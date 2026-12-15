#include <doctest.h>

#include <map>

#include "savetinker/checksum.hpp"
#include "savetinker/editor_store.hpp"
#include "savetinker/network.hpp"
#include "savetinker/qr.hpp"
#include "savetinker/settings.hpp"
#include "test_support.hpp"

namespace {

class FakeHttpClient : public st::HttpClient {
public:
    std::map<std::string, st::HttpResponse> responses;
    std::vector<std::string> requested;

    std::expected<st::HttpResponse, std::string> get(const std::string& url, std::uint64_t maxBytes,
                                                     const st::ProgressCallback& progress) override {
        requested.push_back(url);
        auto found = responses.find(url);
        if (found == responses.end()) return std::unexpected("could not connect");
        if (found->second.body.size() > maxBytes) return std::unexpected("download is larger than allowed");
        if (progress) progress(found->second.body.size(), found->second.body.size());
        return found->second;
    }

    void serve(const std::string& url, std::string_view body, long status = 200) {
        responses[url] = {status, test::bytesOf(body)};
    }
};

std::string repoJson(const std::string& sha = "", std::size_t size = 0) {
    std::string entry = R"({"id":"a.game","name":"Game","version":"1.0","download":"game.zip",
        "games":[{"platform":"switch","title_id":"0100ABCD00000000"}])";
    if (!sha.empty()) entry += R"(,"sha256":")" + sha + "\"";
    if (size) entry += R"(,"size":)" + std::to_string(size);
    return R"({"name":"Repo","editors":[)" + entry + "}]}";
}

}

TEST_CASE("repo refresh downloads, caches and falls back offline") {
    test::TempDir dir;
    FakeHttpClient client;
    client.serve("https://a.example/repo.json", repoJson());
    st::RepoManager manager(client, dir.path());
    st::RepoCatalog catalog;

    auto statuses = manager.refresh({{"https://a.example/repo.json"}, {"https://down.example/repo.json"}}, catalog);
    REQUIRE(statuses.size() == 2);
    CHECK(statuses[0].error.empty());
    CHECK(statuses[0].editorCount == 1);
    CHECK_FALSE(statuses[1].error.empty());
    CHECK(catalog.repos().size() == 1);
    CHECK(catalog.repos()[0].index.editors[0].downloadUrl == "https://a.example/game.zip");

    client.responses.clear();
    st::RepoCatalog offline;
    statuses = manager.refresh({{"https://a.example/repo.json"}}, offline);
    CHECK(statuses[0].fromCache);
    CHECK(offline.repos().size() == 1);

    st::RepoCatalog cachedOnly;
    CHECK(manager.loadCached({{"https://a.example/repo.json"}}, cachedOnly)[0].editorCount == 1);
}

TEST_CASE("repo cache counts as stale when missing or old") {
    test::TempDir dir;
    FakeHttpClient client;
    client.serve("https://a.example/repo.json", repoJson());
    st::RepoManager manager(client, dir.path());
    const std::vector<st::RepoEntry> repos = {{"https://a.example/repo.json"}};
    CHECK(manager.cacheStale(repos, std::chrono::hours(24)));
    st::RepoCatalog catalog;
    manager.refresh(repos, catalog);
    CHECK_FALSE(manager.cacheStale(repos, std::chrono::hours(24)));
    CHECK(manager.cacheStale(repos, std::chrono::hours(-1)));
    CHECK_FALSE(manager.cacheStale({{"https://off.example/repo.json", false}}, std::chrono::hours(24)));
}

TEST_CASE("bad statuses and bad json are errors") {
    test::TempDir dir;
    FakeHttpClient client;
    client.serve("https://a.example/404.json", "missing", 404);
    client.serve("https://a.example/bad.json", "{");
    st::RepoManager manager(client, dir.path());
    st::RepoCatalog catalog;
    const auto statuses = manager.refresh({{"https://a.example/404.json"}, {"https://a.example/bad.json"}}, catalog);
    CHECK(statuses[0].error.find("404") != std::string::npos);
    CHECK(statuses[1].error.find("JSON") != std::string::npos);
    CHECK(catalog.repos().empty());
}

