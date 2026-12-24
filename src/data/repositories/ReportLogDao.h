#pragma once
#include "data/models/ReportLog.h"
#include <QSqlDatabase>
#include <QString>
#include <QList>
#include <QDateTime>
#include <optional>

class ReportLogDao {
public:
    explicit ReportLogDao(QSqlDatabase db);

    bool insert(ReportLog &log);
    bool updateStatus(int id, const QString &status, int retryCount = -1);
    // Giữ tên TT10 của cả artifact đang chờ, đã gửi hoặc bị giữ lại.
    std::optional<bool> hasArtifactPath(const QString &path);

    // Hàng đợi upload mới (format_version >= 1), retry vô hạn theo vòng công
    // bằng: ưu tiên bản lâu chưa thử nhất (updated_at ASC), giới hạn batch.
    // Không có trần retry_count nên file lỗi >5 lần vẫn còn cơ hội.
    QList<ReportLog> loadPending(int limit = 5);
    int countPendingUpload();

    // File định dạng cũ (format_version = 0) đang chờ/failed: giữ lại và
    // hiển thị riêng, KHÔNG tự động upload sau khi nâng cap FTP.
    QList<ReportLog> loadHeldLegacy(int limit = 200);

    // Retention (RetentionWorker): báo cáo đã hoàn tất (success/nodata) cũ
    // hơn cutoff. Không bao giờ trả pending/failed.
    QList<ReportLog> loadOlderThan(const QDateTime &cutoff, int limit = 200);
    bool remove(int id);

    // Mốc cuối cửa sổ đã persist của định dạng mới. Không dùng mốc legacy.
    QDateTime lastGeneratedAt();

private:
    QSqlDatabase m_db;
    ReportLog rowToLog(const class QSqlRecord &r);
};
