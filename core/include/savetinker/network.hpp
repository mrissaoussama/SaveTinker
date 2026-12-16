#pragma once

#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "savetinker/byte_buffer.hpp"
#include "savetinker/repository.hpp"
#include "savetinker/settings.hpp"

namespace st {

struct HttpResponse {
    long status = 0;
    Bytes body;
};

using ProgressCallback = std::function<void(std::uint64_t received, std::uint64_t total)>;

class HttpClient {
public:
    virtual ~HttpClient() = default;
    virtual std::expected<HttpResponse, std::string> get(const std::string& url, std::uint64_t maxBytes,
                                                         const ProgressCallback& progress = {}) = 0;
};

// https only.
bool isHttpsUrl(std::string_view url);

std::expected<Bytes, std::string> download(HttpClient& client, const std::string& url, std::uint64_t maxBytes,
                                           const ProgressCallback& progress = {});

struct RepoStatus {
    std::string url;
    bool fromCache = false;
    std::string error;
    std::size_t editorCount = 0;
};

class RepoManager {
public:
    RepoManager(HttpClient& client, std::filesystem::path cacheDir);

    std::vector<RepoStatus> refresh(const std::vector<RepoEntry>& repos, RepoCatalog& catalog);
    std::vector<RepoStatus> loadCached(const std::vector<RepoEntry>& repos, RepoCatalog& catalog) const;
    bool cacheStale(const std::vector<RepoEntry>& repos, std::chrono::hours maxAge) const;

    std::expected<Bytes, std::string> downloadEditor(const RepoEditorEntry& editor, const ProgressCallback& progress = {});

    // Gets one line per refreshed repository: how long each step took.
    void setLogger(std::function<void(const std::string&)> logger) { logger_ = std::move(logger); }

private:
    std::filesystem::path cachePath(const std::string& url) const;
    std::function<void(const std::string&)> logger_;

    HttpClient& client_;
    std::filesystem::path cacheDir_;
};

struct ReleaseInfo {
    std::string version;
    std::string notes;
    std::string pageUrl;
    std::string assetUrl;
    std::string checksumUrl;
};

std::expected<std::optional<ReleaseInfo>, std::string> parseLatestRelease(std::string_view json, std::string_view currentVersion,
                                                                          std::string_view assetName);

class AppUpdater {
public:
    AppUpdater(HttpClient& client, std::string repoSlug, std::string currentVersion, std::string assetName);

    bool configured() const { return !repoSlug_.empty(); }
    std::expected<std::optional<ReleaseInfo>, std::string> check();
    // `installer`, when set, gets the checked download and may install it (empty result: not handled, replace target).
    using Installer = std::function<std::optional<std::expected<void, std::string>>(ByteView)>;
    std::expected<void, std::string> install(const ReleaseInfo& release, const std::filesystem::path& target,
                                             const ProgressCallback& progress = {}, const Installer& installer = {});
    void setAssetName(std::string name) { assetName_ = std::move(name); }
    const std::string& assetName() const { return assetName_; }

private:
    HttpClient& client_;
    std::string repoSlug_;
    std::string currentVersion_;
    std::string assetName_;
};

}
