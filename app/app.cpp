#include "savetinker/file_util.hpp"
#include "app.hpp"

#include "i18n.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <map>

#include "curl_http_client.hpp"
#include "ftp_service.hpp"
#include "savetinker/manifest.hpp"
#include "ui.hpp"

#include <imgui_internal.h>

#ifndef SAVETINKER_UPDATE_REPO
#define SAVETINKER_UPDATE_REPO ""
#endif
#ifndef SAVETINKER_DEFAULT_REPO
#define SAVETINKER_DEFAULT_REPO ""
#endif

namespace app {

namespace {

#if defined(SAVETINKER_SWITCH2)
constexpr const char* kAppAsset = "SaveTinker-switch2.nro";
#elif defined(__SWITCH__)
constexpr const char* kAppAsset = "SaveTinker.nro";
#elif defined(__3DS__)
constexpr const char* kAppAsset = "SaveTinker.3dsx";
#elif defined(_WIN32)
constexpr const char* kAppAsset = "SaveTinker-windows.zip";
#else
constexpr const char* kAppAsset = "SaveTinker";  // no Linux release
#endif

double now() {
    return ImGui::GetTime();
}

struct PromptState {
    std::string* text;
    std::size_t maxLength;
};

std::size_t utf8Length(const char* text, int bytes) {
    std::size_t count = 0;
    for (int i = 0; i < bytes; ++i) count += (static_cast<unsigned char>(text[i]) & 0xC0) != 0x80;
    return count;
}

int promptCallback(ImGuiInputTextCallbackData* data) {
    auto* state = static_cast<PromptState*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        state->text->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = state->text->data();
    } else if (data->EventFlag == ImGuiInputTextFlags_CallbackEdit && state->maxLength &&
               utf8Length(data->Buf, data->BufTextLen) > state->maxLength) {
        int end = 0;
        for (std::size_t chars = 0; end < data->BufTextLen; ++end) {
            if ((static_cast<unsigned char>(data->Buf[end]) & 0xC0) != 0x80 && chars++ == state->maxLength) break;
        }
        data->DeleteChars(end, data->BufTextLen - end);
    }
    return 0;
}

}

bool lessNoCase(std::string_view a, std::string_view b) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return std::ranges::lexicographical_compare(a, b, {}, lower, lower);
}

App::App(System& system, bool consoleGlyphs)
    : system_(system),
      consoleGlyphs_(consoleGlyphs),
      platform_(std::make_unique<st::FileSavePlatform>(system.createPlatform())),
      settingsPath_(platform_->dataRoot() / "settings.json"),
      settings_(st::loadSettings(settingsPath_, {SAVETINKER_DEFAULT_REPO})),
      editors_(platform_->dataRoot() / "editors"),
      backups_(platform_->dataRoot() / "backups"),
      http_(std::make_unique<st::CurlHttpClient>("SaveTinker/" SAVETINKER_VERSION, system.caBundle())),
      repoManager_(*http_, platform_->dataRoot() / "cache" / "repos"),
      updater_(*http_, SAVETINKER_UPDATE_REPO, SAVETINKER_VERSION, kAppAsset) {
    updater_.setAssetName(system_.updateAsset(kAppAsset));
    std::error_code ignored;
    std::filesystem::create_directories(editors_.libraryDir(), ignored);
    editors_.setCaching(true);
    static_cast<st::CurlHttpClient&>(*http_).setLogger([this](const std::string& line) { log("net", line); });
    repoManager_.setLogger([this](const std::string& line) { log("repo", line); });
    applyLanguage();
    applySaveFolders();
    repoStatuses_ = repoManager_.loadCached(settings_.repos, catalog_);
    reloadTitles();
    screens_.push_back(makeMainScreen());
    ui::focusNextRow();
    // After the game list: one task runs at a time.
    startupChecksPending_ = settings_.checkUpdatesOnStart;
    ftp_ = std::make_unique<FtpService>();
    ftpStartPending_ = settings_.ftpOnStart;
}

App::~App() {
    if (ftp_) ftp_->stop(*this);
}

std::string defaultRepoUrl() {
    return SAVETINKER_DEFAULT_REPO;
}

void App::saveSettings() {
    if (!st::saveSettings(settingsPath_, settings_)) toast(tr("Could not save settings"), true);
}

namespace {

bool isSwitchSystemTitle(const std::string& titleId) {
    if (titleId.size() != 16) return false;
    std::uint64_t value = 0;
    for (const char c : titleId) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0) return false;
        value = value << 4 | static_cast<std::uint64_t>(digit);
    }
    return value < 0x0100000000010000ull || value >= 0x8000000000000000ull;
}

}

void App::reloadTitles() {
    // Also the moment to pick up editor folders changed outside the app (FTP, a copy by hand).
    editors_.invalidate();
    titleReloadPending_ = true;
}

