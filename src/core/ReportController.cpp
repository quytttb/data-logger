#include "ReportController.h"
#include "SettingsController.h"
#include "network/workers/FtpWorker.h"
#include "utils/system/AppPaths.h"
#include "utils/crypto/Crypto.h"
#include "utils/tt10/ReportNaming.h"
#include "tt10/Tt10ReportWriter.h"
#include "data/db/Database.h"
#include "data/repositories/SensorDao.h"
#include "data/repositories/SensorDataDao.h"
#include "data/repositories/ReportLogDao.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QDebug>
#include <QThread>
#include <QSemaphore>
#include <QQmlEngine>
#include <QJSEngine>
#include <QThreadPool>
#include <QMetaObject>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>

IMPLEMENT_QML_SINGLETON(ReportController)

namespace {
// Nhịp tick 5s để cửa sổ ngắn (serverSendInterval=1 phút) sau grace flush 2s
// vẫn được xử lý ngay trong chu kỳ kế tiếp, không bị trượt sang mốc stale.
constexpr int kScheduleTickMs = 5 * 1000;   // report scheduler tick
constexpr int kStopWorkerMs   = 5000;
constexpr int kRetryGraceMs   = 2 * 1000;   // chừa thời gian DatabaseWorker flush DB
// Dung sai bounded trên ngưỡng stale để timer jitter/grace không đẩy nhầm
// anchor vào nhánh "stale".
// Phiên bản định dạng dòng TT10 mới (5 trường/một dòng, fail-closed).
constexpr int kCurrentReportFormatVersion = 1;

bool stopFtpWorkerBounded(FtpWorker *worker, int timeoutMs) {
    if (!worker) return true;
    QThread *t = worker->thread();
    if (!t || !t->isRunning()) {
        QMetaObject::invokeMethod(worker, "stop", Qt::QueuedConnection);
        return true;
    }
    auto sem = std::make_shared<QSemaphore>();
    QMetaObject::invokeMethod(worker, "stop", Qt::QueuedConnection);
    QMetaObject::invokeMethod(worker, [sem]() { sem->release(); }, Qt::QueuedConnection);
    const bool done = sem->tryAcquire(1, timeoutMs);
    if (!done)
        qWarning() << "ReportController: FtpWorker stop did not complete within" << timeoutMs << "ms";
    return done;
}

qint64 canonicalMs(const QDateTime &dt)
{
    return dt.toMSecsSinceEpoch();
}

// Không ghi đè artifact đã tồn tại (báo cáo đang chờ/held hoặc file cũ):
// chọn đường dẫn trống kế tiếp bằng hậu tố số trước đuôi mở rộng.
QString uniquePath(const QString &path)
{
    if (!QFile::exists(path))
        return path;
    const int dot = path.lastIndexOf(QLatin1Char('.'));
    const QString base = dot > 0 ? path.left(dot) : path;
    const QString ext = dot > 0 ? path.mid(dot) : QString();
    for (int i = 1; i < 10000; ++i) {
        const QString candidate = QStringLiteral("%1_%2%3").arg(base).arg(i).arg(ext);
        if (!QFile::exists(candidate))
            return candidate;
    }
    return QString();
}
}

ReportController::ReportController(QObject *parent) : QObject(parent)
{
    m_scheduleTimer = new QTimer(this);
    m_scheduleTimer->setInterval(kScheduleTickMs);
    connect(m_scheduleTimer, &QTimer::timeout, this, &ReportController::onScheduleTick);
    m_scheduleTimer->start();

    m_watcher = new QFutureWatcher<GenerationResult>(this);
    connect(m_watcher, &QFutureWatcher<GenerationResult>::finished,
            this, &ReportController::onGenerationFinished);
}

void ReportController::setFtpWorker(FtpWorker *worker)
{
    if (m_ftpWorker == worker)
        return;
    if (m_ftpWorker) {
        disconnect(m_ftpWorker, nullptr, this, nullptr);
    }
    m_ftpWorker = worker;
    if (m_ftpWorker) {
        connect(m_ftpWorker, &FtpWorker::uploadSuccess,
                this, &ReportController::onUploadSuccess);
        connect(m_ftpWorker, &FtpWorker::uploadFailed,
                this, &ReportController::onUploadFailed);
        connect(m_ftpWorker, &FtpWorker::workerStopped,
                this, &ReportController::onFtpStopped);
    }
    refreshStatus();
}

void ReportController::setSettingsController(SettingsController *settings)
{
    if (m_settings == settings)
        return;
    if (m_settings) {
        disconnect(m_settings, nullptr, this, nullptr);
    }
    m_settings = settings;
    // Không subscribe configSaved ở đây — main.cpp đã là single owner gọi
    // applyServerConfig() qua applyConfig() lambda. Để ReportController cũng
    // subscribe sẽ gọi apply 2 lần mỗi lần Save (duplicate stop/configure/start).
}

