#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "qr_scanner.hpp"
#include "savetinker/platform.hpp"
#include "savetinker/script_host.hpp"

namespace app {

enum class TextKind { Text, Number, Hex, Url };

struct TextRequest {
    std::string title;
    std::string initial;
    TextKind kind = TextKind::Text;
    std::size_t maxLength = 0;
};

class System {
public:
    virtual ~System() = default;

    virtual std::unique_ptr<st::Platform> createPlatform() = 0;
    virtual bool loadFonts() = 0;
    virtual void updateInput() {}
    // Runs first on the thread of each background task.
    virtual void enterWorkerThread() {}
    // Called each frame while a background task runs.
    virtual void whileTaskRuns() {}
    // Memory and instruction caps for editor scripts; they run on the UI thread.
    virtual st::ScriptLimits scriptLimits() const { return {}; }
    // Layout of a 720p screen scaled to the display, but never below this.
    virtual float minimumScale() const { return 0.5f; }
    // Row height in lines of text, for the interface size setting (1.0 is Normal).
    virtual float rowLines(float uiScale) const {
        (void)uiScale;
        return 2.3f;
    }
    // Blocking native keyboard. Nothing means unsupported; an empty inner value means cancelled.
    virtual std::optional<std::optional<std::string>> nativeTextInput(const TextRequest&) { return std::nullopt; }
    virtual std::string language() const { return "en"; }
    virtual std::filesystem::path appPath() const = 0;
    // A PEM file of trusted certificates for https, on consoles whose TLS library ships none. Empty: built in.
    virtual std::string caBundle() { return {}; }
    virtual bool hasTouchKeyboard() const { return false; }
    virtual bool usesKeyboard() const { return true; }
    virtual bool acceptsDroppedFiles() const { return false; }
    virtual std::vector<std::string> defaultSaveFolders() const { return {}; }
    // The SD card's root, offered over FTP. Empty where there is none (PC).
    virtual std::filesystem::path sdCardRoot() const { return {}; }
    virtual std::string environmentWarning() const { return {}; }
    // True when the app runs with less memory than the console could give it (album mode on Switch).
    virtual bool limitedMemory() const { return false; }
    // Starts `titleId` so that, with R held, the homebrew menu opens in its place with full memory.
    virtual std::optional<std::string> relaunchWithFullMemory(const std::string&) { return "not needed on this console"; }
    virtual void requestRestart() {}
    // A camera that reads QR codes, or none.
    virtual std::unique_ptr<QrScanner> openQrScanner() { return nullptr; }
    virtual bool hasCamera() const { return false; }
    // The release file this copy updates from (a 3DS installed as a CIA takes the .cia).
    virtual std::string updateAsset(const std::string& standard) const { return standard; }
    // Installs a downloaded, checked update itself instead of replacing appPath(). Empty: not handled here.
    virtual std::optional<std::expected<void, std::string>> installUpdate(st::ByteView) { return std::nullopt; }
    // The system's open dialog. Nothing means unavailable; an empty inner value means cancelled.
    virtual bool hasNativePicker() const { return false; }
    virtual std::optional<std::optional<std::filesystem::path>> pickPath(const std::string&, bool, const std::filesystem::path&) {
        return std::nullopt;
    }
};

std::unique_ptr<System> createSystem(int argc, char** argv);

}
