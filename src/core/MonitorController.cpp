#include "MonitorController.h"
#include "MonitorModel.h"
#include "SettingsController.h"
#include "network/modbus/ModbusTcpServerService.h"
#include "data/db/Database.h"
#include "data/repositories/SensorDao.h"
#include "data/repositories/AppConfigDao.h"
#include "network/modbus/ModbusWorker.h"
#include "network/workers/DatabaseWorker.h"
#include "utils/system/AppPaths.h"
#include "utils/tt10/Tt10Status.h"
#include <QElapsedTimer>
#include <QMutexLocker>
#include <QSemaphore>
#include <algorithm>
#include <limits>
#include <QFile>
#include <QSet>
#include <QDebug>
#include <QQmlEngine>
#include <QJSEngine>

IMPLEMENT_QML_SINGLETON(MonitorController)

// Colour palette for trending series and DI legend (M3 graph series — dark baseline).
static const QStringList kPalette = {
    "#4DB6AC", "#9FA8DA", "#4FC3F7", "#FFB74D",
    "#CE93D8", "#F48FB1", "#64B5F6", "#81C784"
};
static const QHash<QString, QString> kDiTypeNames = {
    {"00","Monitoring"},{"01","Calibrating"},{"02","Error"},{"03","Maintenance"}
};

// Fixed semantic colors for DI status (instead of dynamic palette)
static const QHash<QString, QString> kDiStatusColors = {
    {"Error",       "#EF5350"},  // red (M3 error)
    {"Maintenance", "#FB8C00"},  // orange
    {"Calibrating", "#FDD835"},  // yellow
    {"Monitoring",  "#66BB6A"}   // green (M3 success-ish)
};

// Priority order for DI status display (higher number = higher priority)
static int diStatusPriority(const QString &label) {
    if (label == "Error") return 3;
    if (label == "Maintenance") return 2;
    if (label == "Calibrating") return 1;
    return 0; // Monitoring
}

namespace {
constexpr int kCpuPollMs       = 10000;  // CPU temperature poll
constexpr int kWatchdogMs      = 5000;   // worker heartbeat check
constexpr int kThreadJoinMs    = 3000;   // graceful worker-thread join timeout
constexpr int kStopWorkerMs    = 5000;   // bounded wait for worker stop slot (H-1)
constexpr int kModbusTimeoutSec = 1;     // ModbusWorker::configure expects timeout in seconds
constexpr int kMaxConsecutiveErrors = 10; // auto-stop monitoring after this many back-to-back Modbus errors

// H-1 fix: gọi slot "stop" kiểu queued rồi chờ semaphore có timeout thay cho
// BlockingQueuedConnection — không bao giờ treo UI/recovery nếu worker thread
// đang kẹt giữa một request (nay đã có timeout riêng, nhưng vẫn phải bounded).
// Semaphore nằm trên heap (shared_ptr) để lambda queued không giữ reference
// tới stack frame đã hủy khi timeout (UAF).
bool stopWorkerBounded(QObject *worker, int timeoutMs) {
    if (!worker) return true;
    QThread *t = worker->thread();
    if (!t || !t->isRunning()) return true;
    auto sem = std::make_shared<QSemaphore>();
    QMetaObject::invokeMethod(worker, "stop", Qt::QueuedConnection);
    QMetaObject::invokeMethod(worker, [sem]() { sem->release(); }, Qt::QueuedConnection);
    const bool done = sem->tryAcquire(1, timeoutMs);
    if (!done)
        qWarning() << "Stop slot did not complete within" << timeoutMs << "ms";
    return done;
}
}

MonitorController::MonitorController(MonitorModel *model,
                                      ModbusTcpServerService *modbusTcp,
                                      QObject *parent)
    : QObject(parent), m_model(model), m_mbtcp(modbusTcp) {

    m_heartbeats = {{"ModbusWorker", {}}, {"DatabaseWorker", {}}, {"FtpWorker", {}}};

    connect(this, &MonitorController::watchdogAlert, this, [this](const QString &msg) {
        emit messageSent(QStringLiteral("Watchdog"), msg);
    });

    m_cpuTimer = new QTimer(this);
    m_cpuTimer->setInterval(kCpuPollMs);
    connect(m_cpuTimer, &QTimer::timeout, this, &MonitorController::readCpuTemp);
    m_cpuTimer->start();

    m_watchdogTimer = new QTimer(this);
    m_watchdogTimer->setInterval(kWatchdogMs);
    connect(m_watchdogTimer, &QTimer::timeout, this, &MonitorController::checkWatchdog);

    m_retryTimer = new QTimer(this);
    m_retryTimer->setSingleShot(true);
    connect(m_retryTimer, &QTimer::timeout, this, [this]() {
        emit retryStateChanged();
        startPolling();
    });
}

bool MonitorController::hasActiveSensors() const {
    return m_model->rowCount() > 0;
}

QString MonitorController::statusText() const {
    // Text ngắn gọn cho badge 7\" kiosk — tránh tràn chữ (badge cắt "..." nếu dài).
    // "stopping"/"ready" gộp thành Pause: chỉ xuất hiện chớp mắt khi Tester
    // connect / Config đang tạm dừng monitor.
    if (m_statusTag == "monitoring")      return QStringLiteral("Running");
    if (m_statusTag == "stopping")        return QStringLiteral("Pause");
    if (m_statusTag == "connection_lost") return QStringLiteral("Retrying");
    if (m_statusTag == "error_retrying")  return QStringLiteral("Error");
    if (!hasActiveSensors())              return QStringLiteral("No sensors");
    if (m_statusTag == "ready")           return QStringLiteral("Pause");
    return QStringLiteral("Running");
}

