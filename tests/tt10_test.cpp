#include "utils/tt10/ReportNaming.h"
#include "tt10/Tt10ReportWriter.h"
#include "data/db/Database.h"
#include "data/models/AppConfig.h"
#include "data/models/Sensor.h"
#include "data/models/SensorData.h"
#include "data/repositories/SensorDao.h"
#include "data/repositories/SensorDataDao.h"
#include <QDateTime>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

namespace {

void closeAllConnections()
{
    const QStringList names = QSqlDatabase::connectionNames();
    for (const QString &name : names) {
        {
            QSqlDatabase db = QSqlDatabase::database(name, false);
            if (db.isOpen())
                db.close();
        }
    }
    for (const QString &name : names)
        QSqlDatabase::removeDatabase(name);
}

} // namespace

class Tt10Test : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY(m_tempDir.isValid());
        m_dbPath = m_tempDir.path() + QStringLiteral("/tt10-test.db");
    }

    void cleanupTestCase()
    {
        closeAllConnections();
    }

    void init()
    {
        closeAllConnections();
        QFile::remove(m_dbPath);
        QVERIFY(Database::init(m_dbPath));
    }

    void reportNaming();
    void dominantStatus();
    void sensorSymbolForReport();
    void fullWindowWritesOneFiveFieldRowPerSensor();
    void partialAndEmptyWindowsCreateNoFile();
    void status03AndUnknownAreOmitted();
    void windowEndIsExclusive();

private:
    int addSensor(const QString &symbol);
    void addCadence(int sensorId, const QDateTime &from, const QDateTime &to,
                    const QString &status, double value, int pollSec = 3);
    bool fileExists(const QString &path) const { return QFile::exists(path); }
    QString readAll(const QString &path) const;

    QTemporaryDir m_tempDir;
    QString m_dbPath;
};

int Tt10Test::addSensor(const QString &symbol)
{
    ScopedDbConnection db;
    SensorDao dao(db);
    Sensor s;
    s.name = symbol;
    s.sensorSymbol = symbol;
    s.unit = QStringLiteral("mg/m3");
    s.decimals = 2;
    s.sensorType = SensorType::Analog;
    s.transmitEnabled = true;
    s.active = true;
    s.reportIndex = 1;
    if (!dao.save(s))
        return 0;
    return s.id;
}

void Tt10Test::addCadence(int sensorId, const QDateTime &from, const QDateTime &to,
                          const QString &status, double value, int pollSec)
{
    ScopedDbConnection db;
    SensorDataDao dao(db);
    QList<SensorData> batch;
    for (QDateTime t = from; t < to; t = t.addSecs(pollSec)) {
        SensorData d;
        d.sensorId = sensorId;
        d.value = value;
        d.status = status;
        d.recordedAt = t;
        batch.append(d);
    }
    QVERIFY(dao.insertBatch(batch));
}

QString Tt10Test::readAll(const QString &path) const
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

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
    // Chỉ mã TT10 thật; 03 không được tham gia / không được ghi ra.
    SensorData a;
    a.status = QStringLiteral("00");
    SensorData b;
    b.status = QStringLiteral("02");
    SensorData c;
    c.status = QStringLiteral("03");
    QCOMPARE(Tt10ReportWriter::dominantStatus({a, b, c}), QStringLiteral("02"));
    QCOMPARE(Tt10ReportWriter::dominantStatusFromDistinct({a.status, b.status, c.status}),
             QStringLiteral("02"));
    QCOMPARE(Tt10ReportWriter::dominantStatusFromDistinct({c.status}), QString());
    QVERIFY(Tt10ReportWriter::dominantStatusFromDistinct({}).isEmpty());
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

void Tt10Test::fullWindowWritesOneFiveFieldRowPerSensor()
{
    const int id1 = addSensor(QStringLiteral("Temp"));
    const int id2 = addSensor(QStringLiteral("CO2"));
    QVERIFY(id1 > 0);
    QVERIFY(id2 > 0);

    const QDateTime from(QDate(2026, 1, 1), QTime(10, 0, 0));
    const QDateTime to = from.addSecs(60);
    addCadence(id1, from, to, QStringLiteral("00"), 10.0);
    addCadence(id2, from, to, QStringLiteral("00"), 20.0);

    const QString path = m_tempDir.path() + QStringLiteral("/two-lines.txt");
    ScopedDbConnection db;
    SensorDao sDao(db);
    SensorDataDao sdDao(db);
    const auto res = Tt10ReportWriter::write(path, sDao.loadAll(true), sdDao,
                                             from, to, 3);
    QCOMPARE(int(res.outcome), int(Tt10ReportWriter::WriteResult::Written));
    QCOMPARE(res.rows, 2);
    QVERIFY(res.diagnostics.isEmpty());

    const QStringList lines = readAll(path).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QCOMPARE(lines.size(), 2);
    for (const QString &line : lines) {
        const QStringList fields = line.split(QLatin1Char('\t'));
        QCOMPARE(fields.size(), 5);
        QCOMPARE(fields.at(3), to.toString(QStringLiteral("yyyyMMddHHmmss")));
        QCOMPARE(fields.at(4), QStringLiteral("00"));
    }
    QCOMPARE(lines.at(0).section(QLatin1Char('\t'), 0, 0), QStringLiteral("Temp"));
    QCOMPARE(lines.at(0).section(QLatin1Char('\t'), 1, 1), QStringLiteral("10.00"));
    QCOMPARE(lines.at(1).section(QLatin1Char('\t'), 0, 0), QStringLiteral("CO2"));
}

