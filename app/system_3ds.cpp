#include <3ds.h>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <filesystem>
#include <fstream>
#include <imgui.h>
#include <malloc.h>

#include "cacert_pem.h"
#include "ctr_platform.hpp"
#include "system.hpp"
#include "touch_panel_3ds.hpp"

namespace app {

std::unique_ptr<QrScanner> openCtrQrScanner(int priority);

namespace {

constexpr std::size_t kSocketBufferSize = 0x100000;

// Installs a CIA from memory onto the SD card, as FBI does. Replacing the running title is allowed; the new copy
// starts next time.
std::expected<void, std::string> installCia(st::ByteView data) {
    if (const Result rc = amInit(); R_FAILED(rc))
        return std::unexpected(std::format("cannot open the title manager (0x{:08X})", static_cast<std::uint32_t>(rc)));
    struct Close {
        ~Close() { amExit(); }
    } close;
    Handle handle = 0;
    if (const Result rc = AM_StartCiaInstall(MEDIATYPE_SD, &handle); R_FAILED(rc))
        return std::unexpected(std::format("cannot start the install (0x{:08X})", static_cast<std::uint32_t>(rc)));
    constexpr std::size_t kChunk = 0x20000;
    for (std::size_t offset = 0; offset < data.size(); offset += kChunk) {
        const auto size = static_cast<u32>(std::min(kChunk, data.size() - offset));
        u32 written = 0;
        const Result rc = FSFILE_Write(handle, &written, offset, data.data() + offset, size, 0);
        if (R_FAILED(rc) || written != size) {
            AM_CancelCIAInstall(handle);
            return std::unexpected(std::format("the install failed while writing (0x{:08X})", static_cast<std::uint32_t>(rc)));
        }
    }
    if (const Result rc = AM_FinishCiaInstall(handle); R_FAILED(rc))
        return std::unexpected(std::format("the install did not finish (0x{:08X})", static_cast<std::uint32_t>(rc)));
    return {};
}

class CtrSystem : public System {
public:
    explicit CtrSystem(std::filesystem::path appPath) : appPath_(std::move(appPath)) {
        socketBuffer_ = static_cast<u32*>(memalign(0x1000, kSocketBufferSize));
        socketsReady_ = socketBuffer_ && R_SUCCEEDED(socInit(socketBuffer_, kSocketBufferSize));
        cfgReady_ = R_SUCCEEDED(cfguInit());
        if (R_FAILED(svcGetThreadPriority(&mainPriority_, CUR_THREAD_HANDLE))) mainPriority_ = 0x30;
    }

    // The 3DS does not preempt a thread for another of the same priority, so a busy task (TLS, JSON, title
    // scan) would hold the screen until it waits on I/O. One step below the UI thread lets frames through.
    // 400x240: the 720p layout at 0.5 fits about 7 rows; this fits about 10.
    // Normal is about 10 px text, Small 9, Tiny 7.
    float minimumScale() const override { return 0.47f; }

    // Old 3DS apps get about 64 MB in all and a 268 MHz CPU: a script must fail well before the console runs out,
    // and a runaway loop must stop in seconds, not tens of seconds.
    st::ScriptLimits scriptLimits() const override {
        bool isNew = false;
        APT_CheckNew3DS(&isNew);
        return isNew ? st::ScriptLimits{32u << 20, 80'000'000} : st::ScriptLimits{16u << 20, 30'000'000};
    }
    // Text is about 9 px here and cannot shrink much, so the interface size mostly changes row height.
    float rowLines(float uiScale) const override { return std::clamp(1.7f * uiScale * uiScale, 1.35f, 2.4f); }

    // The worker runs below the UI thread and only gets the CPU while a frame waits; drawing a frame takes most of
    // it, so a half-second parse took 8 s. Leave it part of every frame instead.
    void whileTaskRuns() override { svcSleepThread(10'000'000); }

    void enterWorkerThread() override {
        svcSetThreadPriority(CUR_THREAD_HANDLE, std::min<s32>(mainPriority_ + 1, 0x3F));
    }

    s32 mainPriority_ = 0x30;

    ~CtrSystem() override {
        if (cfgReady_) cfguExit();
        if (socketsReady_) socExit();
        std::free(socketBuffer_);
    }

    std::unique_ptr<st::Platform> createPlatform() override { return std::make_unique<st::CtrPlatform>(); }

    // The 3DS curl build uses mbedTLS, which trusts no certificate by itself: hand it Mozilla's list.
    std::string caBundle() override {
        const std::filesystem::path path = "sdmc:/3ds/SaveTinker/cacert.pem";
        std::error_code error;
        if (std::filesystem::file_size(path, error) != cacert_pem_size || error) {
            std::filesystem::create_directories(path.parent_path(), error);
            std::ofstream stream(path, std::ios::binary | std::ios::trunc);
            stream.write(reinterpret_cast<const char*>(cacert_pem), static_cast<std::streamsize>(cacert_pem_size));
            if (!stream) return {};
        }
        return path.string();
    }

    bool loadFonts() override {
        ImGui::GetIO().Fonts->AddFontDefaultVector();
        return false;
    }

