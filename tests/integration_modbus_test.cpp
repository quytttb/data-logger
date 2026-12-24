#include "core/MonitorController.h"
#include "core/MonitorModel.h"
#include "data/db/Database.h"
#include "data/repositories/AppConfigDao.h"
#include "data/repositories/SensorDao.h"
#include "network/modbus/ModbusWorker.h"
#include <QFile>
#include <QModbusDataUnit>
#include <QModbusReply>
#include <QModbusRtuSerialClient>
#include <QScopeGuard>
#include <QSerialPort>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>

#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <unistd.h>

namespace {
quint16 rtuCrc(const QByteArray &bytes)
{
    quint16 crc = 0xffff;
    for (const unsigned char byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xa001 : 0);
    }
    return crc;
}

void appendCrc(QByteArray &bytes)
{
    const quint16 crc = rtuCrc(bytes);
    bytes.append(char(crc & 0xff));
    bytes.append(char(crc >> 8));
}

class RtuPeer {
public:
    using Reply = std::function<QByteArray(const QByteArray &)>;

    bool open(Reply reply)
    {
        const int fd = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0)
            return false;
        if (!m_master.open(fd, QIODevice::ReadWrite | QIODevice::Unbuffered,
                           QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return false;
        }
        if (::grantpt(fd) != 0 || ::unlockpt(fd) != 0)
            return false;
        const char *slavePath = ::ptsname(fd);
        if (!slavePath)
            return false;
        port = QString::fromLocal8Bit(slavePath);

        m_notifier = std::make_unique<QSocketNotifier>(fd, QSocketNotifier::Read);
        QObject::connect(m_notifier.get(), &QSocketNotifier::activated, m_notifier.get(),
                         [this, fd, reply = std::move(reply)] {
            char buf[64];
            const auto size = ::read(fd, buf, sizeof(buf));
            if (size <= 0)
                return;
            m_buffered.append(buf, size);
            while (m_buffered.size() >= 8) {
                const auto frame = m_buffered.first(8);
                m_buffered.remove(0, 8);
                if (rtuCrc(frame) != 0) {
                    error = QStringLiteral("CRC sai: ") + QString::fromLatin1(frame.toHex());
                    return;
                }
                auto response = reply(frame);
                if (response.isEmpty())
                    continue;
                appendCrc(response);
                if (::write(fd, response.constData(), response.size()) != response.size()) {
                    error = QStringLiteral("Không ghi được khung RTU trả lời");
                    return;
                }
            }
        });
        return true;
    }

    QString port;
    QString error;

private:
    QByteArray m_buffered;
    QFile m_master;
    std::unique_ptr<QSocketNotifier> m_notifier;
};
}

// Qt thực sự mở serial và gửi RTU qua PTY Linux. Slave số 1 trả 25.0 °C;
// slave số 2 giữ im lặng. Không cần subprocess hay thư viện Python ngoài.
class TestIntegrationModbus : public QObject
{
    Q_OBJECT

private slots:
    void readsAgainAfterSilentSlave()
    {
        QList<int> requests;
        RtuPeer peer;
        QVERIFY2(peer.open([&](const QByteArray &frame) -> QByteArray {
            const int id = static_cast<unsigned char>(frame.at(0));
            if ((id != 1 && id != 2) || frame.sliced(1, 5) != QByteArray::fromHex("0300000001")) {
                peer.error = QStringLiteral("Khung RTU không đúng: ") + QString::fromLatin1(frame.toHex());
                return {};
            }
            requests.append(id);
            return id == 2 ? QByteArray() : QByteArray::fromHex("01030200fa");
        }), "Không tạo được pseudo-terminal Linux");

        QModbusRtuSerialClient client;
        client.setConnectionParameter(QModbusDevice::SerialPortNameParameter, peer.port);
        client.setConnectionParameter(QModbusDevice::SerialBaudRateParameter, 9600);
        client.setConnectionParameter(QModbusDevice::SerialDataBitsParameter, QSerialPort::Data8);
        client.setConnectionParameter(QModbusDevice::SerialParityParameter, QSerialPort::NoParity);
        client.setConnectionParameter(QModbusDevice::SerialStopBitsParameter, QSerialPort::OneStop);
        client.setTimeout(600);
        client.setNumberOfRetries(0);
        QVERIFY2(client.connectDevice(), qPrintable(client.errorString()));

        const QModbusDataUnit request(QModbusDataUnit::HoldingRegisters, 0, 1);
        for (int id : {1, 2, 1}) {
            auto *reply = client.sendReadRequest(request, id);
            QVERIFY(reply);
            QTRY_VERIFY_WITH_TIMEOUT(reply->isFinished(), 3000);
            QVERIFY2(peer.error.isEmpty(), qPrintable(peer.error));
            if (id == 2) {
                QCOMPARE(reply->error(), QModbusDevice::TimeoutError);
                QCOMPARE(client.state(), QModbusDevice::ConnectedState);
            } else {
                QVERIFY2(reply->error() == QModbusDevice::NoError,
                         qPrintable(reply->errorString()));
                QCOMPARE(reply->result().valueCount(), 1);
                QCOMPARE(reply->result().value(0), 250);
            }
            reply->deleteLater();
        }
        QCOMPARE(requests, (QList<int>{1, 2, 1}));
    }

