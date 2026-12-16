#include "savetinker/file_util.hpp"
#include "ctr_platform.hpp"

#include <3ds.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <iterator>
#include <fstream>
#include <utility>

#include "savetinker/file_saves.hpp"
#include "savetinker/smdh.hpp"

namespace st {

namespace {

constexpr const char* kSaveDevice = "stsave";
constexpr const char* kExtDataDevice = "stext";
constexpr const char* kTwlDevice = "sttwl";
constexpr std::uint32_t kDsiWareHigh = 0x00048004;
constexpr std::size_t kBannerSize = 0x23C0;
constexpr std::uint32_t kApplicationHigh = 0x00040000;
constexpr std::uint32_t kUpdateHigh = 0x0004000E;
constexpr std::uint32_t kAddOnHigh = 0x0004008C;

std::string formatTitleId(std::uint64_t id) {
    return std::format("{:016X}", id);
}

std::string formatVersion(std::uint16_t version) {
    return std::format("{}.{}.{}", (version >> 10) & 0x3F, (version >> 4) & 0x3F, version & 0xF);
}

FS_Path saveArchivePath(std::uint64_t id, std::uint8_t mediaType, std::array<std::uint32_t, 3>& storage) {
    storage = {mediaType, static_cast<std::uint32_t>(id), static_cast<std::uint32_t>(id >> 32)};
    return {PATH_BINARY, sizeof(storage), storage.data()};
}

// Extra data of a title lives on the SD card under the id formed by the middle bits of its title id.
FS_Path extDataPath(std::uint64_t id, std::array<std::uint32_t, 3>& storage) {
    storage = {MEDIATYPE_SD, static_cast<std::uint32_t>(id) >> 8, 0};
    return {PATH_BINARY, sizeof(storage), storage.data()};
}

// The TWL NAND keeps a DSiWare save in its title folder; the folder uses the 00030004 category.
std::string dsiWareFolder(std::uint64_t id) {
    return std::format("/title/{:08x}/{:08x}/data", 0x00030004u, static_cast<std::uint32_t>(id));
}

Bytes readBanner(FS_MediaType mediaType, std::uint64_t id) {
    Bytes banner(kBannerSize);
    if (R_FAILED(FSUSER_GetLegacyBannerData(mediaType, id, banner.data()))) return {};
    return banner;
}

Bytes readSmdh(std::uint64_t id, std::uint8_t mediaType) {
    static const std::uint32_t filePath[] = {0x0, 0x0, 0x2, 0x6E6F6369, 0x0};
    const std::uint32_t archivePath[] = {static_cast<std::uint32_t>(id), static_cast<std::uint32_t>(id >> 32), mediaType, 0x0};
    const FS_Path archive{PATH_BINARY, sizeof(archivePath), archivePath};
    const FS_Path file{PATH_BINARY, sizeof(filePath), filePath};
    Handle handle = 0;
    if (R_FAILED(FSUSER_OpenFileDirectly(&handle, ARCHIVE_SAVEDATA_AND_CONTENT, archive, file, FS_OPEN_READ, 0))) return {};
    Bytes data(kSmdhSize);
    u32 read = 0;
    const Result rc = FSFILE_Read(handle, &read, 0, data.data(), static_cast<u32>(data.size()));
    FSFILE_Close(handle);
    if (R_FAILED(rc) || read != data.size()) return {};
    return data;
}

// Holds off sleep and HOME while a save is written; nested guards leave the outer one in charge.
class WriteGuard {
public:
    WriteGuard() {
        if (depth++ > 0) return;
        sleepWasAllowed = aptIsSleepAllowed();
        homeWasAllowed = aptIsHomeAllowed();
        aptSetSleepAllowed(false);
        aptSetHomeAllowed(false);
    }
    ~WriteGuard() {
        if (--depth > 0) return;
        aptSetHomeAllowed(homeWasAllowed);
        aptSetSleepAllowed(sleepWasAllowed);
    }
    WriteGuard(const WriteGuard&) = delete;
    WriteGuard& operator=(const WriteGuard&) = delete;

private:
    static inline int depth = 0;
    static inline bool sleepWasAllowed = true;
    static inline bool homeWasAllowed = true;
};

// Each archive device takes one mount; mounting it again would unmount the save still in use.
std::atomic<bool> saveOpen{false}, extDataOpen{false}, twlOpen{false};

class DeviceClaim {
public:
    explicit DeviceClaim(std::atomic<bool>& flag) : flag_(flag.exchange(true) ? nullptr : &flag) {}
    DeviceClaim(DeviceClaim&& other) noexcept : flag_(std::exchange(other.flag_, nullptr)) {}
    DeviceClaim& operator=(DeviceClaim&&) = delete;
    ~DeviceClaim() {
        if (flag_) flag_->store(false);
    }
    bool held() const { return flag_ != nullptr; }

private:
    std::atomic<bool>* flag_;
};

class CtrSaveMount : public DirectorySaveMount {
public:
    explicit CtrSaveMount(DeviceClaim claim)
        : DirectorySaveMount(std::string(kSaveDevice) + ":/", [] {
              if (const Result rc = archiveCommitSaveData(kSaveDevice); R_FAILED(rc))
                  throw std::runtime_error(std::format("commit failed (0x{:08X})", static_cast<std::uint32_t>(rc)));
          }),
          claim_(std::move(claim)) {}
    ~CtrSaveMount() override { archiveUnmount(kSaveDevice); }

