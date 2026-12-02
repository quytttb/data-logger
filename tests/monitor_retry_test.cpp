#include "core/MonitorController.h"
#include "core/MonitorModel.h"
#include "data/db/Database.h"
#include "data/repositories/AppConfigDao.h"
#include "data/repositories/SensorDao.h"

#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>

class TestMonitorRetry : public QObject
{
    Q_OBJECT

private slots:
    void testBackoffDelays()
    {
        // Base is 5000ms (5s)
        // Retry 0: 5s
        QCOMPARE(MonitorController::computeRetryDelayMs(0), 5000);
        // Retry 1: 10s
        QCOMPARE(MonitorController::computeRetryDelayMs(1), 10000);
        // Retry 2: 20s
        QCOMPARE(MonitorController::computeRetryDelayMs(2), 20000);
        // Retry 3: 40s
        QCOMPARE(MonitorController::computeRetryDelayMs(3), 40000);
        // Retry 4: 60s (capped from 80s)
        QCOMPARE(MonitorController::computeRetryDelayMs(4), 60000);
        // Retry 5+: still capped at 60s
        QCOMPARE(MonitorController::computeRetryDelayMs(5), 60000);
        QCOMPARE(MonitorController::computeRetryDelayMs(10), 60000);
        // Negative count fallback to 0
        QCOMPARE(MonitorController::computeRetryDelayMs(-1), 5000);
    }

    void stopInvalidatesReadings_data()
    {
        QTest::addColumn<bool>("synchronous");
        QTest::newRow("runtime") << false;
        QTest::newRow("shutdown") << true;
    }

    void stopInvalidatesReadings()
    {
        QFETCH(bool, synchronous);
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const auto previousDataDir = qgetenv("DATALOGGER_DATA_DIR");
        qputenv("DATALOGGER_DATA_DIR", QFile::encodeName(tmp.path()));
        const auto restoreEnv = qScopeGuard([&] {
            if (previousDataDir.isNull())
                qunsetenv("DATALOGGER_DATA_DIR");
            else
                qputenv("DATALOGGER_DATA_DIR", previousDataDir);
        });

        // Database tái sử dụng connection theo thread. Dọn cả các tên
        // connection để dòng data kế tiếp không mở lại file tạm của dòng này.
        const auto closeConnections = qScopeGuard([] {
            for (const auto &name : QSqlDatabase::connectionNames())
                QSqlDatabase::removeDatabase(name);
        });
        QVERIFY(Database::init(tmp.filePath(QStringLiteral("test.db"))));
        Sensor sensor;
        sensor.name = QStringLiteral("Temperature");
        {
            ScopedDbConnection db;
            AppConfigDao dao(db);
            auto cfg = dao.load();
            QVERIFY(cfg.id > 0);
            // Không mở thiết bị thật: dùng đường dẫn không tồn tại và cấp mẫu
            // giả lập qua các slot nhận sự kiện của MonitorController.
            cfg.serialPort = tmp.filePath(QStringLiteral("no-serial-device"));
            QVERIFY(dao.save(cfg));
            QVERIFY(SensorDao(db).save(sensor));
        }

        MonitorModel model(nullptr);
        MonitorController controller(&model);
        const auto stopOnFailure = qScopeGuard([&] { controller.stopPollingSync(); });
        controller.startPolling();
        QVERIFY(controller.isPolling());
        QVERIFY(QMetaObject::invokeMethod(&controller, "onConnectionChanged", Qt::DirectConnection,
                                         true));
        const QVariantMap sample{
            {QStringLiteral("sensor_id"), sensor.id},
            {QStringLiteral("value"), 25.0},
            {QStringLiteral("raw_value"), 250.0},
            {QStringLiteral("recorded_at"), QStringLiteral("2026-12-02T09:00:00Z")},
            {QStringLiteral("status"), QStringLiteral("00")},
        };
        QVERIFY(QMetaObject::invokeMethod(&controller, "onDataReady", Qt::DirectConnection, sample));
        const auto before = controller.readingsSnapshot().value(QStringLiteral("sensors")).toList();
        QCOMPARE(before.size(), 1);
        QVERIFY(before.first().toMap().value(QStringLiteral("valid")).toBool());

        QSignalSpy stopped(&controller, &MonitorController::pollingFullyStopped);
        if (synchronous)
            controller.stopPollingSync();
        else
            controller.stopPolling();
        QTRY_COMPARE_WITH_TIMEOUT(stopped.size(), 1, 7000);
        const auto snapshot = controller.readingsSnapshot();
        QCOMPARE(snapshot.value(QStringLiteral("polling")), QVariant(false));
        QCOMPARE(snapshot.value(QStringLiteral("rtu_connected")), QVariant(false));
        const auto readings = snapshot.value(QStringLiteral("sensors")).toList();
        QCOMPARE(readings.size(), 1);
        const auto reading = readings.first().toMap();
        QCOMPARE(reading.value(QStringLiteral("valid")), QVariant(false));
        QCOMPARE(reading.value(QStringLiteral("status")).toString(), QString());
        QCOMPARE(model.data(model.index(0, 0), MonitorModel::ValueRole).toString(),
                 QStringLiteral("—"));
    }
};

QTEST_MAIN(TestMonitorRetry)
#include "monitor_retry_test.moc"
