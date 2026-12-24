#include "ModbusWorker.h"
#include "utils/modbus/Formula.h"
#include "utils/modbus/ModbusCodec.h"
#include "utils/tt10/Tt10Status.h"
#include <QModbusDataUnit>
#include <QDateTime>
#include <QtDebug>
#include <QSet>
#include <QPair>
#include <cmath>
#include <limits>
#include <utility>

namespace {
constexpr int kHeartbeatIntervalMs = 5000;  // liveness ping to MonitorController
}

ModbusWorker::ModbusWorker(QObject *parent) : QObject(parent) {}

ModbusWorker::~ModbusWorker() {
    // m_client cleanup is handled by stop() which runs on the correct thread.
    // By the time the destructor is called (via deleteLater after thread finished),
    // stop() has already run and disconnected/deleted the client.
}

void ModbusWorker::setAlarmBehavior(double hysteresis, bool doFailSafeOnReconnect) {
    m_alarmHysteresis = (hysteresis >= 0.0) ? hysteresis : 0.0;
    m_doFailSafeOnReconnect = doFailSafeOnReconnect;
}

bool ModbusWorker::evaluateAlarmWithHysteresis(double value,
                                               bool wasAlarm,
                                               const QString &prevAlarmType,
                                               bool hasMin, double minTh,
                                               bool hasMax, double maxTh,
                                               double hysteresis,
                                               QString &alarmTypeOut) {
    alarmTypeOut.clear();
    const double hyst = (hysteresis >= 0.0) ? hysteresis : 0.0;
    const bool prevHadMin = wasAlarm && prevAlarmType.contains("min");
    const bool prevHadMax = wasAlarm && prevAlarmType.contains("max");

    // Audit M5: when already in alarm for a given threshold, require the value
    // to move back PAST the safe side of the band (hysteresis) before
    // releasing, so relays don't chatter around the threshold.
    bool minActive = hasMin && (prevHadMin ? value <= minTh + hyst
                                           : value <= minTh);
    bool maxActive = hasMax && (prevHadMax ? value >= maxTh - hyst
                                           : value >= maxTh);

    if (minActive) alarmTypeOut = "min";
    if (maxActive) alarmTypeOut = alarmTypeOut.isEmpty() ? "max" : "min+max";

    return minActive || maxActive;
}

void ModbusWorker::configure(const QString &port, int baudrate, int bytesize,
                              const QString &parity, int stopbits, int timeout,
                              int defaultPollInterval) {
    m_port = port;
    m_baudrate = baudrate;
    m_bytesize = bytesize;
    m_parity = parity;
    m_stopbits = stopbits;
    m_timeout = timeout * 1000;           // convert s → ms
    m_defaultPollInterval = defaultPollInterval * 1000; // s → ms
}

void ModbusWorker::setSensors(const QList<QVariantMap> &sensors) {
    m_sensors = sensors;
}

void ModbusWorker::setDigitalIos(const QHash<int, QList<QVariantMap>> &ioMap) {
    m_digitalIos = ioMap;
}

void ModbusWorker::start() {
    m_running = true;
    // Phiên polling mới: trạng thái chất lượng per-sensor bắt đầu từ đầu,
    // mốc monotonic QElapsedTimer khởi động lại cùng lúc (giá trị lưu trong
    // m_lastGoodMs là ms theo m_uptime — không đổi theo giờ hệ thống).
    m_lastGoodMs.clear();
    m_unavailableLatched.clear();
    m_uptime.start();

    m_client = new QModbusRtuSerialClient(this);

    m_heartbeatTimer = new QTimer(this);
    m_heartbeatTimer->setInterval(kHeartbeatIntervalMs);
    connect(m_heartbeatTimer, &QTimer::timeout, this, &ModbusWorker::onHeartbeatTimer);
    m_heartbeatTimer->start();

    if (!connectToPort()) {
        // Start retry timer
        QTimer::singleShot(m_backoffMs, this, &ModbusWorker::tryReconnect);
        return;
    }
    // connectToPort đã ensure poll timer + kick round poll đầu.
}

