#include "savetinker/editor_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <chrono>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>

#include <miniz.h>

#include "game_target_json.hpp"
#include "savetinker/checksum.hpp"
#include "savetinker/file_util.hpp"
#include "savetinker/platform.hpp"
#include "savetinker/version.hpp"

namespace st {

namespace fs = std::filesystem;

namespace {

constexpr const char* kOriginFile = ".savetinker.json";

// Names Windows maps to devices whatever the extension (NUL.txt is NUL), and names it silently
// trims (a trailing dot or space), which would let two package paths land on one file.
bool isPortableComponent(std::string_view name) {
    if (name.empty() || name.back() == '.' || name.back() == ' ') return name == "." || name == "..";
    std::string stem(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (auto& c : stem) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const char* device : {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"})
        if (stem == device) return false;
    if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9') return false;
    return std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || std::strchr("<>\"|?*", c); });
}

bool isSafePackagePath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.find('\\') != std::string_view::npos ||
        path.find(':') != std::string_view::npos)
        return false;
    for (std::size_t start = 0; start <= path.size();) {
        const auto end = std::min(path.find('/', start), path.size());
        if (!isPortableComponent(path.substr(start, end - start))) return false;
        start = end + 1;
    }
    try {
        const fs::path normalized = fs::path(path).lexically_normal();
        return !normalized.empty() && *normalized.begin() != ".." && normalized.generic_string() == path;
    } catch (const std::exception&) {
        return false;  // bad UTF-8 on Windows
    }
}

Bytes readFile(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("cannot read " + path.string());
    return Bytes(std::istreambuf_iterator<char>(stream), {});
}

void writeFile(const fs::path& path, ByteView data) {
    fs::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    stream.close();
    if (!stream) throw std::runtime_error("cannot write " + path.string());
}

// Delete every folder directly under root whose manifest carries this id, except keep, and only when its own
// version is not newer than keepVersion. Used after an install to clear stale copies of the same id that sit
// under a different folder name (such as a dev build pushed over FTP).
void pruneSameId(const fs::path& root, std::string_view id, const fs::path& keep, std::string_view keepVersion) {
    const auto ceiling = Version::parse(keepVersion);
    std::error_code error;
    if (!fs::is_directory(root, error)) return;
    for (const auto& entry : fs::directory_iterator(root, error)) {
        std::error_code ignored;
        if (!entry.is_directory(ignored)) continue;
        if (fs::equivalent(entry.path(), keep, ignored)) continue;
        const auto name = entry.path().filename().string();
        if (name.starts_with('_') || name.starts_with('.')) continue;
        try {
            const auto bytes = readFile(entry.path() / "manifest.json");
            const auto manifest = parseManifest(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            if (!manifest || manifest->id != id) continue;
            const auto theirs = Version::parse(manifest->version);
            if (ceiling && theirs && *theirs > *ceiling) continue;  // keep a strictly newer local build
            removeTree(entry.path(), ignored);
        } catch (...) {
            // A folder without a readable manifest is not one of ours; leave it be.
        }
    }
}

std::string stripCommonFolder(std::vector<PackageFile>& files) {
    if (files.empty()) return {};
    const auto slash = files.front().path.find('/');
    if (slash == std::string::npos) return {};
    const std::string prefix = files.front().path.substr(0, slash + 1);
    const bool shared = std::ranges::all_of(files, [&](const PackageFile& f) { return f.path.starts_with(prefix); });
    if (!shared) return {};
    for (auto& file : files) file.path.erase(0, prefix.size());
    return prefix;
}

}

const PackageFile* EditorPackage::find(std::string_view path) const {
    auto found = std::ranges::find(files, path, &PackageFile::path);
    return found == files.end() ? nullptr : &*found;
}

