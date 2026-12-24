#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTimeZone>
#include "data/db/Database.h"
#include "data/repositories/SensorDao.h"
#include "data/repositories/SensorDataDao.h"
#include "data/models/Sensor.h"
#include "data/models/SensorData.h"
#include "data/models/ReportLog.h"
#include "data/repositories/ReportLogDao.h"

// Chính sách retention: sensor_data và báo cáo đã hoàn tất giữ 60 ngày;
// báo cáo đang chờ/failed không bao giờ bị xóa; file định dạng cũ được giữ
// riêng (format_version=0) và không tự upload.
class RetentionTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        m_tempDir = new QTemporaryDir();
        QVERIFY(m_tempDir->isValid());
        m_dbPath = m_tempDir->path() + QStringLiteral("/test.db");
    }

    void cleanupTestCase() {
        closeDb();
        delete m_tempDir;
    }

    void init() {
        QFile::remove(m_dbPath);
        closeDb();
        QVERIFY(Database::init(m_dbPath));

        // 1 sensor cha (FK sensor_data.sensor_id bắt buộc).
        ScopedDbConnection db;
        SensorDao sDao(db);
        Sensor s;
        s.name = QStringLiteral("retention-test");
        s.sensorSymbol = QStringLiteral("TEST");
        s.unit = QStringLiteral("C");
        QVERIFY(sDao.save(s));
        m_sensorId = s.id;
        QVERIFY(m_sensorId > 0);
    }

    void cleanup() {
        closeDb();
        QFile::remove(m_dbPath);
    }

    // Cutoff 30 ngày: bản 31 ngày bị xóa, bản 29 ngày + hôm nay giữ lại.
    void cutoff30Days() {
        const QDateTime now = QDateTime::currentDateTime();
        QVERIFY(insertReading(now.addDays(-31), 1.0));
        QVERIFY(insertReading(now.addDays(-29), 2.0));
        QVERIFY(insertReading(now, 3.0));

        ScopedDbConnection db;
        SensorDataDao dao(db);
        const int deleted = dao.deleteOlderThanChunked(now.addDays(-30), 50000);
        QCOMPARE(deleted, 1);
        QCOMPARE(rowCount(), 2);
    }

    // Chia chunk nhỏ (1 dòng/lần) vẫn xóa hết bản quá hạn qua nhiều vòng.
    void chunkedDeletesAllExpired() {
        const QDateTime now = QDateTime::currentDateTime();
        QVERIFY(insertReading(now.addDays(-40), 1.0));
        QVERIFY(insertReading(now.addDays(-35), 2.0));
        QVERIFY(insertReading(now, 3.0));

        ScopedDbConnection db;
        SensorDataDao dao(db);
        const int deleted = dao.deleteOlderThanChunked(now.addDays(-30), 1);
        QCOMPARE(deleted, 2);
        QCOMPARE(rowCount(), 1);
    }

    // Không có bản quá hạn: không xóa gì.
    void nothingExpired() {
        const QDateTime now = QDateTime::currentDateTime();
        QVERIFY(insertReading(now.addDays(-10), 1.0));

        ScopedDbConnection db;
        SensorDataDao dao(db);
        QCOMPARE(dao.deleteOlderThanChunked(now.addDays(-30), 50000), 0);
        QCOMPARE(rowCount(), 1);
    }

    // Cutoff 60 ngày: bản 61 ngày bị xóa, bản 59 ngày giữ lại.
    void cutoff60Days() {
        const QDateTime now = QDateTime::currentDateTime();
        QVERIFY(insertReading(now.addDays(-61), 1.0));
        QVERIFY(insertReading(now.addDays(-59), 2.0));

        ScopedDbConnection db;
        SensorDataDao dao(db);
        QCOMPARE(dao.deleteOlderThanChunked(now.addDays(-60), 50000), 1);
        QCOMPARE(rowCount(), 1);
    }

    void mixedOffsetsUseActualTimeForWindowAndRetention() {
        const auto cutoff = QDateTime::fromString(QStringLiteral("2026-10-24T02:00:00Z"), Qt::ISODate);
        const auto east = QTimeZone::fromSecondsAheadOfUtc(7 * 3600);
        const auto west = QTimeZone::fromSecondsAheadOfUtc(-5 * 3600);
        QVERIFY(insertReading(cutoff.addSecs(-1800).toTimeZone(east), 1.0));
        QVERIFY(insertReading(cutoff.addSecs(1800).toTimeZone(west), 2.0));
        QVERIFY(insertReading(cutoff.addDays(1), 3.0));

        ScopedDbConnection db;
        SensorDataDao dao(db);
        const auto sampleWindow = dao.loadWindowSamples(m_sensorId, cutoff.addSecs(-3600),
                                                         cutoff.addSecs(3600));
        QVERIFY(sampleWindow.ok);
        QCOMPARE(sampleWindow.samples.size(), 2);
        QCOMPARE(dao.deleteOlderThanChunked(cutoff, 50000), 1);

        QSqlQuery remaining(db);
        QVERIFY(remaining.exec(QStringLiteral("SELECT value FROM sensor_data ORDER BY value")));
        QVERIFY(remaining.next());
        QCOMPARE(remaining.value(0).toDouble(), 2.0);
        QVERIFY(remaining.next());
        QCOMPARE(remaining.value(0).toDouble(), 3.0);
        QVERIFY(!remaining.next());
    }

    // Báo cáo completed (success/nodata) quá 60 ngày bị dọn; pending/failed
    // còn trong hàng đợi phải giữ lại bất kể tuổi.
    void reportRetentionKeepsQueuedAndLegacy() {
        const QDateTime now = QDateTime::currentDateTime();
        ScopedDbConnection db;
        ReportLogDao dao(db);

        auto insertAt = [&](const QString &status, int formatVersion,
                            const QDateTime &createdAt) {
            QSqlQuery q(db);
            q.prepare("INSERT INTO report_log "
                      "(file_path, remote_path, status, format_version, created_at, updated_at) "
                      "VALUES (:fp, '', :st, :fv, :ca, :ca)");
            q.bindValue(":fp", QStringLiteral("r-%1-%2.txt").arg(status).arg(formatVersion));
            q.bindValue(":st", status);
            q.bindValue(":fv", formatVersion);
            q.bindValue(":ca", createdAt.toUTC().toString(Qt::ISODateWithMs));
            return q.exec();
        };

        QVERIFY(insertAt(QStringLiteral("success"), 1, now.addDays(-61)));
        QVERIFY(insertAt(QStringLiteral("nodata"), 1, now.addDays(-61)));
        QVERIFY(insertAt(QStringLiteral("pending"), 1, now.addDays(-90)));
        QVERIFY(insertAt(QStringLiteral("failed"), 1, now.addDays(-90)));
        QVERIFY(insertAt(QStringLiteral("failed"), 0, now.addDays(-90)));

        const auto old = dao.loadOlderThan(now.addDays(-60));
        QCOMPARE(old.size(), 2);
        for (const auto &l : old)
            QVERIFY(l.status == QStringLiteral("success")
                    || l.status == QStringLiteral("nodata"));

        // File cũ format 0 đang failed: giữ riêng, không vào hàng đợi upload.
        QCOMPARE(dao.loadHeldLegacy().size(), 1);
        QCOMPARE(dao.hasArtifactPath(QStringLiteral("r-failed-0.txt")), std::optional<bool>(true));
        QCOMPARE(dao.hasArtifactPath(QStringLiteral("unreserved.txt")), std::optional<bool>(false));
        // File mới pending/failed: vẫn trong hàng đợi dù đã 90 ngày.
        QCOMPARE(dao.countPendingUpload(), 2);
    }

    // Retry vô hạn: retry_count > 5 vẫn loadPending; thứ tự công bằng theo
    // updated_at (file mới lỗi bị đẩy về cuối), mỗi batch bị giới hạn.
    void reportRetryBeyondFiveAndFairOrder() {
        ScopedDbConnection db;
        ReportLogDao dao(db);

        auto insertRow = [&](const QString &path, int retry, int fv,
                             const QDateTime &updated) {
            ReportLog r;
            r.filePath = path;
            r.remotePath = QStringLiteral("/");
            r.status = QStringLiteral("failed");
            r.formatVersion = fv;
            r.windowEnd = updated;
            if (!dao.insert(r))
                return -1;
            QSqlQuery q(db);
            q.prepare("UPDATE report_log SET retry_count=:rc, updated_at=:ua WHERE id=:id");
            q.bindValue(":rc", retry);
            q.bindValue(":ua", updated.toUTC().toString(Qt::ISODateWithMs));
            q.bindValue(":id", r.id);
            if (!q.exec())
                return -1;
            return r.id;
        };

        const QDateTime now = QDateTime::currentDateTimeUtc();
        for (int i = 0; i < 6; ++i) {
            QVERIFY(insertRow(QStringLiteral("f%1.txt").arg(i), 7 + i, 1,
                              now.addSecs(-600 + i)) > 0);
        }
        QVERIFY(insertRow(QStringLiteral("legacy.txt"), 0, 0, now.addSecs(-900)) > 0);

        const auto batch = dao.loadPending(5);
        QCOMPARE(batch.size(), 5);
        // Không có bản legacy, mọi bản đều retry_count >= 7.
        for (const auto &l : batch) {
            QVERIFY(l.formatVersion >= 1);
            QVERIFY(l.retryCount >= 7);
        }
        // Bản cũ nhất (updated_at nhỏ nhất) đứng đầu tiên → không starvation.
        QCOMPARE(batch.first().filePath, QStringLiteral("f0.txt"));
    }

private:
    QTemporaryDir *m_tempDir = nullptr;
    QString m_dbPath;
    int m_sensorId = 0;

    void closeDb() {
        for (const QString &name : QSqlDatabase::connectionNames()) {
            QSqlDatabase::database(name).close();
            QSqlDatabase::removeDatabase(name);
        }
    }

    bool insertReading(const QDateTime &at, double value) {
        ScopedDbConnection db;
        SensorDataDao dao(db);
        SensorData d;
        d.sensorId = m_sensorId;
        d.value = value;
        d.recordedAt = at;
        return dao.insertBatch({d});
    }

    int rowCount() {
        ScopedDbConnection db;
        QSqlQuery q(db);
        q.exec(QStringLiteral("SELECT COUNT(*) FROM sensor_data"));
        return q.next() ? q.value(0).toInt() : -1;
    }
};

QTEST_MAIN(RetentionTest)
#include "retention_test.moc"