void ReportController::setRunning(bool v)
{
    if (m_isRunning == v)
        return;
    m_isRunning = v;
    emit statusChanged();
}

void ReportController::setLastStatus(const QString &s)
{
    if (m_lastStatus == s)
        return;
    m_lastStatus = s;
    emit statusChanged();
}

void ReportController::setUploadState(UploadState s)
{
    if (m_uploadState == s)
        return;
    m_uploadState = s;
    emit statusChanged();
}

QString ReportController::previewRemotePath() const
{
    if (!m_settings)
        return {};
    return ReportNaming::buildPreviewPath(m_settings->config(),
                                          QDateTime::currentDateTime());
}

void ReportController::refreshStatus()
{
    {
        ScopedDbConnection db;
        if (db.get().isOpen()) {
            ReportLogDao dao(db);
            m_pendingCount = dao.countPendingUpload();
            m_heldLegacyCount = dao.loadHeldLegacy(1000).size();
        }
    }
    setRunning(m_ftpWorker != nullptr && m_settings && m_settings->serverActive());
    if (m_pendingCount > 0 && m_lastStatus == QStringLiteral("Idle"))
        setLastStatus(QStringLiteral("Pending upload"));
    emit statusChanged();
}

void ReportController::applyServerConfig()
{
    if (!m_ftpWorker || !m_settings)
        return;

    const AppConfig &cfg = m_settings->config();

    if (!cfg.serverActive || cfg.ftpAddress.trimmed().isEmpty()) {
        stopFtpWorkerBounded(m_ftpWorker, kStopWorkerMs);
        setRunning(false);
        setUploadState(UploadStopped);
        setLastStatus(QStringLiteral("Stopped"));
        refreshStatus();
        return;
    }

    const QString password = cfg.ftpPassword.isEmpty()
        ? QString()
        : Crypto::decrypt(cfg.ftpPassword);

    // Reconfigure là data race nếu worker đang tick() upload (timeout 2 phút).
    // Trước đây configure() trực tiếp từ UI thread trong khi FtpWorker đọc
    // m_address/m_username... từ worker thread. Nay FtpWorker::configure()
    // đã lock mutex nên có thể configure ngay cả khi stop timeout, nhưng vẫn
    // phải ưu tiên stop thành công trước khi start lại.
    const bool stopped = stopFtpWorkerBounded(m_ftpWorker, kStopWorkerMs);
    // Configure qua queued invoke để không chạm object thuộc worker thread
    // trong khi queued stop() có thể vẫn đang chạy tail của tick().
    const QString addr = cfg.ftpAddress, user = cfg.ftpUsername, rpath = cfg.ftpRemotePath;
    const int port = cfg.ftpPort;
    QMetaObject::invokeMethod(m_ftpWorker, [w = m_ftpWorker, addr, port, user, password, rpath]() {
        w->configure(addr, port, user, password, rpath);
    }, Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_ftpWorker, "start", Qt::QueuedConnection);
    if (!stopped) {
        qWarning() << "ReportController: reconfigured FtpWorker while previous stop timed out — config will take effect after current upload";
        setLastStatus(QStringLiteral("Reconfiguring…"));
    } else {
        setLastStatus(QStringLiteral("Running"));
    }
    setRunning(true);
    setUploadState(UploadRunning);
    refreshStatus();
}

void ReportController::onUploadSuccess(const QString &localPath, const QString &remotePath)
{
    Q_UNUSED(localPath)
    Q_UNUSED(remotePath)
    setUploadState(UploadOk);
    setLastStatus(QStringLiteral("OK"));
    refreshStatus();
}

void ReportController::onUploadFailed(const QString &localPath, const QString &error)
{
    Q_UNUSED(localPath)
    setUploadState(UploadFailed);
    setLastStatus(error.isEmpty() ? QStringLiteral("Upload failed") : error);
    refreshStatus();
}

void ReportController::onFtpStopped()
{
    setRunning(false);
    setUploadState(UploadStopped);
    setLastStatus(QStringLiteral("Stopped"));
    refreshStatus();
}

