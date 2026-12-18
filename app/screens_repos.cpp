#include <algorithm>
#include <chrono>
#include <expected>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>

#include "app.hpp"
#include "i18n.hpp"
#include "savetinker/checksum.hpp"
#include "savetinker/code_inspect.hpp"
#include "savetinker/manifest.hpp"
#include "savetinker/version.hpp"
#include "ui.hpp"

namespace app {

namespace {

// One wrapped line per game: long names and title ids no longer run off the screen.
void drawGames(const std::vector<st::GameTarget>& games) {
    const std::string separator = "  \xC2\xB7  ";
    for (const auto& game : games) {
        std::string versions;
        for (const auto& version : game.versions) versions += (versions.empty() ? "" : ", ") + version;
        std::string line = game.generic() ? (game.name.empty() ? tr("Any game") : trf("Any game ({})", game.name))
                                          : (game.name.empty() ? game.titleId : game.name + " (" + game.titleId + ")");
        line += separator + st::platformDisplayName(game.platform);
        if (!versions.empty()) line += separator + trf("versions {}", versions);
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextWrapped("%s", line.c_str());
    }
}

// The repository's own homepage; else, for an index on raw.githubusercontent.com, its GitHub page; else the index.
std::string repoPage(const std::string& indexUrl, const st::RepoSource* source) {
    if (source && !source->index.homepage.empty()) return source->index.homepage;
    constexpr std::string_view raw = "https://raw.githubusercontent.com/";
    if (!indexUrl.starts_with(raw)) return indexUrl;
    const auto rest = std::string_view(indexUrl).substr(raw.size());
    const auto owner = rest.find('/');
    const auto repo = owner == std::string_view::npos ? owner : rest.find('/', owner + 1);
    if (repo == std::string_view::npos) return indexUrl;
    return "https://github.com/" + std::string(rest.substr(0, repo));
}

void drawLink(const std::string& label, const std::string& url, const std::string& name = {}) {
    if (url.empty()) return;
    ui::sectionTitle(label);
    if (!name.empty()) ImGui::TextUnformatted(name.c_str());
    ui::dimText(url);
    ui::qrCode(url, ImGui::GetFontSize() * 6);
}

const st::RepoSource* findRepo(App& app, const std::string& url) {
    auto found = std::ranges::find(app.catalog().repos(), url, &st::RepoSource::url);
    return found == app.catalog().repos().end() ? nullptr : &*found;
}

const st::RepoEditorEntry* findRepoEditor(const st::RepoSource* repo, const std::string& id) {
    if (!repo) return nullptr;
    auto found = std::ranges::find(repo->index.editors, id, &st::RepoEditorEntry::id);
    return found == repo->index.editors.end() ? nullptr : &*found;
}

// A size or checksum mismatch usually means the repository changed since it was loaded.
void downloadFailed(App& app, const std::string& error) {
    if (error.find("mismatch") == std::string::npos) return app.showMessage(tr("Download failed"), error);
    app.showMessage(tr("Checksum mismatch"),
                    tr("Download does not match the repository checksum. Refresh and retry. "
                       "If it persists, the file may have been tampered with."));
    app.refreshRepos(false);
}

// Runs on a worker thread.
std::expected<st::InstalledEditorInfo, std::string> installPackage(App& app, const st::EditorPackage& package, const std::string& repoUrl,
                                                                   const std::string& hash) {
    const auto started = std::chrono::steady_clock::now();
    auto installed = app.editors().install(package, repoUrl, hash);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const std::string name = package.manifest.id + " v" + package.manifest.version;
    app.log("install", installed ? std::format("{}: {} files in {:.2f}s", name, package.files.size(), took)
                                 : std::format("{}: {}", name, installed.error()));
    return installed;
}

void installDependencies(App& app, std::vector<st::Dependency> pending, std::vector<std::string> done = {}) {
    while (!pending.empty() && std::ranges::find(done, pending.front().id) != done.end()) pending.erase(pending.begin());
    if (pending.empty()) {
        if (!done.empty()) {
            std::string names;
            for (const auto& id : done) names += (names.empty() ? "" : ", ") + id;
            app.toast(trf("Installed {}", names));
        }
        return;
    }
    const auto dependency = pending.front();
    pending.erase(pending.begin());
    const auto match = app.catalog().findPackage(dependency.id, dependency.version);
    if (!match.editor) {
        app.showMessage(tr("Library not found"),
                        trf("{} ({}) not found in your repositories.",
                            dependency.id, dependency.version));
        return;
    }
    const auto entry = *match.editor;
    const auto repoUrl = match.repo->url;
    app.runTask(trf("Downloading {}", entry.name), [&app, entry, repoUrl, pending, done](Progress& progress) -> std::function<void(App&)> {
        auto bytes = app.repoManager().downloadEditor(entry, [&progress](std::uint64_t got, std::uint64_t total) {
            progress.done = got;
            progress.total = total;
        });
        if (!bytes) return [error = bytes.error()](App& app) { downloadFailed(app, error); };
        auto package = st::openPackage(*bytes);
        if (!package || package->manifest.id != entry.id)
            return [](App& app) { app.showMessage(tr("This package is not valid"), tr("Package id does not match the repository.")); };
        const auto hash = st::toHex(st::sha256(*bytes));
        auto installed = installPackage(app, *package, repoUrl, hash);
        if (!installed) return [error = installed.error()](App& app) { app.showMessage(tr("Install failed"), error); };
        auto next = pending;
        for (const auto& more : app.editors().missingDependencies(package->manifest)) next.push_back(more);
        auto finished = done;
        finished.push_back(entry.id);
        return [next = std::move(next), finished = std::move(finished)](App& app) { installDependencies(app, next, finished); };
    });
}

void offerDependencies(App& app, const st::EditorManifest& manifest, const std::vector<st::Dependency>& missing) {
    if (missing.empty()) return;
    std::string list;
    for (const auto& dependency : missing)
        list += "\n  " + dependency.id + (dependency.version == "*" ? "" : "  " + dependency.version);
    app.confirm(tr("Install required libraries?"), trf("{} needs:{}", manifest.name, list), tr("Install"),
                [missing](App& app) { installDependencies(app, missing); });
}

void downloadAndInspect(App& app, const std::string& repoUrl, const st::RepoEditorEntry& entry) {
    app.runTask(trf("Downloading {}", entry.name), [&app, repoUrl, entry](Progress& progress) -> std::function<void(App&)> {
        auto bytes = app.repoManager().downloadEditor(entry, [&progress](std::uint64_t done, std::uint64_t total) {
            progress.done = done;
            progress.total = total;
        });
        if (!bytes) return [error = bytes.error()](App& app) { downloadFailed(app, error); };
        auto package = st::openPackage(*bytes);
        if (!package) return [error = package.error()](App& app) { app.showMessage(tr("This package is not valid"), error); };
        if (package->manifest.id != entry.id)
            return [](App& app) { app.showMessage(tr("This package is not valid"), tr("Package id does not match the repository.")); };
        const auto hash = st::toHex(st::sha256(*bytes));
        std::optional<st::EditorPackage> previous;
        if (auto installed = app.editors().load(entry.id)) previous = std::move(*installed);
        auto shared = std::make_shared<const st::EditorPackage>(std::move(*package));
        return [shared, previous = std::move(previous), repoUrl, hash](App& app) mutable {
            app.push(makeInspectScreen(trf("Review {}", shared->manifest.name), *shared, std::move(previous), [shared, repoUrl, hash](App& app) {
                app.runTask(trf("Installing {}", shared->manifest.name), [&app, shared, repoUrl, hash](Progress&) -> std::function<void(App&)> {
                    auto installed = installPackage(app, *shared, repoUrl, hash);
                    if (!installed) return [error = installed.error()](App& app) { app.showMessage(tr("Install failed"), error); };
                    auto missing = app.editors().missingDependencies(shared->manifest);
                    // The task blocks input, so the review is still the top screen.
                    return [shared, missing = std::move(missing)](App& app) {
                        app.pop();
                        app.toast(trf("{} installed", shared->manifest.name));
                        offerDependencies(app, shared->manifest, missing);
                    };
                });
            }));
        };
    });
}

class EditorDetailScreen : public Screen {
public:
    explicit EditorDetailScreen(std::string id) : id_(std::move(id)) {}