namespace {

struct TitleScan {
    std::vector<TitleEntry> titles;
    std::map<std::string, std::string> userNames;
};

TitleScan scanTitles(st::Platform& platform, bool hideSystemSaves) {
    TitleScan scan;
    auto& titles_ = scan.titles;
    auto& userNames_ = scan.userNames;
    auto* platform_ = &platform;
    for (const auto& user : platform_->users()) userNames_[user.id] = user.nickname;

    std::map<std::string, TitleEntry> byId;
    for (auto& title : platform_->titles()) byId[title.titleId].info = std::move(title);
    for (auto& save : platform_->saves()) {
        auto& entry = byId[save.titleId];
        if (entry.info.titleId.empty()) {
            entry.info.titleId = save.titleId;
            entry.info.platform = platform_->gamePlatform();
        }
        entry.saves.push_back(std::move(save));
    }
    const bool switchIds = platform_->gamePlatform() == "switch" || platform_->gamePlatform() == "switch2";
    for (auto& [id, entry] : byId) {
        if (hideSystemSaves) {
            std::erase_if(entry.saves, [](const st::SaveInfo& save) { return save.kind == st::SaveKind::System; });
            // System programs have no name; this also keeps the PC demo games.
            if (switchIds && entry.info.name.empty() && isSwitchSystemTitle(id)) continue;
        }
        if (entry.saves.empty()) continue;
        if (entry.info.name.empty()) entry.info.name = id;
        titles_.push_back(std::move(entry));
    }
    std::ranges::sort(titles_, [](const TitleEntry& a, const TitleEntry& b) {
        if (lessNoCase(a.info.name, b.info.name)) return true;
        if (lessNoCase(b.info.name, a.info.name)) return false;
        return a.info.titleId < b.info.titleId;
    });
    return scan;
}

}

void App::startTitleReload() {
    titleReloadPending_ = false;
    const bool hideSystemSaves = settings_.hideSystemSaves;
    runTask(tr("Loading games"), [this, hideSystemSaves](Progress& progress) -> std::function<void(App&)> {
        progress.items = true;
        platform_->setScanProgress([&progress](std::size_t done, std::size_t total) {
            progress.total = total;
            progress.done = done;
        });
        struct Reset {
            st::Platform& platform;
            ~Reset() { platform.setScanProgress({}); }
        } reset{*platform_};
        const auto started = std::chrono::steady_clock::now();
        auto scan = scanTitles(*platform_, hideSystemSaves);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::string report = platform_->scanReport();
        return [scan = std::move(scan), took, report = std::move(report)](App& app) mutable {
            app.log("titles", std::format("loaded in {:.2f}s{}", took, report.empty() ? "" : " (" + report + ")"));
            app.titles_ = std::move(scan.titles);
            ++app.titlesRevision_;
            app.userNames_ = std::move(scan.userNames);
        };
    });
}

const TitleEntry* App::findTitle(const std::string& titleId) const {
    for (const auto& title : titles_)
        if (title.info.titleId == titleId) return &title;
    return nullptr;
}

std::string App::userName(const std::string& userId) const {
    auto found = userNames_.find(userId);
    return found != userNames_.end() && !found->second.empty() ? found->second : userId;
}

std::string App::saveLabel(const st::SaveInfo& save) const {
    switch (save.kind) {
    case st::SaveKind::Account: return userName(save.userId);
    case st::SaveKind::Device: return tr("Device (shared)");
    case st::SaveKind::Bcat: return tr("BCAT data");
    case st::SaveKind::Cache: return save.saveDataIndex > 0 ? trf("Cache {}", save.saveDataIndex) : tr("Cache");
    case st::SaveKind::System: return tr("System");
    case st::SaveKind::ExtData: return tr("Extra data");
    case st::SaveKind::DsCard: return tr("DS cartridge");
    case st::SaveKind::File: return st::pathToUtf8(save.path.filename());
    }
    return tr("Save");
}

void App::applySaveFolders() {
    std::vector<std::filesystem::path> folders;
    for (const auto& folder : settings_.saveFolders.empty() ? system_.defaultSaveFolders() : settings_.saveFolders)
        folders.push_back(st::pathFromUtf8(folder));
    folders.push_back(platform_->dataRoot() / "saves");
    auto& files = static_cast<st::FileSavePlatform&>(*platform_);
    files.setFolders(std::move(folders));
    files.setLocations(settings_.saveLocations);
}

std::vector<st::GameTarget> App::knownGames() {
    std::vector<st::GameTarget> games;
    auto collect = [&](const std::vector<st::GameTarget>& list) {
        for (const auto& game : list) {
            if (game.generic() || game.platform == st::kAnyTitle) continue;
            const bool seen = std::ranges::any_of(games, [&](const st::GameTarget& known) {
                return known.platform == game.platform && known.titleId == game.titleId;
            });
            if (!seen) games.push_back(game);
        }
    };
    for (const auto& editor : editors_.list()) collect(editor.manifest.games);
    for (const auto& repo : catalog_.repos())
        for (const auto& editor : repo.index.editors) collect(editor.games);
    std::ranges::sort(games, [](const st::GameTarget& a, const st::GameTarget& b) {
        return (a.name.empty() ? a.titleId : a.name) < (b.name.empty() ? b.titleId : b.name);
    });
    return games;
}

std::filesystem::path App::logPath() const {
    return platform_->dataRoot() / "logs" / "savetinker.log";
}