void MonitorController::startPolling() {
    if (m_isPolling) return;
    cancelRetry();

    AppConfig cfg;
    QList<Sensor> allSensors;
    QList<AnalogDigitalLink> allLinks;
    {
        ScopedDbConnection db;
        AppConfigDao cfgDao(db);
        cfg = cfgDao.load();
        SensorDao sDao(db);
        allSensors = sDao.loadAll(/*activeOnly=*/true);
        allLinks   = sDao.loadAllLinks();
    }

    if (allSensors.isEmpty()) {
        // D: tránh stale "Error — retrying…" khi đã xóa hết sensor trong lúc retry
        if (m_statusTag == "error_retrying") applyStatus("ready", StatusIdle);
        emit messageSent("Error", "No active sensors. Open Settings to add sensors.");
        return;
    }

    QList<QVariantMap> pollSensors;
    QHash<int, QList<QVariantMap>> digitalIoMap;
    buildPollSensors(allSensors, allLinks, pollSensors, digitalIoMap);

    configureMbtcp(allSensors);

    startWorkerThreads(cfg, pollSensors, digitalIoMap);
    m_watchdogTimer->start();

    qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_heartbeats.begin(); it != m_heartbeats.end(); ++it) {
        // FtpWorker is optional — only monitored while Server upload is active.
        if (it.key() == QLatin1String("FtpWorker"))
            continue;
        it->lastTime = now / 1000.0;
        it->misses = 0;
    }

    m_isPolling  = true;
    m_errorCount = 0;
    m_consecutiveErrors = 0;
    applyStatus("monitoring", StatusOk);
    emit pollingChanged();
    emit errorCountChanged();
    qInfo() << "Polling started:" << allSensors.size() << "sensors";
}

void MonitorController::buildPollSensors(const QList<Sensor> &allSensors,
                                          const QList<AnalogDigitalLink> &allLinks,
                                          QList<QVariantMap> &pollSensors,
                                          QHash<int, QList<QVariantMap>> &digitalIoMap) {
    // Build digital link maps
    QHash<int, QVariantMap> digitalById;
    for (const auto &s : allSensors)
        digitalById[s.id] = {{"id", s.id}, {"name", s.name}, {"sensor_type", sensorTypeToString(s.sensorType)},
                              {"slave_id", s.slaveId}, {"register_address", s.registerAddress}, {"active", s.active}};

    QSet<int> linkedDigitalIds;
    for (const auto &l : allLinks)
        linkedDigitalIds.insert(l.digitalSensorId);

    for (const auto &l : allLinks) {
        auto dsIt = digitalById.find(l.digitalSensorId);
        if (dsIt == digitalById.end()) continue;
        auto ds = *dsIt;
        if (!ds["active"].toBool()) continue;
        QVariantMap ch = ds;
        ch["io_type"]       = ds["sensor_type"];
        ch["label"]         = ds["name"];
        ch["di_type"]       = l.diType;
        ch["address"]       = ds["register_address"];
        ch["trigger_on_max"]= l.triggerOnMax;
        ch["trigger_on_min"]= l.triggerOnMin;
        digitalIoMap[l.analogSensorId].append(ch);
    }

    // Sensors for monitor cards (all)
    QList<QVariantMap> monitorSensorMaps;
    for (const auto &s : allSensors)
        monitorSensorMaps.append({{"id", s.id}, {"name", s.name}, {"unit", s.unit},
                                   {"decimals", s.decimals},
                                   {"sensor_symbol", s.sensorSymbol},
                                   {"sensor_type", sensorTypeToString(s.sensorType)}});
    m_model->loadSensors(monitorSensorMaps);
    clearReadingsCache();
    m_rtuConnected = false;

    // Poll sensors: analog + standalone DI/DO
    for (const auto &s : allSensors) {
        bool isAnalog = (s.sensorType == SensorType::Analog);
        bool isDigital= (s.sensorType == SensorType::DI || s.sensorType == SensorType::DO);
        bool isLinked = linkedDigitalIds.contains(s.id);
        if (isAnalog || (isDigital && !isLinked))
            pollSensors.append({
                {"id", s.id}, {"slave_id", s.slaveId}, {"register_address", s.registerAddress},
                {"register_type", s.registerType}, {"data_type", s.dataType},
                {"data_format", s.dataFormat}, {"coefficient", s.coefficient},
                {"min_threshold", s.minThreshold.has_value() ? QVariant(*s.minThreshold) : QVariant()},
                {"max_threshold", s.maxThreshold.has_value() ? QVariant(*s.maxThreshold) : QVariant()},
                {"sensor_type", sensorTypeToString(s.sensorType)},
            });
    }

    resetTrendBuffers(monitorSensorMaps);

    // Build DI legend
    QList<QVariantMap> linkedDi;
    for (const auto &l : allLinks) {
        auto it = digitalById.find(l.digitalSensorId);
        if (it == digitalById.end()) continue;
        if ((*it)["sensor_type"] == "DI" && (*it)["active"].toBool()) {
            auto m = *it;
            m["di_type"] = l.diType;
            linkedDi.append(m);
        }
    }
    QList<QVariantMap> linkMaps;
    for (const auto &l : allLinks)
        linkMaps.append({{"digital_sensor_id", l.digitalSensorId}, {"di_type", l.diType}});
    buildDiLegend(linkedDi, linkMaps);
}