TEST_CASE("editor downloads are verified") {
    test::TempDir dir;
    FakeHttpClient client;
    const std::string zip = "zip-bytes";
    client.serve("https://a.example/game.zip", zip);
    const auto goodHash = st::toHex(st::sha256(test::viewOf(zip)));
    st::RepoManager manager(client, dir.path());

    auto index = st::parseRepoIndex(repoJson(goodHash, zip.size()), "https://a.example/repo.json");
    REQUIRE(index.has_value());
    CHECK(manager.downloadEditor(index->editors[0]).has_value());

    index = st::parseRepoIndex(repoJson(std::string(64, '0')), "https://a.example/repo.json");
    CHECK(manager.downloadEditor(index->editors[0]).error().find("checksum") != std::string::npos);

    index = st::parseRepoIndex(repoJson("", 3), "https://a.example/repo.json");
    CHECK(manager.downloadEditor(index->editors[0]).error().find("size") != std::string::npos);
}

TEST_CASE("release parsing compares versions and finds assets") {
    const std::string release = R"({"tag_name":"v0.3.0","body":"Fixes","html_url":"https://x/releases/v0.3.0",
        "assets":[{"name":"SaveTinker.nro","browser_download_url":"https://x/SaveTinker.nro"},
                  {"name":"SaveTinker.nro.sha256","browser_download_url":"https://x/SaveTinker.nro.sha256"}]})";
    auto newer = st::parseLatestRelease(release, "0.2.0", "SaveTinker.nro");
    REQUIRE(newer.has_value());
    REQUIRE(newer->has_value());
    CHECK((*newer)->version == "0.3.0");
    CHECK((*newer)->checksumUrl == "https://x/SaveTinker.nro.sha256");

    auto same = st::parseLatestRelease(release, "0.3.0", "SaveTinker.nro");
    REQUIRE(same.has_value());
    CHECK_FALSE(same->has_value());

    CHECK_FALSE(st::parseLatestRelease(release, "0.1.0", "Other.nro").has_value());
    CHECK_FALSE(st::parseLatestRelease("[]", "0.1.0", "SaveTinker.nro").has_value());

    const std::string odd = R"({"tag_name":"v0.3.0","body":null,"html_url":5,"draft":"no",
        "assets":[3,{"name":null},{"name":"SaveTinker.nro","browser_download_url":"https://x/SaveTinker.nro"}]})";
    auto parsed = st::parseLatestRelease(odd, "0.2.0", "SaveTinker.nro");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->has_value());
    CHECK((*parsed)->notes.empty());
    CHECK((*parsed)->assetUrl == "https://x/SaveTinker.nro");
    CHECK_FALSE(st::parseLatestRelease(R"({"tag_name":7})", "0.2.0", "SaveTinker.nro").has_value());
}

TEST_CASE("updater replaces the app only when the checksum matches") {
    test::TempDir dir;
    FakeHttpClient client;
    const std::string binary = "new nro";
    client.serve("https://x/SaveTinker.nro", binary);
    client.serve("https://x/SaveTinker.nro.sha256", st::toHex(st::sha256(test::viewOf(binary))) + "  SaveTinker.nro\n");
    client.serve("https://x/bad.sha256", std::string(64, 'a'));
    const auto target = dir.path() / "SaveTinker.nro";
    test::writeFile(target, "old nro");

    st::AppUpdater updater(client, "owner/repo", "0.1.0", "SaveTinker.nro");
    CHECK(updater.configured());
    st::ReleaseInfo release{"0.2.0", "", "", "https://x/SaveTinker.nro", "https://x/bad.sha256"};
    CHECK_FALSE(updater.install(release, target).has_value());
    CHECK(test::readFile(target) == "old nro");

    release.checksumUrl = "https://x/SaveTinker.nro.sha256";
    REQUIRE(updater.install(release, target).has_value());
    CHECK(test::readFile(target) == "new nro");

    st::AppUpdater unconfigured(client, "", "0.1.0", "SaveTinker.nro");
    CHECK_FALSE(unconfigured.check().has_value());
}

