#pragma once

#include <expected>
#include <filesystem>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "savetinker/byte_buffer.hpp"
#include "savetinker/manifest.hpp"
#include "savetinker/repository.hpp"

namespace st {

struct PackageFile {
    std::string path;
    Bytes content;

    std::string_view text() const { return {reinterpret_cast<const char*>(content.data()), content.size()}; }
};

struct EditorPackage {
    EditorManifest manifest;
    std::vector<PackageFile> files;

    const PackageFile* find(std::string_view path) const;
};

struct PackageLimits {
    std::size_t maxFiles = 512;
    std::uint64_t maxFileSize = 16u << 20;
    std::uint64_t maxTotalSize = 32u << 20;
    std::uint64_t maxIconSize = 64u << 10;
};

std::expected<std::vector<PackageFile>, std::string> readZip(ByteView zip, const PackageLimits& limits = {});
Bytes writeZip(const std::vector<PackageFile>& files);
std::expected<EditorPackage, std::string> openPackage(ByteView zip, const PackageLimits& limits = {});

struct InstalledEditorInfo {
    std::filesystem::path directory;
    EditorManifest manifest;
    std::string repoUrl;
    std::string packageSha256;
    std::string installedAt;
};

struct BrokenEditor {
    std::filesystem::path directory;
    std::string error;
};

// Editors and libraries live in <root>/<id>/. Loose shared modules in <root>/_lib/ are still found by require.
class EditorStore {
public:
    explicit EditorStore(std::filesystem::path root);

    // Keeps list() in memory until install, remove or invalidate(): the app asks for it every frame, and on a
    // 3DS SD card reading each manifest takes long enough to slow scrolling. Off by default.
    void setCaching(bool on);
    // Call after editor folders changed behind the store's back (FTP, a copy by hand).
    void invalidate() const;
    // Changes whenever list() may return something new.
    std::uint64_t revision() const;

    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path libraryDir() const { return root_ / "_lib"; }

    std::vector<InstalledEditorInfo> list(std::vector<BrokenEditor>* broken = nullptr) const;
    std::vector<InstalledEditorInfo> forGame(std::string_view platform, std::string_view titleId) const;
    std::optional<InstalledEditorInfo> find(std::string_view id) const;
    std::expected<EditorPackage, std::string> load(std::string_view id) const;

    std::expected<InstalledEditorInfo, std::string> install(const EditorPackage& package, const std::string& repoUrl,
                                                            const std::string& packageSha256);
    std::expected<void, std::string> remove(std::string_view id);

    std::vector<InstalledEditor> installedVersions() const;

    // Dependencies of `manifest`, and of those, that are not installed in a fitting version.
    std::vector<Dependency> missingDependencies(const EditorManifest& manifest) const;
    // Folders of every installed dependency, nearest first, for require.
    std::vector<std::filesystem::path> dependencyFolders(const EditorManifest& manifest) const;
    std::vector<std::string> dependents(std::string_view id) const;

private:
    std::vector<InstalledEditorInfo> scan(std::vector<BrokenEditor>* broken) const;
    // Call with caching on and the mutex held.
    const std::vector<InstalledEditorInfo>& kept() const;

    struct Cache {
        std::mutex mutex;
        bool on = false;
        bool valid = false;
        std::uint64_t revision = 0;
        std::vector<InstalledEditorInfo> editors;
        std::vector<BrokenEditor> broken;
    };

    std::filesystem::path root_;
    std::unique_ptr<Cache> cache_ = std::make_unique<Cache>();
};

}