void MonitorController::configureMbtcp(const QList<Sensor> &allSensors) {
    if (!m_mbtcp) return;
    QList<int> analogIds;
    QHash<int,int> diMap, doMap;
    for (const auto &s : allSensors) {
        if (s.sensorType == SensorType::Analog) analogIds.append(s.id);
        if (s.sensorType == SensorType::DI) diMap[s.id] = s.registerAddress;
        if (s.sensorType == SensorType::DO) doMap[s.id] = s.registerAddress;
    }
    m_mbtcp->setSensorMap(analogIds);
    m_mbtcp->setDiDoMap(diMap, doMap);
    m_mbtcp->setLoggerStatus(true, false);
}

void MonitorController::startWorkerThreads(const AppConfig &cfg,
                                           const QList<QVariantMap> &pollSensors,
                                           const QHash<int, QList<QVariantMap>> &digitalIoMap) {
    // Start DatabaseWorker
    auto *dbWorker = new DatabaseWorker();
    // Audit M4: persist unflushed queue across shutdown so a crash / SIGTERM
    // can't silently drop buffered readings. Spill file lives in dataDir.
    dbWorker->setSpillPath(AppPaths::dataDir() + QStringLiteral("/db_worker_spill.json"));
    m_dbThread = new QThread(); // no parent — abandon if hung, delete on finished
    dbWorker->moveToThread(m_dbThread);
    connect(m_dbThread, &QThread::started,            dbWorker, &DatabaseWorker::start);
    connect(m_dbThread, &QThread::finished,           dbWorker, &QObject::deleteLater);
    connect(m_dbThread, &QThread::finished,           m_dbThread, &QObject::deleteLater);
    connect(dbWorker, &DatabaseWorker::workerStopped, m_dbThread, &QThread::quit);
    connect(dbWorker, &DatabaseWorker::dbError,       this, &MonitorController::onDbError);
    connect(dbWorker, &DatabaseWorker::heartbeat,     this, &MonitorController::registerHeartbeat);
    m_dbWorker = dbWorker;

    // Start ModbusWorker
    auto *mbWorker = new ModbusWorker();
    mbWorker->configure(cfg.serialPort, cfg.serialBaudrate, cfg.serialBytesize,
                        cfg.serialParity, cfg.serialStopbits, kModbusTimeoutSec, cfg.pollInterval);
    // Audit M5: cấu hình hysteresis alarm + fail-safe policy cho DO (từ app_config).
    mbWorker->setAlarmBehavior(cfg.alarmHysteresis, cfg.doFailSafeOnReconnect);
    mbWorker->setSensors(pollSensors);
    mbWorker->setDigitalIos(digitalIoMap);

    m_modbusThread = new QThread(); // no parent — abandon if hung, delete on finished
    mbWorker->moveToThread(m_modbusThread);
    connect(m_modbusThread, &QThread::started,          mbWorker, &ModbusWorker::start);
    connect(m_modbusThread, &QThread::finished,         mbWorker, &QObject::deleteLater);
    connect(m_modbusThread, &QThread::finished,         m_modbusThread, &QObject::deleteLater);
    // Thread chỉ quit khi stop() đã chạy xong (đồng nhất với DatabaseWorker):
    // quit() trực tiếp sẽ loại bỏ event stop queued chưa dispatch.
    connect(mbWorker, &ModbusWorker::workerStopped,     m_modbusThread, &QThread::quit);
    connect(mbWorker, &ModbusWorker::workerStopped,     this, &MonitorController::onModbusStopped);
     connect(mbWorker, &ModbusWorker::dataReady,         this, &MonitorController::onDataReady);
    connect(mbWorker, &ModbusWorker::modbusError,       this, &MonitorController::onModbusError);
    connect(mbWorker, &ModbusWorker::sensorUnavailable, this, &MonitorController::onSensorUnavailable);
    connect(mbWorker, &ModbusWorker::connectionChanged, this, &MonitorController::onConnectionChanged);
    connect(mbWorker, &ModbusWorker::alarmChanged,      this, &MonitorController::onAlarmChanged);
    connect(mbWorker, &ModbusWorker::heartbeat,         this, &MonitorController::registerHeartbeat);
    m_modbusWorker = mbWorker;

    m_dbThread->start();
    m_modbusThread->start();
}

void MonitorController::stopPolling() {
    stopPollingWithIntent(AfterStop::Nothing);
}