std::expected<std::vector<PackageFile>, std::string> readZip(ByteView zip, const PackageLimits& limits) {
    mz_zip_archive archive{};
    if (!mz_zip_reader_init_mem(&archive, zip.data(), zip.size(), 0)) return std::unexpected("not a valid zip file");

    std::vector<PackageFile> files;
    std::string error;
    std::uint64_t total = 0;
    const mz_uint count = mz_zip_reader_get_num_files(&archive);
    for (mz_uint i = 0; i < count && error.empty(); ++i) {
        mz_zip_archive_file_stat stat;
        if (!mz_zip_reader_file_stat(&archive, i, &stat)) { error = "corrupt zip entry"; break; }
        if (stat.m_is_directory) continue;
        const std::string path = stat.m_filename;
        if (!isSafePackagePath(path)) { error = "unsafe path in package: " + path; break; }
        if (files.size() >= limits.maxFiles) { error = "package has too many files"; break; }
        if (stat.m_uncomp_size > limits.maxFileSize) { error = "file too large: " + path; break; }
        total += stat.m_uncomp_size;
        if (total > limits.maxTotalSize) { error = "package too large"; break; }

        Bytes content(static_cast<std::size_t>(stat.m_uncomp_size));
        if (!mz_zip_reader_extract_to_mem(&archive, i, content.data(), content.size(), 0)) {
            error = "cannot extract " + path;
            break;
        }
        files.push_back({path, std::move(content)});
    }
    mz_zip_reader_end(&archive);
    if (!error.empty()) return std::unexpected(error);
    std::ranges::sort(files, {}, &PackageFile::path);
    return files;
}

Bytes writeZip(const std::vector<PackageFile>& files) {
    mz_zip_archive archive{};
    if (!mz_zip_writer_init_heap(&archive, 0, 0)) throw std::runtime_error("cannot create zip");
    for (const auto& file : files) {
        if (!mz_zip_writer_add_mem(&archive, file.path.c_str(), file.content.data(), file.content.size(), MZ_DEFAULT_COMPRESSION)) {
            mz_zip_writer_end(&archive);
            throw std::runtime_error("cannot add " + file.path);
        }
    }
    void* buffer = nullptr;
    std::size_t size = 0;
    mz_zip_writer_finalize_heap_archive(&archive, &buffer, &size);
    Bytes result(static_cast<std::uint8_t*>(buffer), static_cast<std::uint8_t*>(buffer) + size);
    mz_zip_writer_end(&archive);
    return result;
}

std::expected<EditorPackage, std::string> openPackage(ByteView zip, const PackageLimits& limits) {
    auto files = readZip(zip, limits);
    if (!files) return std::unexpected(files.error());
    EditorPackage package;
    package.files = std::move(*files);
    if (!package.find("manifest.json")) stripCommonFolder(package.files);
    const auto* manifestFile = package.find("manifest.json");
    if (!manifestFile) return std::unexpected("package has no manifest.json");
    auto manifest = parseManifest(manifestFile->text());
    if (!manifest) return std::unexpected("manifest.json: " + manifest.error());
    package.manifest = std::move(*manifest);
    if (!package.manifest.library() && !package.find(package.manifest.entry))
        return std::unexpected("entry script '" + package.manifest.entry + "' is missing");
    return package;
}

EditorStore::EditorStore(fs::path root) : root_(std::move(root)) {}

void EditorStore::setCaching(bool on) {
    const std::lock_guard lock(cache_->mutex);
    cache_->on = on;
    cache_->valid = false;
}

void EditorStore::invalidate() const {
    const std::lock_guard lock(cache_->mutex);
    cache_->valid = false;
    ++cache_->revision;
}

std::uint64_t EditorStore::revision() const {
    const std::lock_guard lock(cache_->mutex);
    return cache_->revision;
}

std::vector<InstalledEditorInfo> EditorStore::list(std::vector<BrokenEditor>* broken) const {
    const std::lock_guard lock(cache_->mutex);
    if (!cache_->on) return scan(broken);
    const auto& editors = kept();
    if (broken) broken->insert(broken->end(), cache_->broken.begin(), cache_->broken.end());
    return editors;
}

const std::vector<InstalledEditorInfo>& EditorStore::kept() const {
    if (!cache_->valid) {
        cache_->broken.clear();
        cache_->editors = scan(&cache_->broken);
        cache_->valid = true;
    }
    return cache_->editors;
}