    void write(const std::string& path, ByteView data) override {
        const WriteGuard guard;
        DirectorySaveMount::write(path, data);
    }
    void commit() override {
        const WriteGuard guard;
        DirectorySaveMount::commit();
    }

private:
    DeviceClaim claim_;
};

// Extra data files and DSiWare saves have a fixed size: they cannot be truncated or grown, only rewritten in
// place or recreated. `folder` is where the save sits inside the archive ("" for its root).
class FixedFileMount : public DirectorySaveMount {
public:
    FixedFileMount(DeviceClaim claim, FS_Archive archive, std::string device, std::string folder = "")
        : DirectorySaveMount(device + ":" + folder + "/"), claim_(std::move(claim)), archive_(archive), device_(std::move(device)),
          folder_(std::move(folder)) {}
    ~FixedFileMount() override {
        FSUSER_CloseArchive(archive_);
        archiveUnmount(device_.c_str());
    }

    void write(const std::string& path, ByteView data) override {
        const WriteGuard guard;
        const std::string fsPath = archivePath(path);
        // One file's size, not a listing of the whole archive for every write.
        std::uint64_t size = 0;
        bool exists = false;
        Handle file = 0;
        if (R_SUCCEEDED(FSUSER_OpenFile(&file, archive_, fsMakePath(PATH_ASCII, fsPath.c_str()), FS_OPEN_READ, 0))) {
            u64 found = 0;
            exists = R_SUCCEEDED(FSFILE_GetSize(file, &found));
            size = found;
            FSFILE_Close(file);
        }
        if (!exists) {
            createAndFill(fsPath, path, data);
            return;
        }
        if (size == data.size()) {
            fill(fsPath, path, data);
            return;
        }
        // New size means a new file: write it beside the old one before deleting the old (no journal here).
        const std::string temporary = fsPath + ".savetinker-tmp";
        FSUSER_DeleteFile(archive_, fsMakePath(PATH_ASCII, temporary.c_str()));
        const bool staged = tryCreateAndFill(temporary, data);
        if (const Result rc = FSUSER_DeleteFile(archive_, fsMakePath(PATH_ASCII, fsPath.c_str())); R_FAILED(rc)) {
            if (staged) FSUSER_DeleteFile(archive_, fsMakePath(PATH_ASCII, temporary.c_str()));
            throw std::runtime_error(std::format("cannot replace {} (0x{:08X})", path, static_cast<std::uint32_t>(rc)));
        }
        if (staged && (rename(temporary, fsPath) || rename(temporary, fsPath))) return;
        // No room for both copies, or no rename: write in place; the backup is the fallback.
        try {
            createAndFill(fsPath, path, data);
        } catch (const std::exception& error) {
            if (staged) throw std::runtime_error(std::format("{}; the new data is in {}:{}", error.what(), device_, temporary));
            throw;
        }
        if (staged) FSUSER_DeleteFile(archive_, fsMakePath(PATH_ASCII, temporary.c_str()));
    }