void MonitorController::stopPollingWithIntent(AfterStop after) {
    cancelRetry();
    // Tester handoff (Nothing) reset backoff như cũ; Restart/Retry giữ
    // nguyên để không phá nhịp backoff/config-refresh hiện tại.
    if (after == AfterStop::Nothing)
        m_retryCount = 0;
    if (!m_isPolling || m_isStopping) return;
    m_afterStop = after;
    m_watchdogTimer->stop();
    m_isStopping = true;
    applyStatus("stopping", StatusIdle);
    emit stoppingChanged();

    // Gọi stop() kiểu queued rồi để workerStopped tự quit thread — TUYỆT ĐỐI
    // không quit() ngay tại đây: QThread::quit() loại bỏ event queued chưa
    // dispatch, khiến stop() (disconnectDevice) không bao giờ chạy, cổng
    // serial treo mở và client sau (Tester) mở chồng lên cùng port → SEGV.
    // DatabaseWorker đã đúng pattern này (workerStopped→quit ở setup).
    if (m_modbusWorker) QMetaObject::invokeMethod(m_modbusWorker, "stop");
    if (m_dbWorker)     QMetaObject::invokeMethod(m_dbWorker, "stop");

    // Finished-counter (Qt 6 SingleShotConnection tự hủy sau 1 lần bắn):
    // đủ 2 workerStopped → finalizeStop ngay, không poll 50ms.
    m_pendingStops = 0;
    if (auto *mb = qobject_cast<ModbusWorker *>(m_modbusWorker.data())) {
        ++m_pendingStops;
        connect(mb, &ModbusWorker::workerStopped, this, &MonitorController::onWorkerAsyncStopped, Qt::SingleShotConnection);
    }
    if (m_dbWorker) {
        ++m_pendingStops;
        connect(m_dbWorker, &DatabaseWorker::workerStopped, this, &MonitorController::onWorkerAsyncStopped, Qt::SingleShotConnection);
    }
    if (m_pendingStops == 0) { finalizeStop(); return; }
    // Backstop khi worker kẹt không emit (không bao giờ block): quá hạn thì
    // finalize cưỡng bức, thread treo tự deleteLater khi finished (abandon).
    QTimer::singleShot(kStopWorkerMs, this, [this]() {
        if (!m_isStopping || m_pendingStops <= 0) return;
        qWarning() << "MonitorController: worker stop hung, force finalize";
        finalizeStop();
    });
}

void MonitorController::onWorkerAsyncStopped() {
    // SingleShotConnection nên mỗi worker chỉ bắn 1 lần cho 1 stopPolling.
    if (!m_isStopping || m_pendingStops <= 0) return;
    if (--m_pendingStops == 0) finalizeStop();
}

void MonitorController::finalizeStop() {
    m_modbusWorker = nullptr;
    m_dbWorker     = nullptr;
    m_pendingStops = 0;
    // Threads are self-deleting on finished (no parent) — just clear pointers.
    // In normal stopPolling() flow quit() was already called and finished will
    // delete them. If called from elsewhere, deleteLater is safe.
    if (m_modbusThread) {
        if (m_modbusThread->isRunning())
            m_modbusThread->quit();
        // finished→deleteLater already connected; clear pointer
        m_modbusThread = nullptr;
    }
    if (m_dbThread) {
        if (m_dbThread->isRunning())
            m_dbThread->quit();
        m_dbThread = nullptr;
    }
    m_isPolling  = false;
    m_isStopping = false;
    m_rtuConnected = false;
    if (m_mbtcp) m_mbtcp->setLoggerStatus(false, false);
    markReadingsUnavailable();
    m_model->setAllStatus({});
    applyStatus("ready", StatusIdle);
    emit pollingChanged();
    emit stoppingChanged();
    // Cổng serial đã được giải phóng hoàn toàn (stop() chạy xong, thread
    // đã chết) — Tester được phép mở port từ thời điểm này.
    emit pollingFullyStopped();
    qInfo() << "Polling stopped.";
    // Ý định đã chốt lúc stopPolling: thực hiện đúng 1 lần rồi xóa.
    const AfterStop after = m_afterStop;
    m_afterStop = AfterStop::Nothing;
    if (after == AfterStop::Restart) {
        QTimer::singleShot(200, this, &MonitorController::startPolling);
    } else if (after == AfterStop::Retry) {
        finishRetry();
    }
}

void MonitorController::stopPollingSync() {
    cancelRetry();
    if (!m_isPolling) return;
    m_watchdogTimer->stop();
    stopWorkerBounded(m_modbusWorker, kStopWorkerMs);
    stopWorkerBounded(m_dbWorker, kStopWorkerMs);
    if (m_modbusThread) {
        QPointer<QThread> t = m_modbusThread;
        m_modbusThread = nullptr;
        t->quit();
        if (!t.isNull() && !t->wait(kThreadJoinMs)) {
            qWarning() << "stopPollingSync: modbus thread hung — will delete on finish";
            // already connected finished→deleteLater
        }
    }
    if (m_dbThread) {
        QPointer<QThread> t = m_dbThread;
        m_dbThread = nullptr;
        t->quit();
        if (!t.isNull() && !t->wait(kThreadJoinMs)) {
            qWarning() << "stopPollingSync: db thread hung — will delete on finish";
        }
    }
    // Workers are deleted automatically via thread->finished → deleteLater
    m_modbusWorker = nullptr;
    m_dbWorker     = nullptr;
    m_pendingStops = 0;
    m_afterStop = AfterStop::Nothing;
    m_isPolling    = false;
    m_isStopping   = false;
    m_rtuConnected = false;
    if (m_mbtcp) m_mbtcp->setLoggerStatus(false, false);
    markReadingsUnavailable();
    m_model->setAllStatus({});
    emit pollingFullyStopped();
}
void MonitorController::refreshSensors() {
    // G: khi đổi config trong lúc retry — reset backoff để thử lại "tươi" với config mới
    bool retryingBefore = isRetrying();
    if (m_isPolling || retryingBefore) {
        qInfo() << "refreshSensors: auto-restarting monitor for live config update";
        cancelRetry();
        if (retryingBefore) { m_retryCount = 0; emit retryStateChanged(); }
        // Async, không block UI: stop xong finalizeStop() tự start lại.
        stopPollingWithIntent(AfterStop::Restart);
        return;
    }

    QList<Sensor> sensors;
    {
        ScopedDbConnection db;
        SensorDao dao(db);
        sensors = dao.loadAll(/*activeOnly=*/true);
    }

    QList<QVariantMap> maps;
    maps.reserve(sensors.size());
    for (const auto &s : sensors)
        maps.append({{"id", s.id}, {"name", s.name}, {"unit", s.unit},
                       {"decimals", s.decimals},
                       {"sensor_symbol", s.sensorSymbol},
                       {"sensor_type", sensorTypeToString(s.sensorType)}});

    refreshSensorsFromList(maps);
}

