#include <algorithm>
#include <functional>
#include <set>
#include <format>

#include "app.hpp"
#include "ftp_service.hpp"
#include "i18n.hpp"
#include "savetinker/file_saves.hpp"
#include "savetinker/manifest.hpp"
#include "savetinker/version.hpp"
#include "ui.hpp"

namespace app {

namespace {

enum class Tab { Games, Editors, Repos, Settings };
constexpr const char* kTabNames[] = {tr_noop("Games"), tr_noop("Editors"), tr_noop("Repositories"), tr_noop("Settings")};

struct GameSort {
    const char* id;
    const char* label;
};
constexpr GameSort kGameSorts[] = {
    {"name", tr_noop("Name")},
    {"recent", tr_noop("Recently played")},
    {"editors", tr_noop("Editors first")},
    {"saves", tr_noop("Most saves")},
    {"title_id", tr_noop("Title ID")},
};

std::size_t gameSortIndex(const std::string& id) {
    for (std::size_t i = 0; i < std::size(kGameSorts); ++i)
        if (id == kGameSorts[i].id) return i;
    return 0;
}

struct GameListRow {
    const TitleEntry* title;
    std::size_t installed;
    std::size_t inRepos;
};

void sortGames(std::vector<GameListRow>& rows, const std::string& mode) {
    auto byName = [](const GameListRow& a, const GameListRow& b) {
        if (lessNoCase(a.title->info.name, b.title->info.name)) return true;
        if (lessNoCase(b.title->info.name, a.title->info.name)) return false;
        return a.title->info.titleId < b.title->info.titleId;
    };
    if (mode == "recent") {
        // Games the console gives no order for (loose PC, GBA and DS saves) follow, by name.
        std::ranges::stable_sort(rows, [&](const GameListRow& a, const GameListRow& b) {
            const int ra = a.title->info.recentRank, rb = b.title->info.recentRank;
            if ((ra < 0) != (rb < 0)) return ra >= 0;
            if (ra != rb) return ra < rb;
            return byName(a, b);
        });
    } else if (mode == "editors") {
        std::ranges::stable_sort(rows, [&](const GameListRow& a, const GameListRow& b) {
            const int ka = a.installed ? 0 : a.inRepos ? 1 : 2, kb = b.installed ? 0 : b.inRepos ? 1 : 2;
            if (ka != kb) return ka < kb;
            return byName(a, b);
        });
    } else if (mode == "saves") {
        std::ranges::stable_sort(rows, [&](const GameListRow& a, const GameListRow& b) {
            if (a.title->saves.size() != b.title->saves.size()) return a.title->saves.size() > b.title->saves.size();
            return byName(a, b);
        });
    } else if (mode == "title_id") {
        std::ranges::stable_sort(rows, [](const GameListRow& a, const GameListRow& b) { return a.title->info.titleId < b.title->info.titleId; });
    } else {
        std::ranges::stable_sort(rows, byName);
    }
}

std::string lowerAscii(std::string_view text) {
    std::string out(text);
    for (auto& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

bool containsNoCase(std::string_view text, const std::string& lowerQuery) {
    return lowerQuery.empty() || lowerAscii(text).find(lowerQuery) != std::string::npos;
}

// Choices in one group widen the list (Switch or 3DS); groups narrow it (with editors, and 3DS).
enum FilterGroup { kKindGroup, kConsoleGroup };

struct FilterChoice {
    std::string id;
    std::string label;
    FilterGroup group;
};

struct ListFilter {
    std::string query;
    std::set<std::string> show;  // empty: everything

    template <typename Matches>
    bool passes(const std::vector<FilterChoice>& choices, FilterGroup group, Matches matches) const {
        bool any = false;
        for (const auto& choice : choices) {
            if (choice.group != group || !show.contains(choice.id)) continue;
            any = true;
            if (matches(choice.id)) return true;
        }
        return !any;
    }
};

bool gameRow(App& app, const TitleEntry& title, std::size_t installedEditors, std::size_t repoEditors) {
    // Two lines of text and an icon; follows the row height so the interface size changes it too.
    const float height = std::max(ImGui::GetFontSize() * 2.6f, ui::rowHeight() * 1.48f);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const auto result = ui::row(title.info.titleId.c_str(), "", "", ui::color::TextDim, false, height);
    if (!result.visible) {
        ImGui::Dummy(ImVec2(0, 0));
        return result.activated;
    }
    const float pad = height * 0.147f;
    const float iconSize = height - pad * 2;

    const ImVec2 after = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(start.x + pad * 1.4f, start.y + pad));
    ui::iconTile(app.textures().get(title.info.titleId, title.info.icon), title.info.name, iconSize);

    auto* draw = ImGui::GetWindowDrawList();
    const float textX = start.x + pad * 2.6f + iconSize;
    const float right = start.x + ImGui::GetContentRegionAvail().x - pad;
    float textRight = right;

    // Installed editors in green, editors only in the repositories in blue.
    const std::string tag = installedEditors   ? (installedEditors == 1 ? tr("Editor") : trf("{} editors", installedEditors))
                            : repoEditors      ? trf("{} in repos", repoEditors)
                                               : "";
    if (!tag.empty()) {
        const float width = ImGui::CalcTextSize(tag.c_str()).x + pad * 0.8f;
        const float left = right - width;
        ImGui::SetCursorScreenPos(ImVec2(left, start.y + (height - ImGui::GetFontSize() * 1.2f) * 0.5f));
        ui::badge(tag, installedEditors ? ui::color::Success : ui::color::Accent);
        textRight = left - pad;
    }

    std::string detail = title.info.publisher;
    if (!title.info.displayVersion.empty()) detail += (detail.empty() ? "" : "  \xC2\xB7  ") + std::string("v") + title.info.displayVersion;
    detail += (detail.empty() ? "" : "  \xC2\xB7  ") + (title.saves.size() == 1 ? tr("1 save") : trf("{} saves", title.saves.size()));
    const float textWidth = std::max(0.0f, textRight - textX);
    ui::drawScrollingText(draw, title.info.name, ImVec2(textX, start.y + pad * 1.1f), textWidth, start.y, start.y + height, ui::color::Text,
                          result.focused);
    ui::drawScrollingText(draw, detail, ImVec2(textX, start.y + pad * 1.3f + ImGui::GetFontSize()), textWidth, start.y, start.y + height,
                          ui::color::TextDim, result.focused);
    ImGui::SetCursorScreenPos(after);
    ImGui::Dummy(ImVec2(0, 0));
    return result.activated;
}

class MainScreen : public Screen {
public:
    std::string title() const override { return tr(kTabNames[static_cast<int>(tab_)]); }

    std::vector<Hint> hints(const App& app) const override {
        // Same buttons on every list: X searches, - reloads.
        std::vector<Hint> hints = {{"A", tr("Open")}, {"L", tr("Tab")}, {"R", tr("Tab")}};
        if (tab_ == Tab::Games || tab_ == Tab::Editors) hints.push_back({"X", tr("Search")});
        if (tab_ == Tab::Games) {
            hints.push_back({"Y", trf("Sort: {}", trc(kGameSorts[gameSortIndex(app.settings().gameSort)].label))});
            hints.push_back({"-", tr("Reload")});
        }
        if (tab_ == Tab::Editors || tab_ == Tab::Repos) hints.push_back({"-", tr("Refresh")});
        if (tab_ == Tab::Repos) hints.push_back({"Y", tr("Add")});
        hints.push_back({app.consoleGlyphs() || !app.system().usesKeyboard() ? "+" : "Ctrl+Q", tr("Exit")});
        return hints;
    }

    void draw(App& app) override {
        if (!app.modalOpen()) {
            if (ui::pressed(ui::Button::L)) switchTab(-1);
            if (ui::pressed(ui::Button::R)) switchTab(1);
            if (ui::quitPressed()) app.quit();
            if (ui::pressed(ui::Button::X) && tab_ == Tab::Games) openSearch(app, gameFilter_);
            if (ui::pressed(ui::Button::X) && tab_ == Tab::Editors) openSearch(app, editorFilter_);
        }
        drawTabs();
        ImGui::BeginChild("##tab", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        if (tabChanged_) {
            ImGui::SetScrollY(0);
            tabChanged_ = false;
        }
        switch (tab_) {
        case Tab::Games: drawGames(app); break;
        case Tab::Editors: drawEditors(app); break;
        case Tab::Repos: drawRepos(app); break;
        case Tab::Settings: drawSettings(app); break;
        }
        ImGui::EndChild();
    }

private:
    // Search, and a "Show" row that opens a list of switches, at the top of a list.
    void drawFilterRows(App& app, ListFilter& filter, const std::vector<FilterChoice>& choices, const std::string& searchHint) {
        // The first entry of the list takes the focus, not these rows (X searches anyway).
        ui::holdFocusRequests(true);
        if (ui::row("##search", tr("Search"), filter.query.empty() ? searchHint : "\"" + filter.query + "\"",
                    filter.query.empty() ? ui::color::TextDim : ui::color::Accent)
                .activated)
            openSearch(app, filter);
        std::string shown;
        for (const auto& choice : choices)
            if (filter.show.contains(choice.id)) shown += (shown.empty() ? "" : ", ") + choice.label;
        if (ui::row("##show", tr("Show"), shown.empty() ? tr("All") : shown, shown.empty() ? ui::color::TextDim : ui::color::Accent)
                .activated)
            ImGui::OpenPopup("##filter");
        ui::holdFocusRequests(false);
        drawFilterPopup(filter, choices);
        ImGui::Spacing();
    }

    static void drawFilterPopup(ListFilter& filter, const std::vector<FilterChoice>& choices) {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(display * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(std::min(ImGui::GetFontSize() * 20, display.x * 0.9f), 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(display.x * 0.9f, display.y * 0.85f));
        if (!ImGui::BeginPopup("##filter")) return;
        for (std::size_t i = 0; i < choices.size(); ++i) {
            const auto& choice = choices[i];
            if (i == 0 || choice.group != choices[i - 1].group)
                ui::sectionTitle(choice.group == kKindGroup ? tr("Show") : tr("Consoles"));
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            const bool on = filter.show.contains(choice.id);
            ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
            const bool activated = ui::row(("##f" + choice.id).c_str(), choice.label).activated;
            ImGui::PopItemFlag();
            if (activated) {
                if (on) filter.show.erase(choice.id);
                else filter.show.insert(choice.id);
            }
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), filter.show.contains(choice.id));
        }
        ImGui::Spacing();
        ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
        if (ui::row("##all", tr("Show all")).activated) filter.show.clear();
        ImGui::PopItemFlag();
        if (ui::row("##done", tr("Done"), "", ui::color::Accent).activated) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    static void openSearch(App& app, ListFilter& filter) {
        app.promptText({tr("Search"), filter.query, TextKind::Text, 64}, [&filter](App&, std::string text) { filter.query = std::move(text); });
    }

    void switchTab(int delta) {
        tab_ = static_cast<Tab>((static_cast<int>(tab_) + delta + 4) % 4);
        tabChanged_ = true;
        ui::focusNextRow();
    }

    void drawTabs() {
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 start = ImGui::GetCursorScreenPos();
        float x = start.x;
        const float pad = ImGui::GetFontSize() * 0.9f;
        const float height = ImGui::GetFontSize() * 1.9f;
        // L/R switch tabs; as nav targets, Up from the first row would land on an unmarked tab instead of wrapping.
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        for (int i = 0; i < 4; ++i) {
            const bool selected = static_cast<int>(tab_) == i;
            const float width = ImGui::CalcTextSize(trc(kTabNames[i])).x + pad * 2;
            ImGui::SetCursorScreenPos(ImVec2(x, start.y));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##tab", ImVec2(width, height), ImGuiButtonFlags_None)) {
                tab_ = static_cast<Tab>(i);
                tabChanged_ = true;
            }
            ImGui::PopID();
            if (selected) draw->AddRectFilled(ImVec2(x, start.y + height - 4), ImVec2(x + width, start.y + height), ui::color::Accent, 2);
            draw->AddText(ImVec2(x + pad, start.y + (height - ImGui::GetFontSize()) * 0.5f),
                          selected ? ui::color::Text : ui::color::TextDim, trc(kTabNames[i]));
            x += width;
        }
        ImGui::PopItemFlag();
        ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + height));
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.4f));
    }

    void drawGames(App& app) {
        if (!app.modalOpen() && ui::pressed(ui::Button::Minus)) {
            // Start-up reuses the list of which games have saves; Reload checks them all again.
            app.platform().requestFullScan();
            app.reloadTitles();
            app.toast(tr("Game list reloaded"));
        }
        if (!app.modalOpen() && ui::pressed(ui::Button::Y)) {
            auto& sort = app.settings().gameSort;
            sort = kGameSorts[(gameSortIndex(sort) + 1) % std::size(kGameSorts)].id;
            app.saveSettings();
            app.toast(trf("Sorted by {}", trc(kGameSorts[gameSortIndex(sort)].label)));
        }
        const auto& titles = app.titles();
        if (titles.empty()) {
#if defined(__SWITCH__) || defined(__3DS__)
            ui::emptyState(tr("No saves found"), tr("No game saves on this console."));
#else
            ui::emptyState(tr("No saves found"), tr("Add one in Settings > Added saves."));
#endif
            return;
        }
        // Counting editors for each game reads every manifest; on 3DS that is too slow to do each frame.
        if (gameRowsRevision_ != app.listRevision() || gameRows_.size() != titles.size()) {
            const auto installedEditors = app.editors().list();
            gameRows_.clear();
            gameChoices_ = {{"editors", tr("With editors"), kKindGroup}};
            for (const auto& title : titles) {
                const auto& platform = title.info.platform;
                const auto& titleId = title.info.titleId;
                const auto installed = std::ranges::count_if(installedEditors, [&](const st::InstalledEditorInfo& editor) {
                    const auto* game = editor.manifest.findGame(platform, titleId);
                    return game && !game->generic();
                });
                const auto inRepos = std::ranges::count_if(app.catalog().findEditors(platform, titleId), [&](const st::EditorMatch& match) {
                    return !match.editor->findGame(platform, titleId)->generic();
                });
                gameRows_.push_back({&title, static_cast<std::size_t>(installed), static_cast<std::size_t>(inRepos)});
                if (std::ranges::none_of(gameChoices_, [&](const FilterChoice& c) { return c.id == platform; }))
                    gameChoices_.push_back({platform, st::platformDisplayName(platform), kConsoleGroup});
            }
            gameRowsRevision_ = app.listRevision();
            shownGamesKey_.clear();
        }
        drawFilterRows(app, gameFilter_, gameChoices_, tr("Name or title ID"));
        std::string key = app.settings().gameSort + "\n" + gameFilter_.query;
        for (const auto& id : gameFilter_.show) key += "\n" + id;
        if (shownGamesKey_ != key) {
            shownGames_ = filterGames(app.settings().gameSort);
            shownGamesKey_ = std::move(key);
        }
        if (shownGames_.empty()) ui::dimText(tr("No games match."));
        for (const auto& row : shownGames_)
            if (gameRow(app, *row.title, row.installed, row.inRepos)) openGame(app, *row.title);
    }

    std::vector<GameListRow> filterGames(const std::string& sort) const {
        const auto query = lowerAscii(gameFilter_.query);
        std::vector<GameListRow> rows;
        rows.reserve(gameRows_.size());
        for (const auto& row : gameRows_) {
            const auto& info = row.title->info;
            if (!containsNoCase(info.name, query) && !containsNoCase(info.titleId, query)) continue;
            if (!gameFilter_.passes(gameChoices_, kKindGroup, [&](const std::string&) { return row.installed > 0; })) continue;
            if (!gameFilter_.passes(gameChoices_, kConsoleGroup, [&](const std::string& id) { return info.platform == id; })) continue;
            rows.push_back(row);
        }
        sortGames(rows, sort);
        return rows;
    }

    // One save and one editor made for the game: straight into the editor, if enabled.
    static void openGame(App& app, const TitleEntry& title) {
        app.push(makeGameScreen(title.info.titleId));
        if (!app.settings().openEditorDirectly || title.saves.size() != 1) return;
        const auto& info = title.info;
        auto editors = app.editors().forGame(info.platform, info.titleId);
        std::erase_if(editors, [&](const st::InstalledEditorInfo& editor) {
            const auto* game = editor.manifest.findGame(info.platform, info.titleId);
            return !game || game->generic() || (!info.displayVersion.empty() && !game->supportsVersion(info.displayVersion));
        });
        if (editors.size() == 1) app.push(makeEditorScreen(app, title.saves.front(), editors.front()));
    }

    void drawEditors(App& app) {
        if (!app.modalOpen() && ui::pressed(ui::Button::Minus)) app.refreshRepos(true);
        // Reading the list copies every manifest: only when something changed.
        if (editorsRevision_ != app.listRevision()) {
            editorsBroken_.clear();
            editors_ = app.editors().list(&editorsBroken_);
            editorUpdates_ = app.catalog().findUpdates(app.editors().installedVersions());
            editorsRevision_ = app.listRevision();
            editorChoices_ = {{"games", tr("Game editors"), kKindGroup}, {"generic", tr("Generic"), kKindGroup}};
            for (const auto& editor : editors_)
                for (const auto& platform : editor.manifest.platforms())
                    if (std::ranges::none_of(editorChoices_, [&](const FilterChoice& c) { return c.id == platform; }))
                        editorChoices_.push_back({platform, st::platformDisplayName(platform), kConsoleGroup});
        }
        const auto& broken = editorsBroken_;
        const auto& editors = editors_;
        const auto& updates = editorUpdates_;
        if (editors.empty() && broken.empty()) {
            ui::emptyState(tr("No editors installed"), trf("Editor folder: {}", ui::displayPath(st::pathToUtf8(app.editors().root()))));
            return;
        }
        const auto& choices = editorChoices_;
        drawFilterRows(app, editorFilter_, choices, tr("Name or game"));
        const auto query = lowerAscii(editorFilter_.query);
        bool any = false;
        for (const auto& editor : editors) {
            const auto& manifest = editor.manifest;
            const bool kind = editorFilter_.passes(choices, kKindGroup, [&](const std::string& id) {
                return id == "generic" ? manifest.generic() : !manifest.library() && !manifest.generic();
            });
            const bool console = editorFilter_.passes(choices, kConsoleGroup, [&](const std::string& id) {
                // An editor for any console also runs on the one picked.
                const auto platforms = manifest.platforms();
                return !manifest.library() &&
                       (std::ranges::contains(platforms, id) || std::ranges::contains(platforms, std::string(st::kAnyTitle)));
            });
            if (!kind || !console) continue;
            if (!query.empty() && !containsNoCase(manifest.name, query) && !containsNoCase(manifest.id, query) &&
                std::ranges::none_of(manifest.games, [&](const st::GameTarget& game) {
                    return containsNoCase(game.name, query) || containsNoCase(game.titleId, query);
                }))
                continue;
            any = true;
            std::string platforms;
            for (const auto& platform : editor.manifest.platforms())
                platforms += (platforms.empty() ? "" : ", ") + st::platformDisplayName(platform);
            if (editor.manifest.library()) platforms = tr("Library");
            const auto update = std::ranges::find_if(updates, [&](const st::EditorUpdate& u) { return u.editor->id == editor.manifest.id; });
            const bool hasUpdate = update != updates.end();
            const std::string value = hasUpdate ? std::string(ui::glyph("\xE2\x86\x91", "^")) + " v" + update->editor->version
                                                : "v" + editor.manifest.version;
            if (ui::row(editor.manifest.id.c_str(), editor.manifest.name + "  |  " + platforms, value,
                        hasUpdate ? ui::color::Accent : ui::color::TextDim)
                    .activated)
                app.push(makeEditorDetailScreen(editor.manifest.id));
        }
        if (!any) ui::dimText(tr("No editors match."));
        for (const auto& item : broken) {
            if (ui::row(st::pathToUtf8(item.directory).c_str(), st::pathToUtf8(item.directory.filename()), tr("Broken"), ui::color::Danger).activated)
                app.showMessage(tr("Editor could not be loaded"), item.error);
        }
    }

    void drawRepos(App& app) {
        if (!app.modalOpen()) {
            if (ui::pressed(ui::Button::Minus)) app.refreshRepos(true);
            if (ui::pressed(ui::Button::Y)) addRepo(app);
        }
        if (ui::row("##add", tr("Add repository..."), "", ui::color::Accent).activated) addRepo(app);
        auto& repos = app.settings().repos;
        if (const auto official = defaultRepoUrl();
            !official.empty() && std::ranges::find(repos, official, &st::RepoEntry::url) == repos.end()) {
            if (ui::row("##official", tr("Add the SaveTinker repository"), "", ui::color::Accent).activated) {
                repos.push_back({official, true});
                app.saveSettings();
                app.refreshRepos(true);
            }
        }
        if (repos.empty()) {
            return;
        }
        for (const auto& repo : repos) {
            const auto source = std::ranges::find(app.catalog().repos(), repo.url, &st::RepoSource::url);
            const bool loaded = source != app.catalog().repos().end();
            const auto status = std::ranges::find(app.repoStatuses(), repo.url, &st::RepoStatus::url);
            std::string name = loaded && !source->index.name.empty() ? source->index.name : repo.url;
            if (!loaded && name.starts_with("https://")) name.erase(0, 8);
            std::string value;
            ImU32 valueColor = ui::color::TextDim;
            const bool refreshing = app.backgroundRunning("repos");
            if (!repo.enabled) value = tr("Disabled");
            else if (!loaded && refreshing) value = tr("Loading...");
            // An error from the cache only means it was never downloaded; a failed download is unreachable.
            else if (status != app.repoStatuses().end() && !status->error.empty() && !loaded && !status->fromCache) {
                value = tr("Unreachable");
                valueColor = ui::color::Danger;
            } else if (loaded) {
                value = trf("{} editors", source->index.editors.size());
                if (status != app.repoStatuses().end() && status->fromCache) value += tr(" (offline copy)");
                if (!source->index.warnings.empty()) {
                    value += "  " + trf("{} skipped", source->index.warnings.size());
                    valueColor = ui::color::Warning;
                }
            } else {
                value = trf("Not loaded, press {}", app.buttonGlyph("-"));
            }
            if (ui::row(repo.url.c_str(), name, value, valueColor).activated) app.push(makeRepoScreen(repo.url));
        }
    }

    static void addRepo(App& app) {
        if (app.system().hasCamera()) {
            app.choose(tr("Add repository"), "",
                       {{tr("Type the address"), [](App& app) { typeRepo(app); }},
                        {tr("Scan a QR code"), [](App& app) {
                             app.push(makeQrScreen(tr("Point the camera at the QR code of a repository (repo.json)."), addRepoUrl));
                         }}});
            return;
        }
        typeRepo(app);
    }

    static void typeRepo(App& app) {
        app.promptText({tr("Repository URL (repo.json)"), "https://", TextKind::Url, 512}, addRepoUrl);
    }

    static void addRepoUrl(App& app, std::string url) {
            while (!url.empty() && (url.back() == ' ' || url.back() == '\n' || url.back() == '\r')) url.pop_back();
            if (!st::isHttpsUrl(url)) {
                app.toast(tr("URL must start with https://"), true);
                return;
            }
            auto& repos = app.settings().repos;
            if (std::ranges::find(repos, url, &st::RepoEntry::url) != repos.end()) {
                app.toast(tr("That repository is already added"), true);
                return;
            }
            repos.push_back({url, true});
            app.saveSettings();
            app.refreshRepos(true);
    }

    static st::SaveLocation* findLocation(App& app, const std::string& path) {
        auto& locations = app.settings().saveLocations;
        auto found = std::ranges::find(locations, path, &st::SaveLocation::path);
        return found == locations.end() ? nullptr : &*found;
    }

    static void updateLocation(App& app, const std::string& path, const std::function<void(st::SaveLocation&)>& change) {
        auto* location = findLocation(app, path);
        if (!location) return;
        change(*location);
        app.saveSettings();
        app.applySaveFolders();
        app.reloadTitles();
    }

    static void addLocation(App& app) {
        auto add = [](App& app, const std::filesystem::path& path) { app.addSaveLocation(path); };
        std::vector<std::pair<std::string, std::function<void(App&)>>> choices;
        if (app.system().hasNativePicker()) {
            // The system dialog picks either files or folders, never both.
            choices.push_back({tr("Pick a file..."), [add](App& app) {
                pickPath(app, tr("Pick a save file"), FilePick::File, defaultBrowseFolder(), add);
            }});
            choices.push_back({tr("Pick a folder..."), [add](App& app) {
                pickPath(app, tr("Pick the save folder"), FilePick::Folder, defaultBrowseFolder(), add);
            }});
        } else {
            choices.push_back({tr("Browse..."), [add](App& app) {
                pickPath(app, tr("Pick a save file or folder"), FilePick::Either, defaultBrowseFolder(), add);
            }});
        }
        choices.push_back({tr("Type a path..."), [](App& app) { typeLocation(app); }});
        app.choose(tr("Add a save"), "", std::move(choices));
    }

    static void typeLocation(App& app) {
        app.promptText({tr("Save file or folder"), "", TextKind::Text, 512}, [](App& app, std::string text) {
            while (!text.empty() && (text.back() == ' ' || text.back() == '"')) text.pop_back();
            while (!text.empty() && (text.front() == ' ' || text.front() == '"')) text.erase(text.begin());
            if (text.empty()) return;
            const auto path = st::pathFromUtf8(text);
            std::error_code error;
            if (!std::filesystem::exists(path, error)) {
                app.toast(tr("Nothing found at that path"), true);
                return;
            }
            app.addSaveLocation(path);
        });
    }

    static void editLocation(App& app, const st::SaveLocation& location) {
        const std::string path = location.path;
        const std::string name = location.name;
        const std::string titleId = location.titleId;
        app.choose(location.name, location.path, {
            {tr("Rename"), [path, name](App& app) {
                app.promptText({tr("Name"), name, TextKind::Text, 128}, [path](App& app, std::string text) {
                    if (!text.empty()) updateLocation(app, path, [&](st::SaveLocation& l) { l.name = text; });
                });
            }},
            {tr("Platform"), [path](App& app) {
                std::vector<std::pair<std::string, std::function<void(App&)>>> choices;
                for (const char* platform : {"pc", "switch", "switch2", "3ds", "nds", "gba"})
                    choices.emplace_back(st::platformDisplayName(platform), [path, platform](App& app) {
                        updateLocation(app, path, [&](st::SaveLocation& l) { l.platform = platform; });
                    });
                app.choose(tr("Platform"), "", std::move(choices));
            }},
            {tr("Game"), [path, titleId](App& app) {
                std::vector<std::pair<std::string, std::function<void(App&)>>> choices;
                for (const auto& game : app.knownGames()) {
                    const auto label = (game.name.empty() ? game.titleId : game.name) + "  (" + st::platformDisplayName(game.platform) + ")";
                    choices.emplace_back(label, [path, game](App& app) {
                        updateLocation(app, path, [&](st::SaveLocation& l) {
                            l.platform = game.platform;
                            l.titleId = game.titleId;
                            if (!game.name.empty()) l.name = game.name;
                        });
                    });
                }
                choices.emplace_back(tr("Enter a title id..."), [path, titleId](App& app) {
                    app.promptText({tr("Title id (16 hex digits)"), titleId, TextKind::Text, 16}, [path](App& app, std::string text) {
                        if (!text.empty() && !st::isValidTitleId(text)) {
                            app.toast(tr("A title id is 16 hex digits"), true);
                            return;
                        }
                        updateLocation(app, path, [&](st::SaveLocation& l) { l.titleId = st::normalizeTitleId(text); });
                    });
                });
                choices.emplace_back(tr("None"), [path](App& app) {
                    updateLocation(app, path, [](st::SaveLocation& l) { l.titleId.clear(); });
                });
                app.choose(tr("Game"), "", std::move(choices));
            }},
            {tr("Remove"), [path, name](App& app) {
                app.confirm(trf("Remove {}?", name), tr("The save files are not deleted."), tr("Remove"), [path](App& app) {
                    std::erase_if(app.settings().saveLocations, [&](const st::SaveLocation& l) { return l.path == path; });
                    app.saveSettings();
                    app.applySaveFolders();
                    app.reloadTitles();
                }, true);
            }},
        });
    }

    void drawSettings(App& app) {
        auto& settings = app.settings();
        bool changed = false;
        ui::sectionTitle(tr("Saving"));
        {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            if (ui::row("##autobackup", tr("Back up before writing")).activated) {
                settings.autoBackup = !settings.autoBackup;
                changed = true;
            }
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), settings.autoBackup);
        }
        {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            if (ui::row("##hidesystem", tr("Hide system saves")).activated) {
                settings.hideSystemSaves = !settings.hideSystemSaves;
                changed = true;
                app.reloadTitles();
            }
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), settings.hideSystemSaves);
        }
        {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            if (ui::row("##opendirect", tr("Open the only editor directly")).activated) {
                settings.openEditorDirectly = !settings.openEditorDirectly;
                changed = true;
            }
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(),
                             settings.openEditorDirectly);
        }
        if (ui::row("##backupall", tr("Back up all games..."), "", ui::color::Accent).activated) confirmBackUpEverything(app);
        {
            const auto result = ui::row("##keep", tr("Backups kept per save"), ui::stepper(std::to_string(settings.backupsToKeep)));
            const int step = ui::horizontalInput(result.id, result.focused);
            if (step < 0 && settings.backupsToKeep > 1) {
                --settings.backupsToKeep;
                changed = true;
            }
            if (step > 0 && settings.backupsToKeep < 100) {
                ++settings.backupsToKeep;
                changed = true;
            }
        }

        ui::sectionTitle(tr("Save file folders (GBA, DS)"));
        {
            const bool defaults = settings.saveFolders.empty();
            const auto folders = defaults ? app.system().defaultSaveFolders() : settings.saveFolders;
            for (std::size_t i = 0; i < folders.size(); ++i) {
                if (ui::row(("##folder" + std::to_string(i)).c_str(), ui::displayPath(folders[i]), defaults ? tr("default") : tr("Remove"),
                            defaults ? ui::color::TextDim : ui::color::Danger)
                        .activated &&
                    !defaults) {
                    const std::string folder = folders[i];
                    app.confirm(tr("Remove this folder?"), folder + "\n" + tr("The save files are not deleted."), tr("Remove"),
                                [folder](App& app) {
                                    std::erase(app.settings().saveFolders, folder);
                                    app.saveSettings();
                                    app.applySaveFolders();
                                    app.reloadTitles();
                                }, true);
                }
            }
            if (ui::row("##addfolder", tr("Add folder..."), "", ui::color::Accent).activated) {
                pickPath(app, tr("Pick a save folder"), FilePick::Folder, defaultBrowseFolder(),
                                         [folders](App& app, const std::filesystem::path& path) {
                                             auto& list = app.settings().saveFolders;
                                             if (list.empty()) list = folders;
                                             list.push_back(st::pathToUtf8(path));
                                             app.saveSettings();
                                             app.applySaveFolders();
                                             app.reloadTitles();
                                         });
            }
        }

        ui::sectionTitle(tr("Added saves"));
        {
            const auto& locations = settings.saveLocations;
            for (std::size_t i = 0; i < locations.size(); ++i) {
                const auto& location = locations[i];
                if (ui::row(("##location" + std::to_string(i)).c_str(), location.name, ui::displayPath(location.path), ui::color::TextDim).activated) {
                    editLocation(app, location);
                    break;
                }
            }
            const std::string label = app.system().acceptsDroppedFiles() ? tr("Add save (or drop here)...") : tr("Add save...");
            if (ui::row("##addlocation", label, "", ui::color::Accent).activated) addLocation(app);
        }

        ui::sectionTitle(tr("FTP"));
        {
            const auto& ftp = app.ftp();
            const std::string state = !ftp.running() ? tr("Off")
                                      : ftp.address().empty() ? tr("Running")
                                                              : std::format("ftp://{}:{}", ftp.address(), ftp.server().port());
            if (ui::row("##ftp", tr("FTP server"), state, ftp.running() ? ui::color::Success : ui::color::TextDim).activated)
                app.push(makeFtpScreen());
        }

        ui::sectionTitle(tr("Display"));
        {
            static constexpr float sizes[] = {0.7f, 0.85f, 1.0f, 1.15f, 1.3f, 1.5f};
            static constexpr const char* names[] = {tr_noop("Tiny"),  tr_noop("Small"),  tr_noop("Normal"),
                                                    tr_noop("Large"), tr_noop("Larger"), tr_noop("Huge")};
            constexpr int count = static_cast<int>(std::size(sizes));
            int index = 2;
            for (int i = 0; i < count; ++i)
                if (std::abs(sizes[i] - settings.uiScale) < 0.01f) index = i;
            if (ui::row("##scale", tr("Interface size"), tr(names[index])).activated) {
                std::vector<std::pair<std::string, std::function<void(App&)>>> options;
                for (int i = 0; i < count; ++i)
                    options.push_back({(i == index ? std::string(ui::glyph("\xE2\x80\xA2", "*")) + " " : std::string()) + tr(names[i]), [size = sizes[i]](App& app) {
                                           app.settings().uiScale = size;
                                           app.saveSettings();
                                       }});
                app.choose(tr("Interface size"), "", std::move(options));
            }
        }
        {
            if (languages_.empty()) languages_ = availableLanguages(app);
            std::size_t index = 0;
            for (std::size_t i = 0; i < languages_.size(); ++i)
                if (languages_[i] == settings.language) index = i;
            if (ui::row("##lang", tr("Language"), languageName(languages_[index])).activated) {
                std::vector<std::pair<std::string, std::function<void(App&)>>> options;
                for (std::size_t i = 0; i < languages_.size(); ++i)
                    options.push_back({(i == index ? std::string(ui::glyph("\xE2\x80\xA2", "*")) + " " : std::string()) + languageName(languages_[i]), [language = languages_[i]](App& app) {
                                           app.settings().language = language;
                                           app.saveSettings();
                                           app.applyLanguage();
                                       }});
                app.choose(tr("Language"), "", std::move(options));
            }
        }

        ui::sectionTitle(tr("Updates"));
        {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            if (ui::row("##checkstart", tr("Check for updates on start")).activated) {
                settings.checkUpdatesOnStart = !settings.checkUpdatesOnStart;
                changed = true;
            }
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), settings.checkUpdatesOnStart);
        }
        if (ui::row("##checknow", tr("Check for updates now"), app.updater().configured() ? "" : tr("Not available in this build")).activated) {
            if (app.updater().configured()) app.checkAppUpdate(false);
            else app.toast(tr("This build has no update source"), true);
        }
        if (ui::row("##repos", tr("Refresh repositories")).activated) app.refreshRepos(true);

        ui::sectionTitle(tr("About"));
        ui::row("##version", tr("Version"), SAVETINKER_VERSION);
        ui::row("##data", tr("Data folder"), ui::displayPath(st::pathToUtf8(app.platform().dataRoot())));
        if (ui::row("##licenses", tr("Open source licenses")).activated)
            app.showMessage(tr("Open source licenses"),
                            "Lua 5.4 (MIT), Dear ImGui (MIT), nlohmann/json (MIT), miniz (MIT), Zstandard (BSD-3-Clause), "
                            "stb (public domain / MIT), QR Code generator (MIT), SDL2 (zlib), libcurl (curl).\n"
                            "3DS: libctru, citro3d (zlib), mbedTLS (Apache 2.0), Mozilla CA certificates (MPL 2.0).\n"
                            "Switch: libnx (ISC), Mesa (MIT).\n"
                            "Details: THIRD_PARTY_NOTICES.md");
        if (changed) app.saveSettings();
    }

    static void confirmBackUpEverything(App& app) {
        std::vector<std::pair<st::SaveInfo, std::string>> saves;
        for (const auto& title : app.titles())
            for (const auto& save : title.saves) saves.emplace_back(save, title.info.name);
        if (saves.empty()) return app.toast(tr("No saves found"), true);
        app.confirm(tr("Back up all games?"), trf("{} saves in {} games.", saves.size(), app.titles().size()), tr("Back up"), [saves](App& app) {
            app.runTask(tr("Backing up"), [&app, saves](Progress& progress) -> std::function<void(App&)> {
                progress.items = true;
                progress.total = saves.size();
                std::string failures;
                std::size_t done = 0;
                for (const auto& [save, name] : saves) {
                    auto mount = app.platform().mount(save);
                    std::string error;
                    if (!mount) error = mount.error();
                    else if (auto record = app.backups().create(**mount, save, name, "manual", st::BackupKind::Manual); !record)
                        error = record.error();
                    if (error.empty()) ++done;
                    else failures += (failures.empty() ? "" : "\n") + name + " (" + app.saveLabel(save) + "): " + error;
                    ++progress.done;
                }
                return [failures, done](App& app) {
                    if (failures.empty()) app.toast(done == 1 ? tr("Backed up 1 save") : trf("Backed up {} saves", done));
                    else app.showMessage(trf("{} backed up, some failed", done), failures);
                };
            });
        });
    }

    static std::vector<std::string> availableLanguages(App& app) {
        std::vector<std::string> codes{"auto"};
        for (auto& code : builtinLanguages()) codes.push_back(std::move(code));
        std::error_code error;
        for (std::filesystem::directory_iterator it(app.platform().dataRoot() / "lang", error), end; !error && it != end; it.increment(error)) {
            if (it->path().extension() != ".json") continue;
            auto code = st::pathToUtf8(it->path().stem());
            if (std::ranges::find(codes, code) == codes.end()) codes.push_back(std::move(code));
        }
        std::sort(codes.begin() + 1, codes.end());
        return codes;
    }

    static std::string languageName(const std::string& code) {
        if (code == "auto") return tr("System");
        if (code == "en") return "English";
        if (code == "fr") return "Fran\xC3\xA7" "ais";
        return code;
    }

    Tab tab_ = Tab::Games;
    ListFilter gameFilter_;
    std::vector<GameListRow> gameRows_;
    std::vector<FilterChoice> gameChoices_;
    std::vector<GameListRow> shownGames_;
    std::string shownGamesKey_;
    std::uint64_t gameRowsRevision_ = ~std::uint64_t{0};
    ListFilter editorFilter_;
    std::vector<st::InstalledEditorInfo> editors_;
    std::vector<st::BrokenEditor> editorsBroken_;
    std::vector<st::EditorUpdate> editorUpdates_;
    std::vector<FilterChoice> editorChoices_;
    std::uint64_t editorsRevision_ = ~std::uint64_t{0};
    bool tabChanged_ = false;
    std::vector<std::string> languages_;
};

}

std::unique_ptr<Screen> makeMainScreen() {
    return std::make_unique<MainScreen>();
}

}
