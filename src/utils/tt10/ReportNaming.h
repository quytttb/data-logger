#pragma once
#include <QDateTime>
#include <QString>

namespace ReportNaming {

QString buildFileName(const QString &filePrefix, const QString &fileSuffix,
                      const QDateTime &ts);
QString buildRemoteDir(const QString &ftpRemotePath, const QString &serverBaseFolder,
                       const QString &serverTimeFolder, const QDateTime &ts);
// Full "dir + file" string shown in Settings as a live preview —
// the single source of truth QML must use instead of rebuilding it in JS.
QString buildPreviewPath(const QString &ftpRemotePath, const QString &serverBaseFolder,
                         const QString &serverTimeFolder, const QString &filePrefix,
                         const QString &fileSuffix, const QDateTime &ts);

template <typename ConfigLike>
inline QString buildFileName(const ConfigLike &cfg, const QDateTime &ts)
{
    return buildFileName(cfg.filePrefix, cfg.fileSuffix, ts);
}

template <typename ConfigLike>
inline QString buildRemoteDir(const ConfigLike &cfg, const QDateTime &ts)
{
    return buildRemoteDir(cfg.ftpRemotePath, cfg.serverBaseFolder, cfg.serverTimeFolder, ts);
}

template <typename ConfigLike>
inline QString buildPreviewPath(const ConfigLike &cfg, const QDateTime &ts)
{
    return buildPreviewPath(cfg.ftpRemotePath, cfg.serverBaseFolder, cfg.serverTimeFolder,
                            cfg.filePrefix, cfg.fileSuffix, ts);
}

} // namespace ReportNaming
