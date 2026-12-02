#include "utils/tt10/ReportNaming.h"
#include "tt10/Tt10ReportWriter.h"
#include "data/models/AppConfig.h"
#include "data/models/Sensor.h"
#include "data/models/SensorData.h"
#include <QDateTime>
#include <QTest>

class Tt10Test : public QObject {
    Q_OBJECT

private slots:
    void reportNaming();
    void dominantStatus();
    void sensorSymbolForReport();
};

void Tt10Test::reportNaming()
{
    AppConfig cfg;
    cfg.filePrefix = QStringLiteral("HN_ABCD_NUO001_");
    cfg.fileSuffix = QStringLiteral("yyyyMMddHHmmss");
    cfg.ftpRemotePath = QStringLiteral("/");
    cfg.serverBaseFolder = QStringLiteral("NUO001");
    cfg.serverTimeFolder = QStringLiteral("yyyy/MM/dd");

    const QDateTime ts(QDate(2026, 1, 1), QTime(12, 0, 0));
    const QString fileName = ReportNaming::buildFileName(cfg, ts);
    QCOMPARE(fileName, QStringLiteral("HN_ABCD_NUO001_20260101120000.txt"));

    const QString remote = ReportNaming::buildRemoteDir(cfg, ts);
    QCOMPARE(remote, QStringLiteral("/NUO001/2026/01/01/"));

    const QString preview = ReportNaming::buildPreviewPath(cfg, ts);
    QCOMPARE(preview, QStringLiteral("/NUO001/2026/01/01/HN_ABCD_NUO001_20260101120000.txt"));
}

void Tt10Test::dominantStatus()
{
    // Kiểm tra ưu tiên các mã thực. Chính sách cửa sổ thiếu mẫu vẫn chờ Q1.
    SensorData a;
    a.status = QStringLiteral("00");
    SensorData b;
    b.status = QStringLiteral("02");
    SensorData c;
    c.status = QStringLiteral("03");
    QCOMPARE(Tt10ReportWriter::dominantStatus({a, b, c}), QStringLiteral("02"));
    QCOMPARE(Tt10ReportWriter::dominantStatusFromDistinct({a.status, b.status, c.status}),
             QStringLiteral("02"));
}

void Tt10Test::sensorSymbolForReport()
{
    Sensor s;
    s.name = QStringLiteral("Nhiệt độ");
    s.sensorSymbol = QStringLiteral("Temp");
    QCOMPARE(Tt10ReportWriter::sensorSymbolForReport(s), QStringLiteral("Temp"));

    s.sensorSymbol.clear();
    QCOMPARE(Tt10ReportWriter::sensorSymbolForReport(s), QStringLiteral("Nhiệt độ"));
}

QTEST_GUILESS_MAIN(Tt10Test)
#include "tt10_test.moc"