void ModbusWorker::stop() {
    m_running = false;
    // Hủy await đang treo + xóa queue: mọi continuation kiểm tra m_running
    // nên không chạy tiếp; cùng thread nên tuyệt đối an toàn.
    m_awaiter.abort();
    m_opQueue.clear();
    m_pumpActive = false;
    if (m_pollTimer)      m_pollTimer->stop();
    if (m_heartbeatTimer) m_heartbeatTimer->stop();
    if (m_client)         m_client->disconnectDevice();
    releasePort();
    emit workerStopped();
}

void ModbusWorker::ensurePollTimer() {
    if (!m_pollTimer) {
        m_pollTimer = new QTimer(this);
        m_pollTimer->setInterval(m_defaultPollInterval);
        connect(m_pollTimer, &QTimer::timeout, this, &ModbusWorker::onPollTimer);
    }
    if (!m_pollTimer->isActive())
        m_pollTimer->start();
}

// ── Async serial pump ────────────────────────────────────────────────
// Mọi request Modbus đi qua FIFO, mỗi lúc 1 in-flight. Mỗi step gửi request
// rồi trả về event loop; finished/timeout chạy continuation. Không
// QEventLoop lồng, không block — stop() chỉ cần hủy await + xóa queue.

void ModbusWorker::enqueueOp(std::function<void()> op) {
    m_opQueue.append(std::move(op));
    if (!m_pumpActive)
        pumpNextOp();
}

void ModbusWorker::pumpNextOp() {
    if (!m_running) {
        m_opQueue.clear();
        m_pumpActive = false;
        return;
    }
    if (m_opQueue.isEmpty()) {
        m_pumpActive = false;
        return;
    }
    m_pumpActive = true;
    auto op = std::move(m_opQueue.first());
    m_opQueue.pop_front();
    op(); // async: kết thúc bằng opDone()
}

void ModbusWorker::opDone() {
    if (!m_running) {
        m_opQueue.clear();
        m_pumpActive = false;
        return;
    }
    pumpNextOp();
}

bool ModbusWorker::acquirePort() {
    if (m_portGuard.has_value()) return true;
    m_portGuard = ModbusPortGuard::Guard::tryLock();
    return m_portGuard.has_value();
}

void ModbusWorker::releasePort() {
    m_portGuard.reset(); // RAII unlock đúng 1 lần, kể cả gọi thừa
}

bool ModbusWorker::connectToPort() {
    if (!m_client)
        m_client = new QModbusRtuSerialClient(this); // recreate after timeout reset

    // Single-owner: Tester đang giữ cổng thì báo busy, thử lại sau (backoff).
    if (!acquirePort()) {
        m_connected = false;
        emit modbusError(QStringLiteral("Serial port busy, retrying %1").arg(m_port));
        return false;
    }

    ModbusRtuHelper::configureRtuClient(m_client, m_port, m_baudrate, m_bytesize,
                                          m_parity, m_stopbits, m_timeout);

    if (m_client->connectDevice()) {
        m_connected = true;
        m_backoffMs = kInitialBackoffMs;
        emit connectionChanged(true);
        qInfo() << "ModbusWorker: connected to" << m_port;
        // Audit M5: fail-safe policy is configurable. Default (true) forces a
        // known-OFF coil state on (re)connect so a stale latched relay can
        // never disagree with the app's reported state. Reset coil là op đầu
        // trong pump nên xong mới tới round poll (giữ đúng thứ tự bản block).
        // Khi fail-safe tắt: quên cache để poll sau tự converge (không ghi
        // coil ngay) — giữ nguyên M5.
        if (m_doFailSafeOnReconnect) {
            enqueueOp([this]() {
                resetDoCoilsAsync([this]() { opDone(); });
            });
        } else {
            // Forget cached alarm/coil state so the next poll re-establishes
            // the desired coil values, but do NOT write the coils now.
            m_alarmStates.clear();
            m_alarmTypes.clear();
            m_doStates.clear(); // unknown physical state → updateDoCoils rewrites
        }
        ensurePollTimer();
        onPollTimer(); // enqueue round poll (chạy sau reset op trong pump)
        return true;
    }

    m_connected = false;
    emit connectionChanged(false);
    emit modbusError(QStringLiteral("Cannot connect to %1").arg(m_port));
    return false;
}