    void remove(const std::string& path) override {
        const std::string fsPath = archivePath(path);
        if (const Result rc = FSUSER_DeleteFile(archive_, fsMakePath(PATH_ASCII, fsPath.c_str())); R_FAILED(rc))
            throw std::runtime_error(std::format("cannot delete {} (0x{:08X})", path, static_cast<std::uint32_t>(rc)));
    }

private:
    bool rename(const std::string& from, const std::string& to) {
        return R_SUCCEEDED(FSUSER_RenameFile(archive_, fsMakePath(PATH_ASCII, from.c_str()), archive_, fsMakePath(PATH_ASCII, to.c_str())));
    }

    std::string archivePath(const std::string& path) const {
        if (!isSafeSavePath(path)) throw std::invalid_argument("path escapes save root: " + path);
        return folder_ + "/" + path;
    }

    Result writeAll(const std::string& fsPath, ByteView data, u32& written) {
        Handle file = 0;
        if (const Result rc = FSUSER_OpenFile(&file, archive_, fsMakePath(PATH_ASCII, fsPath.c_str()), FS_OPEN_WRITE, 0); R_FAILED(rc))
            return rc;
        const Result rc = data.empty() ? 0 : FSFILE_Write(file, &written, 0, data.data(), static_cast<u32>(data.size()), FS_WRITE_FLUSH);
        FSFILE_Close(file);
        return rc;
    }

    void fill(const std::string& fsPath, const std::string& path, ByteView data) {
        u32 written = 0;
        const Result rc = writeAll(fsPath, data, written);
        if (R_FAILED(rc) || written != data.size())
            throw std::runtime_error(std::format("cannot write {} (0x{:08X})", path, static_cast<std::uint32_t>(rc)));
    }

    void createAndFill(const std::string& fsPath, const std::string& path, ByteView data) {
        if (const Result rc = FSUSER_CreateFile(archive_, fsMakePath(PATH_ASCII, fsPath.c_str()), 0, data.size()); R_FAILED(rc))
            throw std::runtime_error(std::format("cannot create {} (0x{:08X})", path, static_cast<std::uint32_t>(rc)));
        fill(fsPath, path, data);
    }

    bool tryCreateAndFill(const std::string& fsPath, ByteView data) {
        if (R_FAILED(FSUSER_CreateFile(archive_, fsMakePath(PATH_ASCII, fsPath.c_str()), 0, data.size()))) return false;
        u32 written = 0;
        if (R_SUCCEEDED(writeAll(fsPath, data, written)) && written == data.size()) return true;
        FSUSER_DeleteFile(archive_, fsMakePath(PATH_ASCII, fsPath.c_str()));
        return false;
    }

    DeviceClaim claim_;
    FS_Archive archive_;
    std::string device_;
    std::string folder_;
};

class DsCardMount : public SaveMount {
public:
    explicit DsCardMount(DsCard::Info card) : card_(std::move(card)) {}

    std::vector<SaveFileEntry> listFiles() override { return {{"save.bin", card_.size}}; }

    Bytes read(const std::string& path) override {
        if (path != "save.bin") throw std::runtime_error("no such file: " + path);
        if (pending_) return *pending_;
        auto data = DsCard::read(card_);
        if (!data) throw std::runtime_error(data.error());
        return *data;
    }

    void write(const std::string& path, ByteView data) override {
        if (path != "save.bin") throw std::runtime_error("DS cartridges only hold save.bin");
        pending_ = Bytes(data.begin(), data.end());
    }

    void remove(const std::string&) override { throw std::runtime_error("cannot remove the cartridge save"); }
    bool singleFile() const override { return true; }

