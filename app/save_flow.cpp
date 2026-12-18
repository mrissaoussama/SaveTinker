#include "save_flow.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <format>
#include <map>

#include "i18n.hpp"
#include "ui.hpp"

namespace app {

std::expected<st::Document, std::string> loadSave(App& app, const st::SaveInfo& save) {
    auto mount = app.platform().mount(save);
    if (!mount) return std::unexpected(mount.error());
    try {
        return st::loadDocument(**mount, [&platform = app.platform(), save] { return platform.mount(save); });
    } catch (const std::exception& error) {
        return std::unexpected(trf("Cannot read the save: {}", error.what()));
    }
}

std::expected<bool, std::string> writeSave(App& app, const SaveTarget& target, const st::Document& document, const std::string& reason,
                                           bool backup, std::size_t keep) {
    const auto started = std::chrono::steady_clock::now();
    auto seconds = [&started] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    auto mount = app.platform().mount(target.save);
    if (!mount) return std::unexpected(mount.error());
    const double mounted = seconds();
    if (backup) {
        // The backup goes to the SD card / data folder; the save itself may live elsewhere.
        std::uintmax_t needed = 0;
        for (const auto& name : document.fileNames()) needed += document.fileSize(name);
        std::error_code spaceError;
        const auto space = std::filesystem::space(app.platform().dataRoot(), spaceError);
        if (!spaceError && space.available < needed + (1u << 20))
            return std::unexpected(trf("Not enough space: {} needed, {} free.", ui::formatSize(needed), ui::formatSize(space.available)));
        auto record = app.backups().create(**mount, target.save, target.titleName, reason);
        if (!record) return std::unexpected(trf("Backup failed, nothing written: {}", record.error()));
        app.backups().prune(target.save.titleId, target.save.slotName(), keep, record->directory);
    }
    const double backedUp = seconds();
    try {
        st::storeDocument(document, **mount);
    } catch (const std::exception& error) {
        return std::unexpected(trf("Write failed: {}", error.what()));
    }
    app.log("write", std::format("{}: mount {:.2f}s, backup {:.2f}s, write {:.2f}s", target.save.titleId, mounted,
                                 backedUp - mounted, seconds() - backedUp));
    return backup;
}

void writeSaveAsync(App& app, SaveTarget& target, const st::Document& document, std::string reason, std::function<void(App&)> onDone) {
    const bool backup = app.settings().autoBackup && !target.backedUp;
    const auto keep = static_cast<std::size_t>(std::max(1, app.settings().backupsToKeep));
    app.runTask(tr("Writing save"), [&app, target, &document, reason = std::move(reason), backup, keep,
                                     onDone = std::move(onDone), &targetRef = target](Progress&) -> std::function<void(App&)> {
        auto written = writeSave(app, target, document, reason, backup, keep);
        if (!written) {
            return [error = written.error()](App& app) { app.showMessage(tr("Save not written"), error); };
        }
        return [onDone, backedUp = *written, &targetRef](App& app) {
            if (backedUp) targetRef.backedUp = true;
            // The game list does not change, and a rescan takes seconds on 3DS.
            app.toast(tr("Save written"));
            if (onDone) onDone(app);
        };
    });
}

std::string backupReasonLabel(const st::BackupRecord& record) {
    const auto& reason = record.reason;
    if (reason.empty()) {
        switch (record.kind) {
        case st::BackupKind::Manual: return tr("Manual");
        case st::BackupKind::Restore: return tr("Before restore");
        case st::BackupKind::Import: return tr("Before import");
        case st::BackupKind::Auto: return {};
        }
    }
    if (reason == "manual") return tr("Manual");
    if (reason == "before restore") return tr("Before restore");
    if (reason == "before import") return tr("Before import");
    if (reason == "before hex edit") return tr("Before hex edit");
    if (reason == "before ftp") return tr("Before FTP");
    if (reason == "before reset") return tr("Before reset");
    for (const std::string_view prefix : {"before edit: ", "before edit with "})
        if (reason.starts_with(prefix)) return trf("Before edit: {}", reason.substr(prefix.size()));
    return reason;  // older records stored translated text
}

std::string localTime(const std::string& utc) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (std::sscanf(utc.c_str(), "%d-%d-%dT%d:%d:%dZ", &year, &month, &day, &hour, &minute, &second) != 6) return utc;
    const auto date = std::chrono::year_month_day(std::chrono::year(year), std::chrono::month(static_cast<unsigned>(month)),
                                                  std::chrono::day(static_cast<unsigned>(day)));
    if (!date.ok()) return utc;
    const auto time = std::chrono::sys_days(date) + std::chrono::hours(hour) + std::chrono::minutes(minute) + std::chrono::seconds(second);
    const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0) return utc;
#else
    if (!localtime_r(&seconds, &local)) return utc;
#endif
    char text[32];
    return std::strftime(text, sizeof text, "%Y-%m-%d %H:%M", &local) ? std::string(text) : utc;
}

