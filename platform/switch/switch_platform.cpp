#include "switch_platform.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>
#include <stdexcept>
#include <switch.h>

#include "savetinker/compression.hpp"
#include "savetinker/manifest.hpp"

namespace st {

namespace {

constexpr const char* kMountName = "stsave";

// [21.0.0+] NACP byte 0x3215 (TitlesDataFormat) = 1 stores the title table as raw deflate: a u16 size, then
// the compressed NacpLanguageEntry[32], in the 0x3000 bytes that held 16 plain entries. libnx reads only the
// plain layout, so the first 16 entries are unpacked in place before picking the language. libounce (Switch 2)
// knows both layouts.
constexpr std::size_t kTitlesDataFormatOffset = 0x3215;

bool unpackTitles([[maybe_unused]] NacpStruct& nacp) {
#ifdef SAVETINKER_SWITCH2
    return true;
#else
    auto* raw = reinterpret_cast<std::uint8_t*>(&nacp);
    if (raw[kTitlesDataFormatOffset] != 1) return true;
    auto* area = reinterpret_cast<std::uint8_t*>(nacp.lang);
    const std::size_t areaSize = sizeof(nacp.lang);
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
#endif
}
constexpr std::uint64_t kFallbackChunkSize = 512 * 1024;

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
    }
    return FsSaveDataType_Account;
}

// Every save goes through the one device name, so only one may be open at a time: a second mount would fail,
// and closing either would unmount the other.
bool saveMounted = false;

class SwitchSaveMount : public DirectorySaveMount {
public:
    explicit SwitchSaveMount(std::uint64_t chunkSize)
        : DirectorySaveMount(std::string(kMountName) + ":/", [] {
              if (const Result rc = fsdevCommitDevice(kMountName); R_FAILED(rc))
                  throw std::runtime_error("commit failed: " + formatResult(rc));
          }, chunkSize) {
        saveMounted = true;
    }
    ~SwitchSaveMount() override {
        fsdevUnmountDevice(kMountName);
        saveMounted = false;
    }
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
    nsReady_ = R_SUCCEEDED(nsInitialize());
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

std::vector<TitleInfo> SwitchPlatform::titles() {
    std::vector<TitleInfo> result;
    if (!nsReady_) return result;
    auto control = std::make_unique<NsApplicationControlData>();
    NsApplicationRecord records[64];
    s32 offset = 0;
    while (true) {
        s32 count = 0;
        if (R_FAILED(nsListApplicationRecord(records, 64, offset, &count)) || count <= 0) break;
        for (s32 i = 0; i < count; ++i) {
            TitleInfo title;
            title.platform = gamePlatform();
            title.titleId = formatTitleId(records[i].application_id);
            title.recentRank = offset + i;
            u64 controlSize = 0;
            if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage, records[i].application_id,
                                                        control.get(), sizeof(NsApplicationControlData), &controlSize))) {
                NacpLanguageEntry* language = nullptr;
                if (unpackTitles(control->nacp) && R_SUCCEEDED(nacpGetLanguageEntry(&control->nacp, &language)) && language) {
                    title.name.assign(language->name, strnlen(language->name, sizeof(language->name)));
                    title.publisher.assign(language->author, strnlen(language->author, sizeof(language->author)));
                }
                title.displayVersion.assign(control->nacp.display_version,
                                            strnlen(control->nacp.display_version, sizeof(control->nacp.display_version)));
                if (controlSize > sizeof(NacpStruct))
                    title.icon.assign(control->icon, control->icon + (controlSize - sizeof(NacpStruct)));
                journalSizes_[title.titleId] = {control->nacp.user_account_save_data_journal_size,
                                                control->nacp.device_save_data_journal_size};
            }
            NsApplicationContentMetaStatus metas[64];
            s32 metaCount = 0;
            if (R_SUCCEEDED(nsListApplicationContentMetaStatus(records[i].application_id, 0, metas, 64, &metaCount))) {
                for (s32 m = 0; m < metaCount; ++m)
                    if (metas[m].meta_type == NcmContentMetaType_AddOnContent)
                        title.addOns.push_back(formatTitleId(metas[m].application_id));
            }
            result.push_back(std::move(title));
        }
        offset += count;
    }
    return result;
}

std::vector<SaveInfo> SwitchPlatform::saves() {
    std::vector<SaveInfo> result;
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User))) return result;
    FsSaveDataInfo infos[32];
    while (true) {
        s64 count = 0;
        if (R_FAILED(fsSaveDataInfoReaderRead(&reader, infos, 32, &count)) || count <= 0) break;
        for (s64 i = 0; i < count; ++i) {
            const auto kind = kindFromType(infos[i].save_data_type);
            if (!kind) continue;
            SaveInfo save;
            save.titleId = formatTitleId(infos[i].application_id);
            save.kind = *kind;
            if (*kind == SaveKind::Account) save.userId = formatUserId(infos[i].uid);
            save.size = infos[i].size;
            save.saveDataId = infos[i].save_data_id;
            if (auto sizes = journalSizes_.find(save.titleId); sizes != journalSizes_.end())
                save.journalSize = *kind == SaveKind::Account ? sizes->second.account : sizes->second.device;
            result.push_back(std::move(save));
        }
    }
    fsSaveDataInfoReaderClose(&reader);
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
    if (saveMounted) return std::unexpected("another save is still open");

    FsSaveDataAttribute attribute{};
    attribute.application_id = parseTitleId(save.titleId);
    attribute.save_data_type = typeFromKind(save.kind);
    if (save.kind == SaveKind::Account) attribute.uid = parseUserId(save.userId);

    FsFileSystem fileSystem;
    const Result rc = fsOpenSaveDataFileSystem(&fileSystem, FsSaveDataSpaceId_User, &attribute);
    if (R_FAILED(rc)) return std::unexpected("cannot open save data: " + formatResult(rc));
    if (fsdevMountDevice(kMountName, fileSystem) == -1) {
        fsFsClose(&fileSystem);
        return std::unexpected("cannot mount save data");
    }

    const std::uint64_t chunkSize = save.journalSize > 0 ? save.journalSize / 2 : kFallbackChunkSize;
    return std::make_unique<SwitchSaveMount>(chunkSize);
}

namespace {

class RomfsGameData : public DirectoryGameData {
public:
    explicit RomfsGameData(std::string device) : DirectoryGameData(device + ":/"), device_(std::move(device)) {}
    ~RomfsGameData() override { romfsUnmount(device_.c_str()); }

private:
    std::string device_;
};

}

std::expected<std::shared_ptr<GameData>, std::string> SwitchPlatform::openGameData(const std::string& titleId) {
    static int mounts = 0;
    const std::string device = "stgame" + std::to_string(mounts++ % 8);
    romfsUnmount(device.c_str());
    // LayeredFS mods live on the SD card; the game reads them in place of its own files, so editors should too.
    const std::vector<std::filesystem::path> mods{std::format("sdmc:/atmosphere/contents/{}/romfs", titleId)};
    if (const Result rc = romfsMountDataStorageFromProgram(parseTitleId(titleId), device.c_str()); R_FAILED(rc)) {
        const auto reason = std::format("cannot open the game files (error 0x{:X})", rc);
        auto modded = withModFolders(std::make_shared<UnavailableGameData>(reason), mods);
        if (std::dynamic_pointer_cast<UnavailableGameData>(modded)) return std::unexpected(reason);
        return modded;
    }
    return withModFolders(std::make_shared<RomfsGameData>(device), mods);
}

}
