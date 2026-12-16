#include <algorithm>
#include <format>
#include <fstream>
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
        return [package = std::move(*package), repoUrl, hash, pending, done](App& app) mutable {
            auto installed = app.editors().install(package, repoUrl, hash);
            if (!installed) return app.showMessage(tr("Install failed"), installed.error());
            done.push_back(package.manifest.id);
            for (const auto& more : app.editors().missingDependencies(package.manifest)) pending.push_back(more);
            installDependencies(app, std::move(pending), std::move(done));
        };
    });
}

void offerDependencies(App& app, const st::EditorManifest& manifest) {
    auto missing = app.editors().missingDependencies(manifest);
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
        return [package = std::move(*package), repoUrl, hash](App& app) mutable {
            std::optional<st::EditorPackage> previous;
            if (auto installed = app.editors().load(package.manifest.id)) previous = std::move(*installed);
            const std::string title = trf("Review {}", package.manifest.name);
            auto copy = package;
            app.push(makeInspectScreen(title, std::move(package), std::move(previous), [copy, repoUrl, hash](App& app) {
                auto installed = app.editors().install(copy, repoUrl, hash);
                if (!installed) return app.showMessage(tr("Install failed"), installed.error());
                app.pop();
                app.toast(trf("{} installed", copy.manifest.name));
                offerDependencies(app, copy.manifest);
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
            if (auto package = app.editors().load(id_))
                app.push(makeInspectScreen(manifest.name, std::move(*package), std::nullopt, nullptr));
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
        : title_(std::move(title)), package_(std::move(package)), previous_(std::move(previous)), install_(std::move(installAction)) {
        for (std::size_t i = 0; i < package_.files.size(); ++i)
            if (package_.files[i].path == package_.manifest.entry) fileIndex_ = i;
        for (const auto& file : package_.files)
            if (file.path.ends_with(".lua"))
                for (auto finding : st::summarizeScript(file.text())) findings_.push_back({file.path, std::move(finding)});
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
            if (previous_ && ui::pressed(ui::Button::X)) showDiff_ = !showDiff_;
            if (install_ && ui::pressed(ui::Button::Plus)) {
                auto action = install_;
                action(app);
                return;
            }
        }
        drawSummary();

        const float listWidth = ImGui::GetFontSize() * 11;
        ImGui::BeginChild("##files", ImVec2(listWidth, 0), ImGuiChildFlags_NavFlattened);
        // Up/down picks the file, so L/R and the C-stick are free to scroll the code (old 3DS has no C-stick).
        if (firstFrame_) ui::cancelFocusRequest();
        for (std::size_t i = 0; i < package_.files.size(); ++i) {
            const auto& file = package_.files[i];
            const bool changed = previous_ && changedFile(file);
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
        if (showDiff_ && previous_) drawDiff(file);
        else drawCode(file);
        ImGui::EndChild();
    }

private:
    struct Finding {
        std::string file;
        st::CodeFinding finding;
    };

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
        std::size_t writes = 0;
        std::vector<std::string> modules, data;
        for (const auto& [file, finding] : findings_) {
            if (finding.kind == st::CodeFinding::Kind::Writes) ++writes;
            if (finding.kind == st::CodeFinding::Kind::Requires) modules.push_back(finding.detail);
            if (finding.kind == st::CodeFinding::Kind::ReadsData) data.push_back(finding.detail);
        }
        std::string summary = trf("{} files  \xC2\xB7  writes to the save in {} places", package_.files.size(), writes);
        if (!modules.empty()) summary += trf("  \xC2\xB7  modules: {}", modules.size());
        if (!data.empty()) summary += trf("  \xC2\xB7  data files: {}", data.size());
        ui::dimText(summary);
        if (package_.manifest.gameData)
            ui::wrappedText(tr("Reads game files"), ui::color::Warning);
        ImGui::Spacing();
    }

    void scrollWithController() {
        if (scrollReset_) {
            ImGui::SetScrollY(0);
            scrollReset_ = false;
        }
        const float page = std::max(ImGui::GetTextLineHeightWithSpacing() * 3, ImGui::GetWindowHeight() * 0.8f);
        auto held = [](ImGuiKey a, ImGuiKey b) { return ImGui::IsKeyPressed(a, true) || ImGui::IsKeyPressed(b, true); };
        if (ImGui::GetIO().WantTextInput) return;
        if (held(ImGuiKey_GamepadRStickDown, ImGuiKey_PageDown) || ui::pressed(ui::Button::R, true)) ImGui::SetScrollY(ImGui::GetScrollY() + page);
        if (held(ImGuiKey_GamepadRStickUp, ImGuiKey_PageUp) || ui::pressed(ui::Button::L, true)) ImGui::SetScrollY(ImGui::GetScrollY() - page);
    }

    void drawCode(const st::PackageFile& file) {
        if (!file.path.ends_with(".lua") && !file.path.ends_with(".json") && !file.path.ends_with(".txt") && !file.path.ends_with(".md")) {
            ui::dimText(trf("Binary file, {}", ui::formatSize(file.content.size())));
            return;
        }
        const auto lines = st::splitLines(file.text());
        const bool lua = file.path.ends_with(".lua");
        st::LuaHighlighter highlighter;
        const float numberWidth = ImGui::CalcTextSize("0000").x;
        auto* draw = ImGui::GetWindowDrawList();
        const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
        std::vector<std::vector<st::Token>> tokens;
        if (lua) {
            tokens.reserve(lines.size());
            for (const auto& line : lines) tokens.push_back(highlighter.line(line));
        }
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(lines.size()), lineHeight);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                ImVec2 position = ImGui::GetCursorScreenPos();
                const auto number = std::to_string(i + 1);
                draw->AddText(ImVec2(position.x + numberWidth - ImGui::CalcTextSize(number.c_str()).x, position.y), ui::color::TextDim,
                              number.c_str());
                float x = position.x + numberWidth + ImGui::GetFontSize();
                if (lua) {
                    for (const auto& token : tokens[static_cast<std::size_t>(i)]) {
                        const std::string text(token.text);
                        draw->AddText(ImVec2(x, position.y), tokenColor(token.kind), text.c_str());
                        x += ImGui::CalcTextSize(text.c_str()).x;
                    }
                } else {
                    draw->AddText(ImVec2(x, position.y), ui::color::Text, lines[static_cast<std::size_t>(i)].c_str());
                    x += ImGui::CalcTextSize(lines[static_cast<std::size_t>(i)].c_str()).x;
                }
                ImGui::Dummy(ImVec2(x - position.x, lineHeight));
            }
        }
    }

    void drawDiff(const st::PackageFile& file) {
        const auto* old = previous_->find(file.path);
        const auto diff = st::diffLines(old ? old->text() : std::string_view{}, file.text());
        const bool anyChange = std::ranges::any_of(diff, [](const st::DiffLine& l) { return l.kind != st::DiffKind::Same; });
        if (!anyChange) {
            ui::dimText(tr("No changes in this file."));
            return;
        }
        auto* draw = ImGui::GetWindowDrawList();
        const float lineHeight = ImGui::GetTextLineHeightWithSpacing();
        for (const auto& line : diff) {
            const ImVec2 position = ImGui::GetCursorScreenPos();
            const char* marker = line.kind == st::DiffKind::Added ? "+" : line.kind == st::DiffKind::Removed ? "-" : " ";
            const ImU32 tint = line.kind == st::DiffKind::Added     ? ui::color::Success
                               : line.kind == st::DiffKind::Removed ? ui::color::Danger
                                                                    : ui::color::TextDim;
            if (line.kind != st::DiffKind::Same)
                draw->AddRectFilled(position, ImVec2(position.x + ImGui::GetContentRegionAvail().x, position.y + lineHeight),
                                    (tint & 0x00FFFFFF) | (0x30u << 24));
            draw->AddText(position, tint, marker);
            draw->AddText(ImVec2(position.x + ImGui::GetFontSize(), position.y), line.kind == st::DiffKind::Same ? ui::color::TextDim : ui::color::Text,
                          line.text.c_str());
            ImGui::Dummy(ImVec2(ImGui::GetFontSize() + ImGui::CalcTextSize(line.text.c_str()).x, lineHeight));
        }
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
    st::EditorPackage package_;
    std::optional<st::EditorPackage> previous_;
    std::function<void(App&)> install_;
    std::vector<Finding> findings_;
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
