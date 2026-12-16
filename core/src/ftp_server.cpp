#include "savetinker/ftp_server.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <deque>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <system_error>
#include <thread>

#include "savetinker/file_saves.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK 0x7F000001u
#endif

namespace st::ftp {

namespace fs = std::filesystem;

namespace {

// ---- Sockets ----

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kNoSocket = INVALID_SOCKET;
using PollEntry = WSAPOLLFD;
void closeHandle(SocketHandle handle) { closesocket(handle); }
bool wouldBlock() {
    const int error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS;
}
int pollSockets(PollEntry* entries, unsigned long count, int timeout) { return WSAPoll(entries, count, timeout); }
void setNonBlocking(SocketHandle handle) {
    u_long on = 1;
    ioctlsocket(handle, FIONBIO, &on);
}
#else
using SocketHandle = int;
constexpr SocketHandle kNoSocket = -1;
using PollEntry = pollfd;
void closeHandle(SocketHandle handle) { ::close(handle); }
bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
int pollSockets(PollEntry* entries, unsigned long count, int timeout) { return ::poll(entries, static_cast<nfds_t>(count), timeout); }
void setNonBlocking(SocketHandle handle) {
    const int flags = fcntl(handle, F_GETFL, 0);
    fcntl(handle, F_SETFL, (flags < 0 ? 0 : flags) | O_NONBLOCK);
}
#endif

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

class Socket {
public:
    Socket() = default;
    explicit Socket(SocketHandle handle) : handle_(handle) {}
    ~Socket() { reset(); }
    Socket(Socket&& other) noexcept : handle_(std::exchange(other.handle_, kNoSocket)) {}
    Socket& operator=(Socket&& other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, kNoSocket);
        }
        return *this;
    }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    explicit operator bool() const { return handle_ != kNoSocket; }
    SocketHandle get() const { return handle_; }
    void reset() {
        if (handle_ != kNoSocket) closeHandle(std::exchange(handle_, kNoSocket));
    }

private:
    SocketHandle handle_ = kNoSocket;
};

constexpr int kPollSlice = 200;

// Waits until `handle` can be read (or written), checking `stop` between short waits. False on timeout or stop.
bool waitFor(SocketHandle handle, bool write, const std::atomic<bool>& stop, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!stop) {
        PollEntry entry{};
        entry.fd = handle;
        entry.events = write ? POLLOUT : POLLIN;
        const int ready = pollSockets(&entry, 1, kPollSlice);
        if (ready > 0) return true;
        if (ready < 0 && !wouldBlock()) return false;
        if (std::chrono::steady_clock::now() >= deadline) return false;
    }
    return false;
}

bool sendAll(SocketHandle handle, const void* data, std::size_t size, const std::atomic<bool>& stop) {
    const auto* bytes = static_cast<const char*>(data);
    while (size > 0) {
        const int chunk = static_cast<int>(std::min<std::size_t>(size, 1 << 16));
        const auto sent = ::send(handle, bytes, chunk, kSendFlags);
        if (sent > 0) {
            bytes += sent;
            size -= static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && wouldBlock()) {
            if (!waitFor(handle, true, stop, std::chrono::seconds(60))) return false;
            continue;
        }
        return false;
    }
    return true;
}

// Bytes received; 0 at the end; -1 on error, timeout or stop.
long receive(SocketHandle handle, void* buffer, std::size_t size, const std::atomic<bool>& stop, std::chrono::milliseconds timeout) {
    while (true) {
        const auto got = ::recv(handle, static_cast<char*>(buffer), static_cast<int>(std::min<std::size_t>(size, 1 << 16)), 0);
        if (got >= 0) return static_cast<long>(got);
        if (!wouldBlock()) return -1;
        if (!waitFor(handle, false, stop, timeout)) return -1;
    }
}

Socket listenOn(std::uint32_t address, std::uint16_t port, int backlog) {
    Socket socket(::socket(AF_INET, SOCK_STREAM, 0));
    if (!socket) return {};
#ifdef SO_REUSEADDR
    if (port != 0) {
        int on = 1;
        ::setsockopt(socket.get(), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&on), sizeof(on));
    }
#endif
    sockaddr_in where{};
    where.sin_family = AF_INET;
    where.sin_addr.s_addr = address;
    where.sin_port = htons(port);
    if (::bind(socket.get(), reinterpret_cast<const sockaddr*>(&where), sizeof(where)) != 0) return {};
    if (::listen(socket.get(), backlog) != 0) return {};
    setNonBlocking(socket.get());
    return socket;
}

std::optional<sockaddr_in> localEnd(SocketHandle handle) {
    sockaddr_in where{};
    socklen_t length = sizeof(where);
    if (::getsockname(handle, reinterpret_cast<sockaddr*>(&where), &length) != 0) return std::nullopt;
    return where;
}