std::vector<InstalledEditorInfo> EditorStore::scan(std::vector<BrokenEditor>* broken) const {
    std::vector<InstalledEditorInfo> editors;
    std::error_code error;
    if (!fs::is_directory(root_, error)) return editors;
    for (const auto& entry : fs::directory_iterator(root_, error)) {
        const auto name = entry.path().filename().string();
        std::error_code ignored;
        if (!entry.is_directory(ignored) || name.starts_with('_') || name.starts_with('.')) continue;
        try {
            const auto manifestBytes = readFile(entry.path() / "manifest.json");
            auto manifest = parseManifest(std::string_view(reinterpret_cast<const char*>(manifestBytes.data()), manifestBytes.size()));
            if (!manifest) throw std::runtime_error(manifest.error());
            InstalledEditorInfo info{entry.path(), std::move(*manifest), {}, {}, {}};
            std::ifstream originStream(entry.path() / kOriginFile);
            if (originStream) {
                const auto origin = nlohmann::json::parse(originStream, nullptr, false);
                auto text = [&](const char* key) {
                    auto found = origin.find(key);
                    return found != origin.end() && found->is_string() ? found->get<std::string>() : std::string();
                };
                if (origin.is_object()) {
                    info.repoUrl = text("repo_url");
                    info.packageSha256 = text("sha256");
                    info.installedAt = text("installed_at");
                }
            }
            editors.push_back(std::move(info));
        } catch (const std::exception& failure) {
            if (broken) broken->push_back({entry.path(), failure.what()});
        }
    }
    // Two folders can carry the same id (for example a dev copy under a different name). Show one per id:
    // the newest version, and on a tie the folder whose name matches the id. The rest are hidden.
    std::ranges::stable_sort(editors, [](const InstalledEditorInfo& a, const InstalledEditorInfo& b) {
        if (a.manifest.id != b.manifest.id) return a.manifest.id < b.manifest.id;
        const auto va = Version::parse(a.manifest.version), vb = Version::parse(b.manifest.version);
        if (va && vb && !(*va == *vb)) return *va > *vb;
        const bool ca = a.directory.filename() == a.manifest.id, cb = b.directory.filename() == b.manifest.id;
        return ca && !cb;
    });
    const auto extra = std::ranges::unique(editors, {}, [](const InstalledEditorInfo& e) { return e.manifest.id; });
    editors.erase(extra.begin(), extra.end());
    std::ranges::sort(editors, {}, [](const InstalledEditorInfo& e) { return e.manifest.name; });
    return editors;
}

std::vector<InstalledEditorInfo> EditorStore::forGame(std::string_view platform, std::string_view titleId) const {
    // Screens ask every frame.
    std::vector<InstalledEditorInfo> matches;
    const auto collect = [&](const std::vector<InstalledEditorInfo>& editors) {
        for (const auto& editor : editors)
            if (editor.manifest.findGame(platform, titleId)) matches.push_back(editor);
    };
    const std::lock_guard lock(cache_->mutex);
    if (cache_->on) collect(kept());
    else collect(scan(nullptr));
    return matches;
}

std::optional<InstalledEditorInfo> EditorStore::find(std::string_view id) const {
    const auto search = [&](const std::vector<InstalledEditorInfo>& editors) -> std::optional<InstalledEditorInfo> {
        const auto found = std::ranges::find_if(editors, [&](const InstalledEditorInfo& e) { return e.manifest.id == id; });
        return found == editors.end() ? std::nullopt : std::optional(*found);
    };
    const std::lock_guard lock(cache_->mutex);
    return cache_->on ? search(kept()) : search(scan(nullptr));
}

std::expected<EditorPackage, std::string> EditorStore::load(std::string_view id) const {
    const auto editor = find(id);
    if (!editor) return std::unexpected("editor not installed: " + std::string(id));
    EditorPackage package{editor->manifest, {}};
    for (const auto& entry : fs::recursive_directory_iterator(editor->directory)) {
        if (!entry.is_regular_file()) continue;
        const auto relative = relativePath(entry.path(), editor->directory);
        if (relative == kOriginFile) continue;
        package.files.push_back({relative, readFile(entry.path())});
    }
    std::ranges::sort(package.files, {}, &PackageFile::path);
    return package;
}