void App::log(const std::string& source, const std::string& text) {
    const auto path = logPath();
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (std::filesystem::exists(path, error) && std::filesystem::file_size(path, error) > (512u << 10)) {
        auto old = path;
        old.replace_extension(".old.log");
        st::replaceFile(path, old, error);
    }
    std::ofstream stream(path, std::ios::app);
    if (!stream) return;
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    stream << std::format("{:%Y-%m-%d %H:%M:%S} [{}] {}\n", now, source, text);
}

void App::addSaveLocation(const std::filesystem::path& path) {
    auto location = st::describeSaveLocation(path);
    auto& locations = settings_.saveLocations;
    if (std::ranges::find(locations, location.path, &st::SaveLocation::path) != locations.end()) {
        toast(tr("That save is already added"), true);
        return;
    }
    toast(trf("Added {}", location.name));
    locations.push_back(std::move(location));
    saveSettings();
    applySaveFolders();
    reloadTitles();
}

void App::applyLanguage() {
    loadTranslations(language(), platform_->dataRoot());
}

std::string App::language() const {
    return settings_.language == "auto" ? system_.language() : settings_.language;
}

void App::push(std::unique_ptr<Screen> screen) {
    if (!screens_.empty()) screens_.back()->savedFocus = ui::focusedRow();
    screens_.push_back(std::move(screen));
    ui::focusNextRow();
}

void App::pop() {
    if (screens_.size() <= 1) return;
    retired_.push_back(std::move(screens_.back()));
    screens_.pop_back();
    ui::restoreFocus(screens_.back()->savedFocus);
}

void App::replaceTop(std::unique_ptr<Screen> screen) {
    retired_.push_back(std::move(screens_.back()));
    screens_.back() = std::move(screen);
    ui::focusNextRow();
}

void App::runTask(std::string label, std::function<std::function<void(App&)>(Progress&)> work) {
    if (task_) {
        toast(tr("Another task is running"), true);
        return;
    }
    auto progress = std::make_shared<Progress>();
    auto future = std::async(std::launch::async, [this, work = std::move(work), progress]() -> std::function<void(App&)> {
        system_.enterWorkerThread();
        try {
            return work(*progress);
        } catch (const std::exception& error) {
            std::string message = error.what();
            return [message](App& app) { app.showMessage(tr("Error"), message); };
        }
    });
    task_ = Task{std::move(label), std::move(progress), std::move(future)};
}

bool App::runBackground(std::string key, std::string label, std::function<std::function<void(App&)>()> work) {
    if (backgroundRunning(key)) return false;
    auto future = std::async(std::launch::async, [this, work = std::move(work)]() -> std::function<void(App&)> {
        system_.enterWorkerThread();
        try {
            return work();
        } catch (const std::exception& error) {
            std::string message = error.what();
            return [message](App& app) { app.log("job", message); };
        }
    });
    jobs_.push_back({std::move(key), std::move(label), std::move(future)});
    return true;
}

bool App::backgroundRunning(const std::string& key) const {
    return std::ranges::any_of(jobs_, [&](const Job& job) { return job.key == key; });
}

void App::promptText(TextRequest request, std::function<void(App&, std::string)> onDone) {
    if (auto native = system_.nativeTextInput(request)) {
        if (*native) onDone(*this, **native);
        return;
    }
    prompt_ = Prompt{request, std::move(onDone), request.initial};
}

void App::confirm(std::string title, std::string message, std::string confirmLabel, std::function<void(App&)> onConfirm,
                  bool destructive) {
    auto& dialog = dialogs_.emplace_back(Dialog{std::move(title), std::move(message), std::move(confirmLabel), std::move(onConfirm)});
    dialog.destructive = destructive;
}

void App::choose(std::string title, std::string message, std::vector<std::pair<std::string, std::function<void(App&)>>> choices) {
    dialogs_.emplace_back(Dialog{std::move(title), std::move(message), {}, {}}).choices = std::move(choices);
}

void App::showMessage(std::string title, std::string message) {
    // Messages often carry an error from the core, in English.
    dialogs_.emplace_back(Dialog{std::move(title), trError(message), {}, {}});
}

void App::toast(std::string text, bool error) {
    toasts_.push_back({error ? trError(text) : std::move(text), error, now() + (error ? 5.0 : 3.0)});
}

bool App::modalOpen() const {
    return task_ || prompt_ || !dialogs_.empty() || popupWasOpen_ || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
}