void ModbusWorker::tryReconnect() {
    if (!m_running) return;
    // Thành công: reset coil + kick poll đã làm trong connectToPort.
    // Thất bại: backoff rồi thử lại.
    if (!connectToPort()) {
        m_backoffMs = qMin(m_backoffMs * 2, kBackoffMax);
        QTimer::singleShot(m_backoffMs, this, &ModbusWorker::tryReconnect);
    }
}

void ModbusWorker::onPollTimer() {
    if (!m_running) return;
    if (!m_connected || !m_client || m_client->state() != QModbusDevice::ConnectedState) {
        if (m_pollTimer) m_pollTimer->stop();
        m_connected = false;
        emit connectionChanged(false);
        emit modbusError(QStringLiteral("Connection lost on %1").arg(m_port));
        m_backoffMs = kInitialBackoffMs;
        QTimer::singleShot(m_backoffMs, this, &ModbusWorker::tryReconnect);
        return;
    }
    // Stale theo lần đọc tốt cuối: cảm biến từng có dữ liệu mà quá hạn không
    // có lần đọc tốt nào → unavailable (mất dữ liệu lâu không kịp báo lỗi).
    checkStaleSensors();
    // Round trước chưa xong (timeout chồng chất) — bỏ qua tick này để pump
    // không bao giờ có 2 in-flight (bản block cũ serialize bằng block).
    if (m_pumpActive || !m_opQueue.isEmpty()) return;

    // Tất cả sensor poll cùng lúc — m_defaultPollInterval là tần suất duy nhất.
    enqueueOp([this]() { pollSensorAt(0, m_sensors); });
}

void ModbusWorker::pollSensorAt(int idx, const QList<QVariantMap> &due) {
    if (!m_running || idx >= due.size()) { opDone(); return; }
    pollSensorAsync(due[idx], [this, idx, due]() { pollSensorAt(idx + 1, due); });
}

// ── Chất lượng dữ liệu per-sensor ─────────────────────────────────────
// Latch: mỗi lần chuyển tốt→hỏng bắn đúng 1 sensorUnavailable; lần đọc tốt
// kế tiếp arm lại. Nhờ vậy silent slave không spam, nhưng trạng thái luôn
// phản ánh dữ liệu thật (không giữ số cũ vô thời hạn). Lỗi per-sensor đi
// qua sensorUnavailable — KHÔNG qua modbusError (chuỗi retry toàn cục chỉ
// dành cho lỗi transport thật).

void ModbusWorker::notifySensorUnavailable(int sensorId, const QString &reason) {
    if (m_unavailableLatched.contains(sensorId)) return;
    m_unavailableLatched.insert(sensorId);
    emit sensorUnavailable(sensorId, reason);
}

void ModbusWorker::notifySensorGood(int sensorId) {
    m_lastGoodMs[sensorId] = m_uptime.elapsed(); // monotonic — miễn nhiễm NTP
    m_unavailableLatched.remove(sensorId);
}

void ModbusWorker::checkStaleSensors() {
    if (m_lastGoodMs.isEmpty()) return;
    const qint64 now = m_uptime.elapsed();
    const qint64 staleAfter = staleAfterFor(m_defaultPollInterval);
    for (const auto &cfg : m_sensors) {
        const int id = cfg["id"].toInt();
        const auto it = m_lastGoodMs.constFind(id);
        if (it == m_lastGoodMs.constEnd()) continue; // chưa từng có dữ liệu tốt
        const qint64 sinceGood = now - it.value();
        if (sinceGood <= staleAfter) continue;
        notifySensorUnavailable(id,
            QStringLiteral("no good read for %1 ms").arg(sinceGood));
    }
}

void ModbusWorker::onHeartbeatTimer() {
    if (m_running)
        emit heartbeat("ModbusWorker");
}

void ModbusWorker::pollSensorAsync(const QVariantMap &cfg, OpDone done) {
    const QString stype = cfg.value("sensor_type", "ANALOG").toString();
    if (stype == "DI")           pollStandaloneDiAsync(cfg, done);
    else if (stype == "DO")      pollStandaloneDoAsync(cfg, done);
    else                         pollAnalogAsync(cfg, done);
}

