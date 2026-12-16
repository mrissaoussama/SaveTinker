#include "save_flow.hpp"

#include <algorithm>
#include <chrono>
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
    for (const std::string_view prefix : {"before edit: ", "before edit with "})
        if (reason.starts_with(prefix)) return trf("Before edit: {}", reason.substr(prefix.size()));
    return reason;  // older records stored translated text
}

bool drawReviewChanges(App& app, const st::Document& document, const std::function<void()>& onConfirm,
                       const std::vector<st::FieldChange>& fields, const std::function<void()>& onDiscard) {
    bool open = true;
    const bool closing = static_cast<bool>(onDiscard);
    const char* popupId = closing ? trc("Unsaved changes") : trc("Review changes");
    ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    // On 3DS 30 x 20 lines is more than the screen; keep the buttons on it.
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2(std::min(ImGui::GetFontSize() * 30, display.x * 0.94f), std::min(ImGui::GetFontSize() * 20, display.y * 0.9f)));
    if (!ImGui::IsPopupOpen(popupId)) ImGui::OpenPopup(popupId);
    if (ImGui::BeginPopupModal(popupId, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        const auto ranges = document.changesSinceLoad();
        std::map<std::string, std::pair<std::size_t, std::size_t>> perFile;
        for (const auto& range : ranges) {
            perFile[range.file].first += 1;
            perFile[range.file].second += range.length;
        }
        // Flattened so the d-pad walks the list and scrolls it, as in the other screens.
        ImGui::BeginChild("##changes", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 1.4f), ImGuiChildFlags_NavFlattened);
        if (closing) ui::wrappedText(tr("Edits not written yet."), ui::color::Warning);
        if (ranges.empty()) {
            ui::dimText(tr("No changes."));
        }
        if (!fields.empty()) {
            ui::sectionTitle(tr("Values"));
            for (const auto& field : fields) {
                const std::string label = field.where.empty() ? field.label : field.where + " > " + field.label;
                ImGui::PushID(field.id.c_str());
                ui::row("##field", label, field.before + "  " + ui::glyph("\xE2\x86\x92", "->") + "  " + field.after, ui::color::Modified);
                ImGui::PopID();
            }
            if (!perFile.empty()) ui::sectionTitle(tr("Files"));
        }
        for (const auto& [file, totals] : perFile) {
            ImGui::TextUnformatted(file.c_str());
            ImGui::SameLine();
            const std::string bytes = totals.second == 1 ? tr("1 byte") : trf("{} bytes", totals.second);
            const std::string places = totals.first == 1 ? tr("1 place") : trf("{} places", totals.first);
            ui::dimText(trf("{} in {}", bytes, places));
        }
        const auto labels = document.appliedLabels();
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
        if (!app.settings().autoBackup) {
            ImGui::Spacing();
            ui::wrappedText(tr("Automatic backups are off."), ui::color::Warning);
        }
        ui::wrapNavigation();
        ImGui::EndChild();

        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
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
