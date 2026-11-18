#include "network/modbus/ModbusTcpServerService.h"

#include <QModbusReply>
#include <QModbusTcpClient>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>

namespace {
QModbusDataUnit readUnit(QModbusTcpClient &client, int address, quint16 count)
{
    auto *reply = client.sendReadRequest(
        QModbusDataUnit(QModbusDataUnit::HoldingRegisters, address, count), 1);
    if (!reply)
        return {};
    QSignalSpy done(reply, &QModbusReply::finished);
    if (!reply->isFinished())
        done.wait(3000);
    const auto result = reply->error() == QModbusDevice::NoError
        ? reply->result() : QModbusDataUnit{};
    reply->deleteLater();
    return result;
}
}

class ModbusTcpStatusTest : public QObject {
    Q_OBJECT
private slots:
    void statusAndAlarmAreIndependent();
};

void ModbusTcpStatusTest::statusAndAlarmAreIndependent()
{
    QTcpServer freePort;
    QVERIFY(freePort.listen(QHostAddress::LocalHost, 0));
    const int port = freePort.serverPort();
    freePort.close();

    ModbusTcpServerService server(nullptr);
    server.start(QStringLiteral("127.0.0.1"), port, 1);
    QVERIFY(server.isListening());
    server.setSensorMap({7});
    server.setLoggerStatus(true, true);

    QModbusTcpClient client;
    client.setConnectionParameter(QModbusDevice::NetworkAddressParameter, QStringLiteral("127.0.0.1"));
    client.setConnectionParameter(QModbusDevice::NetworkPortParameter, port);
    QVERIFY(client.connectDevice());
    QTRY_COMPARE_WITH_TIMEOUT(client.state(), QModbusDevice::ConnectedState, 3000);
    const auto header = readUnit(client, 0, 10);
    QCOMPARE(header.valueCount(), quint32(10));
    QCOMPARE(header.value(0), quint16(2));

    const auto initial = readUnit(client, 10, 8);
    QCOMPARE(initial.value(4), ModbusTcpServerService::kStatusEmpty);
    for (quint16 code = 0; code <= 3; ++code) {
        server.updateValue(7, 12.5f, code, true);
        const auto block = readUnit(client, 10, 8);
        QCOMPARE(block.valueCount(), quint32(8));
        QCOMPARE(block.value(4), code);
        QVERIFY(block.value(1) & ModbusTcpServerService::kQualityAlarm);
        QCOMPARE(bool(block.value(1) & ModbusTcpServerService::kQualityValid), code != 2);
    }
    server.updateValue(7, 12.5f, 0, true);
    const auto alarm = readUnit(client, 10, 8);
    QCOMPARE(alarm.value(4), quint16(0)); // threshold alarm != device error
    server.setLoggerStatus(false, false);
    const auto stopped = readUnit(client, 10, 8);
    QCOMPARE(stopped.value(4), ModbusTcpServerService::kStatusEmpty);
    QCOMPARE(stopped.value(1), ModbusTcpServerService::kQualityStale);
    client.disconnectDevice();
    server.stop();
}

QTEST_GUILESS_MAIN(ModbusTcpStatusTest)
#include "modbus_tcp_status_test.moc"