std::string backupLabel(const st::BackupRecord& record) {
    const std::string when = localTime(record.createdAt);
    if (!record.name.empty()) return record.name + "   " + when;
    const std::string reason = backupReasonLabel(record);
    return reason.empty() ? when : when + "   " + reason;
}

bool drawReviewChanges(App& app, const st::Document& document, const std::function<void()>& onConfirm,
                       const std::vector<st::FieldChange>& fields, const std::function<void()>& onDiscard) {
    bool open = true;
    const bool closing = static_cast<bool>(onDiscard);
    const char* popupId = closing ? trc("Unsaved changes") : trc("Review changes");
    ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    // Sized to its content, but never off the screen (3DS): the list scrolls instead.
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float width = std::min(ImGui::GetFontSize() * 30, display.x * 0.94f);
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    // Nothing edits the save while this is open.
    static std::vector<st::ChangedRange> ranges;
    static std::vector<std::string> labels;
    if (!ImGui::IsPopupOpen(popupId)) {
        ranges = document.changesSinceLoad();
        labels = document.appliedLabels();
        ImGui::OpenPopup(popupId);
    }
    if (ImGui::BeginPopupModal(popupId, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize)) {
        std::map<std::string, std::pair<std::size_t, std::size_t>> perFile;
        for (const auto& range : ranges) {
            perFile[range.file].first += 1;
            perFile[range.file].second += range.length;
        }
        // Values say it all for editor changes; bytes and edit steps are for those who ask.
        bool& showDetails = *ImGui::GetStateStorage()->GetBoolRef(ImGui::GetID("##details"), false);
        const bool details = fields.empty() || showDetails;

        const float listMax = display.y * 0.9f - ImGui::GetFrameHeightWithSpacing() * 3.0f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, std::max(ImGui::GetFontSize() * 3, listMax)));
        // Flattened so the d-pad walks the list and scrolls it, as in the other screens.
        ImGui::BeginChild("##changes", ImVec2(0, 0), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AutoResizeY);
        if (closing && !ranges.empty()) ui::wrappedText(tr("Edits not written yet."), ui::color::Warning);
        if (ranges.empty()) ui::dimText(tr("No changes."));
        for (const auto& field : fields) {
            const std::string label = field.where.empty() ? field.label : field.where + " > " + field.label;
            ImGui::PushID(field.id.c_str());
            ui::row("##field", label, field.before + "  " + ui::glyph("\xE2\x86\x92", "->") + "  " + field.after, ui::color::Modified);
            ImGui::PopID();
        }
        if (!fields.empty() && !ranges.empty() &&
            ui::row("##details", showDetails ? tr("Hide details") : tr("Show details"), ui::dropMark()).activated)
            showDetails = !showDetails;
        if (details && !ranges.empty()) {
            if (!fields.empty()) ui::sectionTitle(tr("Files"));
            for (const auto& [file, totals] : perFile) {
                ImGui::TextUnformatted(file.c_str());
                ImGui::SameLine();
                const std::string bytes = totals.second == 1 ? tr("1 byte") : trf("{} bytes", totals.second);
                const std::string places = totals.first == 1 ? tr("1 place") : trf("{} places", totals.first);
                ui::dimText(trf("{} in {}", bytes, places));
            }
            if (!labels.empty()) {
                ui::sectionTitle(tr("Edits"));
                // Repeated steps on one value (Left pressed five times) show once, with a count.
                for (std::size_t i = 0; i < labels.size();) {
                    std::size_t same = 1;
                    while (i + same < labels.size() && labels[i + same] == labels[i]) ++same;
                    const std::string text = same == 1 ? labels[i] : labels[i] + "  " + ui::glyph("\xC3\x97", "x") + std::to_string(same);
                    ImGui::BulletText("%s", text.c_str());
                    i += same;
                }
            }
        }
        if (!ranges.empty() && !app.settings().autoBackup) {
            ImGui::Spacing();
            ui::wrappedText(tr("Automatic backups are off."), ui::color::Warning);
        }
        ui::wrapNavigation();
        ImGui::EndChild();
        ImGui::Spacing();

        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ranges.empty()) {
            // Nothing differs from the save on disk: there is nothing to write.
            if (ui::primaryButton(closing ? trc("Close") : trc("OK")) || ui::pressed(ui::Button::B)) {
                ImGui::CloseCurrentPopup();
                open = false;
                if (closing) onDiscard();
            }
            ImGui::EndPopup();
            return open;
        }
        if (ui::primaryButton(closing ? trc("Write and close") : trc("Write save"))) {
            ImGui::CloseCurrentPopup();
            open = false;
            onConfirm();
        }
        ImGui::SameLine();
        if (closing && ImGui::Button(trc("Close without writing"))) {
            ImGui::CloseCurrentPopup();
            open = false;
            onDiscard();
        }
        if (closing) ImGui::SameLine();
        if (ImGui::Button(trc("Cancel")) || ui::pressed(ui::Button::B)) {
            ImGui::CloseCurrentPopup();
            open = false;
        }
        ImGui::EndPopup();
    }
    return open;
}

}