std::string formatAddress(std::uint32_t networkOrder) {
    const auto value = ntohl(networkOrder);
    return std::format("{}.{}.{}.{}", value >> 24, (value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
}

// ---- Paths and listings ----

std::vector<std::string> splitPath(std::string_view path) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        if (end > start) parts.emplace_back(path.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

std::string joinPath(const std::vector<std::string>& parts, std::size_t from = 0) {
    std::string path;
    for (std::size_t i = from; i < parts.size(); ++i) path += (path.empty() ? "" : "/") + parts[i];
    return path;
}

struct Civil {
    std::int64_t year;
    unsigned month, day, hour, minute, second;
};

// Days to y/m/d after Howard Hinnant's civil_from_days.
Civil civilTime(std::int64_t seconds) {
    std::int64_t days = seconds / 86400;
    std::int64_t rest = seconds % 86400;
    if (rest < 0) {
        rest += 86400;
        --days;
    }
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const auto dayOfEra = static_cast<unsigned>(days - era * 146097);
    const unsigned yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const unsigned mp = (5 * dayOfYear + 2) / 153;
    const unsigned day = dayOfYear - (153 * mp + 2) / 5 + 1;
    const unsigned month = mp < 10 ? mp + 3 : mp - 9;
    return {static_cast<std::int64_t>(yearOfEra) + era * 400 + (month <= 2), month, day, static_cast<unsigned>(rest / 3600),
            static_cast<unsigned>(rest / 60 % 60), static_cast<unsigned>(rest % 60)};
}

std::int64_t unixNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string compactTime(std::int64_t seconds) {
    const auto t = civilTime(seconds);
    return std::format("{:04}{:02}{:02}{:02}{:02}{:02}", t.year, t.month, t.day, t.hour, t.minute, t.second);
}

std::string listLine(const Entry& entry) {
    static constexpr const char* months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::int64_t when = entry.modified ? entry.modified : unixNow();
    const auto t = civilTime(when);
    const bool recent = std::abs(unixNow() - when) < 180 * 86400;
    const std::string time = recent ? std::format("{:02}:{:02}", t.hour, t.minute) : std::format(" {}", t.year);
    return std::format("{} 1 st st {:>12} {} {:>2} {:>5} {}\r\n", entry.directory ? "drwxr-xr-x" : "-rw-r--r--", entry.size,
                       months[t.month - 1], t.day, time, entry.name);
}

std::string factsLine(const Entry& entry) {
    std::string line = entry.directory ? "type=dir;" : std::format("type=file;size={};", entry.size);
    if (entry.modified) line += "modify=" + compactTime(entry.modified) + ";";
    return line + " " + entry.name;
}

std::int64_t toUnix(fs::file_time_type time) {
    const auto system = time - fs::file_time_type::clock::now() + std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds>(system.time_since_epoch()).count();
}

// ---- Folder on disk ----

class FileReader : public ReadStream {
public:
    FileReader(const fs::path& path, std::uint64_t offset) : stream_(path, std::ios::binary) {
        if (!stream_) throw std::runtime_error("Cannot open the file");
        stream_.seekg(static_cast<std::streamoff>(offset));
        if (!stream_) throw std::runtime_error("Cannot seek in the file");
    }
    std::size_t read(std::span<std::uint8_t> buffer) override {
        stream_.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        if (stream_.bad()) throw std::runtime_error("Read error");
        return static_cast<std::size_t>(stream_.gcount());
    }

private:
    std::ifstream stream_;
};

class FileWriter : public WriteStream {
public:
    FileWriter(const fs::path& path, std::uint64_t offset, bool append) {
        std::error_code error;
        const bool exists = fs::exists(path, error);
        if (append) {
            stream_.open(path, std::ios::binary | std::ios::app);
        } else if (offset > 0 && exists) {
            fs::resize_file(path, offset, error);
            if (error) throw std::runtime_error("Cannot resume: " + error.message());
            stream_.open(path, std::ios::binary | std::ios::in | std::ios::out);
            stream_.seekp(static_cast<std::streamoff>(offset));
        } else {
            if (offset > 0) throw std::runtime_error("Cannot resume a file that is not there");
            stream_.open(path, std::ios::binary | std::ios::trunc);
        }
        if (!stream_) throw std::runtime_error("Cannot write the file");
    }
    void write(std::span<const std::uint8_t> data) override {
        stream_.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!stream_) throw std::runtime_error("Write error (is the card full?)");
    }
    void finish() override {
        stream_.close();
        if (stream_.fail()) throw std::runtime_error("Write error (is the card full?)");
    }

private:
    std::ofstream stream_;
};

class DirectoryVolume : public Volume {
public:
    explicit DirectoryVolume(fs::path root) : root_(std::move(root)) {}

    std::vector<Entry> list(const std::string& path) override {
        std::vector<Entry> entries;
        std::error_code error;
        fs::directory_iterator it(resolve(path), fs::directory_options::skip_permission_denied, error);
        if (error) throw std::runtime_error("Cannot open the folder: " + error.message());
        for (const fs::directory_iterator end; it != end; it.increment(error)) {
            if (error) break;
            if (auto entry = describe(it->path())) entries.push_back(std::move(*entry));
        }
        return entries;
    }

    std::optional<Entry> stat(const std::string& path) override { return describe(resolve(path)); }

    std::unique_ptr<ReadStream> openRead(const std::string& path, std::uint64_t offset) override {
        const auto target = resolve(path);
        std::error_code error;
        if (!fs::is_regular_file(target, error)) throw std::runtime_error("Not a file");
        return std::make_unique<FileReader>(target, offset);
    }

    std::unique_ptr<WriteStream> openWrite(const std::string& path, std::uint64_t offset, bool append) override {
        if (path.empty()) throw std::runtime_error("Not a file");
        const auto target = resolve(path);
        std::error_code error;
        if (fs::is_directory(target, error)) throw std::runtime_error("A folder has that name");
        if (!fs::is_directory(target.parent_path(), error)) throw std::runtime_error("No such folder");
        return std::make_unique<FileWriter>(target, offset, append);
    }

    void makeDirectory(const std::string& path) override {
        std::error_code error;
        if (path.empty() || !fs::create_directory(resolve(path), error))
            throw std::runtime_error(error ? "Cannot make the folder: " + error.message() : "Already there");
    }

    void removeFile(const std::string& path) override {
        const auto target = resolve(path);
        std::error_code error;
        if (!fs::is_regular_file(target, error)) throw std::runtime_error("Not a file");
        if (!fs::remove(target, error)) throw std::runtime_error("Cannot delete: " + error.message());
    }

    void removeDirectory(const std::string& path) override {
        const auto target = resolve(path);
        std::error_code error;
        if (path.empty() || !fs::is_directory(target, error)) throw std::runtime_error("Not a folder");
        if (!fs::is_empty(target, error)) throw std::runtime_error("Folder not empty");
        if (!fs::remove(target, error)) throw std::runtime_error("Cannot delete: " + error.message());
    }

    void rename(const std::string& from, const std::string& to) override {
        if (from.empty() || to.empty()) throw std::runtime_error("Cannot rename the shared folder");
        const auto source = resolve(from), target = resolve(to);
        std::error_code error;
        if (!fs::exists(source, error)) throw std::runtime_error("No such file or folder");
        // FAT on the consoles refuses to rename over a file.
        if (fs::is_regular_file(source, error) && fs::is_regular_file(target, error)) fs::remove(target, error);
        fs::rename(source, target, error);
        if (error) throw std::runtime_error("Cannot rename: " + error.message());
    }

private:
    fs::path resolve(const std::string& path) const { return path.empty() ? root_ : root_ / pathFromUtf8(path); }

    static std::optional<Entry> describe(const fs::path& path) {
        std::error_code error;
        const auto status = fs::status(path, error);
        if (error || !fs::exists(status)) return std::nullopt;
        Entry entry{pathToUtf8(path.filename()), fs::is_directory(status)};
        if (entry.name.empty()) entry.name = ".";
        if (!entry.directory) {
            const auto size = fs::file_size(path, error);
            entry.size = error ? 0 : size;
        }
        const auto time = fs::last_write_time(path, error);
        if (!error) entry.modified = toUnix(time);
        return entry;
    }

    fs::path root_;
};

// ---- Saves ----

class MemoryReader : public ReadStream {
public:
    MemoryReader(Bytes data, std::uint64_t offset) : data_(std::move(data)), position_(std::min<std::uint64_t>(offset, data_.size())) {}
    std::size_t read(std::span<std::uint8_t> buffer) override {
        const auto count = std::min<std::size_t>(buffer.size(), data_.size() - position_);
        std::memcpy(buffer.data(), data_.data() + position_, count);
        position_ += count;
        return count;
    }

private:
    Bytes data_;
    std::size_t position_;
};

class SavesVolume : public Volume, public std::enable_shared_from_this<SavesVolume> {
public:
    struct Save {
        std::string name;
        SaveInfo info;
        std::string titleName;
        bool backedUp = false;
        // Folders made by the client that hold no file yet; a save keeps no empty folders.
        std::set<std::string> folders;
    };
    struct Game {
        std::string name;
        std::vector<Save> saves;
    };

    SavesVolume(Platform& platform, BackupManager& backups, std::vector<GameFolder> games, SavesOptions options)
        : platform_(platform), backups_(backups), options_(options) {
        std::set<std::string> gameNames;
        for (auto& game : games) {
            Game folder{unique(gameNames, game.name), {}};
            std::set<std::string> saveNames;
            for (auto& save : game.saves)
                folder.saves.push_back({unique(saveNames, save.name), std::move(save.save), game.titleName, false, {}});
            games_.push_back(std::move(folder));
        }
    }

    std::vector<Entry> list(const std::string& path) override {
        const auto where = find(path);
        std::vector<Entry> entries;
        if (!where.game) {
            for (const auto& game : games_) entries.push_back({game.name, true});
            return entries;
        }
        if (!where.save) {
            for (const auto& save : where.game->saves) entries.push_back({save.name, true, save.info.size});
            return entries;
        }
        const std::lock_guard lock(mutex_);
        auto mount = open(*where.save);
        const auto files = mount->listFiles();
        const std::string prefix = where.file.empty() ? "" : where.file + "/";
        std::set<std::string> folders;
        bool found = where.file.empty() || where.save->folders.contains(where.file);
        for (const auto& file : files) {
            if (file.path == where.file) throw std::runtime_error("Not a folder");
            if (!file.path.starts_with(prefix)) continue;
            found = true;
            const auto rest = file.path.substr(prefix.size());
            if (const auto slash = rest.find('/'); slash != std::string::npos) folders.insert(rest.substr(0, slash));
            else entries.push_back({rest, false, file.size});
        }
        for (const auto& folder : where.save->folders)
            if (folder.starts_with(prefix) && folder.find('/', prefix.size()) == std::string::npos) folders.insert(folder.substr(prefix.size()));
        if (!found) throw std::runtime_error("No such folder");
        for (const auto& folder : folders) entries.push_back({folder, true});
        return entries;
    }

    std::optional<Entry> stat(const std::string& path) override {
        Where where;
        try {
            where = find(path);
        } catch (const std::runtime_error&) {
            return std::nullopt;
        }
        const auto parts = splitPath(path);
        const std::string name = parts.empty() ? "" : parts.back();
        if (!where.save) return Entry{name, true};
        if (where.file.empty()) return Entry{name, true, where.save->info.size};
        const std::lock_guard lock(mutex_);
        auto mount = open(*where.save);
        return describe(*where.save, mount->listFiles(), where.file, name);
    }

    std::unique_ptr<ReadStream> openRead(const std::string& path, std::uint64_t offset) override {
        const auto where = inSave(path);
        const std::lock_guard lock(mutex_);
        auto mount = open(*where.save);
        const auto entry = describe(*where.save, mount->listFiles(), where.file, where.file);
        if (!entry || entry->directory) throw std::runtime_error("Not a file");
        return std::make_unique<MemoryReader>(mount->read(where.file), offset);
    }

    std::unique_ptr<WriteStream> openWrite(const std::string& path, std::uint64_t offset, bool append) override;

    void makeDirectory(const std::string& path) override {
        const auto where = find(path);
        if (where.file.empty()) throw std::runtime_error("Folders can only be made inside a save");
        const std::lock_guard lock(mutex_);
        auto mount = open(*where.save);
        if (mount->singleFile()) throw std::runtime_error("This save is one file and holds no folders");
        if (describe(*where.save, mount->listFiles(), where.file, where.file)) throw std::runtime_error("Already there");
        where.save->folders.insert(where.file);
    }

    void removeFile(const std::string& path) override {
        const auto where = inSave(path);
        const std::lock_guard lock(mutex_);
        auto mount = open(*where.save);
        if (mount->singleFile()) throw std::runtime_error("This save is one file and cannot be deleted");
        const auto entry = describe(*where.save, mount->listFiles(), where.file, where.file);
        if (!entry || entry->directory) throw std::runtime_error("Not a file");
        backUp(*where.save, *mount);
        mount->remove(where.file);
        mount->commit();
    }

    void removeDirectory(const std::string& path) override {
        const auto where = find(path);
        if (where.file.empty()) throw std::runtime_error("Games and saves cannot be deleted here");
        const std::lock_guard lock(mutex_);
        auto mount = open(*where.save);
        const std::string prefix = where.file + "/";
        for (const auto& file : mount->listFiles())
            if (file.path.starts_with(prefix)) throw std::runtime_error("Folder not empty");
        for (const auto& folder : where.save->folders)
            if (folder.starts_with(prefix)) throw std::runtime_error("Folder not empty");
        if (!where.save->folders.erase(where.file)) throw std::runtime_error("No such folder");
    }

    void rename(const std::string& from, const std::string& to) override {
        const auto source = find(from), target = find(to);
        if (source.file.empty() || target.file.empty()) throw std::runtime_error("Games and saves cannot be renamed");
        if (source.save != target.save) throw std::runtime_error("Files can only be moved within one save");
        Save& save = *source.save;
        const std::lock_guard lock(mutex_);
        auto mount = open(save);
        if (mount->singleFile()) throw std::runtime_error("This save is one file and cannot be renamed");
        const auto files = mount->listFiles();
        const std::string prefix = source.file + "/";
        if (target.file == source.file || target.file.starts_with(prefix)) throw std::runtime_error("Cannot move a folder into itself");
        std::vector<std::pair<std::string, std::string>> moves;
        for (const auto& file : files) {
            if (file.path == source.file) moves.push_back({file.path, target.file});
            else if (file.path.starts_with(prefix)) moves.push_back({file.path, target.file + "/" + file.path.substr(prefix.size())});
        }
        if (const auto existing = describe(save, files, target.file, target.file); existing && existing->directory)
            throw std::runtime_error("A folder has that name");
        if (moves.empty()) {
            if (!save.folders.erase(source.file)) throw std::runtime_error("No such file or folder");
            save.folders.insert(target.file);
            return;
        }
        backUp(save, *mount);
        for (const auto& [old, renamed] : moves) mount->write(renamed, mount->read(old));
        for (const auto& [old, renamed] : moves)
            if (old != renamed) mount->remove(old);
        mount->commit();
        std::erase_if(save.folders, [&](const std::string& folder) { return folder == source.file || folder.starts_with(prefix); });
    }

    void store(Save& save, const std::string& file, const Bytes& data) {
        const std::lock_guard lock(mutex_);
        auto mount = open(save);
        if (mount->singleFile()) {
            const auto files = mount->listFiles();
            if (std::ranges::none_of(files, [&](const SaveFileEntry& entry) { return entry.path == file; }))
                throw std::runtime_error("This save is one file; only that file can be replaced");
        }
        backUp(save, *mount);
        mount->write(file, data);
        mount->commit();
        std::erase_if(save.folders, [&](const std::string& folder) { return file.starts_with(folder + "/"); });
    }

    Bytes existing(Save& save, const std::string& file) {
        const std::lock_guard lock(mutex_);
        auto mount = open(save);
        const auto files = mount->listFiles();
        if (std::ranges::none_of(files, [&](const SaveFileEntry& entry) { return entry.path == file; })) return {};
        return mount->read(file);
    }

    const SavesOptions& options() const { return options_; }

private:
    struct Where {
        Game* game = nullptr;
        Save* save = nullptr;
        std::string file;
    };

    static std::string unique(std::set<std::string>& taken, const std::string& name) {
        const std::string base = safeName(name);
        std::string candidate = base;
        for (int n = 2; taken.contains(candidate); ++n) candidate = std::format("{} ({})", base, n);
        taken.insert(candidate);
        return candidate;
    }

    Where find(const std::string& path) {
        const auto parts = splitPath(path);
        Where where;
        if (parts.empty()) return where;
        const auto game = std::ranges::find(games_, parts[0], &Game::name);
        if (game == games_.end()) throw std::runtime_error("No such file or folder");
        where.game = &*game;
        if (parts.size() == 1) return where;
        const auto save = std::ranges::find(game->saves, parts[1], &Save::name);
        if (save == game->saves.end()) throw std::runtime_error("No such file or folder");
        where.save = &*save;
        where.file = joinPath(parts, 2);
        return where;
    }

    Where inSave(const std::string& path) {
        auto where = find(path);
        if (where.file.empty()) throw std::runtime_error("Files go inside a save folder: <game>/<save>/<file>");
        return where;
    }

    std::unique_ptr<SaveMount> open(const Save& save) {
        auto mount = platform_.mount(save.info);
        if (!mount) throw std::runtime_error("Cannot open the save: " + mount.error());
        return std::move(*mount);
    }

    static std::optional<Entry> describe(const Save& save, const std::vector<SaveFileEntry>& files, const std::string& file,
                                         const std::string& name) {
        const std::string prefix = file + "/";
        bool folder = save.folders.contains(file);
        for (const auto& entry : files) {
            if (entry.path == file) return Entry{name, false, entry.size};
            if (entry.path.starts_with(prefix)) folder = true;
        }
        if (folder) return Entry{name, true};
        return std::nullopt;
    }

    void backUp(Save& save, SaveMount& mount) {
        if (!options_.backup || save.backedUp) return;
        std::uint64_t needed = 0;
        for (const auto& file : mount.listFiles()) needed += file.size;
        std::error_code spaceError;
        const auto space = fs::space(platform_.dataRoot(), spaceError);
        if (!spaceError && space.available < needed + (1u << 20)) throw std::runtime_error("Not enough space for a backup; nothing written");
        auto record = backups_.create(mount, save.info, save.titleName, "before ftp");
        if (!record) throw std::runtime_error("Backup failed, nothing written: " + record.error());
        backups_.prune(save.info.titleId, save.info.slotName(), options_.keep, record->directory);
        save.backedUp = true;
    }

    Platform& platform_;
    BackupManager& backups_;
    SavesOptions options_;
    std::vector<Game> games_;
    std::mutex mutex_;
};

class SaveWriter : public WriteStream {
public:
    SaveWriter(std::shared_ptr<SavesVolume> volume, SavesVolume::Save& save, std::string file, Bytes start)
        : volume_(std::move(volume)), save_(save), file_(std::move(file)), data_(std::move(start)) {}
    void write(std::span<const std::uint8_t> data) override {
        if (data_.size() + data.size() > volume_->options().maxFileSize) throw std::runtime_error("File too large for a save");
        data_.insert(data_.end(), data.begin(), data.end());
    }
    void finish() override { volume_->store(save_, file_, data_); }

private:
    std::shared_ptr<SavesVolume> volume_;
    SavesVolume::Save& save_;
    std::string file_;
    Bytes data_;
};

std::unique_ptr<WriteStream> SavesVolume::openWrite(const std::string& path, std::uint64_t offset, bool append) {
    const auto where = inSave(path);
    Bytes start;
    if (offset > 0 || append) {
        start = existing(*where.save, where.file);
        if (!append) {
            if (offset > start.size()) throw std::runtime_error("Cannot resume past the end of the file");
            start.resize(static_cast<std::size_t>(offset));
        }
    }
    return std::make_unique<SaveWriter>(shared_from_this(), *where.save, where.file, std::move(start));
}

// ---- Server ----

constexpr std::size_t kTransferBuffer = 64 * 1024;
constexpr std::uint16_t kPassiveFirst = 50000;
constexpr std::uint16_t kPassiveCount = 1000;
constexpr auto kIdleTimeout = std::chrono::minutes(15);
constexpr auto kDataTimeout = std::chrono::seconds(60);

}

struct Server::Impl {
    ServerOptions options;
    Socket listener;
    std::uint16_t port = 0;
    std::atomic<bool> stopping{false};
    std::atomic<bool> active{false};
    std::atomic<int> clients{0};
    std::atomic<int> changes{0};
    std::thread acceptThread;
    mutable std::mutex logMutex;
    std::deque<std::string> log;
#ifdef _WIN32
    bool winsock = false;
#endif

    void addLog(std::string line) {
        const std::lock_guard lock(logMutex);
        log.push_back(std::move(line));
        while (log.size() > 60) log.pop_front();
    }

    void acceptLoop();
};

namespace {

class Session {
public:
    Session(Server::Impl& server, Socket control, std::string peer)
        : server_(server), control_(std::move(control)), peer_(std::move(peer)), loggedIn_(server.options.password.empty()) {}

    void run() {
        if (!reply(220, "SaveTinker FTP ready")) return;
        std::string pending;
        std::vector<char> buffer(4096);
        while (!server_.stopping) {
            const auto end = pending.find('\n');
            if (end == std::string::npos) {
                if (pending.size() > 8192) return;
                const long got = receive(control_.get(), buffer.data(), buffer.size(), server_.stopping, kIdleTimeout);
                if (got <= 0) return;
                pending.append(buffer.data(), static_cast<std::size_t>(got));
                continue;
            }
            std::string line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!handle(line)) return;
        }
    }

private:
    struct Location {
        Volume* volume = nullptr;  // none: the root that lists the volumes
        std::string path;
    };

    bool reply(int code, std::string_view text) { return sendText(std::format("{} {}\r\n", code, text)); }
    bool sendText(const std::string& text) { return sendAll(control_.get(), text.data(), text.size(), server_.stopping); }

    std::optional<std::string> absolute(std::string_view argument) const {
        auto parts = argument.starts_with('/') ? std::vector<std::string>{} : splitPath(cwd_);
        for (auto& part : splitPath(argument)) {
            if (part == ".") continue;
            if (part == "..") {
                if (!parts.empty()) parts.pop_back();
                continue;
            }
            if (part.find_first_of("\\:") != std::string::npos || part.find('\0') != std::string::npos) return std::nullopt;
            parts.push_back(std::move(part));
        }
        return "/" + joinPath(parts);
    }

    std::optional<Location> locate(const std::string& path) const {
        const auto& volumes = server_.options.volumes;
        auto parts = splitPath(path);
        if (volumes.size() == 1) return Location{volumes[0].second.get(), joinPath(parts)};
        if (parts.empty()) return Location{};
        for (const auto& [name, volume] : volumes)
            if (name == parts[0]) return Location{volume.get(), joinPath(parts, 1)};
        return std::nullopt;
    }

    // The location of an argument; replies 550 and returns nothing when there is none.
    std::optional<Location> target(std::string_view argument) {
        const auto path = absolute(argument);
        auto location = path ? locate(*path) : std::nullopt;
        if (!location) reply(550, path ? "No such file or folder" : "Invalid name");
        return location;
    }

    std::optional<Entry> statAt(const Location& location) {
        if (!location.volume) return Entry{"/", true};
        if (location.path.empty()) return Entry{".", true};
        return location.volume->stat(location.path);
    }

    std::vector<Entry> listAt(const Location& location) {
        if (location.volume) return location.volume->list(location.path);
        std::vector<Entry> entries;
        for (const auto& [name, volume] : server_.options.volumes) entries.push_back({name, true});
        return entries;
    }

    bool handle(const std::string& line) {
        const auto space = line.find(' ');
        std::string verb = line.substr(0, space);
        std::ranges::transform(verb, verb.begin(), [](char c) { return static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c); });
        const std::string argument = space == std::string::npos ? "" : line.substr(space + 1);

        if (verb == "QUIT") {
            reply(221, "Bye");
            return false;
        }
        if (verb == "USER") {
            if (server_.options.password.empty()) {
                loggedIn_ = true;
                return reply(230, "Logged in");
            }
            loggedIn_ = false;
            return reply(331, "Password required");
        }
        if (verb == "PASS") {
            if (server_.options.password.empty() || argument == server_.options.password) {
                loggedIn_ = true;
                return reply(230, "Logged in");
            }
            server_.addLog(peer_ + ": wrong password");
            std::this_thread::sleep_for(std::chrono::seconds(1));
            return reply(530, "Wrong password");
        }
        if (verb == "SYST") return reply(215, "UNIX Type: L8");
        if (verb == "FEAT")
            return sendText("211-Features:\r\n EPSV\r\n MDTM\r\n MLST type*;size*;modify*;\r\n PASV\r\n REST STREAM\r\n SIZE\r\n UTF8\r\n211 End\r\n");
        if (verb == "OPTS") return reply(200, "OK");
        if (verb == "NOOP") return reply(200, "OK");
        if (verb == "AUTH" || verb == "PBSZ" || verb == "PROT") return reply(502, "TLS is not supported");
        if (!loggedIn_) return reply(530, "Log in first");

        try {
            return command(verb, argument);
        } catch (const std::exception& error) {
            server_.addLog(std::format("{}: {} failed: {}", peer_, verb, error.what()));
            return reply(550, error.what());
        }
    }

    bool command(const std::string& verb, const std::string& argument) {
        if (verb == "PWD" || verb == "XPWD") {
            std::string quoted;
            for (const char c : cwd_) quoted += c == '"' ? "\"\"" : std::string(1, c);
            return reply(257, "\"" + quoted + "\" is the current folder");
        }
        if (verb == "CWD" || verb == "XCWD" || verb == "CDUP" || verb == "XCUP") {
            const std::string where = verb == "CDUP" || verb == "XCUP" ? ".." : argument;
            const auto path = absolute(where);
            const auto location = path ? locate(*path) : std::nullopt;
            const auto entry = location ? statAt(*location) : std::nullopt;
            if (!entry || !entry->directory) return reply(550, "No such folder");
            cwd_ = *path;
            return reply(250, "OK");
        }
        if (verb == "TYPE") return reply(200, "OK");
        if (verb == "MODE") return argument == "S" || argument == "s" ? reply(200, "OK") : reply(504, "Only stream mode");
        if (verb == "STRU") return argument == "F" || argument == "f" ? reply(200, "OK") : reply(504, "Only file structure");
        if (verb == "ALLO") return reply(202, "Not needed");
        if (verb == "ABOR") return reply(226, "Nothing to abort");
        if (verb == "PASV" || verb == "EPSV") return passive(verb == "EPSV", argument);
        if (verb == "PORT" || verb == "EPRT") return reply(502, "Use passive mode");
        if (verb == "REST") {
            std::uint64_t offset = 0;
            const auto [end, error] = std::from_chars(argument.data(), argument.data() + argument.size(), offset);
            if (error != std::errc() || end != argument.data() + argument.size()) return reply(501, "Bad offset");
            restart_ = offset;
            return reply(350, std::format("Restarting at {}", offset));
        }
        if (verb == "LIST" || verb == "NLST" || verb == "MLSD") return listing(verb, argument);
        if (verb == "MLST") {
            const auto location = target(argument.empty() ? cwd_ : argument);
            if (!location) return true;
            auto entry = statAt(*location);
            if (!entry) return reply(550, "No such file or folder");
            entry->name = *absolute(argument.empty() ? cwd_ : argument);
            return sendText("250-Listing\r\n " + factsLine(*entry) + "\r\n250 End\r\n");
        }
        if (verb == "SIZE" || verb == "MDTM") {
            const auto location = target(argument);
            if (!location) return true;
            const auto entry = statAt(*location);
            if (!entry || entry->directory) return reply(550, "Not a file");
            if (verb == "SIZE") return reply(213, std::to_string(entry->size));
            if (!entry->modified) return reply(550, "Time unknown");
            return reply(213, compactTime(entry->modified));
        }
        if (verb == "RETR") return download(argument);
        if (verb == "STOR" || verb == "APPE") return upload(argument, verb == "APPE");
        if (verb == "DELE") {
            const auto location = target(argument);
            if (!location) return true;
            if (!location->volume || location->path.empty()) return reply(550, "Not a file");
            location->volume->removeFile(location->path);
            changed("Deleted " + *absolute(argument));
            return reply(250, "Deleted");
        }
        if (verb == "MKD" || verb == "XMKD") {
            const auto location = target(argument);
            if (!location) return true;
            if (!location->volume || location->path.empty()) return reply(550, "Already there");
            location->volume->makeDirectory(location->path);
            return reply(257, "\"" + *absolute(argument) + "\" made");
        }
        if (verb == "RMD" || verb == "XRMD") {
            const auto location = target(argument);
            if (!location) return true;
            if (!location->volume || location->path.empty()) return reply(550, "This folder cannot be deleted");
            location->volume->removeDirectory(location->path);
            changed("Deleted " + *absolute(argument));
            return reply(250, "Deleted");
        }
        if (verb == "RNFR") {
            const auto location = target(argument);
            if (!location) return true;
            if (!location->volume || location->path.empty() || !statAt(*location)) return reply(550, "No such file or folder");
            renameFrom_ = *absolute(argument);
            return reply(350, "Ready for the new name");
        }
        if (verb == "RNTO") {
            const auto from = std::exchange(renameFrom_, std::string());
            if (from.empty()) return reply(503, "Send RNFR first");
            const auto source = locate(from);
            if (!source) return reply(550, "No such file or folder");
            const auto location = target(argument);
            if (!location) return true;
            if (location->volume != source->volume || !location->volume || location->path.empty())
                return reply(553, "Cannot move between shared folders");
            location->volume->rename(source->path, location->path);
            changed("Renamed " + from + " to " + *absolute(argument));
            return reply(250, "Renamed");
        }
        if (verb == "STAT" && argument.empty()) return reply(211, std::format("SaveTinker FTP, {} connected", server_.clients.load()));
        if (verb == "HELP") return reply(214, "See FEAT");
        return reply(502, "Not supported");
    }

    void changed(const std::string& what) {
        ++server_.changes;
        server_.addLog(what);
    }

    bool passive(bool extended, const std::string& argument) {
        if (extended && (argument == "ALL" || argument == "all")) return reply(200, "OK");
        auto local = localEnd(control_.get());
        if (!local) return reply(425, "Cannot open a data port");
        // 3DS sockets can report 0.0.0.0 for the local end.
        if (local->sin_addr.s_addr == 0) {
            const auto address = localAddress();
            if (address.empty() || inet_pton(AF_INET, address.c_str(), &local->sin_addr) != 1)
                return reply(425, "Cannot open a data port");
        }
        auto data = openPassive(local->sin_addr.s_addr);
        if (!data) {
            passive_.reset();
            return reply(425, "Cannot open a data port");
        }
        const auto port = ntohs(data->sin_port);
        if (extended) return reply(229, std::format("Entering Extended Passive Mode (|||{}|)", port));
        const auto address = ntohl(local->sin_addr.s_addr);
        return reply(227, std::format("Entering Passive Mode ({},{},{},{},{},{})", address >> 24, (address >> 16) & 0xFF,
                                      (address >> 8) & 0xFF, address & 0xFF, port >> 8, port & 0xFF));
    }

    // Port 0 lets the system pick; the 3DS does not, so it walks a range of its own.
    std::optional<sockaddr_in> openPassive(std::uint32_t address) {
        passive_ = listenOn(address, 0, 1);
        if (auto data = passive_ ? localEnd(passive_.get()) : std::nullopt; data && data->sin_port != 0) return data;
        static std::atomic<std::uint16_t> next{0};
        for (int attempt = 0; attempt < 64; ++attempt) {
            const auto port = static_cast<std::uint16_t>(kPassiveFirst + next.fetch_add(1) % kPassiveCount);
            if (port == server_.port) continue;
            passive_ = listenOn(address, port, 1);
            if (!passive_ && !server_.options.localOnly) passive_ = listenOn(INADDR_ANY, port, 1);
            if (passive_) {
                sockaddr_in data{};
                data.sin_family = AF_INET;
                data.sin_addr.s_addr = address;
                data.sin_port = htons(port);
                return data;
            }
        }
        return std::nullopt;
    }

    // Replies 150 and waits for the client on the passive port.
    std::optional<Socket> openData() {
        if (!passive_) {
            reply(425, "Use PASV or EPSV first");
            return std::nullopt;
        }
        Socket listener = std::move(passive_);
        reply(150, "Opening data connection");
        if (!waitFor(listener.get(), false, server_.stopping, std::chrono::seconds(20))) {
            reply(425, "No data connection");
            return std::nullopt;
        }
        Socket data(::accept(listener.get(), nullptr, nullptr));
        if (!data) {
            reply(425, "No data connection");
            return std::nullopt;
        }
        setNonBlocking(data.get());
        return data;
    }

    bool listing(const std::string& verb, std::string argument) {
        // "LIST -la" and similar: options are ignored.
        while (argument.starts_with('-')) {
            const auto space = argument.find(' ');
            argument = space == std::string::npos ? "" : argument.substr(space + 1);
        }
        const auto location = target(argument.empty() ? cwd_ : argument);
        if (!location) return true;
        const auto entry = statAt(*location);
        if (!entry) return reply(550, "No such file or folder");
        std::vector<Entry> entries;
        if (entry->directory) entries = listAt(*location);
        else if (verb == "MLSD") return reply(501, "Not a folder");
        else entries.push_back(*entry);
        std::ranges::sort(entries, [](const Entry& a, const Entry& b) { return a.name < b.name; });

        std::string text;
        for (const auto& item : entries) {
            if (verb == "LIST") text += listLine(item);
            else if (verb == "NLST") text += item.name + "\r\n";
            else text += factsLine(item) + "\r\n";
        }
        auto data = openData();
        if (!data) return true;
        if (!sendAll(data->get(), text.data(), text.size(), server_.stopping)) return reply(426, "Transfer cut off");
        data->reset();
        return reply(226, "Done");
    }

    bool download(const std::string& argument) {
        const auto location = target(argument);
        if (!location) return true;
        const auto offset = std::exchange(restart_, 0);
        if (!location->volume || location->path.empty()) return reply(550, "Not a file");
        auto stream = location->volume->openRead(location->path, offset);
        auto data = openData();
        if (!data) return true;
        std::vector<std::uint8_t> buffer(kTransferBuffer);
        std::uint64_t total = 0;
        while (true) {
            std::size_t count = 0;
            try {
                count = stream->read(buffer);
            } catch (const std::exception& error) {
                return reply(451, error.what());
            }
            if (count == 0) break;
            if (!sendAll(data->get(), buffer.data(), count, server_.stopping)) return reply(426, "Transfer cut off");
            total += count;
        }
        data->reset();
        server_.addLog(std::format("Sent {} ({} bytes)", *absolute(argument), total));
        return reply(226, "Done");
    }

    bool upload(const std::string& argument, bool append) {
        const auto location = target(argument);
        if (!location) return true;
        const auto offset = std::exchange(restart_, 0);
        if (!location->volume || location->path.empty()) return reply(550, "Not a file");
        auto stream = location->volume->openWrite(location->path, offset, append);
        auto data = openData();
        if (!data) return true;
        std::vector<std::uint8_t> buffer(kTransferBuffer);
        std::uint64_t total = 0;
        try {
            while (true) {
                const long got = receive(data->get(), buffer.data(), buffer.size(), server_.stopping, kDataTimeout);
                if (got < 0) return reply(426, "Transfer cut off; nothing kept for saves");
                if (got == 0) break;
                stream->write(std::span(buffer.data(), static_cast<std::size_t>(got)));
                total += static_cast<std::uint64_t>(got);
            }
            data->reset();
            stream->finish();
        } catch (const std::exception& error) {
            server_.addLog(std::format("Upload of {} failed: {}", *absolute(argument), error.what()));
            return reply(451, error.what());
        }
        changed(std::format("Received {} ({} bytes)", *absolute(argument), total));
        return reply(226, "Done");
    }

    Server::Impl& server_;
    Socket control_;
    std::string peer_;
    bool loggedIn_;
    std::string cwd_ = "/";
    std::string renameFrom_;
    std::uint64_t restart_ = 0;
    Socket passive_;
};

}