    void commit() override {
        if (!pending_) return;
        const WriteGuard guard;
        if (auto written = DsCard::write(card_, *pending_); !written) throw std::runtime_error(written.error());
        pending_.reset();
    }

private:
    DsCard::Info card_;
    std::optional<Bytes> pending_;
};

// Game files stay mounted while an editor holds them, so each mount takes a free device name.
std::array<std::atomic<bool>, 8> romfsSlots{};

class RomfsGameData : public DirectoryGameData {
public:
    RomfsGameData(std::string device, std::size_t slot)
        : DirectoryGameData(device + ":/"), device_(std::move(device)), slot_(slot) {}
    ~RomfsGameData() override {
        romfsUnmount(device_.c_str());
        romfsSlots[slot_].store(false);
    }

private:
    std::string device_;
    std::size_t slot_;
};

}

CtrPlatform::CtrPlatform() {
    amReady_ = R_SUCCEEDED(amInit());
    cfgReady_ = R_SUCCEEDED(cfguInit());
}

CtrPlatform::~CtrPlatform() {
    if (cfgReady_) cfguExit();
    if (amReady_) amExit();
}

std::vector<UserAccount> CtrPlatform::users() {
    return {};
}

std::vector<CtrPlatform::InstalledTitle> CtrPlatform::scan() {
    std::vector<InstalledTitle> titles;
    if (!amReady_) return titles;
    std::map<std::uint32_t, std::uint16_t> updates;
    std::map<std::uint32_t, std::vector<std::string>> addOns;
    for (const auto mediaType : {MEDIATYPE_SD, MEDIATYPE_GAME_CARD, MEDIATYPE_NAND}) {
        u32 count = 0;
        if (R_FAILED(AM_GetTitleCount(mediaType, &count)) || count == 0) continue;
        std::vector<u64> ids(count);
        u32 read = 0;
        if (R_FAILED(AM_GetTitleList(&read, mediaType, count, ids.data()))) continue;
        ids.resize(read);
        std::vector<AM_TitleInfo> infos(ids.size());
        const bool haveInfo = R_SUCCEEDED(AM_GetTitleInfo(mediaType, static_cast<u32>(ids.size()), ids.data(), infos.data()));
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const auto high = static_cast<std::uint32_t>(ids[i] >> 32);
            const auto low = static_cast<std::uint32_t>(ids[i]);
            const std::uint16_t version = haveInfo ? infos[i].version : std::uint16_t{0};
            if (mediaType == MEDIATYPE_NAND) {
                // The NAND also holds system titles; only DSiWare has a save to edit there.
                if (high == kDsiWareHigh) titles.push_back({ids[i], static_cast<std::uint8_t>(mediaType), version, {}, {}, true});
            } else if (high == kApplicationHigh) {
                titles.push_back({ids[i], static_cast<std::uint8_t>(mediaType), version, {}, {}});
            }
            else if (high == kUpdateHigh) updates[low] = version;
            else if (high == kAddOnHigh) addOns[low].push_back(formatTitleId(ids[i]));
        }
    }
    installed_.clear();
    for (auto& title : titles) {
        const auto low = static_cast<std::uint32_t>(title.id);
        if (auto update = updates.find(low); update != updates.end()) title.updateVersion = update->second;
        if (auto owned = addOns.find(low); owned != addOns.end()) title.addOns = owned->second;
        installed_[formatTitleId(title.id)] = title;
    }
    dsCard_ = DsCard::detect();
    return titles;
}

namespace {
constexpr char kDetailsMagic[4] = {'S', 'T', 'D', '1'};

// Reads cache records from a file held in memory.
struct Reader {
    std::vector<std::uint8_t> data;
    std::size_t at = 0;
    template <typename T>
    bool get(T& value) {
        if (data.size() - at < sizeof(T)) return false;
        std::memcpy(&value, data.data() + at, sizeof(T));
        at += sizeof(T);
        return true;
    }
    bool bytes(Bytes& out, std::size_t size) {
        if (data.size() - at < size) return false;
        out.assign(data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + size));
        at += size;
        return true;
    }
    bool magic(const char (&expected)[4]) {
        char seen[4] = {};
        return get(seen) && std::equal(seen, seen + 4, expected);
    }
};
constexpr char kSavesMagic[4] = {'S', 'T', 'S', '2'};

void writeWhole(const std::filesystem::path& path, const std::vector<char>& data) {
    writeFileReplacing(path, std::span(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
}

template <typename T>
void put(std::vector<char>& out, const T& value) {
    const auto* bytes = reinterpret_cast<const char*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(T));
}
}

void CtrPlatform::loadSavesCache() {
    if (savesLoaded_) return;
    savesLoaded_ = true;
    Reader in{readWholeFile(dataRoot() / "cache" / "saves.bin")};
    std::uint32_t count = 0;
    if (!in.magic(kSavesMagic) || !in.get(count)) return;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint64_t id = 0;
        CachedSaves entry;
        if (!in.get(id) || !in.get(entry.mask) || !in.get(entry.saveSize) || !in.get(entry.extDataSize)) break;
        savesCache_[id] = entry;
    }
}

