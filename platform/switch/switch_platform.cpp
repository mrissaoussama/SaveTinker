#include "switch_platform.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <set>
#include <stdexcept>
#include <switch.h>

#include "savetinker/compression.hpp"
#include "savetinker/manifest.hpp"

namespace st {

namespace {

constexpr const char* kMountName = "stsave";

// [21.0.0+] NACP byte 0x3215 (TitlesDataFormat) = 1 stores the title table as raw deflate: a u16 size, then
// the compressed NacpLanguageEntry[32], in the 0x3000 bytes that held 16 plain entries. libnx and libounce read
// only the plain layout, so the first 16 entries are unpacked in place before picking the language.
constexpr std::size_t kTitlesDataFormatOffset = 0x3215;

bool unpackTitles(NacpStruct& nacp) {
    auto* raw = reinterpret_cast<std::uint8_t*>(&nacp);
    if (raw[kTitlesDataFormatOffset] != 1) return true;
#ifdef SAVETINKER_SWITCH2
    auto& titleTable = nacp.lang_data.lang;
#else
    auto& titleTable = nacp.lang;
#endif
    auto* area = reinterpret_cast<std::uint8_t*>(titleTable);
    const std::size_t areaSize = sizeof(titleTable);
    const std::size_t length = area[0] | (area[1] << 8);
    if (length == 0 || length > areaSize - 2) return false;
    const ByteView packed(area + 2, length);
    auto titles = deflateDecompress(packed, DeflateFormat::Raw, 0x300 * 32);
    if (!titles) titles = deflateDecompress(packed, DeflateFormat::Zlib, 0x300 * 32);
    if (!titles || titles->empty()) return false;
    std::memset(area, 0, areaSize);
    std::memcpy(area, titles->data(), std::min(titles->size(), areaSize));
    raw[kTitlesDataFormatOffset] = 0;
    return true;
}
constexpr std::uint64_t kFallbackChunkSize = 512 * 1024;
// BCAT saves have no journal size in the NACP and are small.
constexpr std::uint64_t kBcatChunkSize = 128 * 1024;
constexpr std::uint64_t kSaveBlock = 0x4000;
constexpr std::uint64_t kExtendStep = 1 << 20;

std::uint64_t alignUp(std::uint64_t value, std::uint64_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

std::string formatResult(Result rc) {
    return std::format("0x{:X} ({}-{})", rc, R_MODULE(rc) + 2000, R_DESCRIPTION(rc));
}

std::string formatTitleId(std::uint64_t id) {
    return std::format("{:016X}", id);
}

std::uint64_t parseTitleId(const std::string& text) {
    return std::stoull(text, nullptr, 16);
}

std::string formatUserId(const AccountUid& uid) {
    return std::format("{:016X}{:016X}", uid.uid[1], uid.uid[0]);
}

AccountUid parseUserId(const std::string& text) {
    AccountUid uid{};
    if (text.size() == 32) {
        uid.uid[1] = std::stoull(text.substr(0, 16), nullptr, 16);
        uid.uid[0] = std::stoull(text.substr(16), nullptr, 16);
    }
    return uid;
}

std::optional<SaveKind> kindFromType(std::uint8_t type) {
    switch (type) {
    case FsSaveDataType_Account: return SaveKind::Account;
    case FsSaveDataType_Device: return SaveKind::Device;
    case FsSaveDataType_Bcat: return SaveKind::Bcat;
    case FsSaveDataType_Cache: return SaveKind::Cache;
    default: return std::nullopt;
    }
}

FsSaveDataType typeFromKind(SaveKind kind) {
    switch (kind) {
    case SaveKind::Account: return FsSaveDataType_Account;
    case SaveKind::Device: return FsSaveDataType_Device;
    case SaveKind::Bcat: return FsSaveDataType_Bcat;
    case SaveKind::Cache: return FsSaveDataType_Cache;
    case SaveKind::System: return FsSaveDataType_System;
    default: break;
    }
    return FsSaveDataType_Account;
}

// Holds off HOME and auto sleep while a save is written; nested guards leave the outer one in charge.
class WriteGuard {
public:
    WriteGuard() {
        if (depth++ > 0) return;
        bool disabled = false;
        restoreSleep = R_SUCCEEDED(appletIsAutoSleepDisabled(&disabled)) && !disabled &&
                       R_SUCCEEDED(appletSetAutoSleepDisabled(true));
        homeBlocked = R_SUCCEEDED(appletBeginBlockingHomeButton(0));
    }
    ~WriteGuard() {
        if (--depth > 0) return;
        if (homeBlocked) appletEndBlockingHomeButton();
        if (restoreSleep) appletSetAutoSleepDisabled(false);
    }
    WriteGuard(const WriteGuard&) = delete;
    WriteGuard& operator=(const WriteGuard&) = delete;

private:
    static inline int depth = 0;
    static inline bool restoreSleep = false;
    static inline bool homeBlocked = false;
};

// Every save goes through the one device name, so only one may be open at a time: a second mount would fail,
// and closing either would unmount the other.
std::atomic<bool> saveMounted{false};

Result openSave(const FsSaveDataAttribute& attribute, FsSaveDataSpaceId space) {
    FsFileSystem fileSystem;
    if (const Result rc = fsOpenSaveDataFileSystem(&fileSystem, space, &attribute); R_FAILED(rc)) return rc;
    if (fsdevMountDevice(kMountName, fileSystem) == -1) {
        fsFsClose(&fileSystem);
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    return 0;
}

class SwitchSaveMount : public DirectorySaveMount {
public:
    SwitchSaveMount(const SaveInfo& save, FsSaveDataAttribute attribute, std::uint64_t chunkSize)
        : DirectorySaveMount(std::string(kMountName) + ":/", [] {
              if (const Result rc = fsdevCommitDevice(kMountName); R_FAILED(rc))
                  throw std::runtime_error("commit failed: " + formatResult(rc));
          }, chunkSize),
          attribute_(attribute), space_(static_cast<FsSaveDataSpaceId>(save.saveDataSpaceId)), saveDataId_(save.saveDataId),
          size_(save.size), journalSize_(save.journalSize) {}
    ~SwitchSaveMount() override {
        if (mounted_) fsdevUnmountDevice(kMountName);
        saveMounted = false;
    }

    void write(const std::string& path, ByteView data) override {
        const WriteGuard guard;
        DirectorySaveMount::write(path, data);
    }
    void commit() override {
        const WriteGuard guard;
        DirectorySaveMount::commit();
    }

protected:
    // A save is created with a fixed size. When a file grows past the free space, the save is extended (as JKSV
    // does) before anything is written, or the write is refused.
    void makeRoom(std::uint64_t oldSize, std::uint64_t newSize) override {
        const std::uint64_t growth = alignUp(newSize, kSaveBlock) - std::min(alignUp(oldSize, kSaveBlock), alignUp(newSize, kSaveBlock));
        if (growth == 0) return;
        const std::uint64_t free = freeSpace();
        if (growth <= free) return;
        if (journalSize_ == 0 || saveDataId_ == 0)
            throw std::runtime_error(std::format("not enough room in the save ({} KB more needed)", (growth - free + 1023) / 1024));
        const std::uint64_t target = alignUp(size_ + growth - free, kExtendStep);
        commit();
        fsdevUnmountDevice(kMountName);
        mounted_ = false;
        const Result extended = fsExtendSaveDataFileSystem(space_, saveDataId_, static_cast<s64>(target), static_cast<s64>(journalSize_));
        if (const Result rc = openSave(attribute_, space_); R_FAILED(rc))
            throw std::runtime_error("cannot reopen the save: " + formatResult(rc));
        mounted_ = true;
        if (R_FAILED(extended)) throw std::runtime_error("the save is full and cannot grow: " + formatResult(extended));
        size_ = target;
        if (growth > freeSpace()) throw std::runtime_error("the save is still too small after growing it");
    }

private:
    std::uint64_t freeSpace() const {
        FsFileSystem* fileSystem = fsdevGetDeviceFileSystem(kMountName);
        s64 free = 0;
        if (!fileSystem || R_FAILED(fsFsGetFreeSpace(fileSystem, "/", &free)) || free < 0) return 0;
        return static_cast<std::uint64_t>(free);
    }

    FsSaveDataAttribute attribute_;
    FsSaveDataSpaceId space_;
    std::uint64_t saveDataId_;
    std::uint64_t size_;
    std::uint64_t journalSize_;
    bool mounted_ = true;
};

}

std::string SwitchPlatform::gamePlatform() const {
#ifdef SAVETINKER_SWITCH2
    return "switch2";
#else
    return "switch";
#endif
}

SwitchPlatform::SwitchPlatform() {
    accountReady_ = R_SUCCEEDED(accountInitialize(AccountServiceType_Administrator));
    nsReady_ = R_SUCCEEDED(nsRc_ = nsInitialize());
    pmdmntReady_ = R_SUCCEEDED(pmdmntInitialize());
    pminfoReady_ = R_SUCCEEDED(pminfoInitialize());
}

SwitchPlatform::~SwitchPlatform() {
    if (pminfoReady_) pminfoExit();
    if (pmdmntReady_) pmdmntExit();
    if (nsReady_) nsExit();
    if (accountReady_) accountExit();
}

bool SwitchPlatform::appletMode() const {
    const auto type = appletGetAppletType();
    return type != AppletType_Application && type != AppletType_SystemApplication;
}

std::vector<UserAccount> SwitchPlatform::users() {
    std::vector<UserAccount> accounts;
    if (!accountReady_) return accounts;
    AccountUid uids[ACC_USER_LIST_SIZE]{};
    s32 count = 0;
    if (R_FAILED(accountListAllUsers(uids, ACC_USER_LIST_SIZE, &count))) return accounts;
    for (s32 i = 0; i < count; ++i) {
        UserAccount account{formatUserId(uids[i]), {}};
        AccountProfile profile;
        if (R_SUCCEEDED(accountGetProfile(&profile, uids[i]))) {
            AccountProfileBase base{};
            if (R_SUCCEEDED(accountProfileGet(&profile, nullptr, &base)))
                account.nickname.assign(base.nickname, strnlen(base.nickname, sizeof(base.nickname)));
            accountProfileClose(&profile);
        }
        accounts.push_back(std::move(account));
    }
    return accounts;
}

// Switch 2 games can have icons larger than NsApplicationControlData's 0x20000 bytes; a smaller buffer fails.
constexpr std::size_t kControlBufferSize = sizeof(NacpStruct) + 0x100000;

bool SwitchPlatform::readControlData(TitleInfo& title, std::uint64_t applicationId, std::uint8_t* buffer, Result& rc) {
    auto* control = reinterpret_cast<NsApplicationControlData*>(buffer);
    u64 controlSize = 0;
    rc = nsGetApplicationControlData(NsApplicationControlSource_Storage, applicationId, control, kControlBufferSize, &controlSize);
    if (R_FAILED(rc) || controlSize < sizeof(NacpStruct)) return false;
    NacpLanguageEntry* language = nullptr;
    if (unpackTitles(control->nacp) && R_SUCCEEDED(nacpGetLanguageEntry(&control->nacp, &language)) && language) {
        title.name.assign(language->name, strnlen(language->name, sizeof(language->name)));
        title.publisher.assign(language->author, strnlen(language->author, sizeof(language->author)));
    }
    title.displayVersion.assign(control->nacp.display_version,
                                strnlen(control->nacp.display_version, sizeof(control->nacp.display_version)));
    const std::size_t end = std::min<std::size_t>(controlSize, kControlBufferSize);
    if (end > sizeof(NacpStruct)) title.icon.assign(buffer + sizeof(NacpStruct), buffer + end);
    journalSizes_[title.titleId] = {control->nacp.user_account_save_data_journal_size,
                                    control->nacp.device_save_data_journal_size,
                                    control->nacp.cache_storage_journal_size};
    return true;
}

std::vector<TitleInfo> SwitchPlatform::titles() {
    std::vector<TitleInfo> result;
    report_.clear();
    if (!nsReady_) nsReady_ = R_SUCCEEDED(nsRc_ = nsInitialize());
    if (!nsReady_) {
        report_ = std::format("ns unavailable: {}", formatResult(nsRc_));
        return result;
    }
    std::unique_ptr<std::uint8_t, decltype(&std::free)> control(
        static_cast<std::uint8_t*>(std::aligned_alloc(0x1000, kControlBufferSize)), &std::free);
    if (!control) return result;
    std::set<std::uint64_t> known;
    int failures = 0;
    Result lastFailure = 0;
    NsApplicationRecord records[64];
    s32 offset = 0;
    Result listRc = 0;
    while (true) {
        s32 count = 0;
        listRc = nsListApplicationRecord(records, 64, offset, &count);
        if (R_FAILED(listRc) || count <= 0) break;
        for (s32 i = 0; i < count; ++i) {
            TitleInfo title;
            title.platform = gamePlatform();
            title.titleId = formatTitleId(records[i].application_id);
            title.recentRank = offset + i;
            Result rc = 0;
            if (!readControlData(title, records[i].application_id, control.get(), rc)) {
                ++failures;
                lastFailure = rc;
            }
            NsApplicationContentMetaStatus metas[64];
            s32 metaCount = 0;
            if (R_SUCCEEDED(nsListApplicationContentMetaStatus(records[i].application_id, 0, metas, 64, &metaCount))) {
                for (s32 m = 0; m < metaCount; ++m)
                    if (metas[m].meta_type == NcmContentMetaType_AddOnContent)
                        title.addOns.push_back(formatTitleId(metas[m].application_id));
            }
            known.insert(records[i].application_id);
            result.push_back(std::move(title));
        }
        offset += count;
    }
    const std::size_t listed = result.size();

    // Saves of games missing from the application list, as Checkpoint finds them.
    for (const auto space : {FsSaveDataSpaceId_User, FsSaveDataSpaceId_SdUser}) {
        FsSaveDataInfoReader reader;
        if (R_FAILED(fsOpenSaveDataInfoReader(&reader, space))) continue;
        FsSaveDataInfo infos[32];
        while (true) {
            s64 count = 0;
            if (R_FAILED(fsSaveDataInfoReaderRead(&reader, infos, 32, &count)) || count <= 0) break;
            for (s64 i = 0; i < count; ++i) {
                const u64 id = infos[i].application_id;
                if (id == 0 || infos[i].save_data_type == FsSaveDataType_System || !known.insert(id).second) continue;
                TitleInfo title;
                title.platform = gamePlatform();
                title.titleId = formatTitleId(id);
                Result rc = 0;
                if (readControlData(title, id, control.get(), rc)) {
                    result.push_back(std::move(title));
                } else {
                    ++failures;
                    lastFailure = rc;
                }
            }
        }
        fsSaveDataInfoReaderClose(&reader);
    }

    if (R_FAILED(listRc) || failures > 0 || result.size() > listed) {
        report_ = std::format("{} listed, {} from saves", listed, result.size() - listed);
        if (R_FAILED(listRc)) report_ += ", list " + formatResult(listRc);
        if (failures > 0) report_ += std::format(", {} without control data ({})", failures, formatResult(lastFailure));
    }
    return result;
}

std::vector<SaveInfo> SwitchPlatform::saves() {
    std::vector<SaveInfo> result;
    // Cache storage may sit on the SD card instead of the system memory.
    for (const auto space : {FsSaveDataSpaceId_User, FsSaveDataSpaceId_SdUser}) {
        FsSaveDataInfoReader reader;
        if (R_FAILED(fsOpenSaveDataInfoReader(&reader, space))) continue;
        FsSaveDataInfo infos[32];
        while (true) {
            s64 count = 0;
            if (R_FAILED(fsSaveDataInfoReaderRead(&reader, infos, 32, &count)) || count <= 0) break;
            for (s64 i = 0; i < count; ++i) {
                const auto kind = kindFromType(infos[i].save_data_type);
                if (!kind || (space == FsSaveDataSpaceId_SdUser && *kind != SaveKind::Cache)) continue;
                SaveInfo save;
                save.titleId = formatTitleId(infos[i].application_id);
                save.kind = *kind;
                if (*kind == SaveKind::Account) save.userId = formatUserId(infos[i].uid);
                save.size = infos[i].size;
                save.saveDataId = infos[i].save_data_id;
                save.saveDataSpaceId = infos[i].save_data_space_id;
                save.saveDataIndex = infos[i].save_data_index;
                if (auto sizes = journalSizes_.find(save.titleId); sizes != journalSizes_.end()) {
                    switch (*kind) {
                    case SaveKind::Account: save.journalSize = sizes->second.account; break;
                    case SaveKind::Device: save.journalSize = sizes->second.device; break;
                    case SaveKind::Cache: save.journalSize = sizes->second.cache; break;
                    default: break;
                    }
                }
                result.push_back(std::move(save));
            }
        }
        fsSaveDataInfoReaderClose(&reader);
    }
    return result;
}

std::optional<std::string> SwitchPlatform::runningTitleId() {
    if (!pmdmntReady_) return std::nullopt;
    u64 processId = 0;
    if (R_FAILED(pmdmntGetApplicationProcessId(&processId))) return std::nullopt;
    // Launched over a game (or as the application itself), the application process is SaveTinker.
    u64 ownProcessId = 0;
    if (R_SUCCEEDED(svcGetProcessId(&ownProcessId, CUR_PROCESS_HANDLE)) && ownProcessId == processId) return std::nullopt;
    u64 programId = 0;
    if (pminfoReady_ && R_SUCCEEDED(pminfoGetProgramId(&programId, processId))) return formatTitleId(programId);
    return std::string{};
}

std::expected<std::unique_ptr<SaveMount>, std::string> SwitchPlatform::mount(const SaveInfo& save) {
    if (auto running = runningTitleId(); running && (running->empty() || *running == save.titleId))
        return std::unexpected("the game is still running; close it from the HOME menu first");
    if (saveMounted.exchange(true)) return std::unexpected("another save is still open");

    FsSaveDataAttribute attribute{};
    attribute.application_id = parseTitleId(save.titleId);
    attribute.save_data_type = typeFromKind(save.kind);
    if (save.kind == SaveKind::Account) attribute.uid = parseUserId(save.userId);
    if (save.kind == SaveKind::Cache) attribute.save_data_index = save.saveDataIndex;

    const auto space = static_cast<FsSaveDataSpaceId>(save.saveDataSpaceId);
    if (const Result rc = openSave(attribute, space); R_FAILED(rc)) {
        saveMounted = false;
        return std::unexpected("cannot open save data: " + formatResult(rc));
    }

    std::uint64_t chunkSize = save.journalSize > 0 ? save.journalSize / 2 : kFallbackChunkSize;
    if (save.kind == SaveKind::Bcat) chunkSize = kBcatChunkSize;
    return std::make_unique<SwitchSaveMount>(save, attribute, chunkSize);
}

namespace {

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

std::expected<std::shared_ptr<GameData>, std::string> SwitchPlatform::openGameData(const std::string& titleId) {
    std::size_t slot = 0;
    while (slot < romfsSlots.size() && romfsSlots[slot].exchange(true)) ++slot;
    if (slot == romfsSlots.size()) return std::unexpected("too many game files open");
    const std::string device = "stgame" + std::to_string(slot);
    // LayeredFS mods live on the SD card; the game reads them in place of its own files, so editors should too.
    const std::vector<std::filesystem::path> mods{std::format("sdmc:/atmosphere/contents/{}/romfs", titleId)};
    if (const Result rc = romfsMountDataStorageFromProgram(parseTitleId(titleId), device.c_str()); R_FAILED(rc)) {
        romfsSlots[slot].store(false);
        const auto reason = std::format("cannot open the game files (error 0x{:X})", rc);
        auto modded = withModFolders(std::make_shared<UnavailableGameData>(reason), mods);
        if (std::dynamic_pointer_cast<UnavailableGameData>(modded)) return std::unexpected(reason);
        return modded;
    }
    return withModFolders(std::make_shared<RomfsGameData>(device, slot), mods);
}

}