void MonitorController::refreshSensorsFromList(const QList<QVariantMap> &maps) {
    bool retryingBefore = isRetrying();
    if (m_isPolling || retryingBefore) {
        qInfo() << "refreshSensorsFromList: auto-restarting monitor for live config update";
        cancelRetry();
        if (retryingBefore) { m_retryCount = 0; emit retryStateChanged(); }
        // Async, không block UI: stop xong finalizeStop() tự start lại.
        stopPollingWithIntent(AfterStop::Restart);
        return;
    }

    m_model->loadSensors(maps);
    resetTrendBuffers(maps);
}

void MonitorController::registerHeartbeat(const QString &workerName) {
    auto it = m_heartbeats.find(workerName);
    if (it != m_heartbeats.end()) {
        it->lastTime = QDateTime::currentMSecsSinceEpoch() / 1000.0;
        it->misses   = 0;
    }
}

QVariantList MonitorController::getTrendBuffer(int sensorId) const {
    auto it = m_trendBuffers.find(sensorId);
    if (it == m_trendBuffers.end()) return {};
    QVariantList result;
    for (const auto &[ts, val] : it.value())
        result.append(QVariantMap{{"x", ts}, {"y", val}});
    return result;
}

QVariantMap MonitorController::readingsSnapshot() const {
    bool polling = m_isPolling.load(std::memory_order_relaxed);
    bool rtu     = m_rtuConnected.load(std::memory_order_relaxed);
    QMutexLocker lock(&m_readingsMutex);
    QVariantList sensors;
    for (auto it = m_readingsCache.cbegin(); it != m_readingsCache.cend(); ++it)
        sensors.append(it.value());
    return {{"ok", true}, {"polling", polling}, {"rtu_connected", rtu}, {"sensors", sensors}};
}

// ── Internal slots ─────────────────────────────────────────────────────────

void MonitorController::onDataReady(QVariantMap payload) {
    if (!m_isPolling || m_isStopping) return;
    m_consecutiveErrors = 0; // a successful read clears the back-to-back error streak
    if (m_retryCount > 0) {
        const bool wasRetrying = isRetrying();
        m_retryCount = 0;
        if (wasRetrying) emit retryStateChanged();
        qInfo() << "Monitor recovered after retries";
    }

    QVariantList rawDi = payload.value("di_states").toList();
    QVariantList coloredDi;
    for (const auto &diV : rawDi) {
        QVariantMap di = diV.toMap();
        if (di.value("state").toBool()) {
            QString code  = di.value("di_type").toString();
            QString label = kDiTypeNames.value(code, di.value("label").toString());
            QString color = kDiStatusColors.value(label, QStringLiteral("#938F99"));
            coloredDi.append(QVariantMap{{"label", label}, {"color", color}});
        }
    }

    // Sort by priority: Error > Maintenance > Calibrating > Monitoring
    std::sort(coloredDi.begin(), coloredDi.end(), [](const QVariant &a, const QVariant &b) {
        QString labelA = a.toMap().value("label").toString();
        QString labelB = b.toMap().value("label").toString();
        return diStatusPriority(labelA) > diStatusPriority(labelB);
    });

    int sensorId    = payload["sensor_id"].toInt();
    double value    = payload["value"].toDouble();
    double rawValue = payload["raw_value"].toDouble();
    QString recAt   = payload["recorded_at"].toString();
    const QString status = payload.value("status").toString();
    bool isAlarm    = payload.value("is_alarm", false).toBool();
    QString alType  = payload.value("alarm_type").toString();

    m_model->updateValue(sensorId, value, rawValue, recAt, isAlarm, alType, coloredDi, status);
    cacheReading(payload);
    syncLinkedDigitalCards(payload);
    pushTrendPoint(sensorId, recAt, value);

    if (m_dbWorker)
        m_dbWorker->enqueue(payload); // enqueue is mutex-protected, safe to call directly

    if (m_mbtcp) {
        m_mbtcp->updateValue(sensorId, float(value),
                             Tt10Status::toRegisterCode(status, ModbusTcpServerService::kStatusEmpty),
                             isAlarm);
        for (const auto &diV : rawDi) {
            auto di = diV.toMap();
            if (!di.value("state").isNull())
                m_mbtcp->updateDi(di["id"].toInt(), di["state"].toBool());
        }
        for (const auto &doV : payload.value("do_states").toList()) {
            auto doM = doV.toMap();
            if (!doM.value("state").isNull())
                m_mbtcp->updateDo(doM["id"].toInt(), doM["state"].toBool());
        }
    }
}