void CtrPlatform::storeSavesCache() {
    std::vector<char> out(kSavesMagic, kSavesMagic + 4);
    put(out, static_cast<std::uint32_t>(savesCache_.size()));
    for (const auto& [id, entry] : savesCache_) {
        put(out, id);
        put(out, entry.mask);
        put(out, entry.saveSize);
        put(out, entry.extDataSize);
    }
    writeWhole(dataRoot() / "cache" / "saves.bin", out);
}

Bytes CtrPlatform::details(const InstalledTitle& title) {
    const auto cachePath = dataRoot() / "cache" / "titles.bin";
    if (!detailsLoaded_) {
        detailsLoaded_ = true;
        // One read: a stream read the SD card in small, slow pieces.
        Reader in{readWholeFile(cachePath)};
        std::uint32_t count = 0;
        if (in.magic(kDetailsMagic) && in.get(count)) {
            for (std::uint32_t i = 0; i < count; ++i) {
                std::uint64_t id = 0;
                std::uint16_t version = 0;
                std::uint32_t size = 0;
                if (!in.get(id) || !in.get(version) || !in.get(size) || size > kBannerSize + kSmdhSize) break;
                Bytes data;
                if (!in.bytes(data, size)) break;
                detailsCache_[{id, version}] = std::move(data);
            }
        }
    }
    const std::uint16_t version = title.updateVersion.value_or(title.version);
    detailsUsed_.insert({title.id, version});
    if (auto found = detailsCache_.find({title.id, version}); found != detailsCache_.end()) return found->second;
    Bytes data = title.dsiWare ? readBanner(MEDIATYPE_NAND, title.id) : readSmdh(title.id, title.mediaType);
    // Game card titles come and go; keep only titles installed on the console.
    if (!data.empty() && title.mediaType != MEDIATYPE_GAME_CARD) {
        detailsCache_[{title.id, version}] = data;
        detailsChanged_ = true;
    }
    return data;
}

void CtrPlatform::saveDetailsCache() {
    // Titles removed, updated or without a save drop out of the file.
    const auto unused = std::erase_if(detailsCache_, [this](const auto& entry) { return !detailsUsed_.contains(entry.first); });
    detailsUsed_.clear();
    if (!detailsChanged_ && unused == 0) return;
    detailsChanged_ = false;
    std::vector<char> out(kDetailsMagic, kDetailsMagic + 4);
    put(out, static_cast<std::uint32_t>(detailsCache_.size()));
    for (const auto& [key, data] : detailsCache_) {
        put(out, key.first);
        put(out, key.second);
        put(out, static_cast<std::uint32_t>(data.size()));
        out.insert(out.end(), data.begin(), data.end());
    }
    writeWhole(dataRoot() / "cache" / "titles.bin", out);
}

const CtrPlatform::InstalledTitle* CtrPlatform::find(const std::string& titleId) {
    if (installed_.empty()) scan();
    const auto found = installed_.find(titleId);
    return found == installed_.end() ? nullptr : &found->second;
}

std::string CtrPlatform::dsTitleId(const std::string& gameCode) {
    return cartridgeTitleId(gameCode);
}

