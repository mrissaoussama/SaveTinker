#include "savetinker/file_util.hpp"
#include "savetinker/platform.hpp"

#include "savetinker/checksum.hpp"
#include "savetinker/file_saves.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <stdexcept>

#ifdef _WIN32
#include <io.h>
#elif !defined(__SWITCH__) && !defined(__3DS__)
#include <unistd.h>
#endif

namespace st {

namespace fs = std::filesystem;

namespace {

constexpr std::array<std::pair<SaveKind, std::string_view>, 8> kindNames{{
    {SaveKind::Account, "account"},
    {SaveKind::Device, "device"},
    {SaveKind::Bcat, "bcat"},
    {SaveKind::Cache, "cache"},
    {SaveKind::System, "system"},
    {SaveKind::ExtData, "extdata"},
    {SaveKind::DsCard, "ds-card"},
    {SaveKind::File, "file"},
}};

// Windows refuses device names, trailing dots or spaces, and some characters in file names.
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

constexpr std::string_view kTempSuffix = ".savetinker-tmp";

// Writes and flushes to the disk, so a rename right after never exposes a half-written file.
bool writeSynced(const fs::path& path, ByteView data) {
#ifdef _WIN32
    std::FILE* file = _wfopen(path.c_str(), L"wb");
#else
    std::FILE* file = std::fopen(path.c_str(), "wb");
#endif
    if (!file) return false;
    bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size();
    ok = std::fflush(file) == 0 && ok;
#ifdef _WIN32
    ok = _commit(_fileno(file)) == 0 && ok;
#elif !defined(__SWITCH__) && !defined(__3DS__)
    ok = fsync(fileno(file)) == 0 && ok;
#endif
    return std::fclose(file) == 0 && ok;
}

}

std::string_view saveKindName(SaveKind kind) {
    for (const auto& [value, name] : kindNames)
        if (value == kind) return name;
    return "unknown";
}

std::optional<SaveKind> parseSaveKind(std::string_view name) {
    for (const auto& [value, known] : kindNames)
        if (known == name) return value;
    return std::nullopt;
}

std::string SaveInfo::slotName() const {
    std::string name(saveKindName(kind));
    if (kind == SaveKind::Account && !userId.empty()) name += "-" + userId;
    // Index 0 keeps the plain name that older backups use.
    if (kind == SaveKind::Cache && saveDataIndex > 0) name += "-" + std::to_string(saveDataIndex);
    if (kind == SaveKind::File) {
        name += "-";
        for (unsigned char c : pathToUtf8(path.stem())) name += std::isalnum(c) ? static_cast<char>(c) : '_';
        // Same-named files in different folders get their own slot.
        const auto u8 = path.lexically_normal().generic_u8string();
        const std::string full(u8.begin(), u8.end());
        name += std::format("-{:08x}", crc32({reinterpret_cast<const std::uint8_t*>(full.data()), full.size()}));
    }
    return name;
}

DirectorySaveMount::DirectorySaveMount(fs::path root, CommitHook commitHook, std::uint64_t chunkSize, bool atomicWrites)
    : root_(std::move(root)), commitHook_(std::move(commitHook)), chunkSize_(chunkSize), atomicWrites_(atomicWrites) {}

bool isSafeSavePath(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos)
        return false;
    for (std::size_t start = 0; start <= path.size();) {
        const auto end = std::min(path.find('/', start), path.size());
        if (!isPortableComponent(path.substr(start, end - start))) return false;
        start = end + 1;
    }
    try {
        const fs::path relative = fs::path(path).lexically_normal();
        return !relative.empty() && !relative.is_absolute() && *relative.begin() != ".." && *relative.begin() != ".";
    } catch (const std::exception&) {
        return false;
    }
}

fs::path DirectorySaveMount::resolve(const std::string& path) const {
    if (!isSafeSavePath(path)) throw std::invalid_argument("path escapes save root: " + path);
    return root_ / fs::path(path).lexically_normal();
}

std::vector<SaveFileEntry> DirectorySaveMount::listFiles() {
    std::vector<SaveFileEntry> entries;
    std::error_code error;
    fs::recursive_directory_iterator it(root_, fs::directory_options::skip_permission_denied, error);
    if (error) throw std::runtime_error("cannot list the save: " + error.message());
    for (const fs::recursive_directory_iterator end; it != end; it.increment(error)) {
        if (error) throw std::runtime_error("cannot list the save: " + error.message());
        std::error_code ignored;
        if (!it->is_regular_file(ignored)) continue;
        // Left by a write that was cut off. Removed only while the original is there, as it may be the sole copy.
        if (const auto& native = it->path().native(); native.ends_with(fs::path(kTempSuffix).native())) {
            if (fs::exists(fs::path(native.substr(0, native.size() - fs::path(kTempSuffix).native().size())), ignored))
                fs::remove(it->path(), ignored);
            continue;
        }
        entries.push_back({relativePath(it->path(), root_), it->file_size()});
    }
    std::ranges::sort(entries, {}, &SaveFileEntry::path);
    return entries;
}