    std::string title() const override { return name_; }
    std::vector<Hint> hints(const App&) const override { return {{"A", tr("Select")}, {"B", tr("Back")}}; }

    void draw(App& app) override {
        const auto editor = app.editors().find(id_);
        if (!editor) {
            ui::emptyState(tr("Editor removed"));
            return;
        }
        const auto& manifest = editor->manifest;
        name_ = manifest.name;
        if (!manifest.icon.empty()) {
            if (!iconBytes_) iconBytes_ = readIcon(editor->directory / manifest.icon);
            ui::iconTile(app.textures().get("editor:" + manifest.id + ":" + manifest.version, *iconBytes_), manifest.name,
                         ImGui::GetFontSize() * 4);
            ImGui::SameLine();
        }
        ImGui::BeginGroup();
        ImGui::TextUnformatted((manifest.name + "   v" + manifest.version).c_str());
        if (!manifest.description.empty()) ui::dimText(manifest.description);
        if (!manifest.authors.empty()) {
            std::string authors;
            for (const auto& author : manifest.authors) authors += (authors.empty() ? "" : ", ") + author;
            ui::dimText(trf("By {}", authors));
        }
        const auto* repo = findRepo(app, editor->repoUrl);
        ui::dimText(editor->repoUrl.empty() ? tr("Installed manually") : trf("From {}", repo ? repo->index.name : editor->repoUrl));
        ImGui::EndGroup();

        ui::sectionTitle(tr("Actions"));
        if (ui::row("##inspect", tr("Inspect code")).activated) {
            app.runTask(trf("Opening {}", manifest.name), [&app, id = id_](Progress&) -> std::function<void(App&)> {
                auto package = app.editors().load(id);
                if (!package) return [error = package.error()](App& app) { app.showMessage(tr("Error"), error); };
                return [package = std::move(*package)](App& app) mutable {
                    const std::string name = package.manifest.name;
                    app.push(makeInspectScreen(name, std::move(package), std::nullopt, nullptr));
                };
            });
        }
        const auto updates = app.catalog().findUpdates({{manifest.id, manifest.version, editor->repoUrl}});
        if (!updates.empty()) {
            const auto& update = updates.front();
            if (ui::row("##update", tr("Review update"), "v" + update.editor->version, ui::color::Accent).activated)
                downloadAndInspect(app, update.repo->url, *update.editor);
        }
        if (ui::row("##remove", tr("Remove"), "", ui::color::Danger).activated) {
            const auto id = id_;
            const auto users = app.editors().dependents(id);
            std::string usedBy;
            for (const auto& user : users) usedBy += "\n  " + user;
            const std::string message = users.empty() ? std::string()
                                                      : trf("Needed by:{}", usedBy);
            app.confirm(trf("Remove {}?", manifest.name), message, tr("Remove"), [id](App& app) {
                if (auto removed = app.editors().remove(id); !removed) return app.showMessage(tr("Could not remove"), removed.error());
                app.pop();
                app.toast(tr("Editor removed"));
            }, true);
        }

        ui::sectionTitle(tr("Games"));
        drawGames(manifest.games);
        if (!editor->repoUrl.empty()) drawLink(tr("Repository"), repoPage(editor->repoUrl, repo), repo ? repo->index.name : "");
        drawLink(tr("Source"), manifest.source);
    }

private:
    static st::Bytes readIcon(const std::filesystem::path& path) {
        std::ifstream stream(path, std::ios::binary);
        st::Bytes bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        return bytes.size() <= st::PackageLimits{}.maxIconSize ? bytes : st::Bytes{};
    }

