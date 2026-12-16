#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "savetinker/backup.hpp"
#include "savetinker/platform.hpp"

namespace st::ftp {

struct Entry {
    std::string name;
    bool directory = false;
    std::uint64_t size = 0;
    // Unix seconds; 0 when unknown.
    std::int64_t modified = 0;
};

class ReadStream {
public:
    virtual ~ReadStream() = default;
    // Bytes read; 0 at the end. Throws on errors.
    virtual std::size_t read(std::span<std::uint8_t> buffer) = 0;
};

class WriteStream {
public:
    virtual ~WriteStream() = default;
    virtual void write(std::span<const std::uint8_t> data) = 0;
    // Called once the upload is complete. A save keeps nothing when it is never called; a plain folder keeps
    // what arrived, so the client can resume.
    virtual void finish() = 0;
};

// One shared folder. Paths are relative and '/' separated with no ".", ".." or empty parts and no '\' or ':';
// "" is the folder itself. Errors are thrown as exceptions whose message goes to the client.
// Calls may come from several connections at once.
class Volume {
public:
    virtual ~Volume() = default;
    virtual std::vector<Entry> list(const std::string& path) = 0;
    virtual std::optional<Entry> stat(const std::string& path) = 0;
    virtual std::unique_ptr<ReadStream> openRead(const std::string& path, std::uint64_t offset) = 0;
    virtual std::unique_ptr<WriteStream> openWrite(const std::string& path, std::uint64_t offset, bool append) = 0;
    virtual void makeDirectory(const std::string& path) = 0;
    virtual void removeFile(const std::string& path) = 0;
    virtual void removeDirectory(const std::string& path) = 0;
    virtual void rename(const std::string& from, const std::string& to) = 0;
};

std::shared_ptr<Volume> makeDirectoryVolume(std::filesystem::path root);

struct SaveFolder {
    std::string name;
    SaveInfo save;
};

struct GameFolder {
    std::string name;
    std::string titleName;
    std::vector<SaveFolder> saves;
};

struct SavesOptions {
    // Back up each save before its first change.
    bool backup = true;
    std::size_t keep = 10;
    // Largest file accepted into a save; uploads are held in memory until complete.
    std::uint64_t maxFileSize = 128u << 20;
};

// <game>/<save>/<files>. Each change mounts the save, writes and commits; one save is mounted at a time.
// Folder names are made safe and unique here.
std::shared_ptr<Volume> makeSavesVolume(Platform& platform, BackupManager& backups, std::vector<GameFolder> games,
                                        SavesOptions options);

// Characters a folder name cannot hold on FAT or in an FTP path become '_'.
std::string safeName(std::string_view name);

struct ServerOptions {
    // 0 picks a free port.
    std::uint16_t port = 5000;
    // Empty: any user name and password are accepted.
    std::string password;
    int maxClients = 8;
    // Only this machine can connect (127.0.0.1): the PC default, where the LAN is not just the user's.
    bool localOnly = false;
    // With one volume it is the root; with more each is a folder at the root.
    std::vector<std::pair<std::string, std::shared_ptr<Volume>>> volumes;
};

class Server {
public:
    Server();
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    std::expected<void, std::string> start(ServerOptions options);
    // Waits for transfers in progress to notice; each connection is closed.
    void stop();
    bool running() const;
    std::uint16_t port() const;
    int clients() const;
    // Uploads, deletions and renames finished since start.
    int changes() const;
    // Recent activity, oldest first.
    std::vector<std::string> log() const;

    struct Impl;  // internal; public so the connection code in the .cpp can reach it

private:
    std::unique_ptr<Impl> impl_;
};

// This device's address on the local network, or empty.
std::string localAddress();

}
