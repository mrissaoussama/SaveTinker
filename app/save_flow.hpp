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

std::expected<void, std::string> writeSave(App& app, SaveTarget& target, const st::Document& document, const std::string& reason);

// Runs writeSave as a background task so the progress popup animates while the save is written.
// `onDone` runs on the main thread after a successful write.
void writeSaveAsync(App& app, SaveTarget& target, const st::Document& document, std::string reason, std::function<void(App&)> onDone);

// `fields` lists the values edited on screen; the byte counts below them cover everything else.
// With `onDiscard`, the popup is the unsaved-changes prompt shown when leaving: write and close, close without
// writing, or stay.
bool drawReviewChanges(App& app, const st::Document& document, const std::function<void()>& onConfirm,
                       const std::vector<st::FieldChange>& fields = {}, const std::function<void()>& onDiscard = {});

}
