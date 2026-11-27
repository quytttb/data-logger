#pragma once
#include <QString>

namespace DeviceId {

// Short hardware Device ID for display/support.
// Format: "DL-" + last 8 hex characters of the effective hardware ID (uppercase).
QString stationCode();

// SHA-256 hex digest of the effective hardware ID (CPU serial on Pi,
// machineUniqueId fallback on desktop dev) — used for device license binding.
QString fingerprint();

} // namespace DeviceId