void Server::Impl::acceptLoop() {
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Worker> workers;
    const auto reap = [&](bool all) {
        std::erase_if(workers, [&](Worker& worker) {
            if (!all && !*worker.done) return false;
            worker.thread.join();
            return true;
        });
    };
    while (!stopping) {
        reap(false);
        if (!waitFor(listener.get(), false, stopping, std::chrono::milliseconds(kPollSlice))) continue;
        sockaddr_in peer{};
        socklen_t length = sizeof(peer);
        Socket client(::accept(listener.get(), reinterpret_cast<sockaddr*>(&peer), &length));
        if (!client) continue;
        setNonBlocking(client.get());
        const auto address = formatAddress(peer.sin_addr.s_addr);
        if (clients >= options.maxClients) {
            static constexpr char busy[] = "421 Too many connections\r\n";
            sendAll(client.get(), busy, sizeof(busy) - 1, stopping);
            continue;
        }
        ++clients;
        addLog(address + " connected");
        auto done = std::make_shared<std::atomic<bool>>(false);
        try {
            workers.push_back({std::thread([this, done, address, socket = std::move(client)]() mutable {
                                   Session(*this, std::move(socket), address).run();
                                   addLog(address + " left");
                                   --clients;
                                   *done = true;
                               }),
                               done});
        } catch (const std::system_error&) {
            --clients;
            addLog("Cannot start a connection thread");
        }
    }
    reap(true);
}

