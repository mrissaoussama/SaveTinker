#include <doctest.h>

#include <cstdio>
#include <string>

#include "savetinker/ftp_server.hpp"
#include "test_support.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifdef _WIN32
using Handle = SOCKET;
void closeSocket(Handle handle) { closesocket(handle); }
struct Winsock {
    Winsock() {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
    }
    ~Winsock() { WSACleanup(); }
};
#else
using Handle = int;
void closeSocket(Handle handle) { ::close(handle); }
struct Winsock {};
#endif

Handle connectTo(std::uint16_t port) {
    const Handle handle = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in where{};
    where.sin_family = AF_INET;
    where.sin_port = htons(port);
    where.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(handle, reinterpret_cast<const sockaddr*>(&where), sizeof(where)) == 0);
    return handle;
}

// A blocking client that is enough for the tests.
class Client {
public:
    explicit Client(std::uint16_t port) : handle_(connectTo(port)) { CHECK(response().starts_with("220")); }
    ~Client() { closeSocket(handle_); }

    std::string command(const std::string& text) {
        send(handle_, text + "\r\n");
        return response();
    }

    // Runs a data command over PASV. Returns the received data; `upload` is sent instead when given.
    std::string transfer(const std::string& text, const std::string* upload = nullptr, std::string* final = nullptr) {
        const auto reply = command("PASV");
        REQUIRE(reply.starts_with("227"));
        unsigned h1, h2, h3, h4, p1, p2;
        REQUIRE(std::sscanf(reply.c_str() + reply.find('(') + 1, "%u,%u,%u,%u,%u,%u", &h1, &h2, &h3, &h4, &p1, &p2) == 6);
        const Handle data = connectTo(static_cast<std::uint16_t>(p1 << 8 | p2));
        const auto opening = command(text);
        std::string received;
        if (opening.starts_with("150")) {
            if (upload) {
                send(data, *upload);
            } else {
                char buffer[4096];
                for (int got; (got = static_cast<int>(::recv(data, buffer, sizeof(buffer), 0))) > 0;) received.append(buffer, got);
            }
            closeSocket(data);
            const auto done = response();
            if (final) *final = done;
            else CHECK(done.starts_with("226"));
        } else {
            closeSocket(data);
            if (final) *final = opening;
        }
        return received;
    }

private:
    static void send(Handle handle, const std::string& text) {
        REQUIRE(::send(handle, text.data(), static_cast<int>(text.size()), 0) == static_cast<int>(text.size()));
    }

    std::string line() {
        while (true) {
            if (const auto end = buffer_.find("\r\n"); end != std::string::npos) {
                auto text = buffer_.substr(0, end);
                buffer_.erase(0, end + 2);
                return text;
            }
            char chunk[1024];
            const auto got = ::recv(handle_, chunk, sizeof(chunk), 0);
            REQUIRE(got > 0);
            buffer_.append(chunk, static_cast<std::size_t>(got));
        }
    }

    std::string response() {
        auto first = line();
        if (first.size() > 3 && first[3] == '-') {
            const auto end = first.substr(0, 3) + " ";
            while (true) {
                auto next = line();
                first += "\n" + next;
                if (next.starts_with(end)) break;
            }
        }
        return first;
    }

    Handle handle_;
    std::string buffer_;
};

class FolderPlatform : public st::Platform {
public:
    explicit FolderPlatform(std::filesystem::path root) : root_(std::move(root)) {}
    std::string gamePlatform() const override { return "pc"; }
    std::filesystem::path dataRoot() const override { return root_ / "data"; }
    std::vector<st::UserAccount> users() override { return {}; }
    std::vector<st::TitleInfo> titles() override { return {}; }
    std::vector<st::SaveInfo> saves() override { return {}; }
    std::optional<std::string> runningTitleId() override { return std::nullopt; }
    std::expected<std::unique_ptr<st::SaveMount>, std::string> mount(const st::SaveInfo& save) override {
        ++mounts;
        return std::make_unique<st::DirectorySaveMount>(save.path);
    }
    int mounts = 0;

private:
    std::filesystem::path root_;
};

}