namespace {

// Total size of the files in an archive folder and its subfolders.
std::uint64_t folderSize(FS_Archive archive, const std::u16string& folder) {
    Handle handle = 0;
    const FS_Path path{PATH_UTF16, static_cast<u32>((folder.size() + 1) * sizeof(char16_t)), folder.c_str()};
    if (R_FAILED(FSUSER_OpenDirectory(&handle, archive, path))) return 0;
    std::uint64_t total = 0;
    std::vector<std::u16string> folders;
    std::array<FS_DirectoryEntry, 16> entries{};
    for (u32 count = 0; R_SUCCEEDED(FSDIR_Read(handle, &count, entries.size(), entries.data())) && count > 0;) {
        for (u32 i = 0; i < count; ++i) {
            const auto& entry = entries[i];
            if (!(entry.attributes & FS_ATTRIBUTE_DIRECTORY)) {
                total += entry.fileSize;
                continue;
            }
            const std::u16string name(reinterpret_cast<const char16_t*>(entry.name));
            folders.push_back(folder == u"/" ? u"/" + name : folder + u"/" + name);
        }
    }
    FSDIR_Close(handle);
    for (const auto& sub : folders) total += folderSize(archive, sub);
    return total;
}

// The saves a title has, with their size: its save data and extra data, or its DSiWare save folder.
std::vector<SaveInfo> titleSaves(std::uint64_t id, std::uint8_t mediaType, bool dsiWare, FS_Archive twl) {
    std::vector<SaveInfo> found;
    std::array<std::uint32_t, 3> storage{};
    FS_Archive archive = 0;
    if (dsiWare) {
        Handle folder = 0;
        const std::string path = dsiWareFolder(id);
        if (twl && R_SUCCEEDED(FSUSER_OpenDirectory(&folder, twl, fsMakePath(PATH_ASCII, path.c_str())))) {
            FSDIR_Close(folder);
            found.push_back({formatTitleId(id), SaveKind::Device});
            found.back().size = folderSize(twl, std::u16string(path.begin(), path.end()));
        }
        return found;
    }
    if (R_SUCCEEDED(FSUSER_OpenArchive(&archive, ARCHIVE_USER_SAVEDATA, saveArchivePath(id, mediaType, storage)))) {
        found.push_back({formatTitleId(id), SaveKind::Device});
        found.back().size = folderSize(archive, u"/");
        FSUSER_CloseArchive(archive);
    }
    if (R_SUCCEEDED(FSUSER_OpenArchive(&archive, ARCHIVE_EXTDATA, extDataPath(id, storage)))) {
        found.push_back({formatTitleId(id), SaveKind::ExtData});
        found.back().size = folderSize(archive, u"/");
        FSUSER_CloseArchive(archive);
    }
    return found;
}

}

// One pass over the installed titles that also finds their saves, for saves() to return: the app drops titles
// without a save, so their name and icon are not read at all (as Checkpoint does).
std::vector<TitleInfo> CtrPlatform::titles() {
    u8 language = CFG_LANGUAGE_EN;
    if (cfgReady_) CFGU_GetSystemLanguage(&language);
    std::vector<TitleInfo> result;
    scannedSaves_.clear();
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    double probeTime = 0, detailsTime = 0, parseTime = 0;
    std::size_t probed = 0;
    auto seconds = [](Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); };
    const auto titles = scan();
    const double scanTime = seconds(started);
    FS_Archive twl = 0;
    if (R_FAILED(FSUSER_OpenArchive(&twl, ARCHIVE_NAND_TWL_FS, fsMakePath(PATH_EMPTY, "")))) twl = 0;
    loadSavesCache();
    const bool full = std::exchange(fullScan_, false) || savesCache_.empty();
    std::map<std::uint64_t, CachedSaves> seen;
    std::size_t done = 0;
    for (const auto& title : titles) {
        reportScan(done++, titles.size());
        std::vector<SaveInfo> found;
        // Game cards change; probe them every time.
        const auto cached = savesCache_.find(title.id);
        if (!full && cached != savesCache_.end() && title.mediaType != MEDIATYPE_GAME_CARD) {
            const auto& entry = cached->second;
            if (entry.mask & 1) found.push_back({formatTitleId(title.id), SaveKind::Device, {}, entry.saveSize});
            if (entry.mask & 2) found.push_back({formatTitleId(title.id), SaveKind::ExtData, {}, entry.extDataSize});
        } else {
            const auto probe = Clock::now();
            found = titleSaves(title.id, title.mediaType, title.dsiWare, twl);
            probeTime += seconds(probe);
            ++probed;
        }
        CachedSaves entry;
        for (const auto& save : found) {
            const bool extData = save.kind == SaveKind::ExtData;
            entry.mask |= extData ? 2 : 1;
            (extData ? entry.extDataSize : entry.saveSize) = save.size;
        }
        seen[title.id] = entry;
        if (found.empty()) continue;
        std::ranges::move(found, std::back_inserter(scannedSaves_));
        TitleInfo info;
        info.platform = title.dsiWare ? "nds" : "3ds";
        info.titleId = formatTitleId(title.id);
        info.version = title.updateVersion.value_or(title.version);
        // Version 0 is a game with no update installed; "v0.0.0" in the list says nothing useful.
        if (info.version) info.displayVersion = formatVersion(static_cast<std::uint16_t>(info.version));
        info.addOns = title.addOns;
        const auto detailsStart = Clock::now();
        const Bytes raw = details(title);
        detailsTime += seconds(detailsStart);
        const auto parseStart = Clock::now();
        auto parsed = title.dsiWare ? parseDsBanner(raw, language) : parseSmdh(raw, language);
        parseTime += seconds(parseStart);
        if (auto& smdh = parsed) {
            info.name = std::move(smdh->shortTitle);
            info.publisher = std::move(smdh->publisher);
            info.icon = std::move(smdh->iconTga);
        }
        if (info.name.empty()) info.name = info.titleId;
        result.push_back(std::move(info));
    }
    reportScan(titles.size(), titles.size());
    if (seen != savesCache_) {
        savesCache_ = std::move(seen);
        storeSavesCache();
    }
    scanFresh_ = true;
    if (twl) FSUSER_CloseArchive(twl);
    const auto storeStart = Clock::now();
    saveDetailsCache();
    scanReport_ = std::format("{} titles, {} with saves, {} probed: list {:.2f}s, probe {:.2f}s, names {:.2f}s, icons {:.2f}s, "
                              "store {:.2f}s, total {:.2f}s",
                              titles.size(), result.size(), probed, scanTime, probeTime, detailsTime, parseTime,
                              seconds(storeStart), seconds(started));
    if (dsCard_) {
        TitleInfo card;
        card.platform = "nds";
        card.titleId = dsTitleId(dsCard_->gameCode);
        card.name = dsCard_->title.empty() ? dsCard_->gameCode : dsCard_->title;
        card.publisher = "DS cartridge " + dsCard_->gameCode;
        if (auto banner = parseDsBanner(readBanner(MEDIATYPE_GAME_CARD, 0), language)) {
            card.name = std::move(banner->shortTitle);
            card.icon = std::move(banner->iconTga);
        }
        result.push_back(std::move(card));
    }
    return result;
}

