#include <QGuiApplication>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QIcon>
#include <QFileInfo>
#include <QFontDatabase>
#include <QSemaphore>
#include <QTimer>
#include <QElapsedTimer>
#include <QtDebug>

#include "utils/system/AppPaths.h"
#include "utils/system/LogSetup.h"
#include "utils/system/DeviceId.h"
#include "utils/system/DeviceLock.h"
#include "utils/crypto/Crypto.h"
#include "data/db/Database.h"
#include "network/modbus/ModbusTcpServerService.h"
#include "network/rest/RestApiService.h"
#include "network/workers/FtpWorker.h"
#include "network/workers/RetentionWorker.h"
#include "core/MonitorModel.h"
#include "core/SensorListModel.h"
#include "core/AuthService.h"
#include "core/AuditController.h"
#include "core/CalibrationController.h"
#include "core/SettingsController.h"
#include "core/MonitorController.h"
#include "core/history/HistoryViewModel.h"
#include "core/history/TrendingHistoryViewModel.h"
#include "core/TesterController.h"
#include "core/ReportController.h"
#include "core/tt10/SensorSymbols.h"
#include "core/AppDefaultsQml.h"
#include "ThemeSetup.h"

namespace {
constexpr int kThreadJoinMs = 5000;  // graceful FTP thread join on quit

// H-1: mọi chờ I/O phải bounded — dừng worker kiểu queued + semaphore timeout
// thay vì BlockingQueuedConnection (treo quit nếu worker thread kẹt).
// Semaphore nằm trên heap (shared_ptr) để queued lambda không giữ reference
// tới stack frame đã hủy khi timeout (UAF).
void stopWorkerOnQuit(QObject *worker, QThread *thread) {
    if (!worker || !thread)
        return;
    auto sem = std::make_shared<QSemaphore>();
    QMetaObject::invokeMethod(worker, "stop", Qt::QueuedConnection);
    QMetaObject::invokeMethod(worker, [sem]() { sem->release(); }, Qt::QueuedConnection);
    if (!sem->tryAcquire(1, kThreadJoinMs))
        qWarning() << "Worker slot 'stop' did not complete during shutdown";
    thread->quit();
    if (!thread->wait(kThreadJoinMs)) {
        qWarning() << "Worker thread did not finish during shutdown (abandoned — will delete on finished)";
        // Không deleteNow: thread sẽ tự deleteLater khi finished (đã connect).
        // Tránh "QThread: Destroyed while still running" khi app là parent.
        return;
    }
    // Thread đã finish — deleteLater đã được queue, nhưng wait() đã trả về
    // nên không còn risk. Không cần delete thêm.
}
}