    void updateInput() override {
        hidScanInput();
        u32 held = hidKeysHeld() | touch_panel::heldKeys();
        // Buttons still down from the system keyboard stay ignored until released.
        ignoredButtons_ &= held;
        held &= ~ignoredButtons_;
        auto& io = ImGui::GetIO();
        io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        static constexpr std::pair<u32, ImGuiKey> buttons[] = {
            {KEY_A, ImGuiKey_GamepadFaceDown},    {KEY_B, ImGuiKey_GamepadFaceRight},  {KEY_X, ImGuiKey_GamepadFaceUp},
            {KEY_Y, ImGuiKey_GamepadFaceLeft},    {KEY_L, ImGuiKey_GamepadL1},         {KEY_R, ImGuiKey_GamepadR1},
            {KEY_ZL, ImGuiKey_GamepadL2},         {KEY_ZR, ImGuiKey_GamepadR2},        {KEY_START, ImGuiKey_GamepadStart},
            {KEY_SELECT, ImGuiKey_GamepadBack},   {KEY_DUP, ImGuiKey_GamepadDpadUp},   {KEY_DDOWN, ImGuiKey_GamepadDpadDown},
            {KEY_DLEFT, ImGuiKey_GamepadDpadLeft}, {KEY_DRIGHT, ImGuiKey_GamepadDpadRight},
            {KEY_CPAD_LEFT, ImGuiKey_GamepadLStickLeft}, {KEY_CPAD_RIGHT, ImGuiKey_GamepadLStickRight},
            {KEY_CPAD_UP, ImGuiKey_GamepadLStickUp},     {KEY_CPAD_DOWN, ImGuiKey_GamepadLStickDown},
            {KEY_CSTICK_UP, ImGuiKey_GamepadRStickUp},   {KEY_CSTICK_DOWN, ImGuiKey_GamepadRStickDown},
            {KEY_CSTICK_LEFT, ImGuiKey_GamepadRStickLeft}, {KEY_CSTICK_RIGHT, ImGuiKey_GamepadRStickRight},
        };
        for (const auto& [mask, key] : buttons) io.AddKeyEvent(key, (held & mask) != 0);
    }

    std::optional<std::optional<std::string>> nativeTextInput(const TextRequest& request) override {
        const int maxLength = request.maxLength ? static_cast<int>(request.maxLength) : 256;
        SwkbdState keyboard;
        swkbdInit(&keyboard, request.kind == TextKind::Number ? SWKBD_TYPE_NUMPAD : SWKBD_TYPE_NORMAL, 2, maxLength);
        swkbdSetHintText(&keyboard, request.title.c_str());
        swkbdSetInitialText(&keyboard, request.initial.c_str());
        if (request.kind == TextKind::Number) swkbdSetNumpadKeys(&keyboard, L'-', L'.');
        std::string output(static_cast<std::size_t>(maxLength) * 4 + 1, '\0');
        const SwkbdButton button = swkbdInputText(&keyboard, output.data(), output.size());
        ignoredButtons_ = ~0U;
        if (button != SWKBD_BUTTON_CONFIRM) return std::optional<std::string>{};
        output.resize(output.find('\0'));
        return std::optional<std::string>{output};
    }

    std::string language() const override {
        static constexpr const char* codes[] = {"ja", "en", "fr", "de", "it", "es", "zh", "ko", "nl", "pt", "ru", "zh"};
        u8 language = CFG_LANGUAGE_EN;
        if (!cfgReady_ || R_FAILED(CFGU_GetSystemLanguage(&language)) || language >= std::size(codes)) return "en";
        return codes[language];
    }

    std::filesystem::path appPath() const override { return appPath_; }

    std::unique_ptr<QrScanner> openQrScanner() override { return openCtrQrScanner(std::min<s32>(mainPriority_ + 1, 0x3F)); }
    bool hasCamera() const override { return true; }

    // Started from the home menu (installed CIA) rather than the homebrew launcher (.3dsx).
    std::string updateAsset(const std::string& standard) const override {
        return envIsHomebrew() ? standard : "SaveTinker.cia";
    }

    std::optional<std::expected<void, std::string>> installUpdate(st::ByteView data) override {
        if (envIsHomebrew()) return std::nullopt;
        return installCia(data);
    }

    bool hasTouchKeyboard() const override { return true; }
    std::filesystem::path sdCardRoot() const override { return "sdmc:/"; }
    bool usesKeyboard() const override { return false; }

    std::vector<std::string> defaultSaveFolders() const override {
        return {"sdmc:/roms/gba", "sdmc:/roms/nds", "sdmc:/3ds/open_agb_firm/saves", "sdmc:/gm9/out", "sdmc:/mGBA"};
    }

private:
    std::filesystem::path appPath_;
    u32* socketBuffer_ = nullptr;
    bool socketsReady_ = false;
    bool cfgReady_ = false;
    u32 ignoredButtons_ = 0;
};

}

// The homebrew menu passes the full path of the running .3dsx; 3dslink and others may not.
std::unique_ptr<System> createSystem(int argc, char** argv) {
    std::string path = argc > 0 && argv[0] ? argv[0] : "";
    if (!path.starts_with("sdmc:/") || !path.ends_with(".3dsx")) path = "sdmc:/3ds/SaveTinker/SaveTinker.3dsx";
    return std::make_unique<CtrSystem>(path);
}

}