void ModbusWorker::pollAnalogAsync(const QVariantMap &cfg, OpDone done) {
    const int sensorId    = cfg["id"].toInt();
    const int slaveId     = cfg["slave_id"].toInt();
    const int address     = cfg["register_address"].toInt();
    const QString regType = ModbusCodec::normalizeRegisterType(
        cfg.value("register_type", "holding").toString());
    const QString dataType = cfg.value("data_type", "int16").toString();
    const QString dataFormat = cfg.value("data_format", "AB").toString();
    const QString coeff   = cfg.value("coefficient", "{}").toString();

    // Determine QModbusDataUnit::RegisterType
    const QModbusDataUnit::RegisterType regEnum = ModbusCodec::toRegisterEnum(regType);
    const int count = ModbusCodec::registerCountForDataType(dataType);

    if (!m_running || !m_client) { done(); return; }
    QModbusDataUnit request(regEnum, address, count);
    auto *reply = m_client->sendReadRequest(request, slaveId);
    if (!reply) {
        // Client không nhận request (transport đang hỏng) — không reset bus ở
        // đây: onPollTimer tick sau sẽ thấy state != Connected và đi đường
        // reconnect riêng. Các sensor khác vẫn được poll tiếp trong round.
        // Lỗi per-sensor KHÔNG đi vào modbusError (chuỗi retry toàn cục).
        notifySensorUnavailable(sensorId, QStringLiteral("no reply"));
        done();
        return;
    }
    m_awaiter.sendAndAwait(reply, replyWaitMs(),
            [this, cfg, sensorId, dataType, dataFormat, coeff, done](
                    QModbusReply *reply, bool timedOut) {
        if (!m_running) return; // stop() giữa chừng — drop, pump đã reset
        if (timedOut || !reply) {
            // Watchdog của awaiter cháy = treo tầng transport thật (Qt không
            // ngay cả báo timeout cho reply) → reset kết nối. Heartbeat vẫn
            // chạy tiếp (resetConnectionAfterHang không còn dừng heartbeat).
            // Lỗi transport: được phép vào chuỗi retry toàn cục.
            emit modbusError(QStringLiteral("sensor %1: awaiter hang").arg(sensorId));
            notifySensorUnavailable(sensorId, QStringLiteral("transport hang"));
            resetConnectionAfterHang();
            done();
            return;
        }
        if (reply->error() != QModbusDevice::NoError) {
            // Bao gồm TimeoutError của Qt (slave im lặng): lỗi CỦA SENSOR này,
            // KHÔNG phải lý do reset cả bus — các poll khác tiếp tục. Mất
            // liên lạc ≠ "02": không có dữ liệu, không bịa trạng thái.
            notifySensorUnavailable(sensorId, reply->errorString());
            done();
            return;
        }

        const double rawValue = ModbusCodec::decodeDataUnit(reply->result(), dataType, dataFormat);
        const double value = Formula::applyFormula(rawValue, coeff);
        // NaN/Inf hoặc giá trị scale vượt phạm vi float32 (Modbus map v2 xuất
        // float32) phải bị chặn TRƯỚC khi round/convert — công thức hệ số
        // lớn không được biến thành Inf, NaN không được nuốt thành 0.0.
        const double kFloatMax = double(std::numeric_limits<float>::max());
        if (!std::isfinite(rawValue) || !std::isfinite(value)
                || std::fabs(value) > kFloatMax) {
            notifySensorUnavailable(sensorId, QStringLiteral("reading not representable"));
            done();
            return;
        }

        auto minTh = cfg.value("min_threshold");
        auto maxTh = cfg.value("max_threshold");
        const bool hasMin = !minTh.isNull();
        const bool hasMax = !maxTh.isNull();
        QString alarmType;
        // Audit M5: hysteresis prevents relay chatter (giữ nguyên logic).
        const bool prevAlarm  = m_alarmStates.value(sensorId, false);
        const QString prevTyp = m_alarmTypes.value(sensorId);
        const bool isAlarm = evaluateAlarmWithHysteresis(
            value, prevAlarm, prevTyp,
            hasMin, minTh.isValid() ? minTh.toDouble() : 0.0,
            hasMax, maxTh.isValid() ? maxTh.toDouble() : 0.0,
            m_alarmHysteresis, alarmType);

        m_alarmStates[sensorId] = isAlarm;
        m_alarmTypes[sensorId]  = alarmType;
        if (isAlarm != prevAlarm)
            emit alarmChanged({{"sensor_id", sensorId}, {"is_alarm", isAlarm}, {"alarm_type", alarmType}});

        // Converge DO coils (idempotent, chỉ ghi khi khác) rồi đọc DI —
        // giữ đúng thứ tự bản block (updateDoCoils trước readDiStates).
        writeDoChain(buildDoWrites(), 0,
                [this, sensorId, value, rawValue, isAlarm, alarmType, done]() {
            if (!m_running) return;
            const QList<QVariantMap> channels = m_digitalIos.value(sensorId);
            readDiChain(channels, 0, {},
                    [this, sensorId, value, rawValue, isAlarm, alarmType, done](
                            QList<QVariantMap> diStates, bool allKnown) {
                if (!m_running) return;
                // Fail toàn kênh: thiếu một số hạng (kênh DI liên kết không
                // đọc được) ⇒ không xuất giá trị — tuyệt đối không suy diễn
                // status "00" (Đang đo) khi không xác thực được DI.
                if (!allKnown) {
                    notifySensorUnavailable(sensorId,
                        QStringLiteral("linked DI channel unreadable"));
                    done();
                    return;
                }

                QVariantList doStatesList;
                for (const auto &ch : m_digitalIos.value(sensorId)) {
                    if (ch.value("io_type") == "DO" && ch.value("active", true).toBool()) {
                        const int doId = ch["id"].toInt();
                        // Chỉ báo state đã XÁC NHẬN (ghi coil thành công hoặc
                        // đọc lại được). Chưa xác nhận → null, không bịa false.
                        doStatesList.append(QVariantMap{{"id", ch["id"]},
                            {"state", m_doStates.contains(doId)
                                          ? QVariant(m_doStates.value(doId))
                                          : QVariant()}});
                    }
                }

                QString status = QStringLiteral("00");
                for (const auto &di : diStates) {
                    if (di.value("state").toBool()) {
                        status = Tt10Status::pickHigher(status, di.value("di_type").toString());
                        if (status == QLatin1String("02"))
                            break;
                    }
                }

                QVariantList diStatesList;
                for (const auto &di : diStates)
                    diStatesList.append(QVariant(di));

                emit dataReady({
                    {"sensor_id",   sensorId},
                    {"raw_value",   rawValue},
                    {"value",       std::round(value * 10000.0) / 10000.0},
                    {"status",      status},
                    {"recorded_at", QDateTime::currentDateTime().toString(Qt::ISODate)},
                    {"is_alarm",    isAlarm},
                    {"alarm_type",  alarmType.isEmpty() ? QStringLiteral("") : alarmType},
                    {"di_states",   diStatesList},
                    {"do_states",   doStatesList},
                });
                // Mẫu tốt đã xuất: arm lại latch stale cho sensor + mọi kênh
                // DI liên kết đã đọc xác thực trong round này.
                notifySensorGood(sensorId);
                for (const auto &di : diStates)
                    notifySensorGood(di["id"].toInt());
                done();
            });
        });
    });
}

