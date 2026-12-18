#include <algorithm>
#include <cmath>
#include <format>
#include <map>

#include "app.hpp"
#include "i18n.hpp"
#include "save_flow.hpp"
#include "savetinker/checksum.hpp"
#include "savetinker/file_saves.hpp"
#include "savetinker/editor_session.hpp"
#include "ui.hpp"

namespace app {

namespace {

using st::UiNode;
using st::UiValue;
using st::WidgetKind;

constexpr double kInt64Limit = 9223372036854775807.0;

constexpr double kUint64Limit = 18446744073709551615.0;

// Values above INT64_MAX (u64 fields) travel as their two's complement bits.
bool allowsUnsigned64(const UiNode& node) {
    return !node.max || *node.max > kInt64Limit;
}

bool isUnsigned64(const UiNode& node) {
    return node.min && *node.min >= 0 && allowsUnsigned64(node);
}

std::string formatInteger(const UiNode& node, std::int64_t value) {
    if (node.hex) return std::format("0x{:X}", static_cast<std::uint64_t>(value));
    if (value < 0 && isUnsigned64(node)) return std::to_string(static_cast<std::uint64_t>(value));
    return std::to_string(value);
}

std::string formatNumber(const UiNode& node) {
    if (auto integer = std::get_if<std::int64_t>(&node.value)) return formatInteger(node, *integer);
    if (auto number = std::get_if<double>(&node.value)) return std::format("{:.6g}", *number);
    return st::uiValueToString(node.value);
}

std::string formatBound(const UiNode& node, double bound) {
    if (node.kind != WidgetKind::Integer) return std::format("{:.6g}", bound);
    if (bound >= kInt64Limit) {
        const auto value = bound >= kUint64Limit ? UINT64_MAX : static_cast<std::uint64_t>(bound);
        return node.hex ? std::format("0x{:X}", value) : std::to_string(value);
    }
    const auto value = bound <= -kInt64Limit ? INT64_MIN : static_cast<std::int64_t>(bound);
    return node.hex ? (value < 0 ? std::format("-0x{:X}", -static_cast<std::uint64_t>(value)) : std::format("0x{:X}", value))
                    : std::to_string(value);
}

std::optional<UiValue> parseNumber(const UiNode& node, const std::string& text) {
    if (text.empty()) return std::nullopt;
    try {
        std::size_t used = 0;
        if (node.kind == WidgetKind::Float) {
            const double value = std::stod(text, &used);
            return used == text.size() ? std::optional<UiValue>(value) : std::nullopt;
        }
        const bool negative = text.starts_with('-');
        const std::string body = negative ? text.substr(1) : text;
        const bool hex = body.starts_with("0x") || body.starts_with("0X");
        const std::string digits = hex ? body.substr(2) : body;
        if (digits.empty() || digits.front() == '-' || digits.front() == '+') return std::nullopt;
        const auto magnitude = std::stoull(digits, &used, hex ? 16 : 10);
        if (used != digits.size()) return std::nullopt;
        if (negative) {
            if (magnitude > static_cast<std::uint64_t>(INT64_MAX) + 1) return std::nullopt;
            return static_cast<std::int64_t>(0 - magnitude);
        }
        if (magnitude > static_cast<std::uint64_t>(INT64_MAX) && !allowsUnsigned64(node)) return std::nullopt;
        return static_cast<std::int64_t>(magnitude);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// One integer step, saturating at the node's bounds and at the 64-bit range.
std::int64_t stepInteger(const UiNode& node, std::int64_t current, int direction) {
    const auto step = static_cast<std::int64_t>(std::clamp(std::abs(node.step), 1.0, kInt64Limit));
    if (isUnsigned64(node)) {
        const auto value = static_cast<std::uint64_t>(current);
        const auto amount = static_cast<std::uint64_t>(step);
        std::uint64_t next = 0;
        if (direction > 0) {
            if (__builtin_add_overflow(value, amount, &next)) next = UINT64_MAX;
        } else {
            next = value < amount ? 0 : value - amount;
        }
        if (static_cast<double>(next) < *node.min) next = static_cast<std::uint64_t>(std::ceil(*node.min));
        if (node.max && *node.max < kUint64Limit && static_cast<double>(next) > *node.max)
            next = static_cast<std::uint64_t>(std::floor(*node.max));
        return static_cast<std::int64_t>(next);
    }
    std::int64_t next = 0;
    if (__builtin_add_overflow(current, direction > 0 ? step : -step, &next)) next = direction > 0 ? INT64_MAX : INT64_MIN;
    if (node.min && static_cast<double>(next) < *node.min)
        next = *node.min <= -kInt64Limit ? INT64_MIN : static_cast<std::int64_t>(std::ceil(*node.min));
    if (node.max && static_cast<double>(next) > *node.max)
        next = *node.max >= kInt64Limit ? INT64_MAX : static_cast<std::int64_t>(std::floor(*node.max));
    return next;
}

// The save is read on a worker; the script then runs on the main thread.
struct LoadedSave {
    std::unique_ptr<st::Document> document;
    std::string error;
};

class EditorScreen : public Screen {
public:
    EditorScreen(App& app, st::SaveInfo save, st::InstalledEditorInfo editor)
        : target_{std::move(save), {}}, editor_(std::move(editor)) {
        const auto* title = app.findTitle(target_.save.titleId);
        target_.titleName = title ? title->info.name : target_.save.titleId;
        context_.platform = title ? title->info.platform : app.platform().gamePlatform();
        context_.titleId = target_.save.titleId;
        context_.gameName = target_.titleName;
        context_.gameVersion = title ? title->info.displayVersion : "";
        if (title) context_.addOns = title->info.addOns;
        context_.saveKind = std::string(st::saveKindName(target_.save.kind));
        context_.editor = editor_.manifest;
        context_.language = app.language();
    }

    std::string title() const override { return editor_.manifest.name; }
    bool unsaved() const override { return document_ && document_->isDirty(); }

    std::vector<Hint> hints(const App&) const override {
        if (!session_) return {{"B", tr("Back")}};
        std::vector<Hint> hints = {{"A", tr("Edit")}};
        hints.push_back({"Y", focusedHasActions_ ? tr("Actions") : tr("Menu")});
        if (!session_->topLevelLinks().empty()) hints.push_back({"L", tr("Page")}), hints.push_back({"R", tr("Page")});
        hints.push_back({"X", tr("Search")});
        hints.push_back({"ZL", tr("Undo")});
        hints.push_back({"ZR", tr("Redo")});
        hints.push_back({"-", tr("Log")});
        hints.push_back({"+", tr("Write")});
        hints.push_back({"B", tr("Back")});
        return hints;
    }

    bool requestClose(App& app) override {
        if (session_ && !session_->breadcrumbs().empty() && session_->breadcrumbs().size() > 1) {
            report(app, session_->back());
            focusContent_ = true;
            return false;
        }
        if (canLeaveFields_ && fieldsHadFocus_) {
            focusSidebar_ = true;
            return false;
        }
        // Dirty but equal to the save on disk (edited back): nothing to ask.
        if (document_ && document_->isDirty() && !document_->changesSinceLoad().empty()) {
            reviewing_ = true;
            closing_ = true;
            reviewFields_ = session_ ? session_->fieldChanges() : std::vector<st::FieldChange>{};
            return false;
        }
        return true;
    }

    void draw(App& app) override {
        if (stage_ != Stage::Ready && error_.empty()) {
            ui::emptyState(tr("Loading..."));
            if (stage_ == Stage::Start && !app.busy()) startLoad(app);
            // The script runs on the main thread; draw one "Loading..." frame first.
            else if (stage_ == Stage::Script && ++scriptFrames_ > 1) runScript(app);
            return;
        }
        if (!error_.empty() && !errorLogged_) {
            app.log(editor_.manifest.id, "could not open " + target_.save.titleId + ": " + error_);
            flushLog(app);
            errorLogged_ = true;
        }
        if (!error_.empty()) {
            ui::emptyState(tr("Editor could not open the save"), error_);
            return;
        }
        if (!session_) return;
        if (!saveVersionWarning_.empty()) ui::wrappedText(saveVersionWarning_, ui::color::Warning);
        if (editor_.manifest.fullMemory && app.system().limitedMemory()) {
            const auto relaunch = ui::row("##fullmemory", tr("Needs full memory. Relaunch..."), "", ui::color::Warning);
            if (relaunch.activated) offerFullMemory(app);
        }
        if (detectWarning_) {
            ui::wrappedText((detectReason_.empty() ? tr("Save not recognized by this editor.") : detectReason_) + " " +
                                tr("Writing is blocked unless you confirm."),
                            ui::color::Warning);
        }

        if (!app.modalOpen()) {
            handleShortcuts(app);
            if (sidebarHadFocus_ && ui::pressed(ui::Button::Right)) {
                if (previewId_) enterPage(app, *previewId_, false);
                else focusContent_ = true;
            }
            // ImGui does not cross from the fields to the sidebar; without this, Left drops the focus.
            else if (canLeaveFields_ && fieldsHadFocus_ && !ui::adjustableFocused() && ui::pressed(ui::Button::Left)) focusSidebar_ = true;
        }
        sidebarHadFocus_ = false;
        fieldsHadFocus_ = fieldsFocused_;
        fieldsFocused_ = false;
        focusedHelp_.clear();
        focusedHasActions_ = false;

        const auto& links = session_->topLevelLinks();
        const bool sidebar = !links.empty();
        if (sidebar) {
            const int maxLines = 2;
            ImGui::BeginChild("##pages", ImVec2(sidebarWidth(links), 0));
            ui::holdFocusRequests(true);
            const std::string currentTop = session_->breadcrumbs().empty() ? "" : session_->breadcrumbs().front().id;
            bool sidebarFocused = false, previewing = false;
            auto pageRow = [&](const char* id, const std::string& label, const std::string& pageId) {
                const bool current = pageId == currentTop;
                if (current && focusSidebar_) {
                    ImGui::SetKeyboardFocusHere();
                    ImGui::SetNavCursorVisible(true);
                    ImGui::SetScrollHereY(0.5f);
                    ui::cancelFocusRequest();
                    focusSidebar_ = false;
                }
                const auto result = ui::wrappedRow(id, label, current, maxLines);
                sidebarFocused = sidebarFocused || result.focused;
                // Opening runs the editor's script, so skip pages the focus only passes over.
                if (result.focused && !current) {
                    previewing = true;
                    if (previewId_ != pageId) {
                        previewId_ = pageId;
                        previewSince_ = ImGui::GetTime();
                    }
                    if (!pending_ && ImGui::GetTime() - previewSince_ >= kPreviewDelay) {
                        pending_ = [this, &app, pageId] {
                            report(app, session_->openTopLevel(pageId));
                            previewed_ = true;
                        };
                    }
                }
                if (result.activated) enterPage(app, pageId, current);
                if (current && pageChanged_) ImGui::SetScrollHereY(0.5f);
            };
            if (hasRootContent()) pageRow("##root", session_->root().title, "");
            for (const auto& link : links) pageRow(link.pageId.c_str(), link.label, link.pageId);
            sidebarHadFocus_ = sidebarFocused;
            if (!previewing) previewId_.reset();
            ui::holdFocusRequests(false);
            ui::wrapNavigation();
            ImGui::EndChild();
            ImGui::SameLine();
        }

        ImGui::BeginChild("##fields", ImVec2(0, 0));
        const auto& crumbs = session_->breadcrumbs();
        if (crumbs.size() > 1) {
            std::string path;
            for (const auto& crumb : crumbs) path += (path.empty() ? "" : std::string("  ") + ui::glyph("\xE2\x80\xBA", ">") + "  ") + crumb.title;
            ui::dimText(path);
        }
        if (previewed_) {
            ImGui::SetScrollY(0);
            previewed_ = false;
        }
        bool focusFirstRow = false;
        if (pageChanged_) {
            ImGui::SetScrollY(0);
            pageChanged_ = false;
            focusFirstRow = true;
        } else if (focusContent_) {
            const auto remembered = lastFieldFocus_.find(session_->currentPage().id);
            if (remembered != lastFieldFocus_.end()) ui::restoreFocus(remembered->second);
            else ui::focusNextRow();
        }
        focusContent_ = false;
        canLeaveFields_ = sidebar;
        const auto& page = session_->currentPage();
        if (!search_.empty() && ui::row("##search", trf("Search: {}", search_), tr("Clear"), ui::color::Accent).activated) {
            search_.clear();
            pageChanged_ = true;
        }
        // After the search row, so a new search lands on the first result rather than on "Clear".
        if (focusFirstRow) ui::focusNextRow();
        drawNodes(app, page.nodes, sidebar && crumbs.size() <= 1 && page.id.empty());
        if (page.nodes.empty()) ui::dimText(tr("Nothing here."));
        ui::wrapNavigation();
        ImGui::EndChild();

        if (!focusedHasActions_ && !app.modalOpen() && ui::pressed(ui::Button::Y)) ImGui::OpenPopup("##editmenu");
        drawEditMenu(app);
        drawStatusLine(app);
        if (reviewing_) {
            const bool closing = closing_;
            auto onConfirm = [this, &app, closing] { write(app, closing); };
            std::function<void()> onDiscard;
            if (closing) onDiscard = [&app] { app.pop(); };
            if (!drawReviewChanges(app, *document_, onConfirm, reviewFields_, onDiscard)) reviewing_ = closing_ = false;
        }
        drawLog(app);

        if (pending_) {
            auto action = std::move(pending_);
            pending_ = nullptr;
            action();
        }
    }

private:
    static constexpr double kPreviewDelay = 0.15;

    void enterPage(App& app, const std::string& pageId, bool current) {
        pending_ = [this, &app, pageId, current] {
            if (!current) report(app, session_->openTopLevel(pageId));
            pageChanged_ = !current;
            focusContent_ = true;
        };
    }

    void startLoad(App& app) {
        stage_ = Stage::Reading;
        if (const auto missing = app.editors().missingDependencies(editor_.manifest); !missing.empty()) {
            error_ = tr("Missing libraries:");
            for (const auto& dependency : missing) error_ += "\n  " + dependency.id + (dependency.version == "*" ? "" : "  " + dependency.version);
            return;
        }
        app.runTask(tr("Opening save"), [&app, save = target_.save, self = this, alive = std::weak_ptr<bool>(alive_)](Progress&)
                                            -> std::function<void(App&)> {
            auto result = std::make_shared<LoadedSave>();
            auto document = loadSave(app, save);
            if (document) result->document = std::make_unique<st::Document>(std::move(*document));
            else result->error = document.error();
            return [self, alive, result](App&) {
                if (alive.expired()) return;
                self->error_ = result->error;
                self->document_ = std::move(result->document);
                self->stage_ = Stage::Script;
            };
        });
    }

    void runScript(App& app) {
        stage_ = Stage::Ready;
        try {
            host_ = std::make_unique<st::ScriptHost>(
                *document_, context_,
                st::packageModuleLoader(editor_.directory, app.editors().dependencyFolders(editor_.manifest), app.editors().libraryDir()),
                app.system().scriptLimits());
        } catch (const std::exception& failure) {
            error_ = failure.what();
            return;
        }
        host_->setDataLoader(st::directoryDataLoader(editor_.directory));
        host_->setGameDataOpener([&platform = app.platform(), titleId = target_.save.titleId] {
            return platform.openGameData(titleId);
        });
        if (auto loaded = host_->loadEntry(); !loaded) {
            error_ = loaded.error();
            return;
        }
        auto detected = host_->detect();
        if (!detected) {
            error_ = detected.error();
            return;
        }
        detectWarning_ = !*detected;
        detectReason_ = host_->detectReason();
        if (const auto* game = editor_.manifest.findGame(context_.platform, context_.titleId); game && !game->saveVersions.empty()) {
            auto version = host_->saveVersion();
            if (!version) {
                error_ = version.error();
                return;
            }
            if (*version && !game->supportsSaveVersion(**version)) {
                std::string supported;
                for (const auto& pattern : game->saveVersions) supported += (supported.empty() ? "" : ", ") + pattern;
                saveVersionWarning_ = trf("Save format {}; editor supports {}.", **version, supported);
            }
        }
        session_ = std::make_unique<st::EditorSession>(*host_);
        if (auto built = session_->rebuild(); !built) {
            error_ = built.error();
            session_.reset();
            return;
        }
        if (session_->topLevelLinks().empty()) pageChanged_ = true;
        else focusSidebar_ = true;
    }

    void offerFullMemory(App& app) {
        const auto titleId = target_.save.titleId;
        app.confirm(tr("Relaunch with full memory"),
                    tr("Hold R while the game starts."),
                    tr("Start"), [titleId](App& app) {
                        if (auto failed = app.system().relaunchWithFullMemory(titleId)) return app.showMessage(tr("Cannot relaunch"), *failed);
                        app.quit();
                    });
    }

    float sidebarWidth(const std::vector<UiNode>& links) const {
        float widest = hasRootContent() ? ImGui::CalcTextSize(session_->root().title.c_str()).x : 0.0f;
        for (const auto& link : links) widest = std::max(widest, ImGui::CalcTextSize(link.label.c_str()).x);
        const float padding = ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ScrollbarSize;
        const float available = ImGui::GetContentRegionAvail().x;
        return std::clamp(widest + padding, ImGui::GetFontSize() * 6, available * 0.3f);
    }

    bool hasRootContent() const {
        return std::ranges::any_of(session_->root().nodes, [](const UiNode& n) { return n.kind != WidgetKind::PageLink; });
    }

    void handleShortcuts(App& app) {
        if (ui::pressed(ui::Button::ZL, true)) report(app, session_->undo(), true);
        if (ui::pressed(ui::Button::ZR, true)) report(app, session_->redo(), true);
        if (ui::pressed(ui::Button::Plus)) openReview(app);
        if (ui::pressed(ui::Button::Minus)) showLog_ = true;
        if (ui::pressed(ui::Button::X)) openSearch(app);
        const auto& links = session_->topLevelLinks();
        if (!links.empty() && (ui::pressed(ui::Button::L) || ui::pressed(ui::Button::R))) {
            std::vector<std::string> ids;
            if (hasRootContent()) ids.push_back("");
            for (const auto& link : links) ids.push_back(link.pageId);
            const std::string current = session_->breadcrumbs().empty() ? "" : session_->breadcrumbs().front().id;
            auto position = std::ranges::find(ids, current);
            std::size_t index = position == ids.end() ? 0 : static_cast<std::size_t>(position - ids.begin());
            index = ui::pressed(ui::Button::R) ? (index + 1) % ids.size() : (index + ids.size() - 1) % ids.size();
            const auto id = ids[index];
            pending_ = [this, &app, id] {
                report(app, session_->openTopLevel(id));
                pageChanged_ = true;
            };
        }
    }

    void report(App& app, const std::expected<void, std::string>& result, bool quiet = false) {
        if (!result) app.log(editor_.manifest.id, "error: " + result.error());
        flushLog(app);
        if (!result && !quiet) app.showMessage(tr("Editor error"), result.error());
        else if (!result) app.toast(result.error(), true);
    }

    void edit(App& app, const UiNode& node, UiValue value) {
        pending_ = [this, &app, node, value] { report(app, session_->setValue(node, value)); };
    }

    static std::string lower(std::string text) {
        std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    bool matchesSearch(const UiNode& node) const {
        if (search_.empty()) return true;
        std::string text = node.label + " " + node.display + " " + st::uiValueToString(node.value);
        if (const auto selected = node.selectedOption()) text += " " + node.options[*selected].label;
        if (lower(text).find(search_) != std::string::npos) return true;
        return std::ranges::any_of(node.children, [this](const UiNode& child) { return matchesSearch(child); });
    }

    void drawNodes(App& app, const std::vector<UiNode>& nodes, bool skipLinks) {
        for (const auto& node : nodes) {
            if (skipLinks && node.kind == WidgetKind::PageLink) continue;
            if (!matchesSearch(node)) continue;
            ImGui::PushID(node.id.c_str());
            drawNode(app, node);
            ImGui::PopID();
        }
    }

    void trackFocus(const UiNode& node, const ui::RowResult& result) {
        if (!result.focused) return;
        if (result.id) lastFieldFocus_[session_->currentPage().id] = result.id;
        fieldsFocused_ = true;
        focusedHelp_ = node.help;
        if ((node.kind == WidgetKind::Integer || node.kind == WidgetKind::Float) && node.editable() && (node.min || node.max)) {
            const std::string range = trf("Range {} to {}", node.min ? formatBound(node, *node.min) : "-",
                                          node.max ? formatBound(node, *node.max) : "-");
            focusedHelp_ = focusedHelp_.empty() ? range : focusedHelp_ + "  \xC2\xB7  " + range;
        }
        focusedHasActions_ = !node.actions.empty() || node.editable();
        if (focusedHasActions_ && ui::pressed(ui::Button::Y)) {
            actionNode_ = node;
            ImGui::OpenPopup("##actions");
        }
    }

    // The actions Y opens, shown after the label with the button that opens them.
    static std::string actionChips(const App& app, const UiNode& node) {
        std::string chips = app.buttonGlyph("Y") + " ";
        for (std::size_t i = 0; i < node.actions.size(); ++i) chips += (i ? " / " : "") + node.actions[i].label;
        return chips;
    }

    void drawNode(App& app, const UiNode& node) {
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const std::string label = node.label + (node.actions.empty() ? "" : "   " + actionChips(app, node));
        switch (node.kind) {
        case WidgetKind::Integer:
        case WidgetKind::Float: {
            const bool editable = node.editable();
            const auto result = ui::row("##n", label, editable ? ui::stepper(formatNumber(node)) : formatNumber(node),
                                        session_->changed(node) ? ui::color::Modified : editable ? ui::color::Text : ui::color::TextDim);
            trackFocus(node, result);
            if (!editable) break;
            if (const int step = ui::horizontalInput(result.id, result.focused)) {
                if (const auto* integer = std::get_if<std::int64_t>(&node.value)) {
                    const auto next = stepInteger(node, *integer, step);
                    if (next != *integer) edit(app, node, UiValue(next));
                } else {
                    const double current = std::holds_alternative<double>(node.value) ? std::get<double>(node.value) : 0.0;
                    double next = current + step * node.step;
                    if (node.min) next = std::max(next, *node.min);
                    if (node.max) next = std::min(next, *node.max);
                    if (next != current)
                        edit(app, node, node.kind == WidgetKind::Integer ? UiValue(static_cast<std::int64_t>(std::llround(next))) : UiValue(next));
                }
            }
            if (result.activated) promptValue(app, node, [this, node](App& app, UiValue value) { edit(app, node, std::move(value)); });
            break;
        }
        case WidgetKind::Text: {
            const auto text = st::uiValueToString(node.value);
            const auto result = ui::row("##t", label, text.empty() ? tr("(empty)") : text,
                                        session_->changed(node) ? ui::color::Modified : ui::color::TextDim);
            trackFocus(node, result);
            if (result.activated && !node.editable()) app.toast(tr("Read only"));
            if (result.activated && node.editable())
                promptValue(app, node, [this, node](App& app, UiValue value) { edit(app, node, std::move(value)); });
            break;
        }
        case WidgetKind::Toggle: {
            const auto result = ui::row("##g", label);
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), node.toggleState());
            trackFocus(node, result);
            if (result.activated && node.editable()) edit(app, node, node.toggleState() ? node.offValue : node.onValue);
            break;
        }
        case WidgetKind::Choice: {
            const auto selected = ImGui::IsRectVisible(ImVec2(width, ui::rowHeight())) ? node.selectedOption() : std::nullopt;
            const std::string value = selected ? node.options[*selected].label : trf("Unknown ({})", st::uiValueToString(node.value));
            const auto result = ui::row("##c", label, value + "  " + ui::dropMark(),
                                        session_->changed(node) ? ui::color::Modified : selected ? ui::color::Text : ui::color::Warning);
            trackFocus(node, result);
            if (result.activated && node.editable()) {
                choiceNode_ = node;
                choiceFilter_.clear();
                ImGui::OpenPopup("##choice");
            }
            break;
        }
        case WidgetKind::Segmented: drawSegmented(app, node, start, width); break;
        case WidgetKind::Flags: {
            std::size_t count = 0;
            for (std::size_t i = 0; i < node.options.size(); ++i) count += node.flagSet(i);
            const auto result = ui::row("##f", label, trf("{} of {}", count, node.options.size()) + "  " + ui::dropMark(),
                                        session_->changed(node) ? ui::color::Modified : ui::color::TextDim);
            trackFocus(node, result);
            if (result.activated && node.editable()) {
                choiceNode_ = node;
                ImGui::OpenPopup("##flags");
            }
            break;
        }
        case WidgetKind::List: drawList(app, node, label); break;
        case WidgetKind::Button: {
            const auto result = ui::row("##b", label, "", ui::color::Accent);
            ImGui::GetWindowDrawList()->AddText(ImVec2(start.x + width - ImGui::GetFontSize() * 1.5f, start.y + (ui::rowHeight() - ImGui::GetFontSize()) * 0.5f),
                                                ui::color::Accent, ui::glyph("\xE2\x96\xB6", ">"));
            trackFocus(node, result);
            if (result.activated) pending_ = [this, &app, node] { report(app, session_->press(node)); };
            break;
        }
        case WidgetKind::Label: {
            const auto result = ui::row("##l", label, node.display);
            trackFocus(node, result);
            if (result.activated) app.toast(tr("Read only"));
            break;
        }
        case WidgetKind::Note: ui::dimText(node.label); break;
        case WidgetKind::Warning: ui::wrappedText(node.label, ui::color::Warning); break;
        case WidgetKind::Separator: ImGui::Separator(); break;
        case WidgetKind::Image: {
            if (!node.label.empty()) ui::dimText(node.label);
            const auto texture = app.textures().get(node.imageKey, node.image);
            if (!texture) {
                ui::dimText(tr("Cannot read this image."));
                break;
            }
            const float maxHeight = ImGui::GetFontSize() * 12;
            const float scale = std::min({width / static_cast<float>(texture.width), maxHeight / static_cast<float>(texture.height), 4.0f});
            ImGui::Image(ImTextureRef(static_cast<ImTextureID>(texture.id)),
                         ImVec2(static_cast<float>(texture.width) * scale, static_cast<float>(texture.height) * scale), ImVec2(0, 0),
                         ImVec2(texture.uMax, texture.vMax));
            break;
        }
        case WidgetKind::PageLink: {
            const auto result = ui::row("##p", label, ui::glyph("\xE2\x80\xBA", ">"), ui::color::Text);
            trackFocus(node, result);
            if (result.activated) {
                const auto id = node.pageId;
                pending_ = [this, &app, id] {
                    report(app, session_->openPage(id));
                    pageChanged_ = true;
                };
            }
            break;
        }
        case WidgetKind::Section: {
            if (!search_.empty()) ImGui::SetNextItemOpen(true);
            // A page of collapsed sections has no rows to take the focus, so headers take it too.
            ui::claimFocus(ImGui::GetID(label.c_str()));
            // At small scales the default padding leaves no room under the baseline.
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                ImVec2(ImGui::GetStyle().FramePadding.x, std::max(ImGui::GetStyle().FramePadding.y, ImGui::GetFontSize() * 0.4f)));
            const bool open = ImGui::CollapsingHeader(label.c_str(), node.collapsed ? 0 : ImGuiTreeNodeFlags_DefaultOpen);
            ImGui::PopStyleVar();
            ui::RowResult header;
            header.id = ImGui::GetItemID();
            header.focused = ImGui::IsItemFocused();
            trackFocus(node, header);
            if (open) {
                const std::string search = search_;
                if (lower(node.label).find(search_) != std::string::npos) search_.clear();
                ImGui::Indent(ImGui::GetFontSize() * 0.6f);
                drawNodes(app, node.children, false);
                ImGui::Unindent(ImGui::GetFontSize() * 0.6f);
                search_ = search;
            }
            break;
        }
        case WidgetKind::Popup: {
            const auto result = ui::row("##o", label, ui::glyph("\xE2\x80\xA6", "..."));
            trackFocus(node, result);
            if (result.activated) ImGui::OpenPopup("##nodepopup");
            ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            ImGui::SetNextWindowSize(ImVec2(ImGui::GetIO().DisplaySize.x * 0.6f, ImGui::GetIO().DisplaySize.y * 0.7f));
            if (ImGui::BeginPopupModal("##nodepopup", nullptr, ImGuiWindowFlags_NoTitleBar)) {
                ui::sectionTitle(node.label);
                ImGui::BeginChild("##popupbody", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_NavFlattened);
                drawNodes(app, node.children, false);
                ImGui::EndChild();
                if (ImGui::Button(trc("Close")) || ui::pressed(ui::Button::B)) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
            break;
        }
        }

        if (actionNode_ && actionNode_->id == node.id) drawActionsPopup(app);
        if (choiceNode_ && choiceNode_->id == node.id) {
            drawChoicePopup(app);
            drawFlagsPopup(app);
        }
    }

    void promptValue(App& app, const UiNode& node, std::function<void(App&, UiValue)> onValue) {
        if (node.kind == WidgetKind::Text) {
            app.promptText({node.label, st::uiValueToString(node.value), TextKind::Text, node.maxLength},
                           [onValue](App& app, std::string text) { onValue(app, std::move(text)); });
            return;
        }
        std::string range;
        if (node.min && node.max) range = trf(" ({} to {})", formatBound(node, *node.min), formatBound(node, *node.max));
        app.promptText({node.label + range, formatNumber(node), node.hex ? TextKind::Hex : TextKind::Number, 32},
                       [node, onValue](App& app, std::string text) {
                           if (node.hex && !text.starts_with("0x") && !text.starts_with("0X")) text = "0x" + text;
                           auto value = parseNumber(node, text);
                           if (!value) return app.toast(tr("Not a valid number"), true);
                           onValue(app, *value);
                       });
    }

    // One list item as a widget of its own, to format and prompt like one.
    static UiNode listItem(const UiNode& node, std::optional<std::size_t> index) {
        UiNode item;
        item.kind = node.itemKind;
        item.label = node.label;
        item.min = node.min;
        item.max = node.max;
        item.hex = node.hex;
        item.maxLength = node.maxLength;
        if (index && *index < node.items().size()) item.value = st::toValue(node.items()[*index]);
        return item;
    }

    void drawList(App& app, const UiNode& node, const std::string& label) {
        const auto& items = node.items();
        const bool editable = node.editable();
        const bool full = node.maxItems && items.size() >= node.maxItems;
        const std::string count = node.maxItems ? std::format("{} / {}", items.size(), node.maxItems) : std::to_string(items.size());
        const auto header = ui::row("##list", label, editable && !full ? count + "   + " + tr("Add") : count,
                                    session_->changed(node) ? ui::color::Modified : editable ? ui::color::Accent : ui::color::TextDim);
        trackFocus(node, header);
        bool openPicker = false, openMenu = false;
        const auto change = [&](std::optional<std::size_t> index) {
            listNode_ = node.id;
            listIndex_ = index;
            choiceFilter_.clear();
            if (node.options.empty()) promptItem(app, node, index);
            else openPicker = true;
        };
        if (header.activated) {
            if (!editable) app.toast(tr("Read only"));
            else if (full) app.toast(tr("The list is full"));
            else change(std::nullopt);
        }

        const float indent = ImGui::GetFontSize() * 1.2f;
        ImGui::Indent(indent);
        for (std::size_t i = 0; i < items.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            std::string name, detail;
            auto color = ui::color::TextDim;
            if (ImGui::IsRectVisible(ImVec2(ImGui::GetContentRegionAvail().x, ui::rowHeight()))) {
                const auto item = listItem(node, i);
                const auto text = formatNumber(item);
                const auto* option = node.optionFor(item.value);
                name = option ? option->label : node.options.empty() ? text : trf("Unknown ({})", text);
                detail = node.options.empty() ? std::format("#{}", i + 1) : text;
                if (!option && !node.options.empty() && !node.custom) color = ui::color::Warning;
            }
            const auto result = ui::row("##item", name, detail, color);
            if (result.focused) {
                lastFieldFocus_[session_->currentPage().id] = result.id;
                fieldsFocused_ = true;
                focusedHelp_ = node.help;
                focusedHasActions_ = editable || !node.actions.empty();
                if (focusedHasActions_ && ui::pressed(ui::Button::Y)) {
                    listNode_ = node.id;
                    listIndex_ = i;
                    openMenu = true;
                }
            }
            if (result.activated) {
                if (editable) change(i);
                else app.toast(tr("Read only"));
            }
            ImGui::PopID();
        }
        ImGui::Unindent(indent);

        if (openPicker) ImGui::OpenPopup("##listpicker");
        if (openMenu) ImGui::OpenPopup("##listmenu");
        if (listNode_ != node.id) return;
        drawListPicker(app, node);
        drawListMenu(app, node, header.id);
    }

    void promptItem(App& app, const UiNode& node, std::optional<std::size_t> index) {
        promptValue(app, listItem(node, index), [this, node, index](App& app, UiValue value) { storeItem(app, node, index, std::move(value)); });
    }

    void storeItem(App& app, const UiNode& node, std::optional<std::size_t> index, UiValue value) {
        pending_ = [this, &app, node, index, value = std::move(value)] {
            report(app, index ? session_->setItem(node, *index, value) : session_->addItem(node, value));
        };
    }

    void drawListPicker(App& app, const UiNode& node) {
        if (!beginPicker("##listpicker")) return;
        const auto index = listIndex_;
        const bool adding = !index;
        const auto& items = node.items();
        ui::sectionTitle(adding ? trf("Add to {}", node.label) : node.label);
        if (node.custom && ui::row("##custom", tr("Other value..."), "", ui::color::Accent).activated) {
            ImGui::CloseCurrentPopup();
            promptItem(app, node, index);
        }
        const auto* selected = adding ? nullptr : node.optionFor(listItem(node, index).value);
        const auto taken = [&](const UiValue& value) {
            return node.unique && std::ranges::any_of(items, [&](const st::UiScalar& item) { return st::toValue(item) == value; });
        };
        drawOptions(app, node, selected, taken, [&](const st::UiOption& option) {
            if (&option != selected) {
                if (taken(option.value)) return app.toast(tr("Already in the list"));
                storeItem(app, node, index, option.value);
            }
            // Stays open, several values are often added in a row.
            const bool full = node.maxItems && items.size() + 1 >= node.maxItems;
            if (!adding || full) ImGui::CloseCurrentPopup();
        });
        ImGui::EndPopup();
    }

    // Rows take the width there is, so the title alone would set it.
    static void limitMenuSize() {
        const ImVec2 most = ImGui::GetIO().DisplaySize * 0.8f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(ImGui::GetFontSize() * 16, most.x), 0), most);
    }

