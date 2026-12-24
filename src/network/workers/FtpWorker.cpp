#include "FtpWorker.h"
#include "data/db/Database.h"
#include "data/repositories/ReportLogDao.h"
#include "network/ftp/FtpClient.h"
#include <QFileInfo>
#include <QDebug>

namespace {
constexpr int kTickIntervalMs      = 60 * 1000;  // bounded retry cadence
constexpr int kHeartbeatIntervalMs = 30 * 1000;  // liveness ping to MonitorController
constexpr int kUploadTimeoutMs     = 2 * 60 * 1000; // H-2: không treo worker vô hạn khi FTP server im lặng
constexpr int kUploadBatchSize     = 5; // bounded batch; failed rows rotate to back
}

FtpWorker::FtpWorker(QObject *parent) : QObject(parent) {}

void FtpWorker::configure(const QString &address, int port,
                           const QString &username, const QString &password,
                           const QString &remotePath) {
    QMutexLocker lock(&m_cfgMutex);
    m_address    = address;
    m_port       = port;
    m_username   = username;
    m_password   = password;
    m_remotePath = remotePath;
}

void FtpWorker::snapshotConfig(QString *address, int *port, QString *user,
                               QString *pass, QString *remotePath) {
    QMutexLocker lock(&m_cfgMutex);
    if (address)    *address    = m_address;
    if (port)       *port       = m_port;
    if (user)       *user       = m_username;
    if (pass)       *pass       = m_password;
    if (remotePath) *remotePath = m_remotePath;
}

void FtpWorker::start() {
    if (m_running) return;
    m_running = true;

    if (!m_tickTimer) {
        m_tickTimer = new QTimer(this);
        m_tickTimer->setInterval(kTickIntervalMs);
        connect(m_tickTimer, &QTimer::timeout, this, &FtpWorker::tick);
    }
    m_tickTimer->start();

    if (!m_heartbeatTimer) {
        m_heartbeatTimer = new QTimer(this);
        m_heartbeatTimer->setInterval(kHeartbeatIntervalMs);
        connect(m_heartbeatTimer, &QTimer::timeout, this, &FtpWorker::onHeartbeat);
    }
    m_heartbeatTimer->start();

    tick(); // immediate first attempt
}

void FtpWorker::stop() {
    m_running = false;
    if (m_tickTimer)      m_tickTimer->stop();
    if (m_heartbeatTimer) m_heartbeatTimer->stop();

    emit workerStopped();
}

void FtpWorker::onHeartbeat() {
    if (m_running) emit heartbeat("FtpWorker");
}

void FtpWorker::tick() {
    if (!m_running)
        return;
    QString cfgAddr, cfgRemote;
    snapshotConfig(&cfgAddr, nullptr, nullptr, nullptr, &cfgRemote);
    if (cfgAddr.isEmpty()) return;

    QList<ReportLog> pending;
    {
        ScopedDbConnection db;
        if (!db.get().isOpen())
            return;
        ReportLogDao dao(db);
        // Chỉ file định dạng TT10 mới (format_version >= 1); retry vô hạn,
        // mỗi lượt tối đa kUploadBatchSize file, file lỗi bị đẩy về cuối hàng
        // nhờ updated_at nên không làm đói các file phía sau.
        pending = dao.loadPending(kUploadBatchSize);
    }

    for (auto &log : pending) {
        if (!m_running) break;
        QString error;
        const QFileInfo fi(log.filePath);
        // File thiếu/rỗng không được chiếm slot retry vô hạn: giữ nguyên bản
        // ghi + file (nếu có), đánh dấu 'held' để điều tra thủ công, không xóa.
        if (log.filePath.isEmpty() || !fi.exists() || fi.size() <= 0) {
            const QString reason = log.filePath.isEmpty()
                ? QStringLiteral("missing file path")
                : (fi.exists() ? QStringLiteral("empty file") : QStringLiteral("local file missing"));
            {
                ScopedDbConnection db2;
                ReportLogDao dao2(db2);
                if (!dao2.updateStatus(log.id, QStringLiteral("held"), log.retryCount))
                    qWarning() << "FtpWorker: cannot mark report held" << log.id;
            }
            qWarning().noquote() << QStringLiteral("FtpWorker: holding invalid report %1 (%2)")
                                        .arg(log.filePath, reason);
            emit uploadFailed(log.filePath, reason);
            continue;
        }
        if (uploadFile(log.filePath, log.remotePath.isEmpty() ? cfgRemote : log.remotePath, &error)) {
            bool updated = false;
            {
                ScopedDbConnection db2;
                ReportLogDao dao2(db2);
                updated = dao2.updateStatus(log.id, QStringLiteral("success"));
            }
            if (updated) {
                emit uploadSuccess(log.filePath, log.remotePath.isEmpty() ? cfgRemote : log.remotePath);
            } else {
                qWarning() << "FtpWorker: uploaded but cannot mark success in report_log" << log.id;
                emit uploadFailed(log.filePath, QStringLiteral("cannot persist upload status"));
            }
        } else {
            {
                ScopedDbConnection db2;
                ReportLogDao dao2(db2);
                if (!dao2.updateStatus(log.id, QStringLiteral("failed"), log.retryCount + 1))
                    qWarning() << "FtpWorker: cannot record failed attempt" << log.id;
            }
            qWarning().noquote() << QStringLiteral("FtpWorker upload error: %1 (%2)")
                                        .arg(log.filePath, error);
            emit uploadFailed(log.filePath, error);
        }
    }
}

bool FtpWorker::uploadFile(const QString &localPath, const QString &remoteDir, QString *error) {
    const QFileInfo fi(localPath);
    if (!fi.exists()) {
        if (error)
            *error = QStringLiteral("local file missing: ") + localPath;
        return false;
    }
    // Không bao giờ upload file rỗng (fail-closed TT10: bucket NoData không tạo file).
    if (fi.size() <= 0) {
        if (error)
            *error = QStringLiteral("local file empty, refusing upload: ") + localPath;
        return false;
    }

    FtpClient client(kUploadTimeoutMs);
    QString clientError;
    QString snapAddr, snapUser, snapPass;
    int snapPort = AppDefaults::ftpPort;
    snapshotConfig(&snapAddr, &snapPort, &snapUser, &snapPass, nullptr);
    if (client.upload(snapAddr, snapPort > 0 ? snapPort : AppDefaults::ftpPort,
                      snapUser, snapPass, remoteDir, localPath, &clientError)) {
        return true;
    }
    if (error)
        *error = clientError;
    return false;
}
