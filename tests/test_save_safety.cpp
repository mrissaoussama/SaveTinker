#include <doctest.h>

#include <nlohmann/json.hpp>

#include "savetinker/backup.hpp"
#include "savetinker/platform.hpp"
#include "test_support.hpp"

namespace {

std::uint64_t bytesOnDisk(const std::filesystem::path& root) {
    std::uint64_t total = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
        if (entry.is_regular_file()) total += entry.file_size();
    return total;
}

std::uint64_t sizeOr(const std::filesystem::path& path, std::uint64_t missing) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? missing : size;
}

// A journaled save as on Switch: records, at each commit, how much was written since the previous one.
struct JournaledSave {
    test::TempDir dir;
    std::filesystem::path root = dir.path() / "save";
    std::vector<std::uint64_t> perCommit;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> smallFilesAtCommit;
    std::uint64_t lastTotal = 0;
    st::DirectorySaveMount mount;

    explicit JournaledSave(std::uint64_t journal)
        : mount(root, [this] {
              const auto total = bytesOnDisk(root);
              perCommit.push_back(total - lastTotal);
              lastTotal = total;
              smallFilesAtCommit.push_back({sizeOr(root / "a.bin", 0), sizeOr(root / "b.bin", 0)});
          }, journal) {
        std::filesystem::create_directories(root);
    }
};

}

TEST_CASE("journal budget is shared across files and small files are never split") {
    JournaledSave save(100);
    save.mount.write("a.bin", st::Bytes(60, 'a'));
    save.mount.write("b.bin", st::Bytes(60, 'b'));
    save.mount.write("c.bin", st::Bytes(250, 'c'));
    save.mount.commit();

    CHECK(test::readFile(save.root / "a.bin") == std::string(60, 'a'));
    CHECK(test::readFile(save.root / "b.bin") == std::string(60, 'b'));
    CHECK(test::readFile(save.root / "c.bin") == std::string(250, 'c'));
    REQUIRE_FALSE(save.perCommit.empty());
    for (const auto written : save.perCommit) CHECK(written <= 100);
    // A file that fits in the journal is either absent or whole at every commit.
    for (const auto& [a, b] : save.smallFilesAtCommit) {
        CHECK((a == 0 || a == 60));
        CHECK((b == 0 || b == 60));
    }
}

TEST_CASE("a file that fits the remaining journal is written without an extra commit") {
    JournaledSave save(100);
    save.mount.write("a.bin", st::Bytes(30, 'a'));
    save.mount.write("b.bin", st::Bytes(30, 'b'));
    CHECK(save.perCommit.empty());
    save.mount.commit();
    REQUIRE(save.perCommit.size() == 1);
    CHECK(save.perCommit[0] == 60);
}

TEST_CASE("restoring a many-file backup never overflows the journal") {
    JournaledSave save(64);
    for (int i = 0; i < 12; ++i) test::writeFile(save.root / ("f" + std::to_string(i)), std::string(20, 'x'));
    st::SaveInfo info{"0100ABCD00000000", st::SaveKind::Device, ""};
    st::BackupManager manager(save.dir.path() / "backups");
    auto record = manager.create(save.mount, info, "Game", "test");
    REQUIRE(record.has_value());
    for (int i = 0; i < 12; ++i) test::writeFile(save.root / ("f" + std::to_string(i)), std::string(20, 'y'));
    save.lastTotal = bytesOnDisk(save.root);
    save.perCommit.clear();

    REQUIRE(manager.restore(*record, save.mount).has_value());
    for (const auto written : save.perCommit) CHECK(written <= 64);
    CHECK(save.perCommit.size() >= 4);
    CHECK(test::readFile(save.root / "f11") == std::string(20, 'x'));
}

TEST_CASE("save paths stay inside the save") {
    CHECK(st::isSafeSavePath("save.dat"));
    CHECK(st::isSafeSavePath("slots/1.bin"));
    CHECK(st::isSafeSavePath("a/../b.bin"));
    CHECK_FALSE(st::isSafeSavePath(""));
    CHECK_FALSE(st::isSafeSavePath("."));
    CHECK_FALSE(st::isSafeSavePath("../outside"));
    CHECK_FALSE(st::isSafeSavePath("a/../../outside"));
    CHECK_FALSE(st::isSafeSavePath("/abs"));
    CHECK_FALSE(st::isSafeSavePath("C:/Windows"));
    CHECK_FALSE(st::isSafeSavePath("sdmc:/x"));
    CHECK_FALSE(st::isSafeSavePath("..\\outside"));

    test::TempDir dir;
    st::DirectorySaveMount mount(dir.path() / "save");
    CHECK_THROWS(mount.write("../escaped.bin", test::viewOf("x")));
    CHECK_THROWS(mount.read("../escaped.bin"));
    CHECK_THROWS(mount.remove("../escaped.bin"));
    CHECK_FALSE(std::filesystem::exists(dir.path() / "escaped.bin"));
}

TEST_CASE("a backup whose record points outside the save is ignored") {
    test::TempDir dir;
    const auto save = dir.path() / "save";
    test::writeFile(save / "save.dat", "data");
    st::DirectorySaveMount mount(save);
    st::BackupManager manager(dir.path() / "backups");
    auto record = manager.create(mount, {"0100ABCD00000000", st::SaveKind::Device, ""}, "Game", "test");
    REQUIRE(record.has_value());
    REQUIRE(manager.list("0100ABCD00000000").size() == 1);

    auto meta = nlohmann::json::parse(test::readFile(record->directory / "backup.json"));
    meta["files"][0]["path"] = "../../escaped.dat";
    test::writeFile(record->directory / "backup.json", meta.dump());
    CHECK(manager.list("0100ABCD00000000").empty());
}
