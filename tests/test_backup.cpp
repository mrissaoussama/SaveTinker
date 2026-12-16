#include <doctest.h>

#include "savetinker/backup.hpp"
#include "test_support.hpp"

namespace {

struct Fixture {
    test::TempDir dir;
    std::filesystem::path saveDir = dir.path() / "save";
    st::DirectorySaveMount mount{saveDir};
    st::SaveInfo save{"0100ABCD00000000", st::SaveKind::Account, "AAAA"};
    std::chrono::system_clock::time_point now = std::chrono::sys_days{std::chrono::year{2026} / 11 / 14} + std::chrono::hours{9};
    st::BackupManager manager{dir.path() / "backups", [this] { return now; }};

    Fixture() {
        test::writeFile(saveDir / "save.dat", "original");
        test::writeFile(saveDir / "sub/extra.bin", "extra");
    }
};

}

TEST_CASE("creates a backup with metadata and hashes") {
    Fixture f;
    const auto record = f.manager.create(f.mount, f.save, "My Game", "before edit");
    REQUIRE(record.has_value());
    CHECK(record->createdAt == "2026-11-14T09:00:00Z");
    CHECK(record->slot == "account-AAAA");
    CHECK(record->files.size() == 2);
    CHECK(record->totalSize() == 13);
    CHECK(record->directory.filename() == "20261114-090000");
    CHECK(f.manager.verify(*record).has_value());

    const auto listed = f.manager.list("0100ABCD00000000");
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].titleName == "My Game");
    CHECK(listed[0].reason == "before edit");
}

TEST_CASE("same-second backups get distinct folders") {
    Fixture f;
    const auto first = f.manager.create(f.mount, f.save, "G", "a");
    const auto second = f.manager.create(f.mount, f.save, "G", "b");
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(first->directory != second->directory);
    CHECK(f.manager.list("0100ABCD00000000", "account-AAAA").size() == 2);
}

TEST_CASE("restore puts files back and removes new ones") {
    Fixture f;
    const auto record = f.manager.create(f.mount, f.save, "G", "auto");
    REQUIRE(record.has_value());
    test::writeFile(f.saveDir / "save.dat", "changed!");
    test::writeFile(f.saveDir / "new.bin", "new");

    REQUIRE(f.manager.restore(*record, f.mount).has_value());
    CHECK(test::readFile(f.saveDir / "save.dat") == "original");
    CHECK_FALSE(std::filesystem::exists(f.saveDir / "new.bin"));
}

TEST_CASE("restore refuses a tampered backup") {
    Fixture f;
    const auto record = f.manager.create(f.mount, f.save, "G", "auto");
    REQUIRE(record.has_value());
    test::writeFile(record->directory / "files/save.dat", "corrupt");
    const auto result = f.manager.restore(*record, f.mount);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().find("checksum") != std::string::npos);
    CHECK(test::readFile(f.saveDir / "save.dat") == "original");
}

TEST_CASE("prune keeps the newest backups") {
    Fixture f;
    for (int i = 0; i < 4; ++i) {
        REQUIRE(f.manager.create(f.mount, f.save, "G", "auto").has_value());
        f.now += std::chrono::minutes{1};
    }
    CHECK(f.manager.prune("0100ABCD00000000", "account-AAAA", 2) == 1);
    const auto remaining = f.manager.list("0100ABCD00000000", "account-AAAA");
    REQUIRE(remaining.size() == 3);
    CHECK(remaining[0].directory.filename() == "20261114-090300");
    CHECK(remaining[1].directory.filename() == "20261114-090200");
    CHECK(remaining[2].directory.filename() == "20261114-090000");
}

TEST_CASE("prune only removes automatic backups and spares the one just made") {
    Fixture f;
    const auto original = f.manager.create(f.mount, f.save, "G", "before edit");
    f.now += std::chrono::minutes{1};
    const auto manual = f.manager.create(f.mount, f.save, "G", "manual");
    f.now += std::chrono::minutes{1};
    const auto safety = f.manager.create(f.mount, f.save, "G", "before restore", st::BackupKind::Restore);
    f.now += std::chrono::minutes{1};
    const auto autoOne = f.manager.create(f.mount, f.save, "G", "before edit");
    // The clock went back: the newest backup gets the oldest folder name.
    f.now -= std::chrono::hours{2};
    const auto latest = f.manager.create(f.mount, f.save, "G", "before edit");
    REQUIRE((original && manual && safety && autoOne && latest));
    CHECK(manual->kind == st::BackupKind::Manual);

    const auto listed = f.manager.list("0100ABCD00000000", "account-AAAA");
    REQUIRE(listed.size() == 5);
    CHECK(listed.front().directory == latest->directory);
    CHECK(listed.back().directory == original->directory);
    CHECK(listed[2].kind == st::BackupKind::Restore);

    CHECK(f.manager.prune("0100ABCD00000000", "account-AAAA", 1, latest->directory) == 1);
    const auto remaining = f.manager.list("0100ABCD00000000", "account-AAAA");
    REQUIRE(remaining.size() == 4);
    for (const auto& record : remaining) CHECK(record.directory != autoOne->directory);
}

