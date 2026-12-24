#pragma once
#include <QObject>
#include <QString>
#include <QDateTime>
#include <QTimer>
#include <QFutureWatcher>
#include <atomic>
#include <QtQmlIntegration/qqmlintegration.h>
#include "data/models/AppConfig.h"
#include "utils/qml/QmlSingleton.h"

class FtpWorker;
class SettingsController;

// Generates TXT report files (Phụ lục 15 format) and logs them for FTP.
class ReportController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool isRunning READ isRunning NOTIFY statusChanged)
    Q_PROPERTY(UploadState uploadState READ uploadState NOTIFY statusChanged)
    Q_PROPERTY(QString lastStatus READ lastStatus NOTIFY statusChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY statusChanged)
    // File TT10 định dạng cũ đang giữ lại (không tự upload) — hiển thị
    // riêng để người vận hành biết còn tồn, không trộn vào hàng đợi mới.
    Q_PROPERTY(int heldLegacyCount READ heldLegacyCount NOTIFY statusChanged)

public:
    // Upload health for the sidebar dot — replaces lastStatus
    // string-matching ("FAIL"/"ERROR"/"OK") in QML.
    enum UploadState { UploadStopped, UploadRunning, UploadOk, UploadFailed };
    Q_ENUM(UploadState)
    explicit ReportController(QObject *parent);

    DECLARE_QML_SINGLETON(ReportController)

    bool isRunning() const { return m_isRunning; }
    UploadState uploadState() const { return m_uploadState; }
    QString lastStatus() const { return m_lastStatus; }
    int pendingCount() const { return m_pendingCount; }
    int heldLegacyCount() const { return m_heldLegacyCount; }

    void setFtpWorker(FtpWorker *worker);
    void setSettingsController(SettingsController *settings);

    // Sinh/gửi tự động là luồng hệ thống, không mở write path qua QML.
    void generateReport(const QDateTime &from, const QDateTime &to);
    // Live "dir + file" preview for Settings (reads the in-memory config so
    // keystrokes reflect immediately, before Save).
    void refreshStatus();
    void applyServerConfig();

    Q_INVOKABLE QString previewRemotePath() const;

signals:
    void messageSent(QString title, QString body);
    void reportGenerated(QString filePath);
    void statusChanged();

private slots:
    void onUploadSuccess(const QString &localPath, const QString &remotePath);
    void onUploadFailed(const QString &localPath, const QString &error);
    void onFtpStopped();
    void onScheduleTick();

private:
    // Kết quả worker trả về controller thread qua QFutureWatcher (lambda
    // worker chỉ giữ giá trị, không capture `this` ⇒ không UAF khi shutdown).
    struct GenerationResult {
        enum Outcome { Written, NoData, Failed };
        Outcome outcome = Failed;
        QDateTime from;
        QDateTime to;
        QString path;
        QString error;
        QStringList diagnostics;
        int rows = 0;
        bool scheduled = false;
    };

    void setRunning(bool v);
    void setLastStatus(const QString &s);
    void setUploadState(UploadState s);
    // Khởi chạy sinh báo cáo trên thread pool; kết quả quay về controller
    // thread, anchor chỉ tiến khi bucket đã được persist (Written/NoData).
    void scheduleGeneration(const QDateTime &from, const QDateTime &to,
                            const AppConfig &cfg, bool scheduled);
    void onGenerationFinished();

    FtpWorker          *m_ftpWorker = nullptr;
    SettingsController *m_settings  = nullptr;
    QTimer *m_scheduleTimer = nullptr;
    QFutureWatcher<GenerationResult> *m_watcher = nullptr;
    bool                m_isRunning = false;
    UploadState         m_uploadState = UploadStopped;
    QString             m_lastStatus = QStringLiteral("Idle");
    int                 m_pendingCount = 0;
    int                 m_heldLegacyCount = 0;
    std::atomic<bool>   m_generating {false};
    // H-6: thời điểm sinh báo cáo gần nhất (in-memory; mốc khởi động lại được
    // khôi phục từ report_log qua ReportLogDao::lastGeneratedAt()).
    QDateTime           m_lastGenerated;
    // Lỗi DB/file/generate: giữ nguyên đúng cửa sổ đã thất bại để thử lại,
    // không trượt sang bucket kế tiếp.
    QDateTime           m_retryFrom;
    QDateTime           m_retryTo;
};