void Tt10Test::partialAndEmptyWindowsCreateNoFile()
{
    const int id = addSensor(QStringLiteral("NOx"));
    QVERIFY(id > 0);
    const QDateTime from(QDate(2026, 1, 1), QTime(11, 0, 0));
    const QDateTime to = from.addSecs(60);

    // Cửa sổ rỗng: không có mẫu.
    {
        const QString path = m_tempDir.path() + QStringLiteral("/empty.txt");
        ScopedDbConnection db;
        SensorDao sDao(db);
        SensorDataDao sdDao(db);
        const auto res = Tt10ReportWriter::write(path, sDao.loadAll(true), sdDao,
                                                 from, to, 3);
        QCOMPARE(int(res.outcome), int(Tt10ReportWriter::WriteResult::NoData));
        QCOMPARE(res.rows, 0);
        QVERIFY(!fileExists(path));
    }

    // 00 nhưng thiếu nửa cuối cửa sổ (dead sensor) ⇒ bỏ kênh, không bịa 00.
    {
        ScopedDbConnection db;
        SensorDataDao sdDao(db);
        QList<SensorData> batch;
        for (QDateTime t = from; t < from.addSecs(30); t = t.addSecs(3)) {
            SensorData d;
            d.sensorId = id;
            d.value = 5.0;
            d.status = QStringLiteral("00");
            d.recordedAt = t;
            batch.append(d);
        }
        QVERIFY(sdDao.insertBatch(batch));
    }
    {
        const QString path = m_tempDir.path() + QStringLiteral("/partial.txt");
        ScopedDbConnection db;
        SensorDao sDao(db);
        SensorDataDao sdDao(db);
        const auto res = Tt10ReportWriter::write(path, sDao.loadAll(true), sdDao,
                                                 from, to, 3);
        QCOMPARE(int(res.outcome), int(Tt10ReportWriter::WriteResult::NoData));
        QVERIFY(!fileExists(path));
        QVERIFY(!res.diagnostics.isEmpty());
    }
}

void Tt10Test::status03AndUnknownAreOmitted()
{
    const int id = addSensor(QStringLiteral("PM"));
    QVERIFY(id > 0);
    const QDateTime from(QDate(2026, 1, 1), QTime(12, 0, 0));
    const QDateTime to = from.addSecs(60);

    // Toàn bộ 03 (bảo trì) — không được ghi "03" hay bịa "00"/"02".
    addCadence(id, from, to, QStringLiteral("03"), 7.0);
    {
        const QString path = m_tempDir.path() + QStringLiteral("/all03.txt");
        ScopedDbConnection db;
        SensorDao sDao(db);
        SensorDataDao sdDao(db);
        const auto res = Tt10ReportWriter::write(path, sDao.loadAll(true), sdDao,
                                                 from, to, 3);
        QCOMPARE(int(res.outcome), int(Tt10ReportWriter::WriteResult::NoData));
        QVERIFY(!fileExists(path));
        QVERIFY(!res.diagnostics.isEmpty());
    }

    // Trộn 00 + một mẫu 03: fail-closed bỏ cả kênh.
    {
        ScopedDbConnection db;
        SensorDataDao sdDao(db);
        QSqlQuery q(db);
        QVERIFY(q.exec(QStringLiteral(
            "UPDATE sensor_data SET status='00' WHERE sensor_id=%1").arg(id)));
        QVERIFY(q.exec(QStringLiteral(
            "UPDATE sensor_data SET status='03' WHERE sensor_id=%1 AND id=(SELECT MIN(id) FROM sensor_data WHERE sensor_id=%1)").arg(id)));
    }
    {
        const QString path = m_tempDir.path() + QStringLiteral("/mixed03.txt");
        ScopedDbConnection db;
        SensorDao sDao(db);
        SensorDataDao sdDao(db);
        const auto res = Tt10ReportWriter::write(path, sDao.loadAll(true), sdDao,
                                                 from, to, 3);
        QCOMPARE(int(res.outcome), int(Tt10ReportWriter::WriteResult::NoData));
        QVERIFY(!fileExists(path));
    }
}

void Tt10Test::windowEndIsExclusive()
{
    const int id = addSensor(QStringLiteral("SO2"));
    QVERIFY(id > 0);
    const QDateTime from(QDate(2026, 1, 1), QTime(13, 0, 0));
    const QDateTime to = from.addSecs(60);
    addCadence(id, from, to, QStringLiteral("02"), 4.0);

    // Mẫu đúng tại mốc `to` phải bị loại khỏi cửa sổ [from, to) — kể cả
    // trạng thái 03 xấu cũng không được veto nhầm bucket kế tiếp.
    {
        ScopedDbConnection db;
        SensorDataDao sdDao(db);
        SensorData d;
        d.sensorId = id;
        d.value = 999.0;
        d.status = QStringLiteral("03");
        d.recordedAt = to;
        QVERIFY(sdDao.insertBatch({d}));
    }

    const QString path = m_tempDir.path() + QStringLiteral("/exclusive.txt");
    ScopedDbConnection db;
    SensorDao sDao(db);
    SensorDataDao sdDao(db);
    const auto res = Tt10ReportWriter::write(path, sDao.loadAll(true), sdDao,
                                             from, to, 3);
    QCOMPARE(int(res.outcome), int(Tt10ReportWriter::WriteResult::Written));
    QCOMPARE(res.rows, 1);
    const QStringList fields = readAll(path).trimmed().split(QLatin1Char('\t'));
    QCOMPARE(fields.size(), 5);
    QCOMPARE(fields.at(4), QStringLiteral("02"));
}

QTEST_GUILESS_MAIN(Tt10Test)
#include "tt10_test.moc"