std::vector<SaveInfo> CtrPlatform::saves() {
    std::vector<SaveInfo> result;
    if (scanFresh_) {
        // titles() has just scanned when the app reloads its list.
        result = std::move(scannedSaves_);
        scannedSaves_.clear();
    } else {
        FS_Archive twl = 0;
        if (R_FAILED(FSUSER_OpenArchive(&twl, ARCHIVE_NAND_TWL_FS, fsMakePath(PATH_EMPTY, "")))) twl = 0;
        for (const auto& title : scan()) std::ranges::move(titleSaves(title.id, title.mediaType, title.dsiWare, twl), std::back_inserter(result));
        if (twl) FSUSER_CloseArchive(twl);
    }
    scanFresh_ = false;
    if (dsCard_) result.push_back({dsTitleId(dsCard_->gameCode), SaveKind::DsCard, {}, dsCard_->size});
    return result;
}

std::expected<std::unique_ptr<SaveMount>, std::string> CtrPlatform::mount(const SaveInfo& save) {
    if (save.kind == SaveKind::DsCard) {
        if (!dsCard_ || dsTitleId(dsCard_->gameCode) != save.titleId) return std::unexpected("the DS cartridge was removed");
        if (!dsCard_->error.empty()) return std::unexpected(dsCard_->error);
        return std::make_unique<DsCardMount>(*dsCard_);
    }
    const auto* title = find(save.titleId);
    if (!title) return std::unexpected("title is not installed");
    std::array<std::uint32_t, 3> storage{};
    if (title->dsiWare) {
        DeviceClaim claim(twlOpen);
        if (!claim.held()) return std::unexpected("another save is still open");
        // public.sav and private.sav are FAT images of a fixed size; they are rewritten in place, with no commit.
        archiveUnmount(kTwlDevice);
        const FS_Path empty = fsMakePath(PATH_EMPTY, "");
        if (const Result rc = archiveMount(ARCHIVE_NAND_TWL_FS, empty, kTwlDevice); R_FAILED(rc))
            return std::unexpected(std::format("cannot open the DSiWare save (0x{:08X})", static_cast<std::uint32_t>(rc)));
        FS_Archive archive = 0;
        if (const Result rc = FSUSER_OpenArchive(&archive, ARCHIVE_NAND_TWL_FS, empty); R_FAILED(rc)) {
            archiveUnmount(kTwlDevice);
            return std::unexpected(std::format("cannot open the DSiWare save (0x{:08X})", static_cast<std::uint32_t>(rc)));
        }
        return std::make_unique<FixedFileMount>(std::move(claim), archive, kTwlDevice, dsiWareFolder(title->id));
    }
    if (save.kind == SaveKind::ExtData) {
        DeviceClaim claim(extDataOpen);
        if (!claim.held()) return std::unexpected("another save is still open");
        archiveUnmount(kExtDataDevice);
        if (const Result rc = archiveMount(ARCHIVE_EXTDATA, extDataPath(title->id, storage), kExtDataDevice); R_FAILED(rc))
            return std::unexpected(std::format("cannot open extra data (0x{:08X})", static_cast<std::uint32_t>(rc)));
        FS_Archive archive = 0;
        if (const Result rc = FSUSER_OpenArchive(&archive, ARCHIVE_EXTDATA, extDataPath(title->id, storage)); R_FAILED(rc)) {
            archiveUnmount(kExtDataDevice);
            return std::unexpected(std::format("cannot open extra data (0x{:08X})", static_cast<std::uint32_t>(rc)));
        }
        return std::make_unique<FixedFileMount>(std::move(claim), archive, kExtDataDevice);
    }
    DeviceClaim claim(saveOpen);
    if (!claim.held()) return std::unexpected("another save is still open");
    archiveUnmount(kSaveDevice);
    if (const Result rc = archiveMount(ARCHIVE_USER_SAVEDATA, saveArchivePath(title->id, title->mediaType, storage), kSaveDevice);
        R_FAILED(rc))
        return std::unexpected(std::format("cannot open save data (0x{:08X})", static_cast<std::uint32_t>(rc)));
    return std::make_unique<CtrSaveMount>(std::move(claim));
}