    void drawListMenu(App& app, const UiNode& node, ImGuiID headerId) {
        limitMenuSize();
        if (!ImGui::BeginPopup("##listmenu")) return;
        const auto index = listIndex_.value_or(0);
        if (index >= node.items().size()) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        const auto item = listItem(node, index);
        const auto* option = node.optionFor(item.value);
        ui::sectionTitle(option ? option->label : formatNumber(item));
        if (node.editable() && ui::row("##remove", tr("Remove")).activated) {
            pending_ = [this, &app, node, index] { report(app, session_->removeItem(node, index)); };
            if (index + 1 == node.items().size()) ui::restoreFocus(headerId);
            ImGui::CloseCurrentPopup();
        }
        drawUndoRows(app);
        drawActionRows(app, node);
        ImGui::EndPopup();
    }

    void drawSegmented(App& app, const UiNode& node, ImVec2 start, float width) {
        const std::string label = node.label + (node.actions.empty() ? "" : "   " + actionChips(app, node));
        const auto result = ui::row("##s", label);
        trackFocus(node, result);
        if (!result.visible && !result.focused) return;
        const int step = node.editable() ? ui::horizontalInput(result.id, result.focused) : 0;
        const auto selected = node.selectedOption();
        auto* draw = ImGui::GetWindowDrawList();
        const float pad = ImGui::GetFontSize() * 0.5f;
        float x = start.x + width - pad;
        const float height = ImGui::GetFontSize() * 1.5f;
        const float y = start.y + (ui::rowHeight() - height) * 0.5f;
        for (std::size_t i = node.options.size(); i-- > 0;) {
            const auto& text = node.options[i].label;
            const float segment = ImGui::CalcTextSize(text.c_str()).x + pad * 2;
            x -= segment;
            const bool active = selected && *selected == i;
            draw->AddRectFilled(ImVec2(x, y), ImVec2(x + segment - 2, y + height), active ? ui::color::Accent : IM_COL32(60, 66, 80, 255), 5);
            draw->AddText(ImVec2(x + pad, y + (height - ImGui::GetFontSize()) * 0.5f), active ? IM_COL32(15, 20, 25, 255) : ui::color::Text,
                          text.c_str());
        }
        if (!node.editable() || node.options.empty()) return;
        const std::size_t count = node.options.size();
        const std::size_t current = selected.value_or(0);
        std::optional<std::size_t> next;
        if (result.activated) next = (current + 1) % count;
        if (step > 0) next = std::min(current + 1, count - 1);
        if (step < 0) next = current == 0 ? 0 : current - 1;
        if (next && (*next != current || !selected)) edit(app, node, node.options[*next].value);
    }

