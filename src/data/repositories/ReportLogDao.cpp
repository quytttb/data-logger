#include "ReportLogDao.h"
#include "data/db/SqlBind.h"
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QTimeZone>
#include <QMetaType>

namespace {

// DB report_log lưu UTC: ISO-8601 mới (Z/mili giây) hoặc datetime('now') cũ
// dạng "yyyy-MM-dd HH:mm:ss" (SQLite luôn trả UTC). Chuỗi không có offset
// phải hiểu là UTC, nếu không cutoff retention sẽ lệch theo múi giờ máy.
QDateTime parseDbTime(const QString &raw)
{
    if (raw.isEmpty())
        return {};
    QDateTime dt = QDateTime::fromString(raw, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(raw, Qt::ISODate);
    if (!dt.isValid())
        dt = QDateTime::fromString(raw, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid())
        return {};
    if (dt.timeSpec() == Qt::LocalTime)
        dt.setTimeZone(QTimeZone::UTC);
    return dt;
}

} // namespace

ReportLogDao::ReportLogDao(QSqlDatabase db) : m_db(std::move(db)) {}

ReportLog ReportLogDao::rowToLog(const QSqlRecord &r) {
    ReportLog l;
    l.id            = r.value("id").toInt();
    l.filePath      = r.value("file_path").toString();
    l.remotePath    = r.value("remote_path").toString();
    l.status        = r.value("status").toString();
    l.retryCount    = r.value("retry_count").toInt();
    l.formatVersion = r.value("format_version").toInt();
    l.createdAt     = parseDbTime(r.value("created_at").toString());
    l.windowEnd     = parseDbTime(r.value("window_end").toString());
    return l;
}

bool ReportLogDao::insert(ReportLog &log) {
    QSqlQuery q(m_db);
    q.prepare("INSERT INTO report_log "
              "(file_path, remote_path, status, format_version, window_end) "
              "VALUES (:fp, :rp, :st, :fv, :we)");
    q.bindValue(":fp", SqlBind::nonNullText(log.filePath));
    q.bindValue(":rp", SqlBind::nonNullText(log.remotePath));
    q.bindValue(":st", SqlBind::nonNullText(log.status));
    q.bindValue(":fv", log.formatVersion);
    if (log.windowEnd.isValid())
        q.bindValue(":we", log.windowEnd.toUTC().toString(Qt::ISODateWithMs));
    else
        q.bindValue(":we", QVariant(QMetaType::fromType<QString>()));
    if (!q.exec())
        return false;
    log.id = q.lastInsertId().toInt();
    return true;
}

bool ReportLogDao::updateStatus(int id, const QString &status, int retryCount) {
    QSqlQuery q(m_db);
    if (retryCount < 0) {
        q.prepare("UPDATE report_log SET status=:st, "
                  "updated_at=strftime('%Y-%m-%dT%H:%M:%fZ','now') WHERE id=:id");
    } else {
        q.prepare("UPDATE report_log SET status=:st, retry_count=:rc, "
                  "updated_at=strftime('%Y-%m-%dT%H:%M:%fZ','now') WHERE id=:id");
        q.bindValue(":rc", retryCount);
    }
    q.bindValue(":st", status);
    q.bindValue(":id", id);
    return q.exec();
}

std::optional<bool> ReportLogDao::hasArtifactPath(const QString &path) {
    QSqlQuery q(m_db);
    q.prepare("SELECT 1 FROM report_log WHERE file_path = :path LIMIT 1");
    q.bindValue(":path", path);
    if (!q.exec())
        return std::nullopt;
    const bool exists = q.next();
    return q.lastError().isValid() ? std::nullopt : std::optional<bool>(exists);
}

QList<ReportLog> ReportLogDao::loadPending(int limit) {
    if (limit <= 0)
        limit = 5;
    QSqlQuery q(m_db);
    // Chỉ file định dạng mới; file cũ (format_version=0) được giữ riêng.    // Không lọc retry_count: retry vô hạn. Thứ tự updated_at ASC + id ASC
    // đảm bảo file vừa lỗi bị đẩy về cuối hàng, không chặn file khác.
    q.prepare("SELECT * FROM report_log "
              "WHERE status IN ('pending','failed') AND format_version >= 1 "
              "ORDER BY julianday(updated_at) ASC, id ASC LIMIT :lim");
    q.bindValue(":lim", limit);
    QList<ReportLog> result;
    if (!q.exec())
        return result;
    while (q.next())
        result.append(rowToLog(q.record()));
    return result;
}

int ReportLogDao::countPendingUpload() {
    QSqlQuery q(m_db);
    q.prepare("SELECT COUNT(*) FROM report_log "
              "WHERE status IN ('pending','failed') AND format_version >= 1");
    if (!q.exec() || !q.next())
        return 0;
    return q.value(0).toInt();
}

QList<ReportLog> ReportLogDao::loadHeldLegacy(int limit) {
    if (limit <= 0)
        limit = 200;
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM report_log "
              "WHERE format_version < 1 AND status IN ('pending','failed','held') "
              "ORDER BY id ASC LIMIT :lim");
    q.bindValue(":lim", limit);
    QList<ReportLog> result;
    if (!q.exec())
        return result;
    while (q.next())
        result.append(rowToLog(q.record()));
    return result;
}

QList<ReportLog> ReportLogDao::loadOlderThan(const QDateTime &cutoff, int limit) {
    if (limit <= 0)
        limit = 200;
    QSqlQuery q(m_db);
    // datetime(...) chuẩn hóa cả định dạng ISO mới lẫn datetime('now') cũ.
    q.prepare("SELECT * FROM report_log "
              "WHERE status IN ('success','nodata') "
              "AND julianday(created_at) < julianday(:cutoff) "
              "ORDER BY julianday(created_at) ASC LIMIT :lim");
    q.bindValue(":cutoff", cutoff.toUTC().toString(Qt::ISODateWithMs));
    q.bindValue(":lim", limit);
    QList<ReportLog> result;
    if (!q.exec())
        return result;
    while (q.next())
        result.append(rowToLog(q.record()));
    return result;
}

bool ReportLogDao::remove(int id) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM report_log WHERE id=:id");
    q.bindValue(":id", id);
    return q.exec();
}

QDateTime ReportLogDao::lastGeneratedAt() {
    // Chỉ lấy anchor từ bucket định dạng mới (format_version >= 1) có
    // window_end. Bản ghi cũ/legacy KHÔNG được dùng làm mốc để tránh báo cáo
    // lại dữ liệu trước khi sửa như thể đã hợp lệ.
    QSqlQuery q(m_db);
    if (!q.exec("SELECT window_end FROM report_log "
                "WHERE format_version >= 1 AND window_end IS NOT NULL "
                "ORDER BY julianday(window_end) DESC, id DESC LIMIT 1"))
        return {};
    if (!q.next())
        return {};
    return parseDbTime(q.value(0).toString());
}