void App::refreshRepos(bool notify) {
    auto repos = settings_.repos;
    const auto queued = std::chrono::steady_clock::now();
    // In the background: on 3DS a refresh can take minutes, and the game list stays usable meanwhile.
    const bool started = runBackground("repos", tr("Refreshing repositories"), [this, repos, notify, queued]() -> std::function<void(App&)> {
        const auto started = std::chrono::steady_clock::now();
        st::RepoCatalog fresh;
        auto statuses = repoManager_.refresh(repos, fresh);
        const auto worked = std::chrono::steady_clock::now();
        return [fresh = std::move(fresh), statuses = std::move(statuses), notify, queued, started, worked](App& app) mutable {
            const auto seconds = [](auto from, auto to) { return std::chrono::duration<double>(to - from).count(); };
            app.log("repo", std::format("refresh: waited {:.2f}s, worked {:.2f}s, done after {:.2f}s", seconds(queued, started),
                                        seconds(started, worked), seconds(queued, std::chrono::steady_clock::now())));
            app.catalog_ = std::move(fresh);
            ++app.catalogRevision_;
            app.repoStatuses_ = std::move(statuses);
            const auto failed = std::ranges::count_if(app.repoStatuses_, [](const st::RepoStatus& s) { return !s.error.empty(); });
            std::size_t skipped = 0;
            for (const auto& repo : app.catalog_.repos()) {
                skipped += repo.index.warnings.size();
                for (const auto& warning : repo.index.warnings) app.log("repo", repo.url + ": " + warning);
            }
            if (!notify) return;
            if (failed) app.toast(trf("{} repositories unreachable", failed), true);
            else if (skipped) app.toast(trf("Repositories updated, {} broken entries skipped", skipped), true);
            else app.toast(tr("Repositories updated"));
        };
    });
    if (notify) toast(started ? tr("Refreshing repositories...") : tr("Already refreshing"));
}

void App::checkAppUpdate(bool silent) {
    const bool started = runBackground("update", tr("Checking for updates"), [this, silent]() -> std::function<void(App&)> {
        decltype(updater_.check()) result;
        try {
            result = updater_.check();
        } catch (const std::exception& error) {
            if (silent) return nullptr;  // a start-up check stays quiet
            return [message = std::string(error.what())](App& app) { app.showMessage(tr("Update check failed"), message); };
        }
        return [result = std::move(result), silent](App& app) {
            if (!result) {
                if (!silent) app.showMessage(tr("Update check failed"), result.error());
                return;
            }
            if (!*result) {
                if (!silent) app.toast(tr("SaveTinker is up to date"));
                return;
            }
            const auto release = **result;
            if (silent && release.version == app.settings().skippedVersion) return;
            auto install = [release](App& app) {
                app.runTask(tr("Downloading update"), [&app, release](Progress& progress) -> std::function<void(App&)> {
                    auto installed = app.updater().install(
                        release, app.system().appPath(),
                        [&progress](std::uint64_t done, std::uint64_t total) {
                            progress.done = done;
                            progress.total = total;
                        },
                        [&app](st::ByteView data) { return app.system().installUpdate(data); });
                    return [installed](App& app) {
                        if (!installed) {
                            app.showMessage(tr("Update failed"), installed.error());
                            return;
                        }
                        app.system().requestRestart();
                        app.showMessage(tr("Update installed"), tr("Restart SaveTinker to finish."));
                    };
                });
            };
            auto skip = [version = release.version](App& app) {
                app.settings().skippedVersion = version;
                app.saveSettings();
                app.toast(trf("Version {} skipped", version));
            };
            app.choose(trf("Update available: {}", release.version), release.notes.empty() ? tr("New version available.") : release.notes,
                       {{tr("Install"), std::move(install)}, {tr("Skip this version"), std::move(skip)}});
        };
    });
    if (!silent && !started) toast(tr("Already checking for updates"));
}

std::string App::buttonGlyph(const std::string& button) const {
    if (button == "L/R") return buttonGlyph("L") + (consoleGlyphs_ ? "" : "/") + buttonGlyph("R");
    if (consoleGlyphs_) {
        static const std::map<std::string, std::string> glyphs = {
            {"A", "\xEE\x83\xA0"}, {"B", "\xEE\x83\xA1"}, {"X", "\xEE\x83\xA2"}, {"Y", "\xEE\x83\xA3"},
            {"L", "\xEE\x83\xA4"}, {"R", "\xEE\x83\xA5"}, {"ZL", "\xEE\x83\xA6"}, {"ZR", "\xEE\x83\xA7"},
            {"+", "\xEE\x83\xAF"}, {"-", "\xEE\x83\xB0"},
        };
        if (auto found = glyphs.find(button); found != glyphs.end()) return found->second;
        if (button == "<>") return ui::glyph("\xE2\x97\x80\xE2\x96\xB6", "<>");
        return button;
    }
    if (button == "<>") return ui::glyph("\xE2\x86\x90\xE2\x86\x92", "<>");
    if (!system_.usesKeyboard()) {
        static const std::map<std::string, std::string> names = {{"+", "START"}, {"-", "SELECT"}, {"RS", "C-Stick"}};
        if (auto found = names.find(button); found != names.end()) return found->second;
        return button;
    }
    static const std::map<std::string, std::string> keys = {
        {"A", "Enter"}, {"B", "Esc"}, {"X", "X"}, {"Y", "Y"}, {"L", "Q"}, {"R", "E"},
        {"ZL", "Ctrl+Z"}, {"ZR", "Ctrl+Y"}, {"+", "Ctrl+S"}, {"-", "F1"}, {"RS", "PgUp/PgDn"},
    };
    if (auto found = keys.find(button); found != keys.end()) return found->second;
    return button;
}

