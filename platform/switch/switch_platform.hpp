#pragma once

#include <map>
#include <switch.h>

#include "savetinker/platform.hpp"

namespace st {

class SwitchPlatform : public Platform {
public:
    SwitchPlatform();
    ~SwitchPlatform() override;

    std::string gamePlatform() const override;
    std::filesystem::path dataRoot() const override { return "sdmc:/switch/SaveTinker"; }

    std::vector<UserAccount> users() override;
    std::vector<TitleInfo> titles() override;
    std::vector<SaveInfo> saves() override;
    std::optional<std::string> runningTitleId() override;
    std::expected<std::unique_ptr<SaveMount>, std::string> mount(const SaveInfo& save) override;
    std::expected<std::shared_ptr<GameData>, std::string> openGameData(const std::string& titleId) override;

    bool appletMode() const;
    std::string scanReport() const override { return report_; }

private:
    struct JournalSizes {
        std::uint64_t account = 0;
        std::uint64_t device = 0;
        std::uint64_t cache = 0;
    };
    bool readControlData(TitleInfo& title, std::uint64_t applicationId, std::uint8_t* buffer, Result& rc);

    std::map<std::string, JournalSizes> journalSizes_;
    std::string report_;
    Result nsRc_ = 0;
    bool accountReady_ = false;
    bool nsReady_ = false;
    bool pmdmntReady_ = false;
    bool pminfoReady_ = false;
};

}
