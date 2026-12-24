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

float unpackFloat(const QModbusDataUnit &block, int hiIdx)
{
    const quint32 raw = (static_cast<quint32>(block.value(hiIdx)) << 16)
                        | block.value(hiIdx + 1);
    float f = 0.0f;
    std::memcpy(&f, &raw, sizeof(float));
    return f;
}

// Server loopback + client TCP dùng chung cho các test map v2 (không RS485).
struct Loopback
{
    QTcpServer freePort;
    int port = 0;
    ModbusTcpServerService server{nullptr};
    QModbusTcpClient client;

    bool start(const QList<int> &sensorIds)
    {
        if (!freePort.listen(QHostAddress::LocalHost, 0))
            return false;
        port = freePort.serverPort();
        freePort.close();

        server.start(QStringLiteral("127.0.0.1"), port, 1);
        if (!server.isListening())
            return false;
        server.setSensorMap(sensorIds);
        server.setLoggerStatus(true, true);

        client.setConnectionParameter(QModbusDevice::NetworkAddressParameter,
                                      QStringLiteral("127.0.0.1"));
        client.setConnectionParameter(QModbusDevice::NetworkPortParameter, port);
        if (!client.connectDevice())
            return false;
        return true;
    }
    void stop() { client.disconnectDevice(); server.stop(); }
};
}