int main(int argc, char *argv[]) {
    LoggerKit::Theme::applyQuickControlsStyle();
    qputenv("QT_QUICK_CONTROLS_MATERIAL_THEME", "Dark");

    // Touch kiosk: route text input through the on-screen Qt Virtual Keyboard
    // and hide the mouse pointer when rendering directly on DRM/KMS (eglfs).
    qputenv("QT_IM_MODULE", "qtvirtualkeyboard");
    qputenv("QT_QPA_EGLFS_HIDECURSOR", "1");

    QGuiApplication app(argc, argv);
    app.setApplicationName("DataLogger");

    const QString iconFontPath =
        QStringLiteral(":/qt/qml/LoggerKit/Components/resources/fonts/MaterialSymbols/"
                       "MaterialSymbolsOutlined.ttf");
    const int fontId = QFontDatabase::addApplicationFont(iconFontPath);
    if (fontId < 0) {
        qWarning() << "[main] Failed to load icon font from" << iconFontPath
                   << "— icons will show as boxes";
    } else {
        const QStringList families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.isEmpty()) {
            qDebug() << "[main] Icon font loaded:" << families.constFirst();
        }
    }

    // Font chữ duy nhất của app: Inter (OFL-1.1) — hỗ trợ tiếng Việt đầy đủ,
    // tối ưu đọc trên màn hình nhỏ. Nạp các biến thể Regular/Medium/SemiBold/
    // Bold/Italic rồi đặt làm font mặc định toàn app.
    static const QStringList kUiFonts = {
        QStringLiteral(":/qt/qml/DataLogger/App/resources/fonts/Inter/Inter-Regular.otf"),
        QStringLiteral(":/qt/qml/DataLogger/App/resources/fonts/Inter/Inter-Medium.otf"),
        QStringLiteral(":/qt/qml/DataLogger/App/resources/fonts/Inter/Inter-SemiBold.otf"),
        QStringLiteral(":/qt/qml/DataLogger/App/resources/fonts/Inter/Inter-Bold.otf"),
        QStringLiteral(":/qt/qml/DataLogger/App/resources/fonts/Inter/Inter-Italic.otf"),
        QStringLiteral(":/qt/qml/DataLogger/App/resources/fonts/Inter/Inter-BoldItalic.otf"),
    };
    QString uiFamily;
    for (const QString &path : kUiFonts) {
        const int id = QFontDatabase::addApplicationFont(path);
        if (id < 0) {
            qWarning() << "[main] Failed to load UI font from" << path;
            continue;
        }
        // Log family thật mà Qt đăng ký (phòng OTF khai tên khác dự kiến).
        const QStringList fams = QFontDatabase::applicationFontFamilies(id);
        qDebug() << "[main] UI font loaded:" << path.split('/').constLast() << "->" << fams;
        if (uiFamily.isEmpty() && !fams.isEmpty())
            uiFamily = fams.constFirst();
    }
    if (!uiFamily.isEmpty()) {
        QFont uiFont(uiFamily);
        app.setFont(uiFont);
        // Token AppTypography.monoFamily ("monospace") cũng trỏ về font này —
        // giữ đúng quy ước 1 font duy nhất mà không phải sửa kit dùng chung.
        QFont::insertSubstitution(QStringLiteral("monospace"), uiFamily);
        qDebug() << "[main] UI font set to" << uiFamily;
    } else {
        qWarning() << "[main] No UI font family registered — keeping system font";
    }
    app.setApplicationVersion(QStringLiteral(APP_VERSION));
    app.setOrganizationName("DATALOGGER");
    app.setOrganizationDomain("datalogger.local");
    app.setDesktopFileName("data-logger");

    AppPaths::ensureDirectories();
    setupLogging(AppPaths::logDir());

    QString dbPath = AppPaths::dataDir() + "/datalogger.db";
    if (!Database::init(dbPath)) {
        qCritical() << "Failed to initialise database at" << dbPath;
        return 1;
    }

    DeviceLock::State lockState = DeviceLock::check();
    if (lockState == DeviceLock::State::Unbound) {
        if (!DeviceLock::bind()) {
            qCritical() << "Failed to bind device to hardware";
            return 1;
        }
    } else if (lockState == DeviceLock::State::Unauthorized) {
        QQmlApplicationEngine lockEngine;
        lockEngine.rootContext()->setContextProperty(
            QStringLiteral("deviceStationCode"), DeviceId::stationCode());
        QObject::connect(
            &lockEngine,
            &QQmlApplicationEngine::objectCreationFailed,
            &app,
            []() { QCoreApplication::exit(-1); },
            Qt::QueuedConnection);
        lockEngine.loadFromModule("DataLogger.App", "LockScreen");
        if (lockEngine.rootObjects().isEmpty())
            return -1;
        return app.exec();
    }

    // WIP đã bỏ AppPaths::appIconPath; giữ hành vi cũ bằng resource cạnh binary.
    QString iconPath = QCoreApplication::applicationDirPath() + QStringLiteral("/resources/app-icon.png");
    if (!QFileInfo::exists(iconPath))
        iconPath = QCoreApplication::applicationDirPath() + QStringLiteral("/resources/app-icon.svg");
    if (QFileInfo::exists(iconPath))
        app.setWindowIcon(QIcon(iconPath));

    auto *modbusTcp   = new ModbusTcpServerService(&app);
    auto *restApi     = new RestApiService(&app);

    auto *monitorModel  = new MonitorModel(&app);
    auto *sensorList    = new SensorListModel(&app);
    auto *authService   = new AuthService(&app);
    auto *auditCtrl     = new AuditController(&app);
    auto *calibrationCtrl = new CalibrationController(&app);

    auto *settingsCtrl  = new SettingsController(&app);
    auto *monitorCtrl   = new MonitorController(monitorModel, modbusTcp, &app);
    auto *historyVm      = new HistoryViewModel(&app);
    auto *trendHistVm    = new TrendingHistoryViewModel(&app);
    auto *testerCtrl    = new TesterController(&app);
    auto *reportCtrl    = new ReportController(&app);
    auto *sensorSymbols = new SensorSymbols(&app);
    auto *appDefaultsQml = new AppDefaultsQml(&app);

    auto *ftpWorker  = new FtpWorker();          // no parent — self-deleting on thread finished
    auto *ftpThread  = new QThread();               // no parent — abandon if hung on quit
    ftpWorker->moveToThread(ftpThread);
    QObject::connect(ftpThread, &QThread::finished, ftpWorker, &QObject::deleteLater);
    QObject::connect(ftpThread, &QThread::finished, ftpThread, &QObject::deleteLater);
    ftpThread->start();

    // Retention: purge old sensor_data / reports / logs on its own thread so
    // the 24/7 device never fills its SD card (audit C4/H7).
    auto *retentionWorker = new RetentionWorker(); // no parent — self-deleting on thread finished
    auto *retentionThread = new QThread();          // no parent — abandon if hung on quit
    retentionWorker->moveToThread(retentionThread);
    QObject::connect(retentionThread, &QThread::finished, retentionWorker, &QObject::deleteLater);
    QObject::connect(retentionThread, &QThread::finished, retentionThread, &QObject::deleteLater);
    QObject::connect(retentionThread, &QThread::started, retentionWorker, &RetentionWorker::start);
    retentionThread->start();

    ModbusTcpServerService::setInstance(modbusTcp);
    RestApiService::setInstance(restApi);
    MonitorModel::setInstance(monitorModel);
    SensorListModel::setInstance(sensorList);
    AuthService::setInstance(authService);
    AuditController::setInstance(auditCtrl);
    CalibrationController::setInstance(calibrationCtrl);
    SettingsController::setInstance(settingsCtrl);
    QObject::connect(authService, &AuthService::sessionChanged,
                     settingsCtrl, &SettingsController::notifySessionChanged);
    MonitorController::setInstance(monitorCtrl);
    HistoryViewModel::setInstance(historyVm);
    TrendingHistoryViewModel::setInstance(trendHistVm);
    TesterController::setInstance(testerCtrl);
    ReportController::setInstance(reportCtrl);
    SensorSymbols::setInstance(sensorSymbols);
    AppDefaultsQml::setInstance(appDefaultsQml);

    reportCtrl->setFtpWorker(ftpWorker);
    reportCtrl->setSettingsController(settingsCtrl);
    QObject::connect(ftpWorker, &FtpWorker::heartbeat,
                     monitorCtrl, &MonitorController::registerHeartbeat);

    // Keep the Monitor dashboard in sync with sensor add/edit/delete.
    // modelReset is emitted automatically by endResetModel() on every save/delete.
    // Pass already-loaded data via activeMonitorMaps() — no extra DB round-trip.
    QObject::connect(sensorList, &QAbstractItemModel::modelReset,
                     monitorCtrl, [sensorList, monitorCtrl]() {
                         monitorCtrl->refreshSensorsFromList(sensorList->activeMonitorMaps());
                     });
    // DI/DO link add/update/remove doesn't touch sensor rows, so modelReset is
    // not emitted. refreshSensors() re-reads the DB to rebuild diLegend and
    // digitalIoMap — acceptable since link edits are infrequent.
    QObject::connect(sensorList, &SensorListModel::linksChanged,
                     monitorCtrl, &MonitorController::refreshSensors);
    // Keep History sensor filter list in sync — no extra DB read.
    QObject::connect(sensorList, &QAbstractItemModel::modelReset,
                     historyVm, [sensorList, historyVm]() {
                         historyVm->reloadFiltersFromMaps(sensorList->activeMonitorMaps());
                     });
    // Populate the dashboard with already-configured sensors at startup.
    monitorCtrl->refreshSensorsFromList(sensorList->activeMonitorMaps());
    historyVm->reloadFiltersFromMaps(sensorList->activeMonitorMaps());


    settingsCtrl->loadConfig();
    const AppConfig &cfg = settingsCtrl->config();

    // Kiosk chỉ dùng tiếng Anh (đã gỡ selector UI locale khỏi Settings).
    // Giữ column ui_locale trong DB để migration idempotent, nhưng luôn chạy
    // với "en". Đồng thời đẩy system timezone (+ NTP) xuống OS.
    QLocale::setDefault(QLocale(QLocale::English));
    settingsCtrl->syncSystemTime();

    restApi->setReadingsProvider([monitorCtrl]() -> QVariantMap {
        return monitorCtrl->readingsSnapshot();
    });

    // Health endpoint (no auth): thông tin tối thiểu cho Central Logger + agent debug.
    static QElapsedTimer uptimeTimer;
    uptimeTimer.start();
    restApi->setHealthProvider([monitorCtrl]() -> QVariantMap {
        return {
            {QStringLiteral("version"),          QCoreApplication::applicationVersion()},
            {QStringLiteral("uptime_s"),         uptimeTimer.elapsed() / 1000},
            {QStringLiteral("modbus_connected"), monitorCtrl->rtuConnected()},
            {QStringLiteral("crypto_degraded"),  Crypto::isDegraded()},
        };
    });

    if (cfg.modbusTcpEnabled)
        modbusTcp->start(cfg.modbusTcpBind, cfg.modbusTcpPort, cfg.modbusTcpUnitId);

    if (cfg.restApiEnabled)
        restApi->start(cfg.restApiBind, cfg.restApiPort, cfg.restApiToken);

    reportCtrl->applyServerConfig();

    // Reload config and restart affected services when saved from the UI.
    auto applyConfig = [&]() {
        const AppConfig &c = settingsCtrl->config();
        if (c.modbusTcpEnabled)
            modbusTcp->start(c.modbusTcpBind, c.modbusTcpPort, c.modbusTcpUnitId);
        else
            modbusTcp->stop();
        if (c.restApiEnabled)
            restApi->start(c.restApiBind, c.restApiPort, c.restApiToken);
        else
            restApi->stop();
        reportCtrl->applyServerConfig();
        // Restart polling nếu đang chạy để áp dụng poll interval / serial config mới.
        monitorCtrl->refreshSensors();
    };
    QObject::connect(settingsCtrl, &SettingsController::configSaved, &app, applyConfig);
    // Nếu user tắt serverActive ngay trong Settings (trước khi Save), vẫn stop upload
    QObject::connect(settingsCtrl, &SettingsController::serverActiveChanged, &app, [&]() {
        if (!settingsCtrl->config().serverActive)
            reportCtrl->applyServerConfig();
    });

    // Also react to config changes coming from the REST API so that the
    // in-memory SettingsController stays in sync with the DB. REST v1 cannot
    // change REST/Modbus TCP settings, so do not restart those listeners here;
    // restarting REST from inside its own request path can tear down the
    // in-flight response/connection.
    QObject::connect(restApi, &RestApiService::configApplied, &app, [&](int /*revision*/) {
        settingsCtrl->loadConfig();
        sensorList->refresh();
        reportCtrl->applyServerConfig();
        monitorCtrl->refreshSensors();
    }, Qt::QueuedConnection);

    QObject::connect(&app, &QGuiApplication::aboutToQuit, [&]() {
        stopWorkerOnQuit(retentionWorker, retentionThread);
        monitorCtrl->stopPollingSync();
        stopWorkerOnQuit(ftpWorker, ftpThread);
        modbusTcp->stop();
        restApi->stop();
    });

    QQmlApplicationEngine engine;

    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreationFailed,
        &app,
        []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);

    engine.loadFromModule("DataLogger.App", "Main");

    if (engine.rootObjects().isEmpty()) return -1;

    // Auto-start monitoring once the event loop is running, so that the UI is
    // ready to reflect the polling state and receive any startup messages.
    QTimer::singleShot(0, monitorCtrl, [monitorCtrl]() {
        monitorCtrl->startPolling();
    });

    return app.exec();
}
