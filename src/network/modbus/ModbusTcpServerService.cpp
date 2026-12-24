#include "ModbusTcpServerService.h"
#include <QModbusDataUnit>
#include <QDateTime>
#include <QMutexLocker>
#include <QDebug>
#include <cstring>
#include <cmath>
#include <utility>

IMPLEMENT_QML_SINGLETON(ModbusTcpServerService)

ModbusTcpServerService::ModbusTcpServerService(QObject *parent) : QObject(parent) {}

ModbusTcpServerService::~ModbusTcpServerService() {
    stop();
}

void ModbusTcpServerService::start(const QString &bind, int port, int unitId) {
    if (m_state == STATE_LISTENING || m_state == STATE_STARTING) {
        if (m_bind == bind && m_port == port && m_unitId == unitId) return;
        stop();
    }

    m_bind   = bind.isEmpty() ? AppDefaults::bindAnyIPv4 : bind;
    m_port   = port;
    m_unitId = unitId;
    setState(STATE_STARTING);

    if (m_server) { m_server->disconnectDevice(); delete m_server; }
    m_server = new QModbusTcpServer(this);

    // Build initial data map
    QMap<QModbusDataUnit::RegisterType, QModbusDataUnit> regMap;
    regMap[QModbusDataUnit::Coils]           = QModbusDataUnit(QModbusDataUnit::Coils,           0, kBitBlockSize);
    regMap[QModbusDataUnit::DiscreteInputs]  = QModbusDataUnit(QModbusDataUnit::DiscreteInputs,  0, kBitBlockSize);
    regMap[QModbusDataUnit::HoldingRegisters]= QModbusDataUnit(QModbusDataUnit::HoldingRegisters, 0, kHrTotal);
    regMap[QModbusDataUnit::InputRegisters]  = QModbusDataUnit(QModbusDataUnit::InputRegisters,   0, 16);
    m_server->setMap(regMap);

    // Write map version
    m_server->setData(QModbusDataUnit::HoldingRegisters, HR_VERSION, kMapVersion);

    m_server->setConnectionParameter(QModbusDevice::NetworkAddressParameter, m_bind);
    m_server->setConnectionParameter(QModbusDevice::NetworkPortParameter,    m_port);
    m_server->setServerAddress(m_unitId);

    if (!m_server->connectDevice()) {
        setState(STATE_ERROR, m_server->errorString());
        qCritical() << "ModbusTcpServer failed to start:" << m_server->errorString();
        return;
    }

    setState(STATE_LISTENING);
    qInfo() << "Modbus TCP server listening" << m_bind << ":" << m_port << "unit=" << m_unitId;
}

void ModbusTcpServerService::stop() {
    if (m_server) {
        m_server->disconnectDevice();
        m_server->deleteLater();
        m_server = nullptr;
    }
    setState(STATE_STOPPED);
}

void ModbusTcpServerService::setSensorMap(const QList<int> &sensorIds) {
    QMutexLocker lock(&m_mutex);
    m_sensorSlots.clear();
    for (int i = 0; i < sensorIds.size(); ++i)
        m_sensorSlots[sensorIds[i]] = i;

    if (!m_server) return;
    // Clear sensor block
    for (int i = kSensorBase; i < kHrTotal; ++i)
        m_server->setData(QModbusDataUnit::HoldingRegisters, i, 0);
    // Write sensor IDs
    for (auto it = m_sensorSlots.cbegin(); it != m_sensorSlots.cend(); ++it) {
        int base = kSensorBase + it.value() * kSensorStride;
        m_server->setData(QModbusDataUnit::HoldingRegisters, base, quint16(it.key() & 0xFFFF));
        m_server->setData(QModbusDataUnit::HoldingRegisters, base + 1, kQualityStale);
        m_server->setData(QModbusDataUnit::HoldingRegisters, base + 4, kStatusEmpty);
    }
    m_server->setData(QModbusDataUnit::HoldingRegisters, HR_SENSOR_COUNT, quint16(m_sensorSlots.size()));
}

void ModbusTcpServerService::setDiDoMap(const QHash<int,int> &diMap, const QHash<int,int> &doMap) {
    QMutexLocker lock(&m_mutex);
    m_diMap = diMap;
    m_doMap = doMap;

    int ndi = 0;
    for (auto v : diMap) if (v + 1 > ndi) ndi = v + 1;
    int ndo = 0;
    for (auto v : doMap) if (v + 1 > ndo) ndo = v + 1;

    m_diCount = ndi;
    m_doCount = ndo;
    if (m_server) {
        m_server->setData(QModbusDataUnit::HoldingRegisters, HR_NDI, quint16(ndi));
        m_server->setData(QModbusDataUnit::HoldingRegisters, HR_NDO, quint16(ndo));
    }
}

