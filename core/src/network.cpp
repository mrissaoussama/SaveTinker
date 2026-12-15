#include "savetinker/network.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>

#include "savetinker/checksum.hpp"
#include "savetinker/editor_store.hpp"
#include "savetinker/version.hpp"

namespace st {

namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t kMaxIndexSize = 8u << 20;
constexpr std::uint64_t kMaxEditorSize = 32u << 20;
constexpr std::uint64_t kMaxAppSize = 64u << 20;

std::string_view asText(const Bytes& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::optional<std::string> readTextFile(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(stream), {});
}

// One buffered write: on 3DS a stream wrote the SD card in small pieces, and an 18 KB index took seconds.
// Skips the write when the file already holds these bytes.
void writeBinaryFile(const fs::path& path, ByteView data) {
    std::error_code error;
    if (fs::file_size(path, error) == data.size() && !error) {
        if (std::FILE* existing = std::fopen(path.string().c_str(), "rb")) {
            std::vector<std::uint8_t> current(data.size());
            const bool same = std::fread(current.data(), 1, current.size(), existing) == current.size() &&
                              std::equal(current.begin(), current.end(), data.begin());
            std::fclose(existing);
            if (same) return;
        }
    }
    fs::create_directories(path.parent_path());
    std::FILE* file = std::fopen(path.string().c_str(), "wb");
    if (!file) throw std::runtime_error("cannot write " + path.string());
    std::setvbuf(file, nullptr, _IOFBF, std::max<std::size_t>(data.size(), 4096));
    const bool written = std::fwrite(data.data(), 1, data.size(), file) == data.size();
    if (std::fclose(file) != 0 || !written) throw std::runtime_error("cannot write " + path.string());
}

std::string stringField(const nlohmann::json& object, const char* key) {
    auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
}

bool boolField(const nlohmann::json& object, const char* key) {
    auto found = object.find(key);
    return found != object.end() && found->is_boolean() && found->get<bool>();
}

}

bool isHttpsUrl(std::string_view url) {
    constexpr std::string_view scheme = "https://";
    if (url.size() <= scheme.size()) return false;
    for (std::size_t i = 0; i < scheme.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(url[i])) != scheme[i]) return false;
    return true;
}

std::expected<Bytes, std::string> download(HttpClient& client, const std::string& url, std::uint64_t maxBytes,
                                           const ProgressCallback& progress) {
    if (!isHttpsUrl(url)) return std::unexpected("only https:// links are allowed: " + url);
    auto response = client.get(url, maxBytes, progress);
    if (!response) return std::unexpected(response.error());
    if (response->status < 200 || response->status >= 300)
        return std::unexpected(std::format("server answered {} for {}", response->status, url));
    return std::move(response->body);
}

RepoManager::RepoManager(HttpClient& client, fs::path cacheDir) : client_(client), cacheDir_(std::move(cacheDir)) {}

fs::path RepoManager::cachePath(const std::string& url) const {
    const auto digest = sha256(ByteView(reinterpret_cast<const std::uint8_t*>(url.data()), url.size()));
    return cacheDir_ / (toHex(ByteView(digest.data(), 12)) + ".json");
}

std::vector<RepoStatus> RepoManager::refresh(const std::vector<RepoEntry>& repos, RepoCatalog& catalog) {
    std::vector<RepoStatus> statuses;
    for (const auto& repo : repos) {
        RepoStatus status;
        status.url = repo.url;
        using Clock = std::chrono::steady_clock;
        const auto since = [](Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); };
        auto mark = Clock::now();
        auto body = download(client_, repo.url, kMaxIndexSize);
        const double downloaded = since(mark);
        std::optional<RepoIndex> index;
        if (body) {
            mark = Clock::now();
            auto parsed = parseRepoIndex(asText(*body), repo.url);
            const double parseTime = since(mark);
            if (parsed) {
                index = std::move(*parsed);
                mark = Clock::now();
                try {
                    writeBinaryFile(cachePath(repo.url), *body);
                } catch (const std::exception&) {
                }
                if (logger_)
                    logger_(std::format("{}: download {:.2f}s, parse {:.2f}s, cache write {:.2f}s", repo.url, downloaded, parseTime,
                                        since(mark)));
            } else {
                status.error = parsed.error();
            }
        } else {
            status.error = body.error();
        }
        if (!index) {
            if (auto cached = readTextFile(cachePath(repo.url))) {
                if (auto parsed = parseRepoIndex(*cached, repo.url)) {
                    index = std::move(*parsed);
                    status.fromCache = true;
                }
            }
        }
        if (index) {
            status.editorCount = index->editors.size();
            catalog.setRepo({repo.url, repo.enabled, std::move(*index)});
        } else {
            catalog.removeRepo(repo.url);
        }
        statuses.push_back(std::move(status));
    }
    return statuses;
}

