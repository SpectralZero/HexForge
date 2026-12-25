// update_check.hpp — opt-in manual GitHub Releases update checker (WinHTTP,
// HTTPS-only, bounded response) and shared topmost window-priority helper.
#pragma once

#include <windows.h>
#include <string>

namespace hx {

enum class UpdateState {
    Idle,
    Checking,
    UpToDate,
    UpdateAvailable,
    Error,
};

struct UpdateCheckResult {
    UpdateState state = UpdateState::Idle;
    std::string latestVersion;
    std::string releaseUrl;
    std::string message;
};

// Parse "v2.5.0" or "2.5.0" into major/minor/patch. Returns false if malformed.
bool parse_semver(const std::string& text, int& major, int& minor, int& patch);

// Compare two semver strings: -1 if a < b, 0 if equal, +1 if a > b.
// Returns 0 if either string is unparseable.
int compare_semver(const std::string& a, const std::string& b);

// Extract "tag_name" and "html_url" from a GitHub Releases API JSON payload.
bool extract_github_release_info(const std::string& json,
                                 std::string& tagOut,
                                 std::string& htmlUrlOut);

// Perform a bounded HTTPS GET against a GitHub Releases API URL (or convert a
// standard https://github.com/<owner>/<repo>[/releases] URL to the API URL).
// Manual-click only; never auto-downloads binaries.
UpdateCheckResult check_for_update_https(const std::string& url,
                                         const std::string& currentVersion);

// Open an https:// URL in the user's default browser (refuses non-https).
bool open_https_url(const std::string& url);

// Toggle high-priority topmost visibility for a Studio or Trainer window over a
// fullscreen/borderless game. If the window is minimized or behind another
// window, restores it, sets HWND_TOPMOST, and brings it to foreground. If it is
// already foreground and topmost, clears HWND_TOPMOST and minimizes it so focus
// returns cleanly to the game.
void toggle_window_priority_front(HWND hwnd, bool& pinnedTopmost);

} // namespace hx