    void workerKeepsHealthyChannelAndDoesNotPublishNaNAsZero()
    {
        enum class Phase { Good, Silent, Invalid, Recovered };
        Phase phase = Phase::Good;
        bool observedA = false;
        int readsB = 0;
        int unavailableA = 0;
        int unavailableB = 0;
        bool transportLost = false;
        QList<double> publishedA;
        RtuPeer peer;
        QVERIFY(peer.open([&](const QByteArray &frame) -> QByteArray {
            const int id = static_cast<unsigned char>(frame.at(0));
            if ((id != 1 && id != 2) || frame.sliced(1, 5) != QByteArray::fromHex("0300000002")) {
                peer.error = QStringLiteral("Khung poll worker không đúng: ") + QString::fromLatin1(frame.toHex());
                return {};
            }
            if (id == 2)
                return QByteArray::fromHex("02030441200000"); // 10.0
            observedA = true;
            switch (phase) {
            case Phase::Good: return QByteArray::fromHex("01030440a00000"); // 5.0
            case Phase::Silent: return {};
            case Phase::Invalid: return QByteArray::fromHex("0103047fc00000"); // NaN
            case Phase::Recovered: return QByteArray::fromHex("01030400000000"); // 0.0 thật
            }
            return {};
        }));

        ModbusWorker worker;
        worker.configure(peer.port, 9600, 8, QStringLiteral("N"), 1, 1, 1);
        const auto sensor = [](int id, int slave) {
            return QVariantMap{{"id", id}, {"slave_id", slave}, {"register_address", 0},
                               {"data_type", "float32"}, {"data_format", "ABCD"}, {"sensor_type", "ANALOG"}};
        };
        worker.setSensors({sensor(41, 1), sensor(42, 2)});
        connect(&worker, &ModbusWorker::connectionChanged, this,
                [&](bool connected) { transportLost |= !connected; });
        connect(&worker, &ModbusWorker::sensorUnavailable, this, [&](int id, const QString &) {
            if (id == 41)
                ++unavailableA;
            else if (id == 42)
                ++unavailableB;
        });
        connect(&worker, &ModbusWorker::dataReady, this, [&](const QVariantMap &reading) {
            const auto value = reading.value("value");
            if (!value.isValid() || value.isNull() || !reading.value("valid", true).toBool())
                return;
            if (reading.value("sensor_id").toInt() == 41)
                publishedA.append(value.toDouble());
            else if (reading.value("sensor_id").toInt() == 42 && observedA && value.toDouble() == 10.0)
                ++readsB;
        });
        worker.start();

        for (const auto target : {Phase::Good, Phase::Silent, Phase::Invalid, Phase::Recovered}) {
            phase = target;
            QTRY_VERIFY_WITH_TIMEOUT(readsB > 0, 5000);
            QVERIFY2(peer.error.isEmpty(), qPrintable(peer.error));
            QVERIFY(!transportLost);
            QCOMPARE(unavailableB, 0);
            if (target == Phase::Silent)
                QCOMPARE(unavailableA, 1);
            if (target == Phase::Good)
                QCOMPARE(publishedA, (QList<double>{5.0}));
            else if (target == Phase::Recovered)
                QCOMPARE(publishedA, (QList<double>{0.0}));
            else if (target == Phase::Silent)
                QVERIFY2(publishedA.isEmpty(), "Slave không trả lời nhưng worker vẫn phát giá trị");
            else
                QVERIFY2(publishedA.isEmpty(), "Khung NaN bị worker phát thành giá trị đo");
            readsB = 0;
            observedA = false;
            publishedA.clear();
        }
        worker.stop();
    }