void MonitorController::onModbusError(QString msg) {
    if (m_isStopping) return;
    // Chỉ lỗi MỨC KẾT NỐI/transport đi vào đây (connection lost, cannot
    // connect, port busy, awaiter hang) — ModbusWorker không phát lỗi
    // per-sensor trên signal này nữa. m_errorCount: đếm cộng dồn (badge UI);
    // m_consecutiveErrors: chuỗi lỗi kết nối, chỉ dùng để phản ứng mất bus.
    // Trạng thái hỏng per-sensor được báo riêng qua onSensorUnavailable
    // (thẻ "—", REST invalid, Modbus stale bit, badge).
    ++m_errorCount;
    ++m_consecutiveErrors;
    emit errorCountChanged();
    qWarning().noquote() << QStringLiteral("Modbus warning #%1 — %2").arg(m_errorCount).arg(msg);

    if (m_consecutiveErrors >= kMaxConsecutiveErrors) {
        // Throttle popup: chỉ hiện lần đầu của chu kỳ retry, tránh spam kiosk
        if (isRetrying()) {
            qWarning().noquote() << "Modbus errors remain, retry already pending";
            return;
        }
        qCritical().noquote()
            << QStringLiteral("Scheduling retry after %1 consecutive Modbus errors")
                   .arg(m_consecutiveErrors);
        emit messageSent(QStringLiteral("Monitoring"),
                         QStringLiteral("Connection failed after %1 consecutive Modbus timeouts/errors. Retrying…")
                             .arg(m_consecutiveErrors));
        scheduleRetry(QStringLiteral("Modbus: %1 consecutive errors").arg(m_consecutiveErrors));
    }
}

void MonitorController::onSensorUnavailable(int sensorId, const QString &reason) {
    if (!m_isPolling || m_isStopping) return;
    // Lỗi per-sensor KHÔNG đi vào chuỗi retry toàn cục (một slave im lặng
    // không được hạ cả bus) — chỉ đếm badge cộng dồn + xoá dữ liệu hiện có.
    ++m_errorCount;
    emit errorCountChanged();
    qWarning().noquote() << QStringLiteral("Sensor %1 unavailable: %2").arg(sensorId).arg(reason);
    // Chỉ XOÁ dữ liệu hiện có trên từng kênh xuất — không bịa 0, không bịa
    // trạng thái, không phát alarm, KHÔNG ghi mẫu thay thế xuống DB (sự kiện
    // này không tạo dataReady mới):
    //  - Edge model: thẻ về "—", alarm hiển thị gỡ bỏ.
    m_model->clearSensor(sensorId);
    //  - REST cache: value/status/valid xoá, giữ bản ghi cho sensor_id.
    markReadingUnavailable(sensorId);
    //  - Modbus map v2: quality = stale (bit2), +4 = 0xFFFF. Không-op với
    //    DI/DO (FC01/02 không có kênh quality — giới hạn map v2).
    if (m_mbtcp) m_mbtcp->markSensorStale(sensorId);
}

void MonitorController::onConnectionChanged(bool connected) {
    if (!m_isPolling || m_isStopping) return;
    m_rtuConnected = connected;
    if (m_mbtcp) m_mbtcp->setLoggerStatus(m_isPolling, connected);
    if (connected) {
        applyStatus("monitoring", StatusOk);
    } else {
        markReadingsUnavailable();
        m_model->setAllStatus({});
        applyStatus("connection_lost", StatusError);
    }
}

void MonitorController::onModbusStopped() {
    // Thread quit đã do workerStopped→quit trực tiếp (startWorkerThreads);
    // ở đây chỉ xử lý unexpected exit. Không quit() thủ công lần nữa.
    if (m_isStopping) return;
    if (m_isPolling) {
        scheduleRetry(QStringLiteral("ModbusWorker exited unexpectedly"));
    }
}

void MonitorController::onDbError(QString msg) { qCritical().noquote() << "DB error:" << msg; }
void MonitorController::onAlarmChanged(QVariantMap info) {
    qInfo() << "Alarm changed sensor=" << info["sensor_id"].toInt()
            << "alarm=" << info["is_alarm"].toBool();
}

void MonitorController::readCpuTemp() {
    QFile f("/sys/class/thermal/thermal_zone0/temp");
    if (f.open(QIODevice::ReadOnly)) {
        float t = f.readAll().trimmed().toFloat() / 1000.0f;
        if (m_cpuTemp != t) { m_cpuTemp = t; emit cpuTempChanged(); }
    }
}