void App::applyStyle() {
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.WindowRounding = 0;
    style.FrameRounding = 6;
    style.PopupRounding = 8;
    style.GrabRounding = 6;
    style.ScrollbarRounding = 6;
    style.WindowBorderSize = 0;
    style.PopupBorderSize = 1;
    style.FramePadding = ImVec2(12, 8);
    style.ItemSpacing = ImVec2(10, 6);
    style.WindowPadding = ImVec2(20, 14);
    style.ScrollbarSize = 10;
    style.SelectableTextAlign = ImVec2(0, 0.5f);

    auto* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImGui::ColorConvertU32ToFloat4(ui::color::Background);
    colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    colors[ImGuiCol_PopupBg] = ImGui::ColorConvertU32ToFloat4(ui::color::Panel);
    colors[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(ui::color::Text);
    colors[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(ui::color::TextDim);
    colors[ImGuiCol_Button] = ImGui::ColorConvertU32ToFloat4(ui::color::Panel);
    colors[ImGuiCol_ButtonHovered] = ImGui::ColorConvertU32ToFloat4(ui::color::PanelHover);
    colors[ImGuiCol_ButtonActive] = ImGui::ColorConvertU32ToFloat4(ui::color::AccentDim);
    colors[ImGuiCol_FrameBg] = ImGui::ColorConvertU32ToFloat4(ui::color::Panel);
    colors[ImGuiCol_Header] = ImGui::ColorConvertU32ToFloat4(ui::color::AccentDim);
    colors[ImGuiCol_NavCursor] = ImGui::ColorConvertU32ToFloat4(ui::color::Accent);
    colors[ImGuiCol_CheckMark] = ImGui::ColorConvertU32ToFloat4(ui::color::Accent);
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.6f);
    colors[ImGuiCol_Tab] = ImGui::ColorConvertU32ToFloat4(ui::color::Panel);
    colors[ImGuiCol_TabSelected] = ImGui::ColorConvertU32ToFloat4(ui::color::AccentDim);
    // Title bars of modal windows (review changes), which ImGui draws blue by default.
    colors[ImGuiCol_TitleBg] = ImGui::ColorConvertU32ToFloat4(ui::color::Panel);
    colors[ImGuiCol_TitleBgActive] = ImGui::ColorConvertU32ToFloat4(ui::color::PanelHover);
    colors[ImGuiCol_TitleBgCollapsed] = ImGui::ColorConvertU32ToFloat4(ui::color::Panel);
    colors[ImGuiCol_Border] = ImVec4(0.24f, 0.26f, 0.31f, 1.0f);

    style.ScaleAllSizes(scale_);
    style.FontSizeBase = 22.0f * scale_;
    ImGui::GetStyle() = style;
    // ImGui 1.92 keeps the font size from the start of the frame and writes it back over style.FontSizeBase;
    // a new size only takes through this field, from the next frame.
    ImGui::GetStyle()._NextFrameFontSizeBase = style.FontSizeBase;
    appliedScale_ = scale_;
}

// A popup nobody draws any more still counts as open in ImGui, which blocks Back and Install.
static void closeAbandonedPopups() {
    const auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    for (int i = 0; i < stack.Size; ++i) {
        // Opened this frame, its window comes with the next one.
        if (!stack[i].Window || stack[i].Window->Active) continue;
        // A screen opened meanwhile keeps its own focus.
        const auto* focused = ImGui::GetCurrentContext()->NavWindow;
        ImGui::ClosePopupToLevel(i, !focused || focused->RootWindow == stack[i].Window->RootWindow);
        return;
    }
}

void App::frame() {
    ui::beginFrame();
    // ImGui closes popups on B inside NewFrame, so use last frame's popup state to avoid also leaving the screen.
    popupWasOpen_ = popupOpenAtEnd_ || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    // A new size means new glyphs to draw, slow on 3DS: wait until the setting stops changing.
    const float wanted = std::max(system_.minimumScale(), display.y / 720.0f) * settings_.uiScale;
    if (wanted != pendingScale_) {
        pendingScale_ = wanted;
        pendingSince_ = std::chrono::steady_clock::now();
    }
    if (pendingScale_ != appliedScale_ &&
        (appliedScale_ == 0.0f || std::chrono::steady_clock::now() - pendingSince_ > std::chrono::milliseconds(400))) {
        scale_ = pendingScale_;
        applyStyle();
    }
    ui::setRowLines(system_.rowLines(settings_.uiScale));

    if (task_ && task_->result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto finish = task_->result.get();
        task_.reset();
        if (finish) finish(*this);
    }
    for (auto it = jobs_.begin(); it != jobs_.end();) {
        if (it->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ++it;
            continue;
        }
        auto finish = it->result.get();
        it = jobs_.erase(it);
        if (finish) finish(*this);
    }
    if (task_ || !jobs_.empty()) system_.whileTaskRuns();
    if (!task_ && titleReloadPending_) startTitleReload();
    // After the first game list, which the saves folder needs.
    if (!task_ && ftpStartPending_) {
        ftpStartPending_ = false;
        if (!ftp_->start(*this)) toast(ftp_->error(), true);
    }
    ftp_->poll(*this);
    if (!task_ && startupChecksPending_) {
        startupChecksPending_ = false;
        if (repoManager_.cacheStale(settings_.repos, std::chrono::hours(24))) refreshRepos(false);
        if (updater_.configured()) checkAppUpdate(true);
    }

    const ImVec2 margin = ImGui::GetStyle().WindowPadding;
    const float headerHeight = ImGui::GetFontSize() * 2.0f + margin.y;
    const float footerHeight = ImGui::GetFontSize() * 2.2f;
    auto* background = ImGui::GetBackgroundDrawList();
    drawHeader(background, ImVec2(margin.x, margin.y * 0.5f), display.x - margin.x * 2, headerHeight - margin.y * 0.5f);
    drawFooter(background, ImVec2(margin.x, display.y - footerHeight), display.x - margin.x * 2, footerHeight);

    ImGui::SetNextWindowPos(ImVec2(0, headerHeight));
    ImGui::SetNextWindowSize(ImVec2(display.x, display.y - headerHeight - footerHeight));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(margin.x, margin.y * 0.6f));
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    try {
        screens_.back()->draw(*this);
    } catch (const std::exception& error) {
        if (screens_.size() > 1) pop();
        showMessage(tr("Error"), error.what());
    }

    if (!modalOpen()) handleBack();
    drawDialog();
    drawPrompt();
    drawTask();
    ui::wrapNavigation();
    ImGui::End();
    drawToasts();
    ui::dragScroll();
    handleFooterTaps();
    retired_.clear();
    closeAbandonedPopups();
    popupOpenAtEnd_ = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
}