    void workerDoesNotTurnDigitalExceptionIntoOff()
    {
        bool sendException = false;
        bool exceptionSent = false;
        bool readOtherAfterException = false;
        bool digitalUnavailable = false;
        QList<double> validDigital;
        RtuPeer peer;
        QVERIFY(peer.open([&](const QByteArray &frame) -> QByteArray {
            const auto request = frame.first(6);
            if (request == QByteArray::fromHex("010200000001")) {
                if (sendException) {
                    exceptionSent = true;
                    return QByteArray::fromHex("018202"); // Slave báo Illegal Data Address.
                }
                return QByteArray::fromHex("01020101"); // DI ON thật.
            }
            if (request == QByteArray::fromHex("020300000001"))
                return QByteArray::fromHex("0203020019");
            peer.error = QStringLiteral("Khung DI/ANALOG không đúng: ") + QString::fromLatin1(frame.toHex());
            return {};
        }));

        ModbusWorker worker;
        worker.configure(peer.port, 9600, 8, QStringLiteral("N"), 1, 1, 1);
        worker.setSensors({
            {{"id", 1}, {"slave_id", 1}, {"register_address", 0}, {"sensor_type", "DI"}},
            {{"id", 2}, {"slave_id", 2}, {"register_address", 0}, {"sensor_type", "ANALOG"}},
        });
        connect(&worker, &ModbusWorker::sensorUnavailable, this, [&](int id, const QString &) {
            digitalUnavailable |= id == 1;
        });
        connect(&worker, &ModbusWorker::dataReady, this, [&](const QVariantMap &reading) {
            const auto value = reading.value("value");
            if (!value.isValid() || value.isNull() || !reading.value("valid", true).toBool())
                return;
            if (reading.value("sensor_id").toInt() == 1)
                validDigital.append(value.toDouble());
            else if (reading.value("sensor_id").toInt() == 2 && exceptionSent && value.toDouble() == 25.0)
                readOtherAfterException = true;
        });
        worker.start();
        QTRY_COMPARE_WITH_TIMEOUT(validDigital, (QList<double>{1.0}), 5000);
        validDigital.clear();
        sendException = true;
        QTRY_VERIFY_WITH_TIMEOUT(readOtherAfterException, 5000);
        QVERIFY2(peer.error.isEmpty(), qPrintable(peer.error));
        QVERIFY2(validDigital.isEmpty(), "Exception DI bị worker phát thành OFF/0");
        QVERIFY(digitalUnavailable);
        worker.stop();
    }

    void monitorClearsOnlyUnavailableChannelAndRecovers()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QByteArray oldDataDir = qgetenv("DATALOGGER_DATA_DIR");
        qputenv("DATALOGGER_DATA_DIR", tmp.path().toUtf8());
        const auto restoreEnv = qScopeGuard([&] {
            if (oldDataDir.isNull())
                qunsetenv("DATALOGGER_DATA_DIR");
            else
                qputenv("DATALOGGER_DATA_DIR", oldDataDir);
        });

