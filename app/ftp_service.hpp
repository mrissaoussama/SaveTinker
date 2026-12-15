#pragma once

#include <string>

#include "savetinker/ftp_server.hpp"

namespace app {

class App;

// The FTP server lives in the app, not in its screen, so it keeps running after the screen is left.
class FtpService {
public:
    // Shares what the settings name. On failure error() says why.
    bool start(App& app);
    void stop(App& app);
    bool running() const { return server_.running(); }

    // Called every frame: new editor folders show up without a restart.
    void poll(App& app);

    const st::ftp::Server& server() const { return server_; }
    const std::string& address() const { return address_; }
    const std::string& shared() const { return shared_; }
    const std::string& error() const { return error_; }

private:
    st::ftp::Server server_;
    std::string address_;
    std::string shared_;
    std::string error_;
    int seenChanges_ = 0;
};

}