Bytes DirectorySaveMount::read(const std::string& path) {
    std::ifstream stream(resolve(path), std::ios::binary);
    if (!stream) throw std::runtime_error("cannot open " + path);
    return Bytes(std::istreambuf_iterator<char>(stream), {});
}

void DirectorySaveMount::writeAtomic(const fs::path& target, const std::string& path, ByteView data) {
    fs::path temporary = target;
    temporary += kTempSuffix;
    std::error_code error;
    if (!writeSynced(temporary, data)) {
        fs::remove(temporary, error);
        throw std::runtime_error("cannot write " + path + " (is the disk full?)");
    }
    replaceFile(temporary, target, error);
    if (error) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw std::runtime_error("cannot replace " + path + ": " + error.message());
    }
}

void DirectorySaveMount::write(const std::string& path, ByteView data) {
    const auto target = resolve(path);
    fs::create_directories(target.parent_path());
    if (atomicWrites_) {
        writeAtomic(target, path, data);
        return;
    }
    std::error_code error;
    const std::uint64_t existing = fs::file_size(target, error);
    const std::uint64_t oldSize = error ? 0 : existing;
    makeRoom(oldSize, data.size());
    // A file that keeps its size is overwritten in place, so a write cut short leaves its size intact.
    const bool inPlace = !error && existing == data.size();
    // The journal holds `chunkSize_` bytes between commits, across all files. A file that fits is written in one
    // commit; a larger one is split, and the pre-write backup is the fallback.
    const bool budgeted = chunkSize_ > 0 && commitHook_;
    if (budgeted && uncommitted_ > 0 && uncommitted_ + data.size() > chunkSize_) {
        commitHook_();
        uncommitted_ = 0;
    }
    std::uint64_t written = 0;
    do {
        if (budgeted && uncommitted_ >= chunkSize_) {
            commitHook_();
            uncommitted_ = 0;
        }
        const auto mode = std::ios::binary | (inPlace ? std::ios::in | std::ios::out : written == 0 ? std::ios::trunc : std::ios::app);
        std::ofstream stream(target, mode);
        if (!stream) throw std::runtime_error("cannot write " + path);
        if (inPlace) stream.seekp(static_cast<std::streamoff>(written));
        const std::uint64_t room = budgeted ? chunkSize_ - uncommitted_ : data.size() - written;
        const auto length = std::min<std::uint64_t>(room, data.size() - written);
        stream.write(reinterpret_cast<const char*>(data.data() + written), static_cast<std::streamsize>(length));
        stream.close();
        if (!stream) throw std::runtime_error("write failed for " + path);
        written += length;
        uncommitted_ += length;
    } while (written < data.size());
}

void DirectorySaveMount::remove(const std::string& path) {
    fs::remove(resolve(path));
}

void DirectorySaveMount::commit() {
    if (commitHook_) commitHook_();
    uncommitted_ = 0;
}

std::expected<std::shared_ptr<GameData>, std::string> Platform::openGameData(const std::string&) {
    return std::unexpected("reading game files is not supported on this console");
}

std::string relativePath(const fs::path& path, const fs::path& root) {
    const std::string full = path.generic_string();
    std::string prefix = root.generic_string();
    if (!prefix.empty() && prefix.back() != '/') prefix += '/';
    if (full.starts_with(prefix)) return full.substr(prefix.size());
    return path.lexically_relative(root).generic_string();
}

Document loadDocument(SaveMount& mount, const MountOpener& reopen) {
    Document document;
    const auto entries = mount.listFiles();
    std::uint64_t total = 0;
    for (const auto& entry : entries) total += entry.size;
    for (const auto& entry : entries) {
        if (reopen && total > kEagerLoadLimit && entry.size > kLazyFileSize) {
            document.addLazyFile(entry.path, entry.size, [reopen, path = entry.path] {
                auto mounted = reopen();
                if (!mounted) throw std::runtime_error("cannot read " + path + ": " + mounted.error());
                return (*mounted)->read(path);
            });
        } else {
            document.addFile(entry.path, mount.read(entry.path));
        }
    }
    return document;
}

void storeDocument(const Document& document, SaveMount& mount) {
    // Only files that were edited are compared with what is on disk; the rest were never changed.
    std::vector<std::string> written;
    for (const auto& name : document.touchedFiles()) {
        const auto& content = document.file(name).bytes();
        if (mount.read(name) != content) {
            mount.write(name, content);
            written.push_back(name);
        }
    }
    mount.commit();
    // Read back what was committed: a big file goes out in parts (Switch journal), so a failed part shows here.
    for (const auto& name : written)
        if (mount.read(name) != document.file(name).bytes())
            throw std::runtime_error("the save reads back different from what was written (" + name + "); restore the backup");
}

}
