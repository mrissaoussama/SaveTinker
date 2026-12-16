#pragma once

#include <expected>
#include <functional>
#include <string>

#include "app.hpp"
#include "savetinker/document.hpp"
#include "savetinker/editor_session.hpp"

namespace app {

struct SaveTarget {
    st::SaveInfo save;
    std::string titleName;
    bool backedUp = false;
};

std::expected<st::Document, std::string> loadSave(App& app, const st::SaveInfo& save);

// Safe to call from a worker: it reads no settings and changes no app state. `backup` makes a backup first
// (pruned to `keep`). Returns whether a backup was made.
std::expected<bool, std::string> writeSave(App& app, const SaveTarget& target, const st::Document& document, const std::string& reason,
                                           bool backup, std::size_t keep);

// writeSave as a background task. `onDone` runs on the main thread after a successful write.
// `reason` is stored untranslated (see backupReasonLabel).
void writeSaveAsync(App& app, SaveTarget& target, const st::Document& document, std::string reason, std::function<void(App&)> onDone);

// Display text for a stored backup reason.
std::string backupReasonLabel(const st::BackupRecord& record);
// "2026-12-16T17:18:39Z" as local time, "2026-12-16 18:18". Unchanged when it does not parse.
std::string localTime(const std::string& utc);
// A backup in lists: its name, or the time and reason.
std::string backupLabel(const st::BackupRecord& record);

// `fields`: values edited on screen; byte counts cover the rest. With `onDiscard` it is the
// unsaved-changes prompt on leaving: write and close, close without writing, or stay.
bool drawReviewChanges(App& app, const st::Document& document, const std::function<void()>& onConfirm,
                       const std::vector<st::FieldChange>& fields = {}, const std::function<void()>& onDiscard = {});

}