// Pure aggregation tách từ updateDoCoils cũ: gom desired ON + địa chỉ coil
// cho mọi DO (idempotent: chỉ ghi khi khác state đã biết).
QList<ModbusWorker::DoWrite> ModbusWorker::buildDoWrites() const {
    QHash<int, bool> desired;                 // doSensorId -> desired ON
    QHash<int, QPair<int, int>> coilAddr;     // doSensorId -> (slaveId, address)
    for (auto it = m_digitalIos.constBegin(); it != m_digitalIos.constEnd(); ++it) {
        const int analogId       = it.key();
        const bool analogAlarm   = m_alarmStates.value(analogId, false);
        const QString analogType = m_alarmTypes.value(analogId);
        for (const auto &ch : it.value()) {
            if (ch.value("io_type") != "DO" || !ch.value("active", true).toBool())
                continue;
            const int doId    = ch.value("id").toInt();
            const int addr    = ch.value("address", ch.value("register_address", 0)).toInt();
            const int slaveId = ch.value("slave_id").toInt();
            coilAddr[doId] = qMakePair(slaveId, addr);
            bool on = false;
            if (analogAlarm) {
                if (ch.value("trigger_on_max", true).toBool() && analogType.contains("max")) on = true;
                if (ch.value("trigger_on_min", true).toBool() && analogType.contains("min")) on = true;
            }
            desired[doId] = desired.value(doId, false) || on;
        }
    }
    QList<DoWrite> out;
    for (auto it = desired.constBegin(); it != desired.constEnd(); ++it) {
        const int doId  = it.key();
        const bool want = it.value();
        // Skip only when we are certain the coil already holds the desired value.
        if (m_doStates.contains(doId) && m_doStates.value(doId) == want)
            continue;
        const QPair<int, int> sa = coilAddr.value(doId);
        out.append({doId, sa.first, sa.second, want});
    }
    return out;
}