void App::handleBack() {
    if (!ui::pressed(ui::Button::B)) return;
    if (screens_.size() > 1) {
        if (screens_.back()->requestClose(*this)) pop();
    }
}

void App::drawHeader(ImDrawList* draw, ImVec2 origin, float width, float height) {
    const float textY = origin.y + (height - ImGui::GetFontSize()) * 0.5f;
    const char* name = "SaveTinker";
    draw->AddText(ImVec2(origin.x, textY), ui::color::Accent, name);
    const std::string warning = system_.environmentWarning();
    std::string right = warning.empty() ? "v" SAVETINKER_VERSION : warning;
    if (ftp_ && ftp_->running()) right = "FTP  " + right;
    if (!jobs_.empty()) right = jobs_.front().label + "...  " + right;
    const std::string unsaved = !screens_.empty() && screens_.back()->unsaved()
                                    ? std::string(ui::glyph("\xE2\x97\x8F", "*")) + " " + tr("Unsaved") + "  "
                                    : std::string();
    const float unsavedWidth = unsaved.empty() ? 0.0f : ImGui::CalcTextSize(unsaved.c_str()).x;
    const float rightWidth = ImGui::CalcTextSize(right.c_str()).x + unsavedWidth;

    // Narrow screens drop the leading path parts first.
    const std::string separator = std::string("  ") + ui::glyph("\xE2\x80\xBA", ">") + "  ";
    const float left = origin.x + ImGui::CalcTextSize(name).x;
    const float room = origin.x + width - rightWidth - ImGui::GetFontSize() - left;
    std::size_t first = 1;
    std::string path;
    while (true) {
        path = first > 1 ? separator + ui::glyph("\xE2\x80\xA6", "...") : "";
        for (std::size_t i = first; i < screens_.size(); ++i) path += separator + screens_[i]->title();
        if (ImGui::CalcTextSize(path.c_str()).x <= room || first + 1 >= screens_.size()) break;
        ++first;
    }
    ui::drawScrollingText(draw, path, ImVec2(left, textY), std::max(0.0f, room), origin.y, origin.y + height, ui::color::TextDim, false);
    if (!unsaved.empty()) draw->AddText(ImVec2(origin.x + width - rightWidth, textY), ui::color::Modified, unsaved.c_str());
    draw->AddText(ImVec2(origin.x + width - rightWidth + unsavedWidth, textY), warning.empty() ? ui::color::TextDim : ui::color::Warning,
                  right.c_str());
    draw->AddLine(ImVec2(origin.x, origin.y + height), ImVec2(origin.x + width, origin.y + height), IM_COL32(60, 66, 80, 255));
}