void MonitorController::checkWatchdog() {
    double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
    QStringList misses;
    const bool ftpExpected = SettingsController::instance()
        && SettingsController::instance()->serverActive();
    for (auto it = m_heartbeats.begin(); it != m_heartbeats.end(); ++it) {
        const QString &wn = it.key();
        if (wn == QLatin1String("FtpWorker") && !ftpExpected) {
            it->misses = 0;
            continue;
        }
        double limit = (wn == QLatin1String("FtpWorker")) ? 120.0 : 6.0;
        if (it->lastTime > 0 && (now - it->lastTime) > limit) {
            it->misses++;
            if (it->misses > 3) misses << wn;
        } else {
            it->misses = 0;
        }
    }
    if (!misses.isEmpty()) {
        m_watchdogStatus = "ERR: " + misses.join(',');
        for (const auto &m : misses) emit watchdogAlert("Worker dead: " + m);
        if ((misses.contains("ModbusWorker") || misses.contains("DatabaseWorker"))
                && m_isPolling && !m_isStopping) {
            scheduleRetry("Watchdog: workers " + misses.join(',') + " unresponsive");
        }
    } else {
        m_watchdogStatus = "OK";
    }
    emit watchdogChanged();
}

// ── Helpers ────────────────────────────────────────────────────────────────

void MonitorController::applyStatus(const QString &tag, Status mode) {
    m_statusTag = tag;
    m_statusMode = mode;
    emit statusChanged();
}

int MonitorController::computeRetryDelayMs(int retryCount) {
    if (retryCount < 0) retryCount = 0;
    int delayMs = kRetryBaseMs * (1 << qMin(retryCount, 4));
    return qMin(delayMs, kRetryMaxMs);
}

void MonitorController::scheduleRetry(const QString &reason) {
    if (m_retryTimer && m_retryTimer->isActive()) {
        qWarning().noquote() << "Monitor retry already pending, additional trigger:" << reason;
        return; // already waiting
    }

    qWarning().noquote() << "Monitor error, scheduling retry:" << reason;

    // Async, không block UI: stop xong finalizeStop() gọi finishRetry()
    // (đánh dấu ERR + khởi động retry timer). Giữ nguyên nhịp backoff.
    m_retryReason = reason;
    if (!m_isPolling || m_isStopping) {
        finishRetry(); // không có gì để stop — vào retry luôn
        return;
    }
    stopPollingWithIntent(AfterStop::Retry);
}

void MonitorController::finishRetry() {
    // Guard chống double-retry: scheduleRetry path !isPolling gọi trực tiếp,
    // trong khi async stop đang bay cũng có thể finalizeStop → finishRetry.
    if (m_retryTimer && m_retryTimer->isActive()) return;
    // Không suy diễn lỗi thiết bị TT10 từ việc mất kết nối; retry chỉ đổi
    // trạng thái giám sát và đánh dấu các mẫu không còn hợp lệ.
    applyStatus("error_retrying", StatusError);
    m_model->setAllStatus({});
    markReadingsUnavailable();

    // Calculate backoff: 5s, 10s, 20s, 40s, 60s max
    const int delayMs = computeRetryDelayMs(m_retryCount);
    m_retryCount++;

    qInfo() << "Retry #" << m_retryCount << "in" << (delayMs / 1000) << "s";
    m_retryTimer->start(delayMs);
    emit retryStateChanged();
}

void MonitorController::cancelRetry() {
    if (m_retryTimer && m_retryTimer->isActive()) {
        m_retryTimer->stop();
        emit retryStateChanged();
    }
}

void MonitorController::resetTrendBuffers(const QList<QVariantMap> &sensors) {
    m_trendBuffers.clear();
    m_trendIsDigital.clear();
    m_analogSensors.clear();
    QSet<int> freshIds;
    for (int i = 0; i < sensors.size(); ++i) {
        const auto &s = sensors[i];
        const QString type = s.value("sensor_type", "ANALOG").toString();
        if (type != QStringLiteral("ANALOG"))
            continue;
        int id = s["id"].toInt();
        m_trendBuffers[id] = {};
        m_trendIsDigital[id] = false;
        freshIds.insert(id);
        m_analogSensors.append(QVariantMap{
            {"id", id}, {"name", s["name"]}, {"unit", s.value("unit","")},
            {"color", kPalette[i % kPalette.size()]},
            {"sensorType", type},
        });
    }
    // Cắt id filter không còn tồn tại để UI không lọc ra tập rỗng vĩnh viễn.
    const int before = m_trendingFilter.size();
    m_trendingFilter.intersect(freshIds);
    if (m_trendingFilter.size() != before)
        emit trendingFilterChanged();
    updateTrendAxes();
    emit analogSensorsListChanged();
}

QVariantList MonitorController::trendingSelectedIds() const {
    QVariantList out;
    out.reserve(m_trendingFilter.size());
    for (int id : m_trendingFilter)
        out.append(id);
    return out;
}

void MonitorController::setTrendingSelectedIds(const QVariantList &ids) {
    QSet<int> next;
    for (const QVariant &v : ids) {
        const int id = v.toInt();
        if (id > 0 && m_trendBuffers.contains(id))
            next.insert(id);
    }
    if (next == m_trendingFilter)
        return;
    m_trendingFilter = next;
    updateTrendAxes();
    emit trendingFilterChanged();
}