void ModbusWorker::writeDoChain(const QList<DoWrite> &writes, int idx, OpDone done) {
    if (!m_running || !m_client || idx >= writes.size()) { done(); return; }
    const DoWrite w = writes[idx];
    QModbusDataUnit unit(QModbusDataUnit::Coils, w.address, 1);
    unit.setValue(0, w.want ? 1 : 0);
    auto *reply = m_client->sendWriteRequest(unit, w.slaveId);
    if (!reply) { writeDoChain(writes, idx + 1, done); return; } // cũ: continue
    m_awaiter.sendAndAwait(reply, replyWaitMs(),
            [this, writes, idx, done](QModbusReply *reply, bool timedOut) {
        if (!m_running) return;
        if (timedOut || !reply) {
            // Cũ: break (bỏ các write còn lại) nhưng vẫn tiếp tục sensor flow
            // (DI read fail-fast trên client null) — ở đây done() để chain
            // trên (pollAnalog) đi tiếp, giữ đúng semantics. Watchdog awaiter
            // cháy = treo transport thật → reset.
            emit modbusError(QStringLiteral("DO coil %1 write timeout").arg(writes[idx].doId));
            resetConnectionAfterHang();
            done();
            return;
        }
        if (reply->error() == QModbusDevice::NoError) {
            m_doStates[writes[idx].doId] = writes[idx].want;  // only trust on confirmed write
            notifySensorGood(writes[idx].doId);               // state xác thực → arm lại latch
        } else if (!m_doStates.contains(writes[idx].doId)) {
            // Ghi lỗi và chưa từng xác nhận state nào → không được báo false.
            notifySensorUnavailable(writes[idx].doId, reply->errorString());
        }
        writeDoChain(writes, idx + 1, done);
    });
}

void ModbusWorker::readDiChain(const QList<QVariantMap> &channels, int idx,
                               QList<QVariantMap> results,
                               std::function<void(QList<QVariantMap>, bool allKnown)> done) {
    if (!m_running) return;
    // Bỏ qua kênh không phải DI/inactive (giữ đúng filter bản block).
    while (idx < channels.size()) {
        const auto &ch = channels[idx];
        if (ch.value("io_type") == "DI" && ch.value("active", true).toBool())
            break;
        ++idx;
    }
    if (idx >= channels.size()) {
        done(results, true); // mọi kênh DI đã đọc xác thực (hoặc không có kênh)
        return;
    }
    if (!m_client || m_client->state() != QModbusDevice::ConnectedState) {
        // Mất client giữa chain → phần còn lại không xác thực được → fail
        // toàn kênh, không bịa state cho kênh chưa đọc.
        done(results, false);
        return;
    }
    const auto ch = channels[idx];
    const int addr    = ch.value("address", ch.value("register_address", 0)).toInt();
    const int slaveId = ch["slave_id"].toInt();
    const int diId    = ch["id"].toInt();

    QModbusDataUnit req(QModbusDataUnit::DiscreteInputs, addr, 1);
    auto *reply = m_client->sendReadRequest(req, slaveId);
    if (!reply) {
        // FC02 không có kênh quality: kênh hỏng không được báo false — báo
        // unavailable và fail toàn kênh (không suy diễn "00" từ DI thiếu).
        notifySensorUnavailable(diId, QStringLiteral("no reply"));
        done(results, false);
        return;
    }
    m_awaiter.sendAndAwait(reply, replyWaitMs(),
            [this, channels, idx, ch, diId, results, done](QModbusReply *reply, bool timedOut) mutable {
        if (!m_running) return;
        if (timedOut || !reply) {
            // Watchdog awaiter cháy = treo transport thật → reset, dừng chain.
            emit modbusError(QStringLiteral("DI channel %1 awaiter hang").arg(diId));
            notifySensorUnavailable(diId, QStringLiteral("transport hang"));
            resetConnectionAfterHang();
            done(results, false);
            return;
        }
        if (reply->error() != QModbusDevice::NoError) {
            // Exception/timeout của slave: KHÔNG bịa state=false (FC01/02
            // không có quality — giới hạn đã ghi trong contract v2). Fail
            // toàn kênh; card DI liên kết sẽ bị xoá, không suy diễn "00".
            notifySensorUnavailable(diId, reply->errorString());
            done(results, false);
            return;
        }
        results.append({{"id", ch["id"]}, {"label", ch.value("label")},
                        {"di_type", ch.value("di_type")}, {"state", reply->result().value(0) != 0}});
        notifySensorGood(diId);
        readDiChain(channels, idx + 1, results, done);
    });
}

