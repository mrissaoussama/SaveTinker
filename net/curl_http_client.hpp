#pragma once

#include <functional>
#include <mutex>

#include "savetinker/network.hpp"

namespace st {

class CurlHttpClient : public HttpClient {
public:
    // `caBundle` is a PEM file of trusted certificates, for consoles whose TLS library has none built in.
    explicit CurlHttpClient(std::string userAgent, std::string caBundle = {});
    ~CurlHttpClient() override;

    std::expected<HttpResponse, std::string> get(const std::string& url, std::uint64_t maxBytes,
                                                 const ProgressCallback& progress = {}) override;

    // Gets one line per request: timings and whether a new connection was opened.
    void setLogger(std::function<void(const std::string&)> logger) { logger_ = std::move(logger); }

private:
    // One handle for every request: curl keeps the connection and TLS session open between them, so on 3DS
    // a refresh does not pay a new handshake and a new parse of the certificate bundle for each file.
    std::mutex mutex_;
    void* handle_ = nullptr;
    std::string userAgent_;
    std::string caBundle_;
    std::function<void(const std::string&)> logger_;
};

}