TEST_CASE("updater unpacks a zip release next to the app") {
    test::TempDir dir;
    FakeHttpClient client;
    const auto zip = st::writeZip({{"SaveTinker/SaveTinker.exe", st::Bytes{'n', 'e', 'w'}},
                                   {"SaveTinker/SDL2.dll", st::Bytes{'d', 'l', 'l'}}});
    const std::string body(zip.begin(), zip.end());
    client.serve("https://x/SaveTinker-windows.zip", body);
    client.serve("https://x/SaveTinker-windows.zip.sha256", st::toHex(st::sha256(test::viewOf(body))));
    const auto target = dir.path() / "SaveTinker.exe";
    test::writeFile(target, "old");

    st::AppUpdater updater(client, "owner/repo", "0.1.0", "SaveTinker-windows.zip");
    st::ReleaseInfo release{"0.2.0", "", "", "https://x/SaveTinker-windows.zip", "https://x/SaveTinker-windows.zip.sha256"};
    REQUIRE(updater.install(release, target).has_value());
    CHECK(test::readFile(target) == "new");
    CHECK(test::readFile(dir.path() / "SDL2.dll") == "dll");
}

TEST_CASE("updater leaves every file alone when one cannot be written") {
    test::TempDir dir;
    FakeHttpClient client;
    const auto zip = st::writeZip({{"SaveTinker/SaveTinker.exe", st::Bytes{'n', 'e', 'w'}},
                                   {"SaveTinker/SDL2.dll", st::Bytes{'d', 'l', 'l'}}});
    const std::string body(zip.begin(), zip.end());
    client.serve("https://x/SaveTinker-windows.zip", body);
    client.serve("https://x/SaveTinker-windows.zip.sha256", st::toHex(st::sha256(test::viewOf(body))));
    const auto target = dir.path() / "SaveTinker.exe";
    test::writeFile(target, "old");
    test::writeFile(dir.path() / "SDL2.dll", "old dll");
    test::writeFile(dir.path() / "SDL2.dll.new/blocker", "x");

    st::AppUpdater updater(client, "owner/repo", "0.1.0", "SaveTinker-windows.zip");
    st::ReleaseInfo release{"0.2.0", "", "", "https://x/SaveTinker-windows.zip", "https://x/SaveTinker-windows.zip.sha256"};
    CHECK_FALSE(updater.install(release, target).has_value());
    CHECK(test::readFile(target) == "old");
    CHECK(test::readFile(dir.path() / "SDL2.dll") == "old dll");
    CHECK_FALSE(std::filesystem::exists(dir.path() / "SaveTinker.exe.new"));
}

TEST_CASE("settings round trip with clamping") {
    test::TempDir dir;
    const auto path = dir.path() / "settings.json";
    CHECK(st::loadSettings(path).autoBackup);

    st::Settings settings;
    settings.backupsToKeep = 3;
    settings.repos = {{"https://a.example/repo.json", false}};
    REQUIRE(st::saveSettings(path, settings));
    REQUIRE(st::saveSettings(path, settings));
    const auto loaded = st::loadSettings(path);
    CHECK(loaded.backupsToKeep == 3);
    REQUIRE(loaded.repos.size() == 1);
    CHECK_FALSE(loaded.repos[0].enabled);

    test::writeFile(path, R"({"backups_to_keep": 5000, "ui_scale": 9})");
    CHECK(st::loadSettings(path).backupsToKeep == 100);
    CHECK(st::loadSettings(path).uiScale == 2.0f);
}

TEST_CASE("settings with wrong types fall back to defaults") {
    test::TempDir dir;
    const auto path = dir.path() / "settings.json";
    test::writeFile(path, R"({"auto_backup": "yes", "backups_to_keep": "3", "ui_scale": null, "language": 5,
        "backups_to_keep_extra": 1, "hide_system_saves": false, "game_sort": ["name"],
        "save_locations": [{"path": 3}, {"path": "a.sav", "name": null, "platform": 1}],
        "repos": [{"url": null}, {"url": "https://a.example/repo.json", "enabled": "no"}]})");
    const auto loaded = st::loadSettings(path);
    const st::Settings defaults;
    CHECK(loaded.autoBackup == defaults.autoBackup);
    CHECK(loaded.backupsToKeep == defaults.backupsToKeep);
    CHECK(loaded.uiScale == defaults.uiScale);
    CHECK(loaded.language == defaults.language);
    CHECK(loaded.gameSort == defaults.gameSort);
    CHECK_FALSE(loaded.hideSystemSaves);
    REQUIRE(loaded.saveLocations.size() == 1);
    CHECK(loaded.saveLocations[0].platform == "pc");
    REQUIRE(loaded.repos.size() == 1);
    CHECK(loaded.repos[0].enabled);
    CHECK(st::loadSettings(path).backupsToKeep == 10);
    test::writeFile(path, R"({"backups_to_keep": 99999999999})");
    CHECK(st::loadSettings(path).backupsToKeep == 10);
}

