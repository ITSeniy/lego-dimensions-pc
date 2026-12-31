#pragma once

#include <filesystem>
#include <string>

namespace runtime::discord_rpc {

// Starts the background Discord Rich Presence IPC thread (non-blocking).
// Reads config from <root>/launcher.ini and character names from <root>/tools/setup/toypad_portraits.tsv.
// If `force_disabled` is true (e.g. --no-discord-rpc), starts disabled without opening any pipe.
void Start(const std::filesystem::path& root, bool force_disabled = false);

// Stops the background thread and closes the Discord IPC pipe (clears presence immediately).
void Stop();

// Live enable/disable (e.g. from the in-game F1 menu).
void SetEnabled(bool enabled);
bool IsEnabled();

// Notifies Discord RPC that the game loaded a level/world/arena from a .DAT archive.
// `lower_path` is the full lowercase internal path (e.g. "\additionalcontent\opus_adventuretime\levels\hub\hub_adventuretime\...").
void OnArea(const std::string& area, const std::string& lower_path);

// Wakes the worker thread to refresh ToyPad figures / multiplayer state soon.
void NotifyStateChanged();

// Maps an internal area name + path to a clean human-readable display name (empty if ignored/unknown).
// Exposed for unit testing.
std::string ResolveAreaDisplayName(const std::string& area, const std::string& lower_path);

} // namespace runtime::discord_rpc
