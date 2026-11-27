#include "ReportNaming.h"
#include "utils/system/AppDefaults.h"

namespace ReportNaming {

QString buildFileName(const QString &filePrefix, const QString &fileSuffix,
                      const QDateTime &ts)
{
    const QString suffix = fileSuffix.isEmpty() ? AppDefaults::fileSuffix : fileSuffix;
    return filePrefix + ts.toString(suffix) + QStringLiteral(".txt");
}

QString buildRemoteDir(const QString &ftpRemotePath, const QString &serverBaseFolder,
                       const QString &serverTimeFolder, const QDateTime &ts)
{
    QString base = ftpRemotePath.isEmpty() ? AppDefaults::ftpRemotePath : ftpRemotePath;
    if (!base.endsWith(QLatin1Char('/')))
        base += QLatin1Char('/');

    if (!serverBaseFolder.isEmpty()) {
        QString folder = serverBaseFolder;
        if (folder.startsWith(QLatin1Char('/')))
            folder = folder.mid(1);
        if (!folder.endsWith(QLatin1Char('/')))
            folder += QLatin1Char('/');
        base += folder;
    }

    if (!serverTimeFolder.isEmpty()) {
        base += ts.toString(serverTimeFolder);
        if (!base.endsWith(QLatin1Char('/')))
            base += QLatin1Char('/');
    }

    return base;
}

QString buildPreviewPath(const QString &ftpRemotePath, const QString &serverBaseFolder,
                         const QString &serverTimeFolder, const QString &filePrefix,
                         const QString &fileSuffix, const QDateTime &ts)
{
    return buildRemoteDir(ftpRemotePath, serverBaseFolder, serverTimeFolder, ts)
        + buildFileName(filePrefix, fileSuffix, ts);
}

} // namespace ReportNaming
