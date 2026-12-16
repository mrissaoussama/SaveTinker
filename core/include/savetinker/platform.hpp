#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "savetinker/byte_buffer.hpp"
#include "savetinker/document.hpp"
#include "savetinker/game_data.hpp"

namespace st {

struct UserAccount {
    std::string id;
    std::string nickname;
};

enum class SaveKind { Account, Device, Bcat, Cache, System, ExtData, DsCard, File };

std::string_view saveKindName(SaveKind kind);
std::optional<SaveKind> parseSaveKind(std::string_view name);

struct TitleInfo {
    std::string platform;
    std::string titleId;
    std::string name;
    std::string publisher;
    std::string displayVersion;
    std::uint32_t version = 0;
    Bytes icon;
    std::vector<std::string> addOns;
    // Position in the console's own list, most recently played first; -1 when the console gives no order.
    int recentRank = -1;
};

struct SaveInfo {
    std::string titleId;
    SaveKind kind = SaveKind::Account;
    std::string userId;
    std::uint64_t size = 0;
    std::uint64_t journalSize = 0;
    std::uint64_t saveDataId = 0;
    std::filesystem::path path;
    // Switch: where the save lives (FsSaveDataSpaceId) and which cache storage it is.
    std::uint8_t saveDataSpaceId = 0;
    std::uint16_t saveDataIndex = 0;

    std::string slotName() const;
};

struct SaveFileEntry {
    std::string path;
    std::uint64_t size = 0;
};

class SaveMount {
public:
    virtual ~SaveMount() = default;
    virtual std::vector<SaveFileEntry> listFiles() = 0;
    virtual Bytes read(const std::string& path) = 0;
    virtual void write(const std::string& path, ByteView data) = 0;
    virtual void remove(const std::string& path) = 0;
    virtual void commit() = 0;
    // True when the save is one file that cannot be renamed, added to or removed from.
    virtual bool singleFile() const { return false; }
};

// True for a relative path that stays inside a save: no "..", no drive, no leading slash or backslash.
bool isSafeSavePath(std::string_view path);

class DirectorySaveMount : public SaveMount {
public:
    using CommitHook = std::function<void()>;

    // `atomicWrites` writes each file next to the original and renames it over, for plain disks without a journal.
    DirectorySaveMount(std::filesystem::path root, CommitHook commitHook = {}, std::uint64_t chunkSize = 0,
                       bool atomicWrites = false);

    std::vector<SaveFileEntry> listFiles() override;
    Bytes read(const std::string& path) override;
    void write(const std::string& path, ByteView data) override;
    void remove(const std::string& path) override;
    void commit() override;

protected:
    // Called before a file of `oldSize` bytes is rewritten with `newSize`; throws when it cannot fit.
    virtual void makeRoom(std::uint64_t /*oldSize*/, std::uint64_t /*newSize*/) {}

private:
    std::filesystem::path resolve(const std::string& path) const;
    void writeAtomic(const std::filesystem::path& target, const std::string& path, ByteView data);

    std::filesystem::path root_;
    CommitHook commitHook_;
    std::uint64_t chunkSize_;
    bool atomicWrites_;
    std::uint64_t uncommitted_ = 0;
};

class Platform {
public:
    virtual ~Platform() = default;

    virtual std::string gamePlatform() const = 0;
    virtual std::filesystem::path dataRoot() const = 0;

    virtual std::vector<UserAccount> users() = 0;
    virtual std::vector<TitleInfo> titles() = 0;
    virtual std::vector<SaveInfo> saves() = 0;
    virtual std::optional<std::string> runningTitleId() = 0;
    virtual std::expected<std::unique_ptr<SaveMount>, std::string> mount(const SaveInfo& save) = 0;
    virtual std::expected<std::shared_ptr<GameData>, std::string> openGameData(const std::string& titleId);
    // Called once a backup was written back over a save.
    virtual void afterRestore(const SaveInfo&) {}

    // Reports how far titles() and saves() got (done, total), from the thread that scans. Empty to stop.
    using ScanProgress = std::function<void(std::size_t done, std::size_t total)>;
    virtual void setScanProgress(ScanProgress progress) { scanProgress_ = std::move(progress); }
    // The next titles() checks every title for saves again, not only the ones it has not seen before.
    virtual void requestFullScan() {}
    // How long the last titles() took, by step, for the log. Empty where nothing is measured.
    virtual std::string scanReport() const { return {}; }

protected:
    void reportScan(std::size_t done, std::size_t total) const {
        if (scanProgress_) scanProgress_(done, total);
    }

    ScanProgress scanProgress_;
};

// Path of `path` below `root` with forward slashes. Works on device mounts like "save:/" where
// std::filesystem::relative would need canonical paths.
std::string relativePath(const std::filesystem::path& path, const std::filesystem::path& root);

using MountOpener = std::function<std::expected<std::unique_ptr<SaveMount>, std::string>()>;

// Saves above this size keep their big files on disk until an editor reads them, through `reopen`.
constexpr std::uint64_t kEagerLoadLimit = 8u << 20;
constexpr std::uint64_t kLazyFileSize = 256u << 10;

Document loadDocument(SaveMount& mount, const MountOpener& reopen = {});
void storeDocument(const Document& document, SaveMount& mount);

}
