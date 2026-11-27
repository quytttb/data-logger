#pragma once
#include <QString>

namespace AppPaths {

QString dataDir();
QString configDir();
QString logDir();

void ensureDirectories();

} // namespace AppPaths
