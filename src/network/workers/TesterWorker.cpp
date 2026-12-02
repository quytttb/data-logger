#include "TesterWorker.h"
#include "utils/modbus/ModbusCodec.h"
#include <QSerialPort>
#include <QDebug>
#include <cmath>

namespace {
constexpr int kClientTimeoutMs = 1000;  // Modbus client response timeout
// Chờ reply luôn có timeout (AGENTS rule): 2× client timeout + margin.
constexpr int kReplyWaitMs = kClientTimeoutMs * 2 + 500;
}

TesterWorker::TesterWorker(QObject *parent) : QObject(parent) {}

TesterWorker::~TesterWorker() {
    m_awaiter.abort();
    if (m_client) {
        m_client->disconnectDevice();
        delete m_client;
        m_client = nullptr;
    }
}

void TesterWorker::doConnect(const QString &port, int baudrate,
                              int bytesize, const QString &parity, int stopbits) {
    if (port.trimmed().isEmpty()) {
        emit connectionResult(false, QStringLiteral("No serial port selected."));
        emit messageSent(QStringLiteral("Error"),
            QStringLiteral("No serial port selected."));
        return;
    }
    // Single-owner: monitor (hoặc tiến trình khác) đang giữ cổng thì báo
    // busy thay vì mở chồng client lên cùng port (SEGV core 19:13 Pi .15).
    if (!acquirePort(port)) {
        emit connectionResult(false,
            QStringLiteral("Serial port busy: %1").arg(port));
        emit messageSent(QStringLiteral("Error"),
            QStringLiteral("Serial port busy: %1. Stop monitoring or try again.").arg(port));
        return;
    }
    if (m_client) {
        // Reconnect khi idle: hủy scan/await cũ (bản block cũ để scan chạy
        // tiếp trên client mới — sai). Op mới không bị busy reject ở đây vì
        // doConnect là op quản lý kết nối, không phải op dữ liệu.
        m_awaiter.abort();
        finishScan();
        m_client->disconnectDevice();
        m_client->deleteLater();
        m_client = nullptr;
        m_connected = false;
    }

    m_client = new QModbusRtuSerialClient(this);
    ModbusRtuHelper::configureRtuClient(m_client, port, baudrate, bytesize,
                                          parity, stopbits, kClientTimeoutMs);

    if (m_client->connectDevice()) {
        m_connected = true;
        emit connectionResult(true,
            QStringLiteral("Connected: %1 @ %2 baud").arg(port).arg(baudrate));
    } else {
        m_client->deleteLater();
        m_client = nullptr;
        releasePort();
        emit connectionResult(false,
            QStringLiteral("Failed to connect: %1").arg(port));
        emit messageSent(QStringLiteral("Error"),
            QStringLiteral("Failed to connect to %1").arg(port));
    }
}

bool TesterWorker::acquirePort(const QString &port) {
    if (m_portGuard.has_value()) return true;
    auto g = ModbusPortGuard::Guard::tryLock();
    if (!g) return false;
    // Probe: port bị tiến trình ngoài giữ (minicom...) thì cũng báo busy.
    // Mở + đóng ngay lập tức, vô hại với pty/tty thật.
    QSerialPort probe;
    probe.setPortName(port);
    if (!probe.open(QIODevice::ReadWrite))
        return false; // g hủy ở đây → unlock đúng 1 lần
    probe.close();
    m_portGuard = std::move(g);
    return true;
}

void TesterWorker::releasePort() {
    m_portGuard.reset(); // RAII unlock đúng 1 lần, kể cả gọi thừa
}

void TesterWorker::doDisconnect() {
    m_awaiter.abort();
    finishScan(); // chỉ emit scanFinished nếu scan đang chạy
    if (m_client) {
        m_client->disconnectDevice();
        m_client->deleteLater();
        m_client = nullptr;
        m_connected = false;
        emit connectionResult(false, QStringLiteral("Disconnected"));
    }
    releasePort();
}

// ── Async await core (1 in-flight tại 1 thời điểm, cùng thread) ──

bool TesterWorker::checkBusy(const char *op) {
    if (m_awaiter.isBusy() || m_scanning) {
        emit messageSent(QStringLiteral("Busy"),
            QStringLiteral("%1 ignored: another operation is running.")
                .arg(QString::fromUtf8(op)));
        return true;
    }
    return false;
}

void TesterWorker::finishScan() {
    if (!m_scanning) return;
    m_scanning = false;
    emit scanFinished();
}

void TesterWorker::doWriteSingle(const QString &registerType, int address,
                                  const QString &valueStr, int slaveId,
                                  const QString &dataType) {
    if (!m_connected || !m_client) {
        emit messageSent(QStringLiteral("Error"), QStringLiteral("Not connected."));
        return;
    }
    if (checkBusy("Write")) return;

    const QString reg = ModbusCodec::normalizeRegisterType(registerType);
    if (reg == QStringLiteral("coil")) {
        const bool coilVal = valueStr.trimmed() == QStringLiteral("1")
                          || valueStr.trimmed().toLower() == QStringLiteral("true");
        writeCoilInternal(slaveId, address, coilVal);
        return;
    }

    bool convOk = false;
    const double val = valueStr.toDouble(&convOk);
    if (!convOk) {
        emit messageSent(QStringLiteral("Error"), QStringLiteral("Invalid numeric value."));
        return;
    }

    const QVector<quint16> regs = ModbusCodec::encodeRegisters(val, dataType, QStringLiteral("AB"));
    if (regs.isEmpty()) {
        emit writeCompleted({{QStringLiteral("ok"), false},
                             {QStringLiteral("error"), QStringLiteral("Value out of range or NaN/Inf for ") + dataType}});
        return;
    }

    QModbusDataUnit unit(QModbusDataUnit::HoldingRegisters, address, regs.size());
    for (int i = 0; i < regs.size(); ++i) unit.setValue(i, regs[i]);
    auto *reply = m_client->sendWriteRequest(unit, slaveId);
    if (!reply) {
        emit messageSent(QStringLiteral("Error"), QStringLiteral("No reply object."));
        return;
    }
    m_awaiter.sendAndAwait(reply, kReplyWaitMs,
            [this](QModbusReply *reply, bool timedOut) {
        if (timedOut || !reply) {
            emit writeCompleted({{QStringLiteral("ok"), false},
                                 {QStringLiteral("error"), QStringLiteral("Response timeout")}});
            return;
        }
        emit writeCompleted({{QStringLiteral("ok"), reply->error() == QModbusDevice::NoError},
                             {QStringLiteral("error"), reply->errorString()}});
    });
}

