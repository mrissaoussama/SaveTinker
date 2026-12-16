#pragma once

#include <map>
#include <set>
#include <optional>

#include "ds_card.hpp"
#include "savetinker/platform.hpp"

namespace st {

class CtrPlatform : public Platform {
public:
    CtrPlatform();
    ~CtrPlatform() override;

    std::string gamePlatform() const override { return "3ds"; }
    std::filesystem::path dataRoot() const override { return "sdmc:/3ds/SaveTinker"; }

    std::vector<UserAccount> users() override;
    std::vector<TitleInfo> titles() override;
    std::vector<SaveInfo> saves() override;
    std::optional<std::string> runningTitleId() override { return std::nullopt; }
    std::expected<std::unique_ptr<SaveMount>, std::string> mount(const SaveInfo& save) override;
    std::expected<std::shared_ptr<GameData>, std::string> openGameData(const std::string& titleId) override;
    void afterRestore(const SaveInfo& save) override;

    static std::string dsTitleId(const std::string& gameCode);

private:
    struct InstalledTitle {
        std::uint64_t id = 0;
        std::uint8_t mediaType = 0;
        std::uint16_t version = 0;
        std::optional<std::uint16_t> updateVersion;
        std::vector<std::string> addOns;
        bool dsiWare = false;
    };

    std::vector<InstalledTitle> scan();
    const InstalledTitle* find(const std::string& titleId);
    // SMDH or DS banner of a title, read from the title on first use and then from an SD card cache: reading
    // each title takes about 0.2 s, minutes on a console with hundreds of titles.
    Bytes details(const InstalledTitle& title);
    void saveDetailsCache();

    std::map<std::string, InstalledTitle> installed_;
    std::vector<SaveInfo> scannedSaves_;
    bool scanFresh_ = false;
    std::string scanReport_;
public:
    void requestFullScan() override { fullScan_ = true; }
    std::string scanReport() const override { return scanReport_; }
private:
    std::map<std::pair<std::uint64_t, std::uint16_t>, Bytes> detailsCache_;
    bool detailsLoaded_ = false;
    bool detailsChanged_ = false;
    std::set<std::pair<std::uint64_t, std::uint16_t>> detailsUsed_;
    // Which titles have a save and which extra data, and their sizes, from the last scan: opening two archives for
    // each of a few hundred titles took most of the start-up time. Bit 0: save, bit 1: extra data.
    struct CachedSaves {
        std::uint8_t mask = 0;
        std::uint64_t saveSize = 0;
        std::uint64_t extDataSize = 0;
        bool operator==(const CachedSaves&) const = default;
    };
    std::map<std::uint64_t, CachedSaves> savesCache_;
    bool savesLoaded_ = false;
    bool fullScan_ = false;
    void loadSavesCache();
    void storeSavesCache();
    std::optional<DsCard::Info> dsCard_;
    bool amReady_ = false;
    bool cfgReady_ = false;
};

}