void ReportController::onScheduleTick()
{
    if (!m_settings)
        return;
    // Single source of truth: snapshot the in-memory config once here and
    // hand it to the worker thread — no second DB read inside generation.
    const AppConfig cfg = m_settings->config();
    if (!cfg.serverActive || cfg.serverSendInterval <= 0)
        return;

    // Đang sinh báo cáo trước đó: không chồng cửa sổ, không đổi anchor.
    if (m_generating.load(std::memory_order_relaxed))
        return;

    const QDateTime now = QDateTime::currentDateTime();

    // Có bucket lỗi đang chờ retry: thử lại đúng cửa sổ cũ. Hết hạn retention
    // (60 ngày) thì bỏ bucket lỗi, không bịa lại dữ liệu lịch sử.
    if (m_retryFrom.isValid() && m_retryTo.isValid()) {
        if (canonicalMs(m_retryFrom) < canonicalMs(now.addDays(-60))) {
            qWarning() << "ReportController: retry window expired, dropping"
                       << m_retryFrom << m_retryTo;
            m_retryFrom = {};
            m_retryTo = {};
        } else {
            scheduleGeneration(m_retryFrom, m_retryTo, cfg, /*scheduled=*/false);
            return;
        }
    }

    const QTime start = QTime::fromString(cfg.serverStartTime, QStringLiteral("HH:mm"));
    if (start.isValid()) {
        const QTime current = now.time();
        if (current < start)
            return;
    }

    // Anchor chỉ lấy từ bucket định dạng mới đã persist. Nếu chưa có, đặt
    // anchor trong bộ nhớ = hiện tại và chờ trọn một cửa sổ — không dùng mẫu
    // lịch sử trước bản sửa làm nội dung báo cáo.
    if (!m_lastGenerated.isValid()) {
        const QDateTime persisted = [this]() {
            ScopedDbConnection db;
            if (!db.get().isOpen())
                return QDateTime();
            return ReportLogDao(db).lastGeneratedAt();
        }();
        if (persisted.isValid()) {
            m_lastGenerated = persisted.toLocalTime();
        } else {
            m_lastGenerated = now;
            return;
        }
    }

    const qint64 intervalMs = qint64(cfg.serverSendInterval) * 60 * 1000;

    // Mọi mốc cửa sổ dùng giờ địa phương để tên file/TT10 timestamp khớp
    // thời gian vận hành; so sánh thời gian tuyệt đối qua toMSecsSinceEpoch.
    // Đồng hồ nhảy xa / app tắt lâu: không backfill lịch sử — đặt lại anchor
    // = hiện tại và chờ trọn một cửa sổ. Dung sai bounded (2 chu kỳ +
    // kRetryGraceMs + 2 tick) đủ cho jitter/grace của interval ngắn.
    const qint64 staleLimitMs = intervalMs * 2 + kRetryGraceMs
                                + qint64(kScheduleTickMs) * 2;
    if (canonicalMs(now) - canonicalMs(m_lastGenerated) > staleLimitMs) {
        qWarning() << "ReportController: report anchor stale, skipping backlog";
        m_lastGenerated = now;
        return;
    }

    const QDateTime from = m_lastGenerated;
    const QDateTime to = from.addMSecs(intervalMs);

    // Chỉ xử lý khi cửa sổ đã kết thúc và dữ liệu đã có thời gian flush DB
    // (DatabaseWorker flush mỗi 1s; chừa 2s bounded grace).
    if (to > now.addMSecs(-kRetryGraceMs))
        return;

    scheduleGeneration(from, to, cfg, /*scheduled=*/true);
}