    std::string id_;
    std::string name_ = tr("Editor");
    std::optional<st::Bytes> iconBytes_;
};

class RepoScreen : public Screen {
public:
    explicit RepoScreen(std::string url) : url_(std::move(url)) {}

    std::string title() const override { return name_; }
    std::vector<Hint> hints(const App&) const override { return {{"A", tr("Select")}, {"Y", tr("Options")}, {"B", tr("Back")}}; }

    void draw(App& app) override {
        const auto* repo = findRepo(app, url_);
        auto& entries = app.settings().repos;
        auto entry = std::ranges::find(entries, url_, &st::RepoEntry::url);
        if (entry == entries.end()) {
            ui::emptyState(tr("Repository removed"));
            return;
        }
        name_ = repo && !repo->index.name.empty() ? repo->index.name : tr("Repository");
        if (!app.modalOpen() && ui::pressed(ui::Button::Y)) ImGui::OpenPopup("##repooptions");

        ImGui::TextUnformatted(name_.c_str());
        ui::dimText(url_);
        if (repo && !repo->index.maintainer.empty()) ui::dimText(trf("Maintained by {}", repo->index.maintainer));
        if (repo && !repo->index.description.empty()) ui::dimText(repo->index.description);
        const auto status = std::ranges::find(app.repoStatuses(), url_, &st::RepoStatus::url);
        if (status != app.repoStatuses().end() && !status->error.empty())
            ui::wrappedText((status->fromCache ? tr("Offline copy.") + " " : "") + status->error, ui::color::Warning);
        if (!entry->enabled) ui::wrappedText(tr("This repository is disabled."), ui::color::Warning);
        if (repo && !repo->index.warnings.empty()) {
            ui::sectionTitle(tr("Skipped entries"));
            for (const auto& warning : repo->index.warnings) ui::wrappedText(warning, ui::color::Warning);
        }

        ui::sectionTitle(tr("Editors"));
        if (!repo || repo->index.editors.empty()) ui::dimText(tr("No editors listed."));
        if (repo) {
            for (const auto& editor : repo->index.editors) {
                const auto installed = app.editors().find(editor.id);
                std::string state = "v" + editor.version;
                ImU32 stateColor = ui::color::TextDim;
                if (installed) {
                    const auto mine = st::Version::parse(installed->manifest.version);
                    const auto theirs = st::Version::parse(editor.version);
                    const bool newer = mine && theirs && *theirs > *mine;
                    state = newer ? std::string(ui::glyph("\xE2\x86\x91", "^")) + " v" + editor.version
                                  : std::string(ui::glyph("\xE2\x97\x8F", "*"));
                    stateColor = newer ? ui::color::Accent : ui::color::Success;
                }
                std::string platforms;
                for (const auto& game : editor.games)
                    if (platforms.find(st::platformDisplayName(game.platform)) == std::string::npos)
                        platforms += (platforms.empty() ? "" : ", ") + st::platformDisplayName(game.platform);
                if (editor.library()) platforms = tr("Library");
                if (ui::row(editor.id.c_str(), editor.name + "  |  " + platforms, state, stateColor).activated)
                    app.push(makeRepoEditorScreen(url_, editor.id));
            }
        }
        if (repo && !repo->index.homepage.empty()) drawLink(tr("Homepage"), repo->index.homepage);
        drawLink(tr("Share this repository"), url_);
        drawOptions(app, *entry);
    }

private:
    void drawOptions(App& app, st::RepoEntry& entry) {
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x * 0.8f, ImGui::GetIO().DisplaySize.y * 0.8f));
        if (!ImGui::BeginPopup("##repooptions")) return;
        if (ui::row("##refresh", tr("Refresh")).activated) {
            ImGui::CloseCurrentPopup();
            app.refreshRepos(true);
        }
        if (ui::row("##toggle", entry.enabled ? tr("Disable") : tr("Enable")).activated) {
            ImGui::CloseCurrentPopup();
            entry.enabled = !entry.enabled;
            app.saveSettings();
            app.refreshRepos(false);
        }
        if (ui::row("##remove", tr("Remove repository"), "", ui::color::Danger).activated) {
            ImGui::CloseCurrentPopup();
            const auto url = url_;
            app.confirm(tr("Remove repository?"), url, tr("Remove"), [url](App& app) {
                std::erase_if(app.settings().repos, [&](const st::RepoEntry& e) { return e.url == url; });
                app.catalog().removeRepo(url);
                app.saveSettings();
                app.pop();
            }, true);
        }
        ImGui::EndPopup();
    }