class ModbusTcpStatusTest : public QObject {
    Q_OBJECT
private slots:
    void statusAndAlarmAreIndependent();
    // quality_test coverage (folded: tests/CMakeLists.txt đóng băng cho nhiệm
    // vụ này — tách ra target riêng khi được phép sửa CMake).
    void markSensorStaleMarksOnlyThatSlot();
    void staleAlarmBitClearedAndHr1Recomputed();
    void thresholdAlarmDrivesHr1RegardlessOfTt10();
    void tt10ErrorAloneDoesNotLightHr1();
    void unknownStatusNeverBecomesMeasuring();
    void rtuDropMarksAllSlotsStale();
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

// markSensorStale: chỉ slot được gọi chuyển stale, slot khác nguyên vẹn;
// byte giá trị giữ nguyên (không bịa 0); +4 = 0xFFFF; chất lượng = bit2.
void ModbusTcpStatusTest::markSensorStaleMarksOnlyThatSlot()
{
    Loopback lb;
    QVERIFY(lb.start({7, 9}));
    QTRY_COMPARE_WITH_TIMEOUT(lb.client.state(), QModbusDevice::ConnectedState, 3000);

    lb.server.updateValue(7, 12.5f, 0, false);  // 7: giá trị tốt, không alarm
    lb.server.updateValue(9, -1.5f, 1, true);   // 9: hiệu chuẩn + threshold alarm
    const auto before7 = readUnit(lb.client, 10, 8);
    const auto before9 = readUnit(lb.client, 18, 8);
    QCOMPARE(before7.value(1), quint16(ModbusTcpServerService::kQualityValid));
    QCOMPARE(unpackFloat(before7, 2), 12.5f);
    QCOMPARE(before9.value(1), quint16(ModbusTcpServerService::kQualityValid
                                       | ModbusTcpServerService::kQualityAlarm));

    lb.server.markSensorStale(7);
    const auto after7 = readUnit(lb.client, 10, 8);
    QCOMPARE(after7.value(1), ModbusTcpServerService::kQualityStale);
    QCOMPARE(after7.value(4), ModbusTcpServerService::kStatusEmpty);
    QCOMPARE(unpackFloat(after7, 2), 12.5f);          // byte cũ giữ nguyên
    const auto after9 = readUnit(lb.client, 18, 8);
    QCOMPARE(after9.value(1), before9.value(1));      // slot 9 không đổi
    QCOMPARE(after9.value(4), quint16(1));

    // ID không nằm trong map: no-op, không crash, không lệch slot khác.
    lb.server.markSensorStale(123);
    QCOMPARE(readUnit(lb.client, 18, 8).value(1), before9.value(1));
    // Slot analog hợp lệ thứ hai: hàm per-slot hoạt động đúng trên slot đó.
    lb.server.markSensorStale(9);
    const auto stale9 = readUnit(lb.client, 18, 8);
    QCOMPARE(stale9.value(1), ModbusTcpServerService::kQualityStale);
    QCOMPARE(stale9.value(4), ModbusTcpServerService::kStatusEmpty);
    QCOMPARE(unpackFloat(stale9, 2), -1.5f);          // không bịa 0
    lb.stop();
}

// markSensorStale xoá cờ alarm của slot; HR1 bit2 tính lại theo alarm ngưỡng
// còn lại của các slot khác.
void ModbusTcpStatusTest::staleAlarmBitClearedAndHr1Recomputed()
{
    Loopback lb;
    QVERIFY(lb.start({5, 6}));
    QTRY_COMPARE_WITH_TIMEOUT(lb.client.state(), QModbusDevice::ConnectedState, 3000);

    lb.server.updateValue(5, 100.0f, 0, true);  // alarm ngưỡng
    lb.server.updateValue(6, 1.0f, 0, false);
    QCOMPARE(bool(readUnit(lb.client, 1, 1).value(0) & 0x4), true); // HR1 any alarm

    lb.server.markSensorStale(5);
    const auto stale5 = readUnit(lb.client, 10, 8);
    QCOMPARE(stale5.value(1), ModbusTcpServerService::kQualityStale); // alarm bit xoá
    // Slot 6 không alarm, slot 5 stale (alarm xoá) → HR1 bit2 phải tắt.
    QCOMPARE(bool(readUnit(lb.client, 1, 1).value(0) & 0x4), false);
    lb.stop();
}

// Cảnh báo ngưỡng sáng HR1 bit2 kể cả khi TT10 = "02" (độc lập với TT10).
void ModbusTcpStatusTest::thresholdAlarmDrivesHr1RegardlessOfTt10()
{
    Loopback lb;
    QVERIFY(lb.start({5}));
    QTRY_COMPARE_WITH_TIMEOUT(lb.client.state(), QModbusDevice::ConnectedState, 3000);

    lb.server.updateValue(5, 100.0f, 2, true); // threshold alarm + device error 02
    const auto block = readUnit(lb.client, 10, 8);
    QCOMPARE(block.value(4), quint16(2));      // "02" được công bố nguyên vẹn
    QVERIFY(block.value(1) & ModbusTcpServerService::kQualityAlarm);
    QVERIFY(!(block.value(1) & ModbusTcpServerService::kQualityValid));
    QCOMPARE(bool(readUnit(lb.client, 1, 1).value(0) & 0x4), true); // HR1 sáng theo alarm
    lb.stop();
}

// TT10 "02" một mình (không cảnh báo ngưỡng) KHÔNG được sáng HR1 bit2 —
// lỗi thiết bị là trạng thái ở +4, không phải cảnh báo ngưỡng.
void ModbusTcpStatusTest::tt10ErrorAloneDoesNotLightHr1()
{
    Loopback lb;
    QVERIFY(lb.start({5}));
    QTRY_COMPARE_WITH_TIMEOUT(lb.client.state(), QModbusDevice::ConnectedState, 3000);

    lb.server.updateValue(5, 100.0f, 2, false); // "02", không alarm ngưỡng
    const auto block = readUnit(lb.client, 10, 8);
    QCOMPARE(block.value(4), quint16(2));
    QVERIFY(!(block.value(1) & ModbusTcpServerService::kQualityAlarm));
    QCOMPARE(bool(readUnit(lb.client, 1, 1).value(0) & 0x4), false); // HR1 im lặng
    lb.stop();
}

// +4 = 0xFFFF (không biết) không bao giờ biến thành "Measuring": quality
// không có bit valid.
void ModbusTcpStatusTest::unknownStatusNeverBecomesMeasuring()
{
    Loopback lb;
    QVERIFY(lb.start({5}));
    QTRY_COMPARE_WITH_TIMEOUT(lb.client.state(), QModbusDevice::ConnectedState, 3000);

    lb.server.updateValue(5, 42.0f, ModbusTcpServerService::kStatusEmpty, false);
    const auto block = readUnit(lb.client, 10, 8);
    QCOMPARE(block.value(4), ModbusTcpServerService::kStatusEmpty);
    QCOMPARE(block.value(1), quint16(0)); // không valid, không alarm
    lb.stop();
}

// RTU rớt (polling/rtu mất) → mọi slot stale + 0xFFFF; alarm bit xoá.
void ModbusTcpStatusTest::rtuDropMarksAllSlotsStale()
{
    Loopback lb;
    QVERIFY(lb.start({5, 6}));
    QTRY_COMPARE_WITH_TIMEOUT(lb.client.state(), QModbusDevice::ConnectedState, 3000);
    lb.server.updateValue(5, 10.0f, 0, true);
    lb.server.updateValue(6, 20.0f, 0, false);

    lb.server.setLoggerStatus(true, false); // RTU rớt, vẫn polling
    for (const int base : {10, 18}) {
        const auto block = readUnit(lb.client, base, 8);
        QCOMPARE(block.value(1), ModbusTcpServerService::kQualityStale);
        QCOMPARE(block.value(4), ModbusTcpServerService::kStatusEmpty);
    }
    QCOMPARE(bool(readUnit(lb.client, 1, 1).value(0) & 0x4), false); // alarm xoá theo stale
    lb.stop();
}

QTEST_GUILESS_MAIN(ModbusTcpStatusTest)
#include "modbus_tcp_status_test.moc"