// Games store a secure value with their save to refuse older copies. A restored backup is an older copy,
// so the value is cleared, as Checkpoint and JKSM do; the game writes a new one on its next save.
void CtrPlatform::afterRestore(const SaveInfo& save) {
    if (save.kind != SaveKind::Device) return;
    const auto* title = find(save.titleId);
    if (!title || title->mediaType != MEDIATYPE_SD || title->dsiWare) return;
    const auto low = static_cast<std::uint32_t>(title->id);
    std::uint64_t value = (static_cast<std::uint64_t>(SECUREVALUE_SLOT_SD) << 32) | (((low >> 8) & 0xFFFFF) << 8) | (low & 0xFF);
    u8 existed = 0;
    FSUSER_ControlSecureSave(SECURESAVE_ACTION_DELETE, &value, sizeof(value), &existed, sizeof(existed));
}

std::expected<std::shared_ptr<GameData>, std::string> CtrPlatform::openGameData(const std::string& titleId) {
    const auto* title = find(titleId);
    if (!title) return std::unexpected("title is not installed");
    if (title->dsiWare) return std::unexpected("DSiWare game files cannot be read");
    std::size_t slot = 0;
    while (slot < romfsSlots.size() && romfsSlots[slot].exchange(true)) ++slot;
    if (slot == romfsSlots.size()) return std::unexpected("too many game files open");
    const std::string device = "stgame" + std::to_string(slot);
    const std::vector<std::filesystem::path> mods{std::format("sdmc:/luma/titles/{}/romfs", titleId)};
    if (const Result rc = romfsMountFromTitle(title->id, static_cast<FS_MediaType>(title->mediaType), device.c_str()); R_FAILED(rc)) {
        romfsSlots[slot].store(false);
        const auto reason = std::format("cannot open the game files (0x{:08X})", static_cast<std::uint32_t>(rc));
        auto modded = withModFolders(std::make_shared<UnavailableGameData>(reason), mods);
        if (std::dynamic_pointer_cast<UnavailableGameData>(modded)) return std::unexpected(reason);
        return modded;
    }
    return withModFolders(std::make_shared<RomfsGameData>(device, slot), mods);
}

}
