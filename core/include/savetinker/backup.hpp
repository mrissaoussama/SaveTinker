#pragma once

#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string_view>
#include <string>
#include <vector>

#include "savetinker/platform.hpp"

namespace st {

struct BackupFile {
    std::string path;
    std::uint64_t size = 0;
    std::string sha256;
};

// Only Auto backups (taken before a write) are pruned.
enum class BackupKind { Auto, Manual, Restore, Import };

std::string_view backupKindName(BackupKind kind);

struct BackupRecord {
    std::filesystem::path directory;
    std::string titleId;
    std::string titleName;
    std::string slot;
    std::string createdAt;
    std::string reason;
    // Given by the user; empty for most backups.
    std::string name;
    BackupKind kind = BackupKind::Auto;
    // Creation order within the slot; 0 for records written before it existed.
    std::uint64_t sequence = 0;
    std::vector<BackupFile> files;
    // Set when the save had no files, so an empty file list is not mistaken for a broken record.
    bool emptySave = false;

    std::uint64_t totalSize() const;
};

// Layout: <root>/<titleId>/<slot>/<timestamp>/{backup.json, files/...}
class BackupManager {
public:
    using Clock = std::function<std::chrono::system_clock::time_point()>;

    explicit BackupManager(std::filesystem::path root, Clock clock = std::chrono::system_clock::now);

    // The backup is read back and checked before this returns. A reason of "manual" with the default kind
    // is stored as Manual.
    std::expected<BackupRecord, std::string> create(SaveMount& mount, const SaveInfo& save, const std::string& titleName,
                                                    const std::string& reason, BackupKind kind = BackupKind::Auto,
                                                    const std::string& name = {});
    // Sets or clears the record's name.
    std::expected<void, std::string> rename(const BackupRecord& record, const std::string& name) const;
    // Newest first. Records of one slot are ordered by creation, not by the clock.
    std::vector<BackupRecord> list(const std::string& titleId, const std::string& slot = {}) const;
    // Changes whenever list() may return something new.
    std::uint64_t revision() const { return revision_; }
    std::expected<void, std::string> verify(const BackupRecord& record) const;
    std::expected<void, std::string> restore(const BackupRecord& record, SaveMount& mount) const;
    // Replaces the save with the files of any folder: a copied backup, or a save from another device.
    std::expected<void, std::string> importFolder(const std::filesystem::path& folder, SaveMount& mount) const;
    // Copies the backed up files, without SaveTinker's record, to `folder`.
    std::expected<BackupRecord, std::string> exportTo(const BackupRecord& record, const std::filesystem::path& folder) const;
    bool remove(const BackupRecord& record) const;
    // Keeps the newest `keep` Auto backups, every other kind, the slot's oldest backup and `exclude`.
    std::size_t prune(const std::string& titleId, const std::string& slot, std::size_t keep,
                      const std::filesystem::path& exclude = {}) const;

private:
    std::optional<BackupRecord> readRecord(const std::filesystem::path& directory) const;
    std::expected<void, std::string> writeOver(const std::vector<std::pair<std::string, std::filesystem::path>>& files,
                                               SaveMount& mount) const;

    std::filesystem::path root_;
    Clock clock_;
    mutable std::atomic<std::uint64_t> revision_{0};
};

}
