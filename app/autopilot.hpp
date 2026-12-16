#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace app {

// Test helper: replays button presses from a script and saves framebuffer screenshots.
// Script lines: "press A", "press DOWN 3", "hold A 60" (frames), "type text", "tap x y", "drag x y dx dy", "wait 30", "shot name",
// "quit". Lines starting with # are ignored.
class Autopilot {
public:
    static std::optional<Autopilot> load(const std::filesystem::path& script, std::filesystem::path outputDir);

    bool beforeFrame();
    void afterRender(int width, int height);
    bool wantsShot() const { return !pendingShot_.empty(); }
    void saveShot(const std::vector<unsigned char>& rgba, int width, int height);

private:
    struct Step {
        enum class Kind { Press, Hold, Type, Touch, Wait, Shot, Quit } kind;
        std::string argument;
        int count = 1;
    };

    std::vector<Step> steps_;
    std::filesystem::path outputDir_;
    std::size_t index_ = 0;
    int waitFrames_ = 0;
    int releaseKey_ = 0;
    int holdFrames_ = 0;
    std::vector<std::pair<float, float>> touchPath_;
    std::size_t touchStep_ = 0;
    std::string pendingShot_;
};

}