TEST_CASE("qr codes encode urls") {
    const auto code = st::makeQrCode("https://example.com/repo.json");
    REQUIRE(code.has_value());
    CHECK(code->size >= 21);
    CHECK(code->dark(0, 0));
}

TEST_CASE("only https links are fetched") {
    CHECK(st::isHttpsUrl("https://a.example/repo.json"));
    CHECK(st::isHttpsUrl("HTTPS://a.example/repo.json"));
    CHECK_FALSE(st::isHttpsUrl("http://a.example/repo.json"));
    CHECK_FALSE(st::isHttpsUrl("https://"));
    CHECK_FALSE(st::isHttpsUrl("file:///etc/passwd"));
    CHECK_FALSE(st::isHttpsUrl("ftp://a.example/x"));

    FakeHttpClient client;
    client.serve("http://a.example/repo.json", repoJson());
    auto result = st::download(client, "http://a.example/repo.json", 1 << 20);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().find("https") != std::string::npos);
    CHECK(client.requested.empty());
}

TEST_CASE("editors from an http repository resolve to http and are refused") {
    test::TempDir dir;
    FakeHttpClient client;
    client.serve("http://a.example/game.zip", "zip");
    auto index = st::parseRepoIndex(repoJson(std::string(64, '0')), "http://a.example/repo.json");
    REQUIRE(index.has_value());
    st::RepoManager manager(client, dir.path());
    CHECK_FALSE(manager.downloadEditor(index->editors[0]).has_value());
    CHECK(client.requested.empty());
}

TEST_CASE("editor downloads without a sha256 are refused") {
    test::TempDir dir;
    FakeHttpClient client;
    client.serve("https://a.example/game.zip", "zip-bytes");
    st::RepoManager manager(client, dir.path());
    auto index = st::parseRepoIndex(repoJson(), "https://a.example/repo.json");
    REQUIRE(index.has_value());
    const auto result = manager.downloadEditor(index->editors[0]);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().find("sha256") != std::string::npos);
}

TEST_CASE("updater refuses a release without a usable checksum") {
    test::TempDir dir;
    FakeHttpClient client;
    client.serve("https://x/SaveTinker.nro", "new nro");
    client.serve("https://x/short.sha256", "abc");
    const auto target = dir.path() / "SaveTinker.nro";
    test::writeFile(target, "old nro");
    st::AppUpdater updater(client, "owner/repo", "0.1.0", "SaveTinker.nro");

    st::ReleaseInfo release{"0.2.0", "", "", "https://x/SaveTinker.nro", ""};
    auto result = updater.install(release, target);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().find("sha256") != std::string::npos);

    release.checksumUrl = "https://x/short.sha256";
    CHECK_FALSE(updater.install(release, target).has_value());
    CHECK(test::readFile(target) == "old nro");
}

TEST_CASE("default repositories are added on first start only") {
    test::TempDir dir;
    const auto path = dir.path() / "settings.json";
    const std::vector<std::string> defaults{"https://official.example/repo.json"};

    auto first = st::loadSettings(path, defaults);
    REQUIRE(first.repos.size() == 1);
    CHECK(first.repos[0].url == "https://official.example/repo.json");
    CHECK(first.repos[0].enabled);

    test::writeFile(path, R"({"auto_backup": false})");
    CHECK(st::loadSettings(path, defaults).repos.size() == 1);

    first.repos.clear();
    REQUIRE(st::saveSettings(path, first));
    CHECK(st::loadSettings(path, defaults).repos.empty());

    first.repos = {{"https://mine.example/repo.json", true}};
    REQUIRE(st::saveSettings(path, first));
    const auto mine = st::loadSettings(path, defaults);
    REQUIRE(mine.repos.size() == 1);
    CHECK(mine.repos[0].url == "https://mine.example/repo.json");

    CHECK(st::loadSettings(dir.path() / "none.json", {""}).repos.empty());
}