    std::string url_;
    std::string name_ = tr("Repository");
};

class RepoEditorScreen : public Screen {
public:
    RepoEditorScreen(std::string repoUrl, std::string id) : repoUrl_(std::move(repoUrl)), id_(std::move(id)) {}

    std::string title() const override { return name_; }
    std::vector<Hint> hints(const App&) const override { return {{"A", tr("Select")}, {"B", tr("Back")}}; }

    void draw(App& app) override {
        const auto* repo = findRepo(app, repoUrl_);
        const auto* entry = findRepoEditor(repo, id_);
        if (!entry) {
            ui::emptyState(tr("No longer in this repository"));
            return;
        }
        name_ = entry->name;
        ImGui::TextUnformatted((entry->name + "   v" + entry->version).c_str());
        if (!entry->description.empty()) ui::dimText(entry->description);
        if (!entry->authors.empty()) {
            std::string authors;
            for (const auto& author : entry->authors) authors += (authors.empty() ? "" : ", ") + author;
            ui::dimText(trf("By {}", authors));
        }
        ui::dimText(trf("From {}", repo->index.name) + (entry->size ? "  \xC2\xB7  " + ui::formatSize(entry->size) : "") +
                    (entry->updated.empty() ? "" : "  \xC2\xB7  " + trf("updated {}", entry->updated)));
        if (entry->sha256.empty())
            ui::wrappedText(tr("No checksum listed."), ui::color::Warning);

        ui::sectionTitle(tr("Actions"));
        const auto installed = app.editors().find(id_);
        const std::string action = installed ? (installed->manifest.version == entry->version ? tr("Reinstall") : tr("Review update"))
                                             : tr("Review and install");
        if (ui::row("##install", action, installed ? trf("installed v{}", installed->manifest.version) : "", ui::color::Accent).activated)
            downloadAndInspect(app, repoUrl_, *entry);
        if (!entry->changelog.empty()) {
            ui::sectionTitle(tr("Changes"));
            ui::wrappedText(entry->changelog);
        }
        ui::sectionTitle(tr("Games"));
        drawGames(entry->games);
        drawLink(tr("Repository"), repoPage(repoUrl_, repo), repo->index.name);
        drawLink(tr("Source"), entry->source);
    }

private:
    std::string repoUrl_;
    std::string id_;
    std::string name_ = tr("Editor");
};

