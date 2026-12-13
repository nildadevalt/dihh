#pragma once

namespace FeatureGates
{
// Marker files live under %APPDATA%\Orion. Disabled libraries are skipped when
// an environment is created; changing a marker takes effect on next inject /
// teleport, not by unloading an already-running script's library.
bool OthEnabled();
bool RaknetEnabled();

// Runtime gates polled from a cached marker check (at most twice a second):
// Logs() follows %APPDATA%\Orion\logs.on; InternalUI() is on by default and
// is disabled by %APPDATA%\Orion\internal-ui.off.
bool Logs();
bool InternalUI();

void SetOthEnabled(bool enabled);
void SetRaknetEnabled(bool enabled);
} // namespace FeatureGates