void TesterWorker::writeCoilInternal(int slaveId, int address, bool value) {
    if (!m_connected || !m_client) return;
    QModbusDataUnit unit(QModbusDataUnit::Coils, address, 1);
    unit.setValue(0, value ? 1 : 0);
    auto *reply = m_client->sendWriteRequest(unit, slaveId);
    if (!reply) return;
    m_awaiter.sendAndAwait(reply, kReplyWaitMs,
            [this](QModbusReply *reply, bool timedOut) {
        if (timedOut || !reply) {
            emit writeCompleted({{QStringLiteral("ok"), false},
                                 {QStringLiteral("error"), QStringLiteral("Response timeout")}});
            return;
        }
        emit writeCompleted({{QStringLiteral("ok"), reply->error() == QModbusDevice::NoError}});
    });
}

void TesterWorker::doScanSlavesByAddr(int startAddr, int endAddr, int registersPerRead,
                                       const QString &registerType, const QString &dataType,
                                       int slaveId, const QString &dataFormat) {
    if (!m_connected || !m_client) {
        emit messageSent(QStringLiteral("Error"), QStringLiteral("Not connected."));
        emit scanFinished(); // controller có thể đã chuyển sang Scanning khi slot tới
        return;
    }
    if (startAddr > endAddr) {
        emit messageSent(QStringLiteral("Error"),
                          QStringLiteral("Start address must be \u2264 end address."));
        emit scanFinished();
        return;
    }
    if (checkBusy("Scan")) { emit scanFinished(); return; }

    const QString reg = ModbusCodec::normalizeRegisterType(registerType);

    ++m_scanGeneration;
    m_scanning = true;
    m_scanStep  = qMax(1, registersPerRead);
    m_scanTotal = (endAddr - startAddr) / m_scanStep + 1;
    m_scanCur = 0;
    m_scanAddrCur = startAddr;
    m_scanAddrEnd = endAddr;
    m_scanSlave = slaveId;
    m_scanRegEnum = ModbusCodec::toRegisterEnum(reg);
    m_scanDataType = dataType;
    m_scanDataFormat = dataFormat;
    scanAddrStep();
}

void TesterWorker::scanAddrStep() {
    if (!m_scanning || !m_connected || !m_client) { finishScan(); return; }
    if (m_scanAddrCur > m_scanAddrEnd) { finishScan(); return; }
    const int addr = m_scanAddrCur;
    m_scanAddrCur += m_scanStep;
    emit scanProgressUpdated(++m_scanCur, m_scanTotal);

    const int count = (m_scanRegEnum == QModbusDataUnit::Coils
                    || m_scanRegEnum == QModbusDataUnit::DiscreteInputs)
        ? 1 : qMax(1, ModbusCodec::registerCountForDataType(m_scanDataType));

    QModbusDataUnit request(m_scanRegEnum, addr, count);
    auto *reply = m_client->sendReadRequest(request, m_scanSlave);
    if (!reply) {
        emit messageSent(QStringLiteral("Error"),
                         QStringLiteral("Unable to send Modbus scan request."));
        finishScan();
        return;
    }

    const quint64 generation = m_scanGeneration;
    m_awaiter.sendAndAwait(reply, kReplyWaitMs, [this, addr, generation](QModbusReply *reply, bool timedOut) {
        // Stop/reconnect tăng generation; bỏ toàn bộ result/continuation muộn
        // của scan đã hủy, không ảnh hưởng lệnh ghi độc lập.
        if (!m_scanning || generation != m_scanGeneration)
            return;
        if (timedOut || !reply) {
            queueScanAddrStep(generation);
            return;
        }
        if (reply->error() == QModbusDevice::NoError) {
            const double raw = ModbusCodec::decodeDataUnit(
                reply->result(), m_scanDataType, m_scanDataFormat);
            emit scanResultByAddress(addr, formatDecodedValue(raw, m_scanDataType));
        }
        queueScanAddrStep(generation);
    });
}

void TesterWorker::queueScanAddrStep(quint64 generation) {
    QMetaObject::invokeMethod(this, [this, generation] {
        if (m_scanning && generation == m_scanGeneration)
            scanAddrStep();
    }, Qt::QueuedConnection);
}

void TesterWorker::doStopScan() {
    if (!m_scanning)
        return;
    ++m_scanGeneration;
    // Khi m_scanning=true, invariant 1-in-flight bảo đảm awaiter thuộc scan;
    // vì vậy không thể hủy nhầm write đang chạy.
    m_awaiter.abort();
    finishScan();
}

// ── Helpers ────────────────────────────────────────────────────────────────

QString TesterWorker::formatDecodedValue(double raw, const QString &dataType) const {
    if (dataType == QStringLiteral("float32"))
        return QString::number(raw, 'f', 4);
    if (std::floor(raw) == raw)
        return QString::number(qint64(raw));
    return QString::number(raw, 'g', 6);
}
