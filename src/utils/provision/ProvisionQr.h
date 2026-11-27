#pragma once
#include <QString>

namespace ProvisionQr {

/// Base64-encoded PNG suitable for QML `data:image/png;base64,...` (QR, ECC medium).
QString pngBase64(const QString &payload, int pixelSize = 8);

} // namespace ProvisionQr