class InspectScreen : public Screen {
public:
    InspectScreen(std::string title, st::EditorPackage package, std::optional<st::EditorPackage> previous,
                  std::function<void(App&)> installAction)
        : title_(std::move(title)), work_(std::make_shared<Work>()), package_(work_->package), previous_(work_->previous),
          install_(std::move(installAction)) {
        work_->package = std::move(package);
        work_->previous = std::move(previous);
        for (std::size_t i = 0; i < package_.files.size(); ++i) {
            if (package_.files[i].path == package_.manifest.entry) fileIndex_ = i;
            changed_.push_back(previous_ && changedFile(package_.files[i]));
        }
    }

    std::string title() const override { return title_; }

    std::vector<Hint> hints(const App&) const override {
        std::vector<Hint> hints = {{"L", tr("Scroll")}, {"R", tr("Scroll")}};
        if (previous_) hints.push_back({"X", showDiff_ ? tr("Show code") : tr("Show changes")});
        if (install_) hints.push_back({"+", tr("Install")});
        hints.push_back({"B", tr("Back")});
        return hints;
    }

    void draw(App& app) override {
        if (!app.modalOpen()) {
            if (previous_ && ui::pressed(ui::Button::X)) {
                showDiff_ = !showDiff_;
                scrollReset_ = true;
            }
            if (install_ && ui::pressed(ui::Button::Plus)) {
                auto action = install_;
                action(app);
                return;
            }
        }
        if (!work_->summary) startSummary(app);
        drawSummary();

        const float listWidth = ImGui::GetFontSize() * 11;
        ImGui::BeginChild("##files", ImVec2(listWidth, 0), ImGuiChildFlags_NavFlattened);
        // Up/down picks the file, so L/R and the C-stick are free to scroll the code (old 3DS has no C-stick).
        if (firstFrame_) ui::cancelFocusRequest();
        for (std::size_t i = 0; i < package_.files.size(); ++i) {
            const auto& file = package_.files[i];
            const bool changed = changed_[i];
            if (firstFrame_ && i == fileIndex_) {
                ImGui::SetKeyboardFocusHere();
                ImGui::SetNavCursorVisible(true);
            }
            const auto result = ui::row(file.path.c_str(), file.path, changed ? ui::glyph("\xE2\x97\x8F", "*") : "", ui::color::Modified,
                                        i == fileIndex_);
            if ((result.activated || (result.focused && !firstFrame_)) && fileIndex_ != i) {
                fileIndex_ = i;
                scrollReset_ = true;
            }
        }
        firstFrame_ = false;
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##code", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        scrollWithController();
        const auto& file = package_.files[fileIndex_];
        if (showDiff_ && previous_) drawDiff(app, file);
        else drawCode(file);
        ImGui::EndChild();
    }

private:
    struct Summary {
        std::size_t writes = 0, modules = 0, data = 0;
    };
    struct DiffRow {
        st::DiffKind kind;
        std::string text;
    };
    // Shared with the background jobs, which may outlive the screen. Written on the main thread only.
    struct Work {
        st::EditorPackage package;
        std::optional<st::EditorPackage> previous;
        std::optional<Summary> summary;
        std::map<std::string, std::vector<DiffRow>> diffs;  // empty: no changes
    };