TEST_CASE("ftp serves a folder") {
    Winsock winsock;
    test::TempDir dir;
    test::writeFile(dir.path() / "hello.txt", "hello");
    st::ftp::Server server;
    REQUIRE(server.start({.port = 0, .password = "pw", .volumes = {{"sd", st::ftp::makeDirectoryVolume(dir.path())}}}));
    Client client(server.port());

    CHECK(client.command("LIST").starts_with("530"));
    CHECK(client.command("USER me").starts_with("331"));
    CHECK(client.command("PASS nope").starts_with("530"));
    CHECK(client.command("PASS pw").starts_with("230"));
    CHECK(client.command("FEAT").find("MLST") != std::string::npos);

    CHECK(client.transfer("RETR hello.txt") == "hello");
    CHECK(client.transfer("LIST").find("hello.txt") != std::string::npos);
    CHECK(client.transfer("MLSD").find("type=file;size=5;") != std::string::npos);

    const std::string upload = "new file";
    client.transfer("STOR sub/a.txt", &upload, nullptr);
    CHECK(client.command("MKD sub").starts_with("257"));
    client.transfer("STOR /sub/a.txt", &upload);
    CHECK(test::readFile(dir.path() / "sub" / "a.txt") == upload);
    CHECK(client.command("CWD sub").starts_with("250"));
    CHECK(client.command("PWD").find("\"/sub\"") != std::string::npos);
    CHECK(client.command("SIZE a.txt") == "213 8");

    // Resume an upload at byte 4.
    CHECK(client.command("REST 4").starts_with("350"));
    const std::string tail = "FILE!";
    client.transfer("STOR a.txt", &tail);
    CHECK(test::readFile(dir.path() / "sub" / "a.txt") == "new FILE!");

    CHECK(client.command("RNFR a.txt").starts_with("350"));
    CHECK(client.command("RNTO ../b.txt").starts_with("250"));
    CHECK(std::filesystem::exists(dir.path() / "b.txt"));
    CHECK(client.command("CDUP").starts_with("250"));
    CHECK(client.command("RMD sub").starts_with("250"));
    CHECK(client.command("DELE b.txt").starts_with("250"));
    CHECK_FALSE(std::filesystem::exists(dir.path() / "b.txt"));

    // Nothing leaves the shared folder.
    CHECK(client.command("CWD ../../..").starts_with("250"));
    CHECK(client.command("PWD").find("\"/\"") != std::string::npos);
    CHECK(client.command("CWD ..\\..").starts_with("550"));
    CHECK(client.command("DELE C:/x").starts_with("550"));
    CHECK(client.command("RMD /").starts_with("550"));
    CHECK(server.changes() == 5);
    CHECK(client.command("QUIT").starts_with("221"));
    server.stop();
    CHECK_FALSE(server.running());
}

TEST_CASE("ftp writes saves with one backup each") {
    Winsock winsock;
    test::TempDir dir;
    test::writeFile(dir.path() / "save1" / "game.sav", "old!");
    test::writeFile(dir.path() / "save1" / "deep" / "x.bin", "xx");
    test::writeFile(dir.path() / "card" / "card.sav", "card");
    FolderPlatform platform(dir.path());
    st::BackupManager backups(dir.path() / "data" / "backups");
    st::SaveInfo save{.titleId = "0100000000001000", .kind = st::SaveKind::Account, .userId = "u1"};
    save.path = dir.path() / "save1";
    st::ftp::GameFolder game{"Game: The Sequel?", "Game", {{"Player", save}, {"Player", save}}};
    auto saves = st::ftp::makeSavesVolume(platform, backups, {game}, {.backup = true, .keep = 5});

    st::ftp::Server server;
    REQUIRE(server.start({.port = 0, .volumes = {{"saves", saves}, {"sd", st::ftp::makeDirectoryVolume(dir.path() / "card")}}}));
    Client client(server.port());
    CHECK(client.command("USER anonymous").starts_with("230"));

    CHECK(client.transfer("NLST /") == "saves\r\nsd\r\n");
    CHECK(client.transfer("NLST /saves") == "Game_ The Sequel_\r\n");
    CHECK(client.transfer("NLST /saves/Game_ The Sequel_") == "Player\r\nPlayer (2)\r\n");
    CHECK(client.command("CWD /saves/Game_ The Sequel_/Player").starts_with("250"));
    CHECK(client.transfer("NLST") == "deep\r\ngame.sav\r\n");
    CHECK(client.transfer("RETR deep/x.bin") == "xx");

    std::string final;
    const std::string data = "new save";
    client.transfer("STOR /saves/Game_ The Sequel_/loose.bin", &data, &final);
    CHECK(final.starts_with("550"));
    client.transfer("STOR game.sav", &data);
    CHECK(test::readFile(save.path / "game.sav") == data);
    CHECK(backups.list(save.titleId).size() == 1);
    const auto backup = backups.list(save.titleId).front();
    CHECK(test::readFile(backup.directory / "files" / "game.sav") == "old!");

    // A folder made by the client is listed until a file goes into it.
    CHECK(client.command("MKD extra").starts_with("257"));
    CHECK(client.transfer("NLST").find("extra") != std::string::npos);
    client.transfer("STOR extra/e.bin", &data);
    CHECK(test::readFile(save.path / "extra" / "e.bin") == data);
    CHECK(client.command("RMD extra").starts_with("550"));

    CHECK(client.command("RNFR deep").starts_with("350"));
    CHECK(client.command("RNTO moved").starts_with("250"));
    CHECK(test::readFile(save.path / "moved" / "x.bin") == "xx");
    CHECK_FALSE(std::filesystem::exists(save.path / "deep" / "x.bin"));
    CHECK(client.command("DELE moved/x.bin").starts_with("250"));
    CHECK(client.command("RNFR game.sav").starts_with("350"));
    CHECK(client.command("RNTO /sd/game.sav").starts_with("553"));

    // Still the one backup from before the first change.
    CHECK(backups.list(save.titleId).size() == 1);
    CHECK(client.transfer("RETR /sd/card.sav") == "card");
    server.stop();
}

TEST_CASE("ftp folder names are safe") {
    CHECK(st::ftp::safeName("Zelda: BotW") == "Zelda_ BotW");
    CHECK(st::ftp::safeName("a/b\\c") == "a_b_c");
    CHECK(st::ftp::safeName("..") == "_");
    CHECK(st::ftp::safeName("name. ") == "name");
}