std::expected<InstalledEditorInfo, std::string> EditorStore::install(const EditorPackage& package, const std::string& repoUrl,
                                                                     const std::string& packageSha256) {
    const auto& id = package.manifest.id;
    if (!isValidEditorId(id) || id.starts_with('_') || id.starts_with('.')) return std::unexpected("invalid editor id");
    const fs::path staging = root_ / (".staging-" + id);
    const fs::path previous = root_ / (".previous-" + id);
    const fs::path target = root_ / id;
    std::error_code ignored;
    try {
        removeTree(staging, ignored);
        removeTree(previous, ignored);
        for (const auto& file : package.files) {
            if (!isSafePackagePath(file.path)) throw std::runtime_error("unsafe path: " + file.path);
            writeFile(staging / file.path, file.content);
        }
        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        const nlohmann::json origin = {{"repo_url", repoUrl}, {"sha256", packageSha256},
                                       {"version", package.manifest.version},
                                       {"installed_at", std::format("{:%Y-%m-%dT%H:%M:%SZ}", now)}};
        const auto originText = origin.dump(2);
        writeFile(staging / kOriginFile, ByteView(reinterpret_cast<const std::uint8_t*>(originText.data()), originText.size()));
        // Move the old copy aside rather than delete it, so a failed swap can put it back.
        const bool replacing = fs::exists(target);
        if (replacing) fs::rename(target, previous);
        try {
            fs::rename(staging, target);
        } catch (...) {
            if (replacing) fs::rename(previous, target, ignored);
            throw;
        }
        removeTree(previous, ignored);
        // Remove any other folder that carries the same id (for example a dev build copied in by hand under a
        // different folder name), so the freshly installed copy is the only one with this id and updates take.
        // A folder whose own version is newer is left alone, so an in-progress local build is not thrown away.
        pruneSameId(root_, id, target, package.manifest.version);
    } catch (const std::exception& error) {
        removeTree(staging, ignored);
        invalidate();
        return std::unexpected(std::string("install failed: ") + error.what());
    }
    invalidate();
    auto installed = find(id);
    if (!installed) return std::unexpected("installed editor could not be read back");
    return *installed;
}

std::expected<void, std::string> EditorStore::remove(std::string_view id) {
    const auto editor = find(id);
    if (!editor) return std::unexpected("editor not installed");
    std::error_code error;
    removeTree(editor->directory, error);
    invalidate();
    if (error) return std::unexpected("cannot remove: " + error.message());
    return {};
}

namespace {

void walkDependencies(const std::vector<InstalledEditorInfo>& installed, const EditorManifest& manifest,
                      std::vector<std::string>& seen, std::vector<std::filesystem::path>* folders, std::vector<Dependency>* missing) {
    for (const auto& dependency : manifest.dependencies) {
        if (std::ranges::find(seen, dependency.id) != seen.end()) continue;
        seen.push_back(dependency.id);
        auto found = std::ranges::find_if(installed, [&](const InstalledEditorInfo& e) { return e.manifest.id == dependency.id; });
        if (found == installed.end() || !versionMatches(dependency.version, found->manifest.version)) {
            if (missing) missing->push_back(dependency);
            continue;
        }
        if (folders) folders->push_back(found->directory);
        walkDependencies(installed, found->manifest, seen, folders, missing);
    }
}

}

std::vector<Dependency> EditorStore::missingDependencies(const EditorManifest& manifest) const {
    std::vector<Dependency> missing;
    std::vector<std::string> seen{manifest.id};
    walkDependencies(list(), manifest, seen, nullptr, &missing);
    return missing;
}

std::vector<fs::path> EditorStore::dependencyFolders(const EditorManifest& manifest) const {
    std::vector<fs::path> folders;
    std::vector<std::string> seen{manifest.id};
    walkDependencies(list(), manifest, seen, &folders, nullptr);
    return folders;
}

std::vector<std::string> EditorStore::dependents(std::string_view id) const {
    std::vector<std::string> names;
    for (const auto& editor : list())
        if (std::ranges::any_of(editor.manifest.dependencies, [&](const Dependency& d) { return d.id == id; }))
            names.push_back(editor.manifest.name);
    return names;
}

std::vector<InstalledEditor> EditorStore::installedVersions() const {
    std::vector<InstalledEditor> result;
    for (const auto& editor : list()) result.push_back({editor.manifest.id, editor.manifest.version, editor.repoUrl});
    return result;
}

}