    static constexpr std::size_t kRowBytes = 240;

    void startSummary(App& app) {
        app.runBackground("inspect", tr("Reading code"), [work = work_]() -> std::function<void(App&)> {
            auto summary = summarize(work->package);
            return [work, summary](App&) { work->summary = summary; };
        });
    }

    static Summary summarize(const st::EditorPackage& package) {
        Summary summary;
        for (const auto& file : package.files) {
            if (!file.path.ends_with(".lua")) continue;
            for (const auto& finding : st::summarizeScript(file.text())) {
                if (finding.kind == st::CodeFinding::Kind::Writes) ++summary.writes;
                if (finding.kind == st::CodeFinding::Kind::Requires) ++summary.modules;
                if (finding.kind == st::CodeFinding::Kind::ReadsData) ++summary.data;
            }
        }
        return summary;
    }

    static std::vector<DiffRow> makeDiff(const Work& work, const std::string& path) {
        const auto* file = work.package.find(path);
        const auto* old = work.previous->find(path);
        if (old && old->content == file->content) return {};
        std::vector<DiffRow> rows;
        for (const auto& line : st::diffLines(old ? old->text() : std::string_view{}, file->text())) {
            if (line.text.size() <= kRowBytes) {
                rows.push_back({line.kind, line.text});
                continue;
            }
            for (const auto& row : st::layoutCode(line.text, false, kRowBytes))
                rows.push_back({line.kind, std::string(row.tokens.empty() ? std::string_view{} : row.tokens.front().text)});
        }
        return rows;
    }

