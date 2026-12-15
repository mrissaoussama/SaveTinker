#include "curl_http_client.hpp"

#include <curl/curl.h>

#include <format>

namespace st {

namespace {

struct Transfer {
    HttpResponse response;
    std::uint64_t maxBytes;
    bool tooLarge = false;
    const ProgressCallback* progress;
};

std::size_t receive(char* data, std::size_t size, std::size_t count, void* userData) {
    auto& transfer = *static_cast<Transfer*>(userData);
    const std::size_t length = size * count;
    if (transfer.response.body.size() + length > transfer.maxBytes) {
        transfer.tooLarge = true;
        return 0;
    }
    transfer.response.body.insert(transfer.response.body.end(), data, data + length);
    return length;
}

int reportProgress(void* userData, curl_off_t total, curl_off_t received, curl_off_t, curl_off_t) {
    auto& transfer = *static_cast<Transfer*>(userData);
    if (transfer.progress && *transfer.progress)
        (*transfer.progress)(static_cast<std::uint64_t>(received), static_cast<std::uint64_t>(total));
    return 0;
}

}

CurlHttpClient::CurlHttpClient(std::string userAgent, std::string caBundle)
    : userAgent_(std::move(userAgent)), caBundle_(std::move(caBundle)) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

CurlHttpClient::~CurlHttpClient() {
    if (handle_) curl_easy_cleanup(static_cast<CURL*>(handle_));
    curl_global_cleanup();
}

std::expected<HttpResponse, std::string> CurlHttpClient::get(const std::string& url, std::uint64_t maxBytes,
                                                              const ProgressCallback& progress) {
    if (!isHttpsUrl(url)) return std::unexpected("only https:// links are allowed: " + url);
    const std::lock_guard lock(mutex_);
    if (!handle_) handle_ = curl_easy_init();
    if (!handle_) return std::unexpected("cannot start a download");
    CURL* handle = static_cast<CURL*>(handle_);
    // Clears the options of the last request; open connections and TLS sessions stay.
    curl_easy_reset(handle);
#ifdef __3DS__
    // No IPv6 on 3DS; asking for it only adds a DNS round trip.
    curl_easy_setopt(handle, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
#endif

    Transfer transfer{{}, maxBytes, false, &progress};
    char errorText[CURL_ERROR_SIZE] = {};
    curl_easy_setopt(handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle, CURLOPT_USERAGENT, userAgent_.c_str());
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 5L);
    // A redirect must not drop to plain http either.
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(handle, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(handle, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
    curl_easy_setopt(handle, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(handle, CURLOPT_SSL_VERIFYHOST, 2L);
    if (!caBundle_.empty()) curl_easy_setopt(handle, CURLOPT_CAINFO, caBundle_.c_str());
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 64L);
    curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(handle, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, reportProgress);
    curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &transfer);
    curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, errorText);

    const CURLcode code = curl_easy_perform(handle);
    curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &transfer.response.status);
    if (logger_) {
        curl_off_t connect = 0, tls = 0, total = 0;
        long connections = 0;
        curl_easy_getinfo(handle, CURLINFO_CONNECT_TIME_T, &connect);
        curl_easy_getinfo(handle, CURLINFO_APPCONNECT_TIME_T, &tls);
        curl_easy_getinfo(handle, CURLINFO_TOTAL_TIME_T, &total);
        curl_easy_getinfo(handle, CURLINFO_NUM_CONNECTS, &connections);
        logger_(std::format("GET {} -> {} in {:.2f}s (connect {:.2f}s, tls {:.2f}s, {}, {} bytes)", url, transfer.response.status,
                            static_cast<double>(total) / 1e6, static_cast<double>(connect) / 1e6, static_cast<double>(tls) / 1e6,
                            connections ? "new connection" : "reused connection", transfer.response.body.size()));
    }

    if (transfer.tooLarge) return std::unexpected("download is larger than allowed");
    if (code != CURLE_OK) return std::unexpected(errorText[0] ? std::string(errorText) : std::string(curl_easy_strerror(code)));
    return std::move(transfer.response);
}

}