void App::drawFooter(ImDrawList* draw, ImVec2 origin, float width, float height) {
    draw->AddLine(origin, ImVec2(origin.x + width, origin.y), IM_COL32(60, 66, 80, 255));
    float x = origin.x + width;
    const float y = origin.y + (height - ImGui::GetFontSize()) * 0.5f;
    auto hints = screens_.back()->hints(*this);
    // A focused number or choice row changes with Left/Right.
    if (ui::adjustableFocused() && !modalOpen()) hints.insert(hints.begin(), {"<>", tr("Change")});
    // L and R with the same label (previous and next tab, page or file) share one legend entry.
    for (auto it = hints.begin(); it != hints.end(); ++it) {
        if (it->button != "L") continue;
        const auto partner = std::ranges::find_if(hints, [&](const Hint& hint) { return hint.button == "R" && hint.label == it->label; });
        if (partner == hints.end()) continue;
        it->button = "L/R";
        hints.erase(partner);
        break;
    }
    // Hints that do not fit (3DS) drop secondary buttons first; the buttons still work.
    auto hintsWidth = [&] {
        float total = 0;
        for (const auto& hint : hints)
            total += ImGui::CalcTextSize(hint.label.c_str()).x + ImGui::CalcTextSize(buttonGlyph(hint.button).c_str()).x +
                     ImGui::GetFontSize() * 1.75f;
        return total;
    };
    for (const char* button : {"ZR", "ZL", "X", "+", "Ctrl+Q", "-", "L/R", "L", "R", "<>"}) {
        if (hintsWidth() <= width) break;
        std::erase_if(hints, [&](const Hint& hint) { return hint.button == button; });
    }
    footerTargets_.clear();
    for (auto it = hints.rbegin(); it != hints.rend(); ++it) {
        const float right = x;
        const std::string glyph = buttonGlyph(it->button);
        const float labelWidth = ImGui::CalcTextSize(it->label.c_str()).x;
        const float glyphWidth = ImGui::CalcTextSize(glyph.c_str()).x;
        x -= labelWidth;
        draw->AddText(ImVec2(x, y), ui::color::Text, it->label.c_str());
        x -= glyphWidth + ImGui::GetFontSize() * 0.35f;
        if (!consoleGlyphs_) {
            const float pad = ImGui::GetFontSize() * 0.2f;
            draw->AddRectFilled(ImVec2(x - pad, y - pad * 0.5f), ImVec2(x + glyphWidth + pad, y + ImGui::GetFontSize() + pad * 0.5f),
                                IM_COL32(70, 76, 92, 255), pad);
        }
        draw->AddText(ImVec2(x, y), ui::color::Text, glyph.c_str());
        if (it->button == "L/R") {
            // Tapping the left half of the shared entry acts as L, the right half as R.
            const float middle = x + glyphWidth * 0.5f;
            footerTargets_.push_back({ImVec2(x - ImGui::GetFontSize() * 0.4f, origin.y), ImVec2(middle, origin.y + height), "L"});
            footerTargets_.push_back({ImVec2(middle, origin.y), ImVec2(right, origin.y + height), "R"});
        } else {
            footerTargets_.push_back({ImVec2(x - ImGui::GetFontSize() * 0.4f, origin.y), ImVec2(right, origin.y + height), it->button});
        }
        x -= ImGui::GetFontSize() * 1.4f;
    }
    footerLeft_ = ImVec2(origin.x, y);
    footerRoom_ = std::max(0.0f, x - origin.x);
}

void App::handleFooterTaps() {
    auto& io = ImGui::GetIO();
    if (releaseFooterKey_ != ImGuiKey_None) {
        io.AddKeyEvent(releaseFooterKey_, false);
        releaseFooterKey_ = ImGuiKey_None;
    }
    if (!ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ui::wasDragged()) return;
    static const std::map<std::string, ImGuiKey> keys = {
        {"A", ImGuiKey_GamepadFaceDown}, {"B", ImGuiKey_GamepadFaceRight}, {"X", ImGuiKey_GamepadFaceUp},
        {"Y", ImGuiKey_GamepadFaceLeft}, {"L", ImGuiKey_GamepadL1},        {"R", ImGuiKey_GamepadR1},
        {"ZL", ImGuiKey_GamepadL2},      {"ZR", ImGuiKey_GamepadR2},       {"+", ImGuiKey_GamepadStart},
        {"-", ImGuiKey_GamepadBack},     {"RS", ImGuiKey_GamepadRStickDown},
    };
    for (const auto& target : footerTargets_) {
        if (io.MousePos.x < target.min.x || io.MousePos.x > target.max.x || io.MousePos.y < target.min.y ||
            io.MousePos.y > target.max.y)
            continue;
        if (auto key = keys.find(target.button); key != keys.end()) {
            io.AddKeyEvent(key->second, true);
            releaseFooterKey_ = key->second;
        }
        break;
    }
}

void App::drawTask() {
    if (!task_) return;
    if (!ImGui::IsPopupOpen("##task")) ImGui::OpenPopup("##task");
    ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 22, 0));
    if (ImGui::BeginPopupModal("##task", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s", task_->label.c_str());
        const auto total = task_->progress->total.load();
        const auto done = task_->progress->done.load();
        if (total > 0) {
            ui::progressBar(static_cast<float>(done) / static_cast<float>(total),
                            task_->progress->items ? std::format("{} / {}", done, total)
                                                   : ui::formatSize(done) + " / " + ui::formatSize(total));
        } else {
            const float phase = static_cast<float>(std::fmod(ImGui::GetTime(), 1.2) / 1.2);
            ui::progressBar(-1.0f * phase, "");
        }
        ImGui::EndPopup();
    }
}