MonitorController::TrendAxes MonitorController::computeTrendAxes(
        qint64 nowMs,
        const QHash<int, std::deque<std::pair<double,double>>> &buffers,
        const QHash<int, bool> &isDigital,
        const QSet<int> &filterIds)
{
    TrendAxes axes;
    axes.xMax = double(nowMs);
    axes.xMin = double(nowMs - kTrendWindowMs);

    const auto inFilter = [&](int id) {
        return filterIds.isEmpty() || filterIds.contains(id);
    };

    bool hasAnalog = false, hasDigital = false;
    for (auto it = isDigital.cbegin(); it != isDigital.cend(); ++it) {
        if (!inFilter(it.key())) continue;
        if (it.value()) hasDigital = true;
        else            hasAnalog  = true;
    }

    double yLo = std::numeric_limits<double>::max();
    double yHi = std::numeric_limits<double>::lowest();
    for (auto it = buffers.cbegin(); it != buffers.cend(); ++it) {
        if (!inFilter(it.key())) continue;
        for (const auto &[ts, val] : it.value()) {
            (void)ts;
            if (val < yLo) yLo = val;
            if (val > yHi) yHi = val;
        }
    }
    if (yLo == std::numeric_limits<double>::max()) {
        yLo = 0; yHi = 1;
    }
    // A digital-only chart must visibly include both states.
    if (hasDigital && !hasAnalog) {
        yLo = 0; yHi = 1;
    } else if (yHi <= yLo) {
        yHi = yLo + 1;
    }
    double margin = (yHi - yLo) * 0.1;
    if (margin == 0) margin = 1;
    axes.yMin = yLo - margin;
    axes.yMax = yHi + margin;
    return axes;
}

void MonitorController::updateTrendAxes()
{
    const TrendAxes axes = computeTrendAxes(QDateTime::currentMSecsSinceEpoch(),
                                            m_trendBuffers, m_trendIsDigital,
                                            m_trendingFilter);
    m_trendXMin = axes.xMin;
    m_trendXMax = axes.xMax;
    m_trendYMin = axes.yMin;
    m_trendYMax = axes.yMax;
    emit trendAxesChanged();
}

void MonitorController::pushTrendPoint(int sensorId, const QString &recAt, double value) {
    auto it = m_trendBuffers.find(sensorId);
    if (it == m_trendBuffers.end()) return;
    QDateTime dt = QDateTime::fromString(recAt, Qt::ISODate);
    double tsMs = dt.isValid() ? dt.toMSecsSinceEpoch() : QDateTime::currentMSecsSinceEpoch();
    auto &buf = it.value();
    buf.push_back({tsMs, value});
    if (buf.size() > static_cast<size_t>(kTrendBufferSize)) buf.pop_front();
    updateTrendAxes();
    emit newDataPoint(sensorId, tsMs, value);
}

void MonitorController::buildDiLegend(const QList<QVariantMap> &diSensors,
                                        const QList<QVariantMap> &links) {
    QHash<int, QString> diTypeMap;
    for (const auto &l : links)
        diTypeMap.insert(l["digital_sensor_id"].toInt(), l["di_type"].toString());

    QStringList seenLabels;
    for (const auto &s : diSensors) {
        QString code  = diTypeMap.value(s["id"].toInt());
        QString label = kDiTypeNames.value(code, s["name"].toString());
        if (!label.isEmpty() && !seenLabels.contains(label))
            seenLabels << label;
    }

    m_diLabelToColor.clear();
    m_diLegend.clear();
    for (int i = 0; i < seenLabels.size(); ++i) {
        QString color = kPalette[i % kPalette.size()];
        m_diLabelToColor[seenLabels[i]] = color;
        m_diLegend.append(QVariantMap{{"label", seenLabels[i]}, {"color", color}});
    }
    emit diLegendChanged();
}

void MonitorController::syncLinkedDigitalCards(const QVariantMap &payload) {
    QString recAt = payload.value("recorded_at").toString();
    for (const auto &v : payload.value("di_states").toList()) {
        auto di = v.toMap();
        if (!di.value("state").isNull())
            m_model->updateValue(di["id"].toInt(), di["state"].toBool() ? 1.0 : 0.0, 0, recAt);
    }
    for (const auto &v : payload.value("do_states").toList()) {
        auto doM = v.toMap();
        if (!doM.value("state").isNull())
            m_model->updateValue(doM["id"].toInt(), doM["state"].toBool() ? 1.0 : 0.0, 0, recAt);
    }
}

void MonitorController::cacheReading(const QVariantMap &payload) {
    int sid = payload["sensor_id"].toInt();
    QMutexLocker lock(&m_readingsMutex);
    m_readingsCache[sid] = {
        {"sensor_id", sid},
        {"value",     payload.value("value")},
        {"is_alarm",  payload.value("is_alarm", false)},
        {"alarm_type",payload.value("alarm_type")},
        {"status",    payload.value("status")},
        {"recorded_at", payload.value("recorded_at")},
        {"valid", true},
    };
}

void MonitorController::markReadingsUnavailable() {
    QMutexLocker lock(&m_readingsMutex);
    for (auto &v : m_readingsCache) {
        // Xoá giá trị/status, đánh dấu invalid — không giữ số cũ như thể vẫn
        // hợp lệ, không bịa 0 thay thế.
        v["value"]  = QVariant();
        v["status"] = QString();
        v["valid"]  = false;
    }
}

void MonitorController::markReadingUnavailable(int sensorId) {
    QMutexLocker lock(&m_readingsMutex);
    auto it = m_readingsCache.find(sensorId);
    if (it == m_readingsCache.end()) return; // chưa có mẫu nào — không tạo mới
    (*it)["value"]  = QVariant();
    (*it)["status"] = QString();
    (*it)["valid"]  = false;
}

void MonitorController::clearReadingsCache() {
    QMutexLocker lock(&m_readingsMutex);
    m_readingsCache.clear();
}
