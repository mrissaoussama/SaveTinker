#include <fstream>
#include <imgui.h>
#include <string_view>

#include "native_dialog.hpp"
#include "pc_platform.hpp"
#include "savetinker/file_saves.hpp"
#include "system.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace app {

namespace {

namespace fs = std::filesystem;

class PcSystem : public System {
public:
    PcSystem(fs::path console, fs::path executable) : console_(std::move(console)), executable_(std::move(executable)) {}

    std::unique_ptr<st::Platform> createPlatform() override {
        return std::make_unique<st::PcPlatform>(console_);
    }

    std::vector<std::string> defaultSaveFolders() const override {
        return {st::pathToUtf8(console_ / "gba"), st::pathToUtf8(console_ / "nds")};
    }

    bool loadFonts() override {
        auto& io = ImGui::GetIO();
        for (const char* candidate : {"C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                      "/System/Library/Fonts/Supplemental/Arial.ttf"}) {
            if (fs::exists(candidate)) {
                io.Fonts->AddFontFromFileTTF(candidate, 0.0f);
                if (fs::exists("C:/Windows/Fonts/seguisym.ttf")) {
                    ImFontConfig merge;
                    merge.MergeMode = true;
                    io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/seguisym.ttf", 0.0f, &merge);
                }
                return false;
            }
        }
        io.Fonts->AddFontDefault();
        return false;
    }

    fs::path appPath() const override { return executable_; }
    bool acceptsDroppedFiles() const override { return true; }
    // --no-native-dialogs keeps the built-in browser, for controller-only setups.
    bool hasNativePicker() const override { return nativeDialogs_; }
    std::optional<std::optional<fs::path>> pickPath(const std::string& title, bool folder, const fs::path& start) override {
        auto picked = nativePickPath(title, folder, start);
        if (!picked) nativeDialogs_ = false;
        return picked;
    }
    void disableNativeDialogs() { nativeDialogs_ = false; }

private:
    fs::path console_;
    fs::path executable_;
    bool nativeDialogs_ = true;
};

}

namespace {

void prepareDemo(const fs::path& console) {
    const fs::path examples = SAVETINKER_EXAMPLES_DIR;
    std::error_code error;
    fs::copy(examples / "console", console, fs::copy_options::recursive | fs::copy_options::skip_existing, error);
    fs::create_directories(console / "SaveTinker" / "editors", error);
    for (const auto& editor : fs::directory_iterator(examples / "editors", error))
        fs::copy(editor.path(), console / "SaveTinker" / "editors" / editor.path().filename(),
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, error);
}

// Arguments as paths. On Windows argv holds the ANSI code page, which loses characters outside it.
std::vector<fs::path> commandLine(int argc, char** argv) {
    std::vector<fs::path> arguments;
#ifdef _WIN32
    int count = 0;
    if (wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 0; i < count; ++i) arguments.emplace_back(wide[i]);
        LocalFree(wide);
        return arguments;
    }
#endif
    for (int i = 0; i < argc; ++i) arguments.emplace_back(argv[i]);
    return arguments;
}

}

std::unique_ptr<System> createSystem(int argc, char** argv) {
    const auto arguments = commandLine(argc, argv);
    fs::path console = fs::current_path() / "console";
    bool demo = false;
    bool nativeDialogs = true;
    for (std::size_t i = 1; i < arguments.size(); ++i) {
        const auto& argument = arguments[i];
        if (argument == "--console" && i + 1 < arguments.size()) console = arguments[++i];
        else if (argument == "--demo") demo = true;
        else if (argument == "--no-native-dialogs") nativeDialogs = false;
    }
    if (demo) {
        console = fs::current_path() / "demo-console";
        prepareDemo(console);
    }
    std::error_code error;
    fs::path executable = arguments.empty() ? fs::path() : fs::absolute(arguments[0], error);
    auto system = std::make_unique<PcSystem>(console, executable);
    if (!nativeDialogs) system->disableNativeDialogs();
    return system;
}

}