void App::drawPrompt() {
    if (!prompt_) return;
    if (!prompt_->opened) {
        ImGui::OpenPopup("##prompt");
        prompt_->opened = true;
    }
    ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 26, 0));
    bool close = false;
    if (ImGui::BeginPopupModal("##prompt", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("%s", prompt_->request.title.c_str());
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackResize;
        if (prompt_->request.maxLength) flags |= ImGuiInputTextFlags_CallbackEdit;
        if (prompt_->request.kind == TextKind::Hex) flags |= ImGuiInputTextFlags_CharsHexadecimal;
        if (prompt_->request.kind == TextKind::Number) flags |= ImGuiInputTextFlags_CharsScientific;
        PromptState state{&prompt_->buffer, prompt_->request.maxLength};
        const bool submitted = ImGui::InputText("##value", prompt_->buffer.data(), prompt_->buffer.capacity() + 1, flags,
                                                promptCallback, &state);
        if (submitted || ui::primaryButton(trc("OK"))) {
            auto onDone = std::move(prompt_->onDone);
            auto value = prompt_->buffer;
            close = true;
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            prompt_.reset();
            onDone(*this, value);
            return;
        }
        ImGui::SameLine();
        if (ImGui::Button(trc("Cancel")) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            close = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (close) prompt_.reset();
}

void App::drawDialog() {
    if (dialogs_.empty()) return;
    auto* dialog_ = &dialogs_.front();
    if (!dialog_->opened) {
        ImGui::OpenPopup("##dialog");
        dialog_->opened = true;
    }
    ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 28, 0));
    if (ImGui::BeginPopupModal("##dialog", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::Accent);
        ImGui::TextWrapped("%s", dialog_->title.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
        if (!dialog_->message.empty()) {
            ImGui::BeginChild("##message", ImVec2(0, std::min(ImGui::GetFontSize() * 14,
                                                               ImGui::CalcTextSize(dialog_->message.c_str(), nullptr, false,
                                                                                   ImGui::GetFontSize() * 26).y + 8)));
            ImGui::TextWrapped("%s", dialog_->message.c_str());
            ImGui::EndChild();
            ImGui::Spacing();
        }

        bool done = false;
        std::function<void(App&)> action;
        if (!dialog_->choices.empty()) {
            for (std::size_t i = 0; i < dialog_->choices.size(); ++i) {
                if (i == 0 && ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
                const auto& [label, onChoose] = dialog_->choices[i];
                const bool chosen = i == 0 ? ui::primaryButton(label.c_str()) : ImGui::Button(label.c_str());
                if (chosen) {
                    action = onChoose;
                    done = true;
                }
                ImGui::SameLine();
            }
            if (ImGui::Button(trc("Cancel")) || (ui::pressed(ui::Button::B) && !ImGui::IsWindowAppearing())) done = true;
        } else if (dialog_->onConfirm) {
            const bool destructive = dialog_->destructive;
            if (!destructive && ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            if (destructive) {
                // Held, not pressed: a stray A cannot delete or overwrite anything.
                constexpr float kHoldSeconds = 0.8f;
                const std::string label = trf("Hold: {}", dialog_->confirmLabel);
                ui::dangerButton(label.c_str());
                const bool keyHeld = ImGui::IsItemFocused() && (ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown) || ImGui::IsKeyDown(ImGuiKey_Enter) ||
                                                                ImGui::IsKeyDown(ImGuiKey_Space));
                if (ImGui::IsItemActive() || keyHeld) dialog_->held += ImGui::GetIO().DeltaTime;
                else dialog_->held = 0;
                const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                const float fill = std::min(1.0f, dialog_->held / kHoldSeconds);
                if (fill > 0)
                    ImGui::GetWindowDrawList()->AddRectFilled(min, ImVec2(min.x + (max.x - min.x) * fill, max.y), IM_COL32(255, 255, 255, 60),
                                                              ImGui::GetStyle().FrameRounding);
                if (dialog_->held >= kHoldSeconds) {
                    action = dialog_->onConfirm;
                    done = true;
                }
            } else if (ui::primaryButton(dialog_->confirmLabel.c_str())) {
                action = dialog_->onConfirm;
                done = true;
            }
            ImGui::SameLine();
            if (destructive && ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            if (ImGui::Button(trc("Cancel")) || (ui::pressed(ui::Button::B) && !ImGui::IsWindowAppearing())) done = true;
        } else {
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            if (ui::primaryButton(trc("OK")) || (ui::pressed(ui::Button::B) && !ImGui::IsWindowAppearing())) done = true;
        }
        if (done) {
            ImGui::CloseCurrentPopup();
            dialogs_.pop_front();
        }
        ImGui::EndPopup();
        if (action) action(*this);
    }
}

void App::drawToasts() {
    std::erase_if(toasts_, [](const Toast& toast) { return toast.until < now(); });
    if (toasts_.empty()) return;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    float y = display.y - ImGui::GetFontSize() * 3.2f;
    auto* draw = ImGui::GetForegroundDrawList();
    const float wrap = std::min(display.x * 0.8f, ImGui::GetFontSize() * 24);
    for (auto it = toasts_.rbegin(); it != toasts_.rend(); ++it) {
        const ImVec2 size = ImGui::CalcTextSize(it->text.c_str(), nullptr, false, wrap);
        const float pad = ImGui::GetFontSize() * 0.6f;
        const ImVec2 max(display.x - pad, y);
        const ImVec2 min(max.x - size.x - pad * 2, max.y - size.y - pad * 1.4f);
        draw->AddRectFilled(min, max, ui::color::Panel, pad * 0.6f);
        draw->AddRect(min, max, it->error ? ui::color::Danger : ui::color::Accent, pad * 0.6f, 0, 2.0f);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(min.x + pad, min.y + pad * 0.7f), ui::color::Text, it->text.c_str(),
                      nullptr, wrap);
        y = min.y - pad * 0.5f;
    }
}

}