bool RepoManager::cacheStale(const std::vector<RepoEntry>& repos, std::chrono::hours maxAge) const {
    return std::ranges::any_of(repos, [&](const RepoEntry& repo) {
        if (!repo.enabled) return false;
        std::error_code error;
        const auto written = fs::last_write_time(cachePath(repo.url), error);
        return error || fs::file_time_type::clock::now() - written > maxAge;
    });
}

std::vector<RepoStatus> RepoManager::loadCached(const std::vector<RepoEntry>& repos, RepoCatalog& catalog) const {
    std::vector<RepoStatus> statuses;
    for (const auto& repo : repos) {
        RepoStatus status;
        status.url = repo.url;
        status.fromCache = true;
        auto cached = readTextFile(cachePath(repo.url));
        std::expected<RepoIndex, std::string> parsed = std::unexpected(std::string("not downloaded yet"));
        if (cached) parsed = parseRepoIndex(*cached, repo.url);
        if (parsed) {
            status.editorCount = parsed->editors.size();
            catalog.setRepo({repo.url, repo.enabled, std::move(*parsed)});
        } else {
            status.error = parsed.error();
        }
        statuses.push_back(std::move(status));
    }
    return statuses;
}

std::expected<Bytes, std::string> RepoManager::downloadEditor(const RepoEditorEntry& editor, const ProgressCallback& progress) {
    auto body = download(client_, editor.downloadUrl, kMaxEditorSize, progress);
    if (!body) return body;
    if (editor.size && body->size() != editor.size)
        return std::unexpected(std::format("size mismatch: expected {} bytes, got {}", editor.size, body->size()));
    if (editor.sha256.empty())
        return std::unexpected("the repository lists no sha256 for this editor, so the download cannot be checked");
    if (toHex(sha256(*body)) != editor.sha256)
        return std::unexpected("checksum mismatch, the download may be corrupt or tampered with");
    return body;
}

std::expected<std::optional<ReleaseInfo>, std::string> parseLatestRelease(std::string_view json, std::string_view currentVersion,
                                                                          std::string_view assetName) {
    const auto root = nlohmann::json::parse(json, nullptr, false);
    if (!root.is_object()) return std::unexpected("invalid release information");
    ReleaseInfo release;
    release.version = stringField(root, "tag_name");
    release.notes = stringField(root, "body");
    release.pageUrl = stringField(root, "html_url");
    const auto latest = Version::parse(release.version);
    const auto current = Version::parse(currentVersion);
    if (!latest) return std::unexpected("release has no usable version tag");
    if (current && *latest <= *current) return std::optional<ReleaseInfo>{};
    if (boolField(root, "draft") || boolField(root, "prerelease")) return std::optional<ReleaseInfo>{};

    if (auto assets = root.find("assets"); assets != root.end() && assets->is_array()) {
        const std::string checksumName = std::string(assetName) + ".sha256";
        for (const auto& asset : *assets) {
            if (!asset.is_object()) continue;
            const auto name = stringField(asset, "name");
            if (name == assetName) release.assetUrl = stringField(asset, "browser_download_url");
            else if (name == checksumName) release.checksumUrl = stringField(asset, "browser_download_url");
        }
    }
    if (release.assetUrl.empty()) return std::unexpected("release " + release.version + " has no " + std::string(assetName));
    if (release.version.starts_with('v') || release.version.starts_with('V')) release.version.erase(0, 1);
    return std::optional<ReleaseInfo>{std::move(release)};
}

