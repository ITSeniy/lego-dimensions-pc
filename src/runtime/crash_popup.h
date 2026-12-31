#pragma once

namespace runtime {

// Enables or disables launching the crash-report popup process on unhandled crash.
// Disabled automatically during --selftest, --timeout, --prewarm-only, or when LD_NO_CRASH_POPUP=1.
void SetCrashPopupEnabled(bool enabled);

// Spawns a fresh instance of lego_dimensions --crash-report so the user sees a
// crash dialog with a pre-filled GitHub Issue link and log file location.
// Safe to call from VectoredHandler / PosixSignalHandler / SIGABRT / std::terminate.
void LaunchCrashPopup(const char* summary);

// Call at the very start of main(), before Vulkan/HLE initialization.
// Returns >= 0 if --crash-report mode ran (caller should exit with this code); -1 otherwise.
int MaybeRunCrashReportMode(int argc, char** argv);

} // namespace runtime