    static bool beginPicker(const char* id) {
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 22, ImGui::GetIO().DisplaySize.y * 0.75f));
        return ImGui::BeginPopup(id);
    }

    void drawChoicePopup(App& app) {
        if (!beginPicker("##choice")) return;
        const auto& node = *choiceNode_;
        ui::sectionTitle(node.label);
        drawOptions(app, node, node.optionFor(node.value), [](const UiValue&) { return false; }, [&](const st::UiOption& option) {
            edit(app, node, option.value);
            ImGui::CloseCurrentPopup();
        });
        ImGui::EndPopup();
    }

    // Picking an option does not close the popup by itself.
    template <typename Taken, typename Pick>
    void drawOptions(App& app, const UiNode& node, const st::UiOption* selected, Taken taken, Pick pick) {
        if (node.options.size() > 12) {
            if (ui::row("##filter", choiceFilter_.empty() ? tr("Search...") : trf("Search: {}", choiceFilter_), "", ui::color::Accent).activated ||
                ui::pressed(ui::Button::X))
                app.promptText({trf("Search {}", node.label), choiceFilter_, TextKind::Text, 64},
                               [this](App&, std::string text) { choiceFilter_ = std::move(text); });
        }
        ImGui::BeginChild("##options", ImVec2(0, 0), ImGuiChildFlags_NavFlattened);
        ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
        const st::UiOption* picked = nullptr;
        const auto filter = lower(choiceFilter_);
        for (std::size_t i = 0; i < node.options.size(); ++i) {
            const auto& option = node.options[i];
            if (!filter.empty() && lower(option.label).find(filter) == std::string::npos) continue;
            ImGui::PushID(static_cast<int>(i));
            const bool isSelected = selected == &option;
            const bool inList = !isSelected && ImGui::IsRectVisible(ImVec2(1, ui::rowHeight())) && taken(option.value);
            const auto result = ui::row("##opt", option.label, inList ? tr("added") : st::uiValueToString(option.value),
                                        inList ? ui::color::Accent : ui::color::TextDim, isSelected);
            if (isSelected && ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus(), ImGui::SetScrollHereY(0.5f);
            if (result.activated) picked = &option;
            ImGui::PopID();
        }
        ImGui::PopItemFlag();
        ImGui::EndChild();
        if (picked) pick(*picked);
    }

    void drawFlagsPopup(App& app) {
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 22, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x * 0.8f, ImGui::GetIO().DisplaySize.y * 0.8f));
        if (!ImGui::BeginPopup("##flags")) return;
        const auto& node = *choiceNode_;
        ui::sectionTitle(node.label);
        // Rows are selectables, which close their popup by default; toggling a flag keeps the list open.
        ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
        for (std::size_t i = 0; i < node.options.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            const bool on = node.flagSet(i);
            if (ui::row("##flag", node.options[i].label).activated)
                pending_ = [this, &app, node, i, on] {
                    report(app, session_->setFlag(node, i, !on));
                    refreshChoiceNode();
                };
            ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), on);
            ImGui::PopID();
        }
        ImGui::PopItemFlag();
        ImGui::EndPopup();
    }

    void drawActionsPopup(App& app) {
        limitMenuSize();
        if (!ImGui::BeginPopup("##actions")) return;
        const auto node = *actionNode_;
        ui::sectionTitle(node.label);
        drawUndoRows(app);
        drawActionRows(app, node);
        ImGui::EndPopup();
    }

    void drawActionRows(App& app, const UiNode& node) {
        for (std::size_t i = 0; i < node.actions.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ui::row("##action", node.actions[i].label).activated) {
                pending_ = [this, &app, node, i] { report(app, session_->runAction(node, i)); };
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        if (node.editable()) {
            if (ui::row("##reset", tr("Reset to loaded value"), session_->changed(node) ? tr("changed") : "", ui::color::Modified).activated) {
                pending_ = [this, &app, node] { report(app, session_->reset(node)); };
                ImGui::CloseCurrentPopup();
            }
        }
    }

    // Old 3DS/2DS have no ZL/ZR, so undo and redo are also menu rows.
    void drawUndoRows(App& app) {
        if (ui::row("##undo", tr("Undo")).activated) {
            pending_ = [this, &app] { report(app, session_->undo(), true); };
            ImGui::CloseCurrentPopup();
        }
        if (ui::row("##redo", tr("Redo")).activated) {
            pending_ = [this, &app] { report(app, session_->redo(), true); };
            ImGui::CloseCurrentPopup();
        }
    }

    void drawEditMenu(App& app) {
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 18, 0));
        if (!ImGui::BeginPopup("##editmenu")) return;
        drawUndoRows(app);
        if (ui::row("##search", tr("Search")).activated) {
            ImGui::CloseCurrentPopup();
            openSearch(app);
        }
        if (ui::row("##log", tr("Log")).activated) {
            ImGui::CloseCurrentPopup();
            showLog_ = true;
        }
        if (ui::row("##write", tr("Write")).activated) {
            ImGui::CloseCurrentPopup();
            openReview(app);
        }
        if (ui::pressed(ui::Button::B)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    void openReview(App& app) {
        if (document_->changesSinceLoad().empty()) {
            app.toast(tr("No changes to write"));
            return;
        }
        reviewing_ = true;
        reviewFields_ = session_->fieldChanges();
    }

    void openSearch(App& app) {
        app.promptText({tr("Search this page"), search_, TextKind::Text, 64}, [this](App&, std::string text) {
            search_ = lower(std::move(text));
            pageChanged_ = true;
        });
    }

    void refreshChoiceNode() {
        if (!choiceNode_) return;
        std::function<const UiNode*(const std::vector<UiNode>&)> find = [&](const std::vector<UiNode>& nodes) -> const UiNode* {
            for (const auto& node : nodes) {
                if (node.id == choiceNode_->id) return &node;
                if (auto* child = find(node.children)) return child;
            }
            return nullptr;
        };
        if (auto* fresh = find(session_->currentPage().nodes)) choiceNode_ = *fresh;
    }

    void drawStatusLine(App& app) {
        if (!focusedHelp_.empty()) {
            auto* draw = ImGui::GetForegroundDrawList();
            const ImVec2 at = app.footerTextPosition();
            const float room = app.footerTextRoom() - ImGui::GetFontSize() * 0.5f;
            if (room >= ImGui::GetFontSize() * 8.0f) {
                ui::drawScrollingText(draw, focusedHelp_, at, room, at.y - ImGui::GetFontSize() * 0.3f, at.y + ImGui::GetFontSize() * 1.3f,
                                      ui::color::TextDim, true);
            } else {
                // Small screens: own line above the footer.
                const float line = ImGui::GetFontSize() * 1.4f;
                const float top = at.y - line - ImGui::GetFontSize() * 0.4f;
                const float width = ImGui::GetIO().DisplaySize.x - at.x * 2;
                draw->AddRectFilled(ImVec2(at.x - 4, top), ImVec2(at.x + width + 4, top + line), IM_COL32(30, 33, 40, 240), 4);
                ui::drawScrollingText(draw, focusedHelp_, ImVec2(at.x, top + (line - ImGui::GetFontSize()) * 0.5f), width, top, top + line,
                                      ui::color::TextDim, true);
            }
        }
    }

    void flushLog(App& app) {
        if (!host_) return;
        const auto& entries = host_->log();
        for (; loggedEntries_ < entries.size(); ++loggedEntries_) {
            const auto& entry = entries[loggedEntries_];
            app.log(editor_.manifest.id, (entry.level == st::LogEntry::Level::Warning ? "warning: " : "") + entry.message);
        }
    }

    void drawLog(App& app) {
        flushLog(app);
        if (showLog_) {
            ImGui::OpenPopup("##log");
            showLog_ = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetIO().DisplaySize.x * 0.7f, ImGui::GetIO().DisplaySize.y * 0.6f));
        if (!ImGui::BeginPopup("##log")) return;
        ui::sectionTitle(tr("Editor log"));
        ui::dimText(trf("Also written to {}", st::pathToUtf8(app.logPath())));
        if (host_->log().empty()) ui::dimText(tr("No output."));
        for (const auto& entry : host_->log())
            ui::wrappedText(entry.message, entry.level == st::LogEntry::Level::Warning ? ui::color::Warning : ui::color::Text);
        ImGui::EndPopup();
    }

    void write(App& app, bool closeAfter) {
        // The editor did not recognize this save: its offsets may be wrong for it, so writing needs a second yes.
        if (detectWarning_ && !writeConfirmed_) {
            app.confirm(tr("Save not recognized"),
                        tr("This editor did not recognize the save. Writing may damage it. A backup is made first if backups are on."),
                        tr("Write anyway"), [this, closeAfter, alive = std::weak_ptr<bool>(alive_)](App& app) {
                            if (alive.expired()) return;
                            writeConfirmed_ = true;
                            write(app, closeAfter);
                        },
                        true);
            return;
        }
        if (auto prepared = host_->beforeSave(); !prepared) {
            app.showMessage(tr("Editor could not prepare the save"), prepared.error());
            return;
        }
        writeSaveAsync(app, target_, *document_, "before edit: " + editor_.manifest.name, [this, closeAfter](App& app) {
            document_->markSaved();
            session_->markSaved();
            if (closeAfter) {
                app.pop();
                return;
            }
            report(app, session_->rebuild());
        });
    }

    enum class Stage { Start, Reading, Script, Ready };

    SaveTarget target_;
    st::InstalledEditorInfo editor_;
    st::ScriptContext context_;
    Stage stage_ = Stage::Start;
    int scriptFrames_ = 0;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);  // finishers check it after the screen may be gone
    std::unique_ptr<st::Document> document_;
    std::unique_ptr<st::ScriptHost> host_;
    std::unique_ptr<st::EditorSession> session_;
    std::string error_;
    bool detectWarning_ = false;
    bool writeConfirmed_ = false;
    std::string detectReason_;
    std::string saveVersionWarning_;
    std::size_t loggedEntries_ = 0;
    bool errorLogged_ = false;
    bool reviewing_ = false;
    bool closing_ = false;
    std::vector<st::FieldChange> reviewFields_;
    bool showLog_ = false;
    bool pageChanged_ = false;
    bool previewed_ = false;
    std::optional<std::string> previewId_;  // sidebar page under the focus, not opened yet
    double previewSince_ = 0;
    std::string focusedHelp_;
    bool focusedHasActions_ = false;
    bool focusSidebar_ = false;
    bool focusContent_ = false;
    bool canLeaveFields_ = false;
    bool sidebarHadFocus_ = false;
    bool fieldsFocused_ = false;
    bool fieldsHadFocus_ = false;
    std::map<std::string, ImGuiID> lastFieldFocus_;
    std::optional<UiNode> choiceNode_;
    std::optional<UiNode> actionNode_;
    std::string choiceFilter_;
    std::string listNode_;                  // list whose menu or picker is open
    std::optional<std::size_t> listIndex_;  // none when adding
    std::string search_;
    std::function<void()> pending_;
};

}

std::unique_ptr<Screen> makeEditorScreen(App& app, const st::SaveInfo& save, const st::InstalledEditorInfo& editor) {
    return std::make_unique<EditorScreen>(app, save, editor);
}

}