void ReportController::scheduleGeneration(const QDateTime &from, const QDateTime &to,
                                          const AppConfig &cfg, bool scheduled)
{
    if (m_generating.exchange(true, std::memory_order_relaxed))
        return;

    const QString dataDir = AppPaths::dataDir();
    // Worker chỉ giữ giá trị (không capture `this`); QtConcurrent::run +
    // QFutureWatcher của controller bảo đảm kết quả về đúng thread và không
    // UAF nếu controller bị hủy khi worker còn chạy.
    QFuture<GenerationResult> future = QtConcurrent::run(
        [from, to, cfg, scheduled, dataDir]() -> GenerationResult {
            GenerationResult res;
            res.from = from;
            res.to = to;
            res.scheduled = scheduled;

            if (cfg.filePrefix.trimmed().isEmpty()) {
                res.outcome = GenerationResult::Failed;
                res.error = QStringLiteral("File prefix is not configured (TT10).");
                return res;
            }

            const QString fname = ReportNaming::buildFileName(cfg, to);
            if (fname.contains(QLatin1Char('/')) || fname.contains(QLatin1Char('\\'))
                || fname.contains(QLatin1Char('\n')) || fname.contains(QLatin1Char('\r'))
                || fname.contains(QLatin1Char('\t'))) {
                res.outcome = GenerationResult::Failed;
                res.error = QStringLiteral("Invalid TT10 file name.");
                return res;
            }
            QDir().mkpath(dataDir);
            const QString path = QDir(dataDir).filePath(fname);
            const QString remoteDir = ReportNaming::buildRemoteDir(cfg, to);

            ScopedDbConnection db;
            if (!db.get().isOpen()) {
                res.outcome = GenerationResult::Failed;
                res.error = QStringLiteral("Cannot open database for report generation.");
                return res;
            }

            SensorDao sDao(db);
            SensorDataDao sdDao(db);
            ReportLogDao logDao(db);
            const auto reserved = logDao.hasArtifactPath(path);
            const QFileInfo output(path);
            if (!reserved.has_value() || *reserved || output.exists() || output.isSymLink()) {
                // Không ghi đè, cũng không tự thêm hậu tố vào tên TT10 sẽ gửi.
                res.outcome = GenerationResult::Failed;
                res.error = QStringLiteral("TT10 file name already used or could not be verified: ")
                            + fname;
                return res;
            }

            bool sensorsOk = false;
            auto sensors = sDao.loadAll(true, &sensorsOk);
            if (!sensorsOk) {
                res.outcome = GenerationResult::Failed;
                res.error = QStringLiteral("Cannot read sensor catalog for TT10 report.");
                return res;
            }
            std::sort(sensors.begin(), sensors.end(),
                      [](const Sensor &a, const Sensor &b) {
                          return a.reportIndex < b.reportIndex;
                      });

            const auto wrote = Tt10ReportWriter::write(path, sensors, sdDao,
                                                       from, to, cfg.pollInterval);
            res.diagnostics = wrote.diagnostics;
            res.rows = wrote.rows;
            if (wrote.outcome == Tt10ReportWriter::WriteResult::Error) {
                res.outcome = GenerationResult::Failed;
                res.error = wrote.error;
                return res;
            }

            const bool written =
                wrote.outcome == Tt10ReportWriter::WriteResult::Written;
            // NoData vẫn ghi report_log (status "nodata") để bucket được đánh
            // dấu đã xử lý và anchor tiến, không lặp vô hạn; không tạo file.
            ReportLog log;
            log.filePath = written ? path : QString();
            log.remotePath = remoteDir;
            log.status = written ? QStringLiteral("pending") : QStringLiteral("nodata");
            log.formatVersion = kCurrentReportFormatVersion;
            log.windowEnd = to;
            if (!logDao.insert(log)) {
                // Không xóa file vừa ghi: đổi tên thành .orphan duy nhất để
                // không mất artifact và không bị upload nhầm.
                if (written) {
                    const QString orphan = uniquePath(path + QStringLiteral(".orphan"));
                    if (!orphan.isEmpty() && !QFile::rename(path, orphan))
                        qWarning() << "ReportController: cannot rename orphan report"
                                   << path;
                }
                res.outcome = GenerationResult::Failed;
                res.error = QStringLiteral("Cannot persist report log.");
                return res;
            }

            res.outcome = written ? GenerationResult::Written
                                  : GenerationResult::NoData;
            res.path = written ? path : QString();
            return res;
        });

    m_watcher->setFuture(future);
}

void ReportController::onGenerationFinished()
{
    const GenerationResult res = m_watcher->result();
    if (!res.diagnostics.isEmpty()) {
        qWarning().noquote() << "ReportController: TT10 diagnostics:"
                             << res.diagnostics.join(QStringLiteral(" | "));
        emit messageSent(QStringLiteral("TT10 report"),
                         res.diagnostics.join(QLatin1Char('\n')));
    }

    switch (res.outcome) {
    case GenerationResult::Written:
        m_lastGenerated = res.to.toLocalTime();
        m_retryFrom = {};
        m_retryTo = {};
        refreshStatus();
        emit reportGenerated(res.path);
        break;
    case GenerationResult::NoData:
        // Không có dữ liệu hợp lệ: đánh dấu bucket đã xử lý, đi tiếp.
        m_lastGenerated = res.to.toLocalTime();
        m_retryFrom = {};
        m_retryTo = {};
        refreshStatus();
        if (res.scheduled)
            qInfo() << "ReportController: bucket has no valid TT10 data;"
                    << "skipped without creating an empty file";
        break;
    case GenerationResult::Failed:
        // Lỗi DB/file: giữ nguyên cửa sổ để thử lại; không tiến anchor.
        m_retryFrom = res.from;
        m_retryTo = res.to;
        qWarning().noquote() << "ReportController: report generation failed;"
                             << "will retry same window:" << res.error;
        emit messageSent(QStringLiteral("Error"), res.error);
        break;
    }
    m_generating.store(false, std::memory_order_relaxed);
}

void ReportController::generateReport(const QDateTime &from, const QDateTime &to) {
    if (!m_settings)
        return;
    scheduleGeneration(from, to, m_settings->config(), /*scheduled=*/false);
}