void ModbusTcpServerService::updateValue(int sensorId, float value, quint16 statusCode, bool alarm) {
    QMutexLocker lock(&m_mutex);
    auto it = m_sensorSlots.find(sensorId);
    if (it == m_sensorSlots.end() || !m_server) return;

    int base = kSensorBase + it.value() * kSensorStride;
    quint16 hi, lo;
    packFloat32(value, hi, lo);
    quint32 ts = static_cast<quint32>(QDateTime::currentSecsSinceEpoch());
    quint16 tsHi, tsLo;
    packU32(ts, tsHi, tsLo);

    // Trạng thái TT10 độc lập với cờ chất lượng/cảnh báo ngưỡng.
    const bool knownStatus = statusCode <= kStatusMaint;
    const bool valid = knownStatus && statusCode != kStatusErr && std::isfinite(value);
    quint16 quality = valid ? kQualityValid : 0;
    if (alarm) quality |= kQualityAlarm;
    m_server->setData(QModbusDataUnit::HoldingRegisters, base + 1, quality);
    m_server->setData(QModbusDataUnit::HoldingRegisters, base + 4,
                      knownStatus ? statusCode : kStatusEmpty);
    m_server->setData(QModbusDataUnit::HoldingRegisters, base + 2, hi);
    m_server->setData(QModbusDataUnit::HoldingRegisters, base + 3, lo);
    m_server->setData(QModbusDataUnit::HoldingRegisters, HR_TS_HI, tsHi);
    m_server->setData(QModbusDataUnit::HoldingRegisters, HR_TS_LO, tsLo);
    refreshAnyAlarmBit();
}

void ModbusTcpServerService::markSensorStale(int sensorId) {
    QMutexLocker lock(&m_mutex);
    auto it = m_sensorSlots.find(sensorId);
    if (it == m_sensorSlots.end() || !m_server) return;

    const int base = kSensorBase + it.value() * kSensorStride;
    // Chỉ bit stale: valid/alarm xoá — không bịa alarm hay giá trị 0 cho
    // cảm biến mất dữ liệu. Byte +2..+3 giữ nguyên; client ignoring value
    // khi không valid/stale theo contract. +4 = 0xFFFF (không có dữ liệu).
    m_server->setData(QModbusDataUnit::HoldingRegisters, base + 1, kQualityStale);
    m_server->setData(QModbusDataUnit::HoldingRegisters, base + 4, kStatusEmpty);
    refreshAnyAlarmBit();
}

void ModbusTcpServerService::updateDi(int sensorId, bool state) {
    QMutexLocker lock(&m_mutex);
    auto it = m_diMap.find(sensorId);
    if (it == m_diMap.end() || it.value() < 0 || it.value() >= m_diCount) return;
    if (m_server)
        m_server->setData(QModbusDataUnit::DiscreteInputs, it.value(), state ? 1 : 0);
}

void ModbusTcpServerService::updateDo(int sensorId, bool state) {
    QMutexLocker lock(&m_mutex);
    auto it = m_doMap.find(sensorId);
    if (it == m_doMap.end() || it.value() < 0 || it.value() >= m_doCount) return;
    if (m_server)
        m_server->setData(QModbusDataUnit::Coils, it.value(), state ? 1 : 0);
}

void ModbusTcpServerService::setLoggerStatus(bool polling, bool rtuConnected) {
    QMutexLocker lock(&m_mutex);
    if (!m_server) return;
    quint16 cur = 0;
    m_server->data(QModbusDataUnit::HoldingRegisters, HR_STATUS, &cur);
    quint16 flags = cur & FLAG_ALARM; // preserve alarm bit
    if (polling)      flags |= FLAG_POLLING;
    if (rtuConnected) flags |= FLAG_RTU;
    m_server->setData(QModbusDataUnit::HoldingRegisters, HR_STATUS, flags);
    if (!polling || !rtuConnected) {
        // Mất nguồn dữ liệu: không suy đoán trạng thái thiết bị từ kết nối.
        for (auto slot : std::as_const(m_sensorSlots)) {
            const int base = kSensorBase + slot * kSensorStride;
            m_server->setData(QModbusDataUnit::HoldingRegisters, base + 1, kQualityStale);
            m_server->setData(QModbusDataUnit::HoldingRegisters, base + 4, kStatusEmpty);
        }
        refreshAnyAlarmBit();
    }
}

void ModbusTcpServerService::refreshAnyAlarmBit() {
    if (!m_server) return;
    // HR1 bit2 = "any alarm" theo nghĩa CẢNH BÁO NGƯỠNG (quality bit1), độc
    // lập với mã TT10 ở +4. Lỗi thiết bị "02" là trạng thái thiết bị (đã hiển
    // thị ở +4), không được biến thành cảnh báo ngưỡng ở HR1 — và ngược lại,
    // một cảnh báo ngưỡng không bị TT10 che đi.
    bool anyAlarm = false;
    for (auto slot : std::as_const(m_sensorSlots)) {
        quint16 f = 0;
        m_server->data(QModbusDataUnit::HoldingRegisters, kSensorBase + slot * kSensorStride + 1, &f);
        if (f & kQualityAlarm) { anyAlarm = true; break; }
    }
    quint16 cur = 0;
    m_server->data(QModbusDataUnit::HoldingRegisters, HR_STATUS, &cur);
    quint16 next = (cur & ~FLAG_ALARM) | (anyAlarm ? FLAG_ALARM : 0);
    m_server->setData(QModbusDataUnit::HoldingRegisters, HR_STATUS, next);
}

void ModbusTcpServerService::packFloat32(float v, quint16 &hi, quint16 &lo) const {
    quint32 raw; std::memcpy(&raw, &v, sizeof(float));
    packU32(raw, hi, lo);
}
void ModbusTcpServerService::packU32(quint32 v, quint16 &hi, quint16 &lo) const {
    hi = quint16(v >> 16); lo = quint16(v & 0xFFFF);
}

void ModbusTcpServerService::setState(const QString &s, const QString &err) {
    bool cs = (s != m_state), ce = (err != m_lastError);
    m_state = s; m_lastError = err;
    if (cs) emit stateChanged();
    if (ce) emit lastErrorChanged();
}