        bool silent = false;
        bool recovered = false;
        RtuPeer peer;
        QVERIFY(peer.open([&](const QByteArray &frame) -> QByteArray {
            const auto request = frame.first(6);
            if (request.startsWith(QByteArray::fromHex("010300"))
                && request.last(2) == QByteArray::fromHex("0001")) {
                if (silent) {
                    if (request.at(3) == 0)
                        return {};
                    return QByteArray::fromHex("018302"); // Các kênh A khác trả exception.
                }
                return QByteArray::fromHex(recovered ? "0103020014" : "0103020005");
            }
            if (request == QByteArray::fromHex("020300000001"))
                return QByteArray::fromHex(silent ? "020302001e" : "0203020019");
            peer.error = QStringLiteral("Khung monitor không đúng: ") + QString::fromLatin1(frame.toHex());
            return {};
        }));
        QVERIFY(Database::init(tmp.filePath(QStringLiteral("monitor-fixture.sqlite"))));
        Sensor a;
        a.name = QStringLiteral("A");
        a.decimals = 1;
        Sensor b = a;
        b.name = QStringLiteral("B");
        b.slaveId = 2;
        {
            ScopedDbConnection db;
            AppConfigDao cfgDao(db);
            auto cfg = cfgDao.load();
            cfg.serialPort = peer.port;
            cfg.serialBaudrate = 9600;
            cfg.serialParity = QStringLiteral("N");
            cfg.pollInterval = 1;
            QVERIFY(cfgDao.save(cfg));
            SensorDao dao(db);
            QVERIFY(dao.save(a));
            // Tất cả 12 kênh trên A gặp lỗi trước khi đến kênh B tốt trong
            // cùng lượt. Lỗi kênh không được kích hoạt backoff toàn bus.
            for (int address = 1; address < 12; ++address) {
                Sensor extra;
                extra.name = QStringLiteral("A-%1").arg(address);
                extra.registerAddress = address;
                QVERIFY(dao.save(extra));
            }
            QVERIFY(dao.save(b));
        }

        MonitorModel model(nullptr);
        MonitorController controller(&model);
        const auto stop = qScopeGuard([&] { controller.stopPollingSync(); });
        const auto reading = [&](int id) -> QVariantMap {
            for (const auto &item : controller.readingsSnapshot().value("sensors").toList()) {
                const auto entry = item.toMap();
                if (entry.value("sensor_id").toInt() == id)
                    return entry;
            }
            return {};
        };
        const auto cardValue = [&](int id) -> QString {
            for (int i = 0; i < model.rowCount(); ++i) {
                const auto row = model.index(i, 0);
                if (model.data(row, MonitorModel::SensorIdRole).toInt() == id)
                    return model.data(row, MonitorModel::ValueRole).toString();
            }
            return {};
        };
        controller.startPolling();
        QTRY_COMPARE_WITH_TIMEOUT(cardValue(a.id), QStringLiteral("5.0"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(cardValue(b.id), QStringLiteral("25.0"), 5000);
        QVERIFY(reading(a.id).value("valid").toBool());
        silent = true;
        QTRY_COMPARE_WITH_TIMEOUT(cardValue(a.id), QStringLiteral("—"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(cardValue(b.id), QStringLiteral("30.0"), 5000);
        QVERIFY(controller.rtuConnected());
        const auto unavailable = reading(a.id);
        QVERIFY(!unavailable.isEmpty());
        QVERIFY(!unavailable.value("valid").toBool());
        QVERIFY(unavailable.value("value").isNull());
        QVERIFY(unavailable.value("status").toString().isEmpty());
        QVERIFY(reading(b.id).value("valid").toBool());
        QVERIFY(controller.isPolling() && !controller.isStopping() && !controller.isRetrying());
        silent = false;
        recovered = true;
        QTRY_COMPARE_WITH_TIMEOUT(cardValue(a.id), QStringLiteral("20.0"), 5000);
        QVERIFY(reading(a.id).value("valid").toBool());
        QVERIFY2(peer.error.isEmpty(), qPrintable(peer.error));
        controller.stopPolling();
        QTRY_VERIFY_WITH_TIMEOUT(!controller.isPolling() && !controller.isStopping(), 5000);
    }
};

QTEST_GUILESS_MAIN(TestIntegrationModbus)
#include "integration_modbus_test.moc"