void ModbusWorker::resetConnectionAfterHang() {
    if (m_pollTimer)      m_pollTimer->stop();
    // Heartbeat KHÔNG dừng: nó là tín hiệu sống của worker, không phụ thuộc
    // kết nối. Dừng heartbeat ở đây từng khiến watchdog tưởng worker chết
    // trong lúc backoff và kích hoạt retry song song (lỗi "silent slave /
    // reset heartbeat" — worker còn sống nhưng bị watchdog kết tội).
    m_connected = false;
    if (m_client) {
        m_client->disconnectDevice();
        m_client->deleteLater();
        m_client = nullptr; // connectToPort() recreates it via backoff
    }
    releasePort(); // cổng thực sự rảnh — Tester có thể lấy trong lúc backoff
    emit connectionChanged(false);
    m_backoffMs = kInitialBackoffMs;
    if (m_running)
        QTimer::singleShot(m_backoffMs, this, &ModbusWorker::tryReconnect);
}


void ModbusWorker::pollStandaloneDiAsync(const QVariantMap &cfg, OpDone done) {
    const int sensorId = cfg["id"].toInt();
    const int slaveId  = cfg["slave_id"].toInt();
    const int address  = cfg["register_address"].toInt();

    if (!m_running || !m_client) { done(); return; }
    QModbusDataUnit request(QModbusDataUnit::DiscreteInputs, address, 1);
    auto *reply = m_client->sendReadRequest(request, slaveId);
    if (!reply) {
        notifySensorUnavailable(sensorId, QStringLiteral("no reply"));
        done();
        return;
    }
    m_awaiter.sendAndAwait(reply, replyWaitMs(),
            [this, sensorId, done](QModbusReply *reply, bool timedOut) {
        if (!m_running) return;
        if (timedOut || !reply) {
            // Watchdog awaiter cháy = treo transport thật → reset.
            emit modbusError(QStringLiteral("DI reply timeout sensor %1").arg(sensorId));
            notifySensorUnavailable(sensorId, QStringLiteral("transport hang"));
            resetConnectionAfterHang();
            done();
            return;
        }
        if (reply->error() != QModbusDevice::NoError) {
            // Exception/timeout slave (gồm Qt TimeoutError — slave im lặng):
            // KHÔNG bịa state=false/status "00"; sensor này unavailable, các
            // poll khác tiếp tục. Không đi vào modbusError (retry toàn cục).
            notifySensorUnavailable(sensorId, reply->errorString());
            done();
            return;
        }
        const bool state = reply->result().value(0) != 0;

        emit dataReady({
            {"sensor_id",   sensorId},
            {"raw_value",   state ? 1 : 0},
            {"value",       state ? 1 : 0},
            {"status",      QString("00")},
            {"recorded_at", QDateTime::currentDateTime().toString(Qt::ISODate)},
            {"is_alarm",    false},
            {"alarm_type",  QStringLiteral("")},
            {"di_states",   QVariantList{}},
        });
        notifySensorGood(sensorId);
        done();
    });
}