Server::Server() : impl_(std::make_unique<Impl>()) {}

Server::~Server() {
    stop();
}

std::expected<void, std::string> Server::start(ServerOptions options) {
    stop();
    if (options.volumes.empty()) return std::unexpected("nothing is shared");
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return std::unexpected("network unavailable");
    impl_->winsock = true;
#endif
    impl_->listener = listenOn(htonl(options.localOnly ? INADDR_LOOPBACK : INADDR_ANY), options.port, 8);
    if (!impl_->listener) {
        stop();
        return std::unexpected(std::format("cannot listen on port {}; is it in use?", options.port));
    }
    const auto local = localEnd(impl_->listener.get());
    impl_->port = local ? ntohs(local->sin_port) : options.port;
    impl_->options = std::move(options);
    impl_->stopping = false;
    impl_->changes = 0;
    {
        const std::lock_guard lock(impl_->logMutex);
        impl_->log.clear();
    }
    try {
        impl_->acceptThread = std::thread([impl = impl_.get()] { impl->acceptLoop(); });
    } catch (const std::system_error& error) {
        stop();
        return std::unexpected(std::string("cannot start the server: ") + error.what());
    }
    impl_->active = true;
    return {};
}

void Server::stop() {
    impl_->stopping = true;
    if (impl_->acceptThread.joinable()) impl_->acceptThread.join();
    impl_->listener.reset();
    impl_->options.volumes.clear();
    impl_->active = false;
#ifdef _WIN32
    if (std::exchange(impl_->winsock, false)) WSACleanup();
#endif
}