    bool changedFile(const st::PackageFile& file) const {
        const auto* old = previous_->find(file.path);
        return !old || old->content != file.content;
    }

    void drawSummary() {
        ImGui::TextUnformatted((package_.manifest.name + "   v" + package_.manifest.version).c_str());
        if (previous_) {
            ImGui::SameLine();
            ui::badge(trf("installed v{}", previous_->manifest.version), ui::color::TextDim);
        }
        std::string summary = tr("Reading code") + "...";
        if (work_->summary) {
            const auto& [writes, modules, data] = *work_->summary;
            summary = trf("{} files  \xC2\xB7  writes to the save in {} places", package_.files.size(), writes);
            if (modules) summary += trf("  \xC2\xB7  modules: {}", modules);
            if (data) summary += trf("  \xC2\xB7  data files: {}", data);
        }
        ui::dimText(summary);
        if (package_.manifest.gameData)
            ui::wrappedText(tr("Reads game files"), ui::color::Warning);
        ImGui::Spacing();
    }

    void scrollWithController() {
        if (scrollReset_) {
            ImGui::SetScrollX(0);
            ImGui::SetScrollY(0);
            scrollReset_ = false;
            rowWidth_ = 0;
        }
        const float page = std::max(ImGui::GetTextLineHeightWithSpacing() * 3, ImGui::GetWindowHeight() * 0.8f);
        if (ImGui::GetIO().WantTextInput) return;
        ui::scrollWithRightStick();
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true) || ui::pressed(ui::Button::R, true)) ImGui::SetScrollY(ImGui::GetScrollY() + page);
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true) || ui::pressed(ui::Button::L, true)) ImGui::SetScrollY(ImGui::GetScrollY() - page);
    }

    // The widest row seen so far sets the scroll width.
    template <typename DrawRow>
    void drawRows(std::size_t count, DrawRow drawRow) {
        const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(count), lineHeight);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const ImVec2 position = ImGui::GetCursorScreenPos();
                rowWidth_ = std::max(rowWidth_, drawRow(static_cast<std::size_t>(i), position, lineHeight));
                ImGui::Dummy(ImVec2(rowWidth_, lineHeight));
            }
        }
    }

    static void addText(ImVec2 position, ImU32 color, std::string_view text) {
        ImGui::GetWindowDrawList()->AddText(position, color, text.data(), text.data() + text.size());
    }

    static float textWidth(std::string_view text) {
        return ImGui::CalcTextSize(text.data(), text.data() + text.size()).x;
    }

    void drawCode(const st::PackageFile& file) {
        if (!file.path.ends_with(".lua") && !file.path.ends_with(".json") && !file.path.ends_with(".txt") && !file.path.ends_with(".md")) {
            ui::dimText(trf("Binary file, {}", ui::formatSize(file.content.size())));
            return;
        }
        if (laidOut_ != &file) {
            rows_ = st::layoutCode(file.text(), file.path.ends_with(".lua"), kRowBytes);
            laidOut_ = &file;
        }
        const float numberWidth = ImGui::CalcTextSize("0000").x;
        drawRows(rows_.size(), [&](std::size_t i, ImVec2 position, float) {
            const auto& row = rows_[i];
            if (row.number) {
                const auto number = std::to_string(row.number);
                addText(ImVec2(position.x + numberWidth - textWidth(number), position.y), ui::color::TextDim, number);
            }
            float x = position.x + numberWidth + ImGui::GetFontSize();
            for (const auto& token : row.tokens) {
                addText(ImVec2(x, position.y), tokenColor(token.kind), token.text);
                x += textWidth(token.text);
            }
            return x - position.x;
        });
    }

    void drawDiff(App& app, const st::PackageFile& file) {
        const auto found = work_->diffs.find(file.path);
        if (found == work_->diffs.end()) {
            // One at a time. A file picked meanwhile starts after the running one.
            app.runBackground("diff", tr("Comparing"), [work = work_, path = file.path]() -> std::function<void(App&)> {
                auto rows = makeDiff(*work, path);
                return [work, path, rows = std::move(rows)](App&) mutable { work->diffs[path] = std::move(rows); };
            });
            ui::dimText(tr("Comparing") + "...");
            return;
        }
        const auto& rows = found->second;
        if (rows.empty()) {
            ui::dimText(tr("No changes in this file."));
            return;
        }
        auto* draw = ImGui::GetWindowDrawList();
        drawRows(rows.size(), [&](std::size_t i, ImVec2 position, float lineHeight) {
            const auto& line = rows[i];
            const char* marker = line.kind == st::DiffKind::Added ? "+" : line.kind == st::DiffKind::Removed ? "-" : " ";
            const ImU32 tint = line.kind == st::DiffKind::Added     ? ui::color::Success
                               : line.kind == st::DiffKind::Removed ? ui::color::Danger
                                                                    : ui::color::TextDim;
            if (line.kind != st::DiffKind::Same)
                draw->AddRectFilled(position, ImVec2(position.x + std::max(rowWidth_, ImGui::GetContentRegionAvail().x), position.y + lineHeight),
                                    (tint & 0x00FFFFFF) | (0x30u << 24));
            addText(position, tint, marker);
            addText(ImVec2(position.x + ImGui::GetFontSize(), position.y), line.kind == st::DiffKind::Same ? ui::color::TextDim : ui::color::Text,
                    line.text);
            return ImGui::GetFontSize() + textWidth(line.text);
        });
    }

    static ImU32 tokenColor(st::TokenKind kind) {
        switch (kind) {
        case st::TokenKind::Keyword: return IM_COL32(200, 140, 255, 255);
        case st::TokenKind::Builtin: return IM_COL32(90, 200, 230, 255);
        case st::TokenKind::String: return IM_COL32(150, 210, 120, 255);
        case st::TokenKind::Number: return IM_COL32(240, 170, 100, 255);
        case st::TokenKind::Comment: return IM_COL32(120, 128, 145, 255);
        case st::TokenKind::Plain: return ui::color::Text;
        }
        return ui::color::Text;
    }

    std::string title_;
    std::shared_ptr<Work> work_;
    const st::EditorPackage& package_;
    const std::optional<st::EditorPackage>& previous_;
    std::function<void(App&)> install_;
    std::vector<bool> changed_;
    std::vector<st::CodeRow> rows_;
    const st::PackageFile* laidOut_ = nullptr;
    float rowWidth_ = 0.0f;
    std::size_t fileIndex_ = 0;
    bool showDiff_ = false;
    bool scrollReset_ = false;
    bool firstFrame_ = true;
};

}

std::unique_ptr<Screen> makeEditorDetailScreen(const std::string& editorId) {
    return std::make_unique<EditorDetailScreen>(editorId);
}

std::unique_ptr<Screen> makeRepoScreen(const std::string& repoUrl) {
    return std::make_unique<RepoScreen>(repoUrl);
}

std::unique_ptr<Screen> makeRepoEditorScreen(const std::string& repoUrl, const std::string& editorId) {
    return std::make_unique<RepoEditorScreen>(repoUrl, editorId);
}

std::unique_ptr<Screen> makeInspectScreen(std::string title, st::EditorPackage package, std::optional<st::EditorPackage> previous,
                                          std::function<void(App&)> installAction) {
    return std::make_unique<InspectScreen>(std::move(title), std::move(package), std::move(previous), std::move(installAction));
}

}