namespace {

// Writes every file next to its target first, then swaps them in. Windows will not overwrite a running
// program or a loaded DLL but lets it be renamed, so each old file is moved aside rather than replaced.
// A failure part way puts the old files back.
std::expected<void, std::string> replaceFiles(const std::vector<std::pair<fs::path, ByteView>>& files) {
    auto staged = [](const fs::path& target) { return fs::path(target.string() + ".new"); };
    auto aside = [](const fs::path& target) { return fs::path(target.string() + ".old"); };
    std::error_code ignored;
    auto discardStaged = [&] {
        for (const auto& [target, content] : files) fs::remove(staged(target), ignored);
    };
    try {
        for (const auto& [target, content] : files) writeBinaryFile(staged(target), content);
    } catch (const std::exception& failure) {
        discardStaged();
        return std::unexpected(failure.what());
    }

    struct Swapped {
        fs::path target;
        bool hadOld;
    };
    std::vector<Swapped> swapped;
    for (const auto& [target, content] : files) {
        std::error_code error;
        fs::remove(aside(target), ignored);
        const bool hadOld = fs::exists(target, ignored);
        if (hadOld) fs::rename(target, aside(target), error);
        if (!error) fs::rename(staged(target), target, error);
        if (!error) {
            swapped.push_back({target, hadOld});
            continue;
        }
        if (hadOld && !fs::exists(target, ignored)) fs::rename(aside(target), target, ignored);
        for (auto it = swapped.rbegin(); it != swapped.rend(); ++it) {
            fs::remove(it->target, ignored);
            if (it->hadOld) fs::rename(aside(it->target), it->target, ignored);
        }
        discardStaged();
        return std::unexpected("cannot replace " + target.filename().string() + ": " + error.message());
    }
    // Fails while the old file is in use; the next update clears it.
    for (const auto& item : swapped) fs::remove(aside(item.target), ignored);
    return {};
}

}

AppUpdater::AppUpdater(HttpClient& client, std::string repoSlug, std::string currentVersion, std::string assetName)
    : client_(client), repoSlug_(std::move(repoSlug)), currentVersion_(std::move(currentVersion)), assetName_(std::move(assetName)) {}

std::expected<std::optional<ReleaseInfo>, std::string> AppUpdater::check() {
    if (!configured()) return std::unexpected("no update source configured for this build");
    auto body = download(client_, "https://api.github.com/repos/" + repoSlug_ + "/releases/latest", kMaxIndexSize);
    if (!body) return std::unexpected(body.error());
    return parseLatestRelease(asText(*body), currentVersion_, assetName_);
}

std::expected<void, std::string> AppUpdater::install(const ReleaseInfo& release, const fs::path& target,
                                                     const ProgressCallback& progress) {
    if (release.checksumUrl.empty())
        return std::unexpected("release " + release.version + " has no " + assetName_ + ".sha256, update not installed");
    auto checksum = download(client_, release.checksumUrl, 4096);
    if (!checksum) return std::unexpected("cannot fetch checksum: " + checksum.error());
    std::string expectedHash(asText(*checksum).substr(0, 64));
    std::ranges::transform(expectedHash, expectedHash.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (expectedHash.size() != 64 || !std::ranges::all_of(expectedHash, [](unsigned char c) { return std::isxdigit(c); })) return std::unexpected("the release checksum file is malformed, update not installed");
    auto body = download(client_, release.assetUrl, kMaxAppSize, progress);
    if (!body) return std::unexpected(body.error());
    if (toHex(sha256(*body)) != expectedHash)
        return std::unexpected("checksum mismatch, update not installed");

    if (!assetName_.ends_with(".zip")) return replaceFiles({{target, ByteView(*body)}});

    // A zip holds one top folder (SaveTinker/) with the program and the DLLs it loads.
    PackageLimits limits;
    limits.maxFileSize = limits.maxTotalSize = kMaxAppSize;
    auto files = readZip(*body, limits);
    if (!files) return std::unexpected(files.error());
    std::vector<std::pair<fs::path, ByteView>> replacements;
    for (const auto& file : *files) {
        const auto slash = file.path.find('/');
        if (slash == std::string::npos || slash + 1 == file.path.size()) continue;
        replacements.emplace_back(target.parent_path() / fs::path(file.path.substr(slash + 1)), ByteView(file.content));
    }
    if (replacements.empty()) return std::unexpected("the update archive holds no files");
    return replaceFiles(replacements);
}

}