void ModbusWorker::pollStandaloneDoAsync(const QVariantMap &cfg, OpDone done) {
    const int sensorId = cfg["id"].toInt();
    const int slaveId  = cfg["slave_id"].toInt();
    const int address  = cfg["register_address"].toInt();

    if (!m_running || !m_client) { done(); return; }
    QModbusDataUnit request(QModbusDataUnit::Coils, address, 1);
    auto *reply = m_client->sendReadRequest(request, slaveId);
    if (!reply) {
        notifySensorUnavailable(sensorId, QStringLiteral("no reply"));
        done();
        return;
    }
    m_awaiter.sendAndAwait(reply, replyWaitMs(),
            [this, sensorId, done](QModbusReply *reply, bool timedOut) {
        if (!m_running) return;
        if (timedOut || !reply) {
            // Watchdog awaiter cháy = treo transport thật → reset.
            emit modbusError(QStringLiteral("DO reply timeout sensor %1").arg(sensorId));
            notifySensorUnavailable(sensorId, QStringLiteral("transport hang"));
            resetConnectionAfterHang();
            done();
            return;
        }
        if (reply->error() != QModbusDevice::NoError) {
            // Không phát OFF giả — giữ trạng thái cũ, tránh ghi DB sai; báo
            // unavailable để UI/REST biết dữ liệu không còn tin cậy. Không
            // đi vào modbusError (lỗi per-sensor, không phải mất bus).
            notifySensorUnavailable(sensorId, reply->errorString());
            done();
            return;
        }
        const bool state = reply->result().value(0) != 0;
        m_doStates[sensorId] = state;
        notifySensorGood(sensorId);

        emit dataReady({
            {"sensor_id",   sensorId},
            {"raw_value",   state ? 1 : 0},
            {"value",       state ? 1 : 0},
            {"status",      state ? QString("ON") : QString("OFF")},
            {"recorded_at", QDateTime::currentDateTime().toString(Qt::ISODate)},
            {"is_alarm",    false},
            {"alarm_type",  QStringLiteral("")},
            {"di_states",   QVariantList{}},
        });
        done();
    });
}


void ModbusWorker::resetDoCoilsAsync(OpDone done) {
    // Forget cached alarm/coil state so the next poll re-establishes everything.
    m_alarmStates.clear();
    m_alarmTypes.clear();
    if (!m_running || !m_client || m_client->state() != QModbusDevice::ConnectedState) {
        m_doStates.clear();  // unknown physical state; force a rewrite on first poll
        done();
        return;
    }

    QList<DoWrite> writes;
    QSet<int> doneIds;
    for (auto it = m_digitalIos.constBegin(); it != m_digitalIos.constEnd(); ++it) {
        for (const auto &ch : it.value()) {
            if (ch.value("io_type") != "DO") continue;
            const int doId = ch.value("id").toInt();
            if (doneIds.contains(doId)) continue;
            doneIds.insert(doId);
            const int addr    = ch.value("address", ch.value("register_address", 0)).toInt();
            const int slaveId = ch.value("slave_id").toInt();
            writes.append({doId, slaveId, addr, false});
        }
    }
    resetWriteAt(writes, 0, done);
}

void ModbusWorker::resetWriteAt(const QList<DoWrite> &writes, int idx, OpDone done) {
    if (!m_running || !m_client || idx >= writes.size()) { done(); return; }
    const DoWrite w = writes[idx];
    QModbusDataUnit unit(QModbusDataUnit::Coils, w.address, 1);
    unit.setValue(0, 0);
    auto *reply = m_client->sendWriteRequest(unit, w.slaveId);
    if (!reply) {
        m_doStates.remove(w.doId);
        resetWriteAt(writes, idx + 1, done);
        return;
    }
    m_awaiter.sendAndAwait(reply, replyWaitMs(),
            [this, writes, idx, done](QModbusReply *reply, bool timedOut) {
        if (!m_running) return;
        const int doId = writes[idx].doId;
        if (timedOut || !reply) {
            emit modbusError(QStringLiteral("DO coil %1 reset timeout").arg(doId));
            notifySensorUnavailable(doId, QStringLiteral("transport hang"));
            resetConnectionAfterHang();
            done(); // connection was reset — abort remaining resets
            return;
        }
        if (reply->error() == QModbusDevice::NoError) {
            m_doStates[doId] = false;
            notifySensorGood(doId);
        } else {
            m_doStates.remove(doId);  // leave unknown so updateDoCoils retries
            notifySensorUnavailable(doId, reply->errorString());
        }
        resetWriteAt(writes, idx + 1, done);
    });
}
