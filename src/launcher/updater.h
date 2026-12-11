#pragma once

// Updates from the project's GitHub releases (LAPIFORS_UPDATE_URL can point
// at another releases/latest answer, for tests): finds the latest release, and
// for a packaged copy downloads this platform's archive, checks its SHA-256,
// and puts the new files in place of the old (the old ones are renamed
// *.old and removed on the next start). A copy built from source only
// reports that a release is out.

#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace lapifors::launcher {

// "v1.2.3" or "1.2.3" -> {1, 2, 3}; missing parts are 0.
std::vector<int> parse_version(std::string_view v);
// true when `a` is a later version than `b`.
bool newer_version(std::string_view a, std::string_view b);

// SHA-256 of a file, as lowercase hex; empty if it can't be read.
std::string sha256_file(const std::filesystem::path& p);
std::string sha256_hex(std::string_view data);

// The release asset for this platform: "lapifors-<ver>-<this suffix>".
const char* asset_suffix();

// The folder a release archive replaces (Lapifors.app on macOS, the folder
// holding bin/ on Linux, the folder holding lapifors.exe on Windows); empty
// when this copy was built from source and is not an installed package.
std::filesystem::path install_root();

// Removes *.old files an earlier update left behind.
void clean_after_update();

class Updater {
public:
    enum class State { Idle, Checking, UpToDate, Available, Downloading, Ready, Failed };
    struct View {
        State state = State::Idle;
        std::string latest;   // tag, e.g. "v0.2.0"
        std::string page;     // the release's web page
        std::string message;  // what went wrong
        bool can_install = false;
    };

    ~Updater();
    void check();    // in the background
    void install();  // in the background, after check() found one
    View view();
    bool busy();
    void wait();  // for the command line: until the background step ends
    // Starts the new copy (after install) and returns true; the caller quits.
    bool restart();

private:
    void join();
    void set(State s, std::string message = {});

    std::mutex m_;
    View v_;
    std::string asset_url_, asset_digest_, sums_url_, asset_name_;
    std::thread worker_;
};

}  // namespace lapifors::launcher