namespace {

void writeLegacyRecord(const std::filesystem::path& directory, const std::string& reason) {
    test::writeFile(directory / "files/save.dat", "original");
    test::writeFile(directory / "backup.json",
                    R"({"title_id":"0100ABCD00000000","slot":"account-AAAA","reason":")" + reason +
                        R"(","files":[{"path":"save.dat","size":8,"sha256":"0682c5f2076f099c34cfdd15a9e063849ed437a49677e6fcc5b4198c76575be5"}]})");
}

}

TEST_CASE("old records sort by folder with numeric suffixes") {
    Fixture f;
    const auto slotDir = f.dir.path() / "backups/0100ABCD00000000/account-AAAA";
    writeLegacyRecord(slotDir / "20261114-090000", "before edit");
    writeLegacyRecord(slotDir / "20261114-090000-9", "manual");
    writeLegacyRecord(slotDir / "20261114-090000-10", "before edit");
    const auto listed = f.manager.list("0100ABCD00000000", "account-AAAA");
    REQUIRE(listed.size() == 3);
    CHECK(listed[0].directory.filename() == "20261114-090000-10");
    CHECK(listed[1].directory.filename() == "20261114-090000-9");
    CHECK(listed[1].kind == st::BackupKind::Manual);
    CHECK(listed[2].kind == st::BackupKind::Auto);
    CHECK(f.manager.verify(listed[0]).has_value());

    const auto created = f.manager.create(f.mount, f.save, "G", "before edit");
    REQUIRE(created.has_value());
    CHECK(f.manager.list("0100ABCD00000000", "account-AAAA").front().directory == created->directory);
}

TEST_CASE("records without files or with bad fields are skipped, and restore refuses an empty record") {
    Fixture f;
    const auto slotDir = f.dir.path() / "backups/0100ABCD00000000/account-AAAA";
    test::writeFile(slotDir / "a/backup.json", R"({"title_id":"0100ABCD00000000","reason":"x"})");
    test::writeFile(slotDir / "b/backup.json", R"({"title_id":5,"reason":[],"files":[{"path":"save.dat","size":"big"}]})");
    test::writeFile(slotDir / "c/backup.json", R"({"files":[]})");
    test::writeFile(slotDir / "d/backup.json", "{broken");
    CHECK(f.manager.list("0100ABCD00000000").empty());

    st::BackupRecord empty;
    empty.directory = slotDir / "a";
    const auto result = f.manager.restore(empty, f.mount);
    REQUIRE_FALSE(result.has_value());
    CHECK(test::readFile(f.saveDir / "save.dat") == "original");
}

TEST_CASE("a backup of an empty save is marked and restorable") {
    test::TempDir dir;
    std::filesystem::create_directories(dir.path() / "save");
    st::DirectorySaveMount mount{dir.path() / "save"};
    st::BackupManager manager{dir.path() / "backups"};
    const st::SaveInfo save{"0100ABCD00000000", st::SaveKind::Device, ""};
    const auto record = manager.create(mount, save, "G", "before edit");
    REQUIRE(record.has_value());
    CHECK(record->emptySave);
    REQUIRE(manager.list("0100ABCD00000000").size() == 1);
    test::writeFile(dir.path() / "save/new.bin", "x");
    REQUIRE(manager.restore(manager.list("0100ABCD00000000").front(), mount).has_value());
    CHECK_FALSE(std::filesystem::exists(dir.path() / "save/new.bin"));
}

TEST_CASE("backups keep a name and can be renamed") {
    Fixture f;
    const auto record = f.manager.create(f.mount, f.save, "My Game", "manual", st::BackupKind::Manual, "Before boss");
    REQUIRE(record.has_value());
    auto listed = f.manager.list("0100ABCD00000000");
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].name == "Before boss");
    REQUIRE(f.manager.rename(listed[0], "Chapter 3").has_value());
    listed = f.manager.list("0100ABCD00000000");
    CHECK(listed[0].name == "Chapter 3");
    CHECK(f.manager.verify(listed[0]).has_value());
    REQUIRE(f.manager.rename(listed[0], "").has_value());
    CHECK(f.manager.list("0100ABCD00000000")[0].name.empty());
}
