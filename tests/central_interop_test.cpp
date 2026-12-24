#include "data/db/Database.h"
#include "data/repositories/AppConfigDao.h"
#include "data/repositories/SensorDao.h"
#include "network/modbus/ModbusMapParser.h"
#include "network/modbus/ModbusTcpServerService.h"
#include "network/rest/RestApiService.h"
#include "network/rest/RestConfigParser.h"
#include <QModbusTcpClient>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>

namespace ModbusParser = CentralLogger::Network::ModbusMapParser;
namespace ConfigParser = CentralLogger::Network::RestConfigParser;

class CentralInteropTest final : public QObject {
    Q_OBJECT

private slots:
    void centralParsesActualEdgeConfig()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QVERIFY(Database::init(tmp.filePath(QStringLiteral("interop.sqlite"))));
        int analogId = 0;
        int revision = -1;
        {
            ScopedDbConnection db;
            AppConfigDao app(db);
            auto cfg = app.load();
            cfg.stationCode = QStringLiteral("NUO001");
            cfg.modbusTcpUnitId = 8;
            QVERIFY(app.save(cfg));
            revision = app.load().configRevision;

            SensorDao dao(db);
            Sensor analog;
            analog.name = QStringLiteral("pH");
            analog.minThreshold = 6.5;
            QVERIFY(dao.save(analog));
            analogId = analog.id;

            Sensor di;
            di.sensorType = SensorType::DI;
            di.registerAddress = 10;
            di.name = QStringLiteral("Device error");
            QVERIFY(dao.save(di));
            AnalogDigitalLink link;
            link.analogSensorId = analogId;
            link.digitalSensorId = di.id;
            link.diType = QStringLiteral("02");
            QVERIFY(dao.saveLink(link));
        }

        RestApiService rest(nullptr);
        rest.start(QStringLiteral("127.0.0.1"), 0, QStringLiteral("interop-fixture"));
        QVERIFY2(rest.isListening(), qPrintable(rest.lastError()));
        QSignalSpy applied(&rest, &RestApiService::configApplied);
        QNetworkAccessManager manager;
        manager.setProxy(QNetworkProxy::NoProxy);
        QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/config")
                                         .arg(rest.listeningPort())));
        request.setRawHeader("Authorization", "Bearer interop-fixture");
        for (int i = 0; i < 2; ++i) { // Add, rồi Reload; không ghi ngược về Edge.
            auto *reply = manager.get(request);
            QTRY_VERIFY_WITH_TIMEOUT(reply->isFinished(), 2000);
            QVERIFY2(reply->error() == QNetworkReply::NoError, qPrintable(reply->errorString()));
            const auto raw = reply->readAll();
            reply->deleteLater();
            QVERIFY(!raw.contains("interop-fixture"));
            const auto config = ConfigParser::parseConfigResponse(1, raw);
            QVERIFY(config.valid);
            QCOMPARE(config.revision, revision);
            QCOMPARE(config.stationCode, QStringLiteral("NUO001"));
            QCOMPARE(config.modbusTcpUnitId, 8);
            QCOMPARE(config.sensors.size(), 2);
            bool seenAnalog = false;
            bool seenDi = false;
            for (const auto &sensor : config.sensors) {
                if (sensor.sensorType == QStringLiteral("ANALOG")) {
                    seenAnalog = true;
                    QCOMPARE(sensor.edgeSensorId, analogId);
                    QCOMPARE(sensor.minThreshold, std::optional<double>(6.5));
                    QVERIFY(sensor.maxThresholdSpecified && !sensor.maxThreshold);
                } else {
                    seenDi = true;
                    QCOMPARE(sensor.sensorType, QStringLiteral("DI"));
                    QCOMPARE(sensor.edgeSensorId, 10);
                    QCOMPARE(sensor.diType, QStringLiteral("02"));
                    QVERIFY(sensor.allParentIds.contains(analogId));
                }
            }
            QVERIFY(seenAnalog && seenDi);
        }
        QCOMPARE(applied.count(), 0);
        ScopedDbConnection db;
        QCOMPARE(AppConfigDao(db).load().configRevision, revision);
    }

    void centralDistinguishesGoodStaleRecoveredAnalog()
    {
        QTcpServer portReservation;
        QVERIFY(portReservation.listen(QHostAddress::LocalHost, 0));
        const int port = portReservation.serverPort();
        portReservation.close();

        constexpr int unitId = 8;
        ModbusTcpServerService edge(nullptr);
        edge.start(QStringLiteral("127.0.0.1"), port, unitId);
        QVERIFY2(edge.isListening(), qPrintable(edge.lastError()));
        edge.setSensorMap({41, 42});
        edge.setLoggerStatus(true, true);
        edge.updateValue(41, 0.0f, 0);
        edge.updateValue(42, 3.25f, 0, true);

        QModbusTcpClient client;
        client.setConnectionParameter(QModbusDevice::NetworkAddressParameter, QStringLiteral("127.0.0.1"));
        client.setConnectionParameter(QModbusDevice::NetworkPortParameter, port);
        QVERIFY(client.connectDevice());
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), QModbusDevice::ConnectedState, 2000);

        for (int phase = 0; phase < 3; ++phase) {
            if (phase == 1)
                edge.markSensorStale(41);
            else if (phase == 2)
                edge.updateValue(41, 7.5f, 1);
            const QModbusDataUnit request(QModbusDataUnit::HoldingRegisters, 0, 26);
            auto *reply = client.sendReadRequest(request, unitId);
            QVERIFY(reply);
            QTRY_VERIFY_WITH_TIMEOUT(reply->isFinished(), 2000);
            QVERIFY2(reply->error() == QModbusDevice::NoError, qPrintable(reply->errorString()));
            const auto regs = reply->result().values();
            reply->deleteLater();
            QCOMPARE(regs.size(), 26);
            const auto header = ModbusParser::parseHeader(regs);
            QVERIFY(header.isValid());
            QCOMPARE(header.mapVersion, 2);
            QCOMPARE(header.na, 2);
            QVERIFY(header.isPolling() && header.isRtuConnected() && header.isAnyAlarm());
            const auto samples = ModbusParser::parseAnalogChunk(regs.constData() + 10, 16, header.mapVersion);
            QCOMPARE(samples.size(), 2);
            QCOMPARE(samples.at(0).edgeSensorId, 41);
            QCOMPARE(samples.at(1).edgeSensorId, 42);
            QCOMPARE(samples.at(1).statusCode, QStringLiteral("00"));
            QCOMPARE(samples.at(1).value, 3.25f);
            QVERIFY(samples.at(1).isValid() && !samples.at(1).isStale() && samples.at(1).isAlarm());
            QCOMPARE(samples.at(0).isStale(), phase == 1);
            QCOMPARE(samples.at(0).isValid(), phase != 1);
            if (phase == 1) {
                QCOMPARE(regs.at(14), 0xffff);
                QVERIFY(samples.at(0).statusCode.isEmpty());
            } else {
                QCOMPARE(samples.at(0).statusCode, phase == 0 ? QStringLiteral("00") : QStringLiteral("01"));
                QCOMPARE(samples.at(0).value, phase == 0 ? 0.0f : 7.5f);
            }
        }
    }
};

QTEST_GUILESS_MAIN(CentralInteropTest)
#include "central_interop_test.moc"
