#pragma once

#include "savetinker/network.hpp"

namespace st {

class CurlHttpClient : public HttpClient {
public:
    // `caBundle` is a PEM file of trusted certificates, for consoles whose TLS library has none built in.
    explicit CurlHttpClient(std::string userAgent, std::string caBundle = {});
    ~CurlHttpClient() override;

    std::expected<HttpResponse, std::string> get(const std::string& url, std::uint64_t maxBytes,
                                                 const ProgressCallback& progress = {}) override;

private:
    std::string userAgent_;
    std::string caBundle_;
};

}