bool Server::running() const {
    return impl_->active;
}

std::uint16_t Server::port() const {
    return impl_->port;
}

int Server::clients() const {
    return impl_->clients;
}

int Server::changes() const {
    return impl_->changes;
}

std::vector<std::string> Server::log() const {
    const std::lock_guard lock(impl_->logMutex);
    return {impl_->log.begin(), impl_->log.end()};
}

std::shared_ptr<Volume> makeDirectoryVolume(fs::path root) {
    return std::make_shared<DirectoryVolume>(std::move(root));
}

std::shared_ptr<Volume> makeSavesVolume(Platform& platform, BackupManager& backups, std::vector<GameFolder> games,
                                        SavesOptions options) {
    return std::make_shared<SavesVolume>(platform, backups, std::move(games), options);
}

std::string safeName(std::string_view name) {
    std::string safe;
    for (const char c : name) {
        const auto byte = static_cast<unsigned char>(c);
        safe += byte < 0x20 || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos ? '_' : c;
    }
    while (!safe.empty() && (safe.back() == ' ' || safe.back() == '.')) safe.pop_back();
    while (!safe.empty() && safe.front() == ' ') safe.erase(safe.begin());
    if (safe.empty() || safe == "." || safe == "..") safe = "_";
    return safe;
}

std::string localAddress() {
#ifdef __3DS__
    if (const long id = gethostid(); id != 0 && id != -1) return formatAddress(static_cast<std::uint32_t>(id));
#endif
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return {};
#endif
    std::string address;
    // Connecting a UDP socket sends nothing; it only picks the interface that leads out.
    if (Socket probe(::socket(AF_INET, SOCK_DGRAM, 0)); probe) {
        sockaddr_in remote{};
        remote.sin_family = AF_INET;
        remote.sin_port = htons(53);
        remote.sin_addr.s_addr = htonl(0x08080808);
        if (::connect(probe.get(), reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) == 0)
            if (const auto local = localEnd(probe.get()); local && local->sin_addr.s_addr != 0)
                address = formatAddress(local->sin_addr.s_addr);
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return address;
}

}
