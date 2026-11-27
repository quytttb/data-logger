#pragma once

#include <QJsonObject>
#include <QSqlDatabase>
#include <QString>

// Endpoint cấu hình REST v1. Central Logger hiện chỉ đọc (GET /api/v1/config);
// POST vẫn giữ cho client khác và không gắn nhầm danh tính tài khoản kiosk.
// Cấu hình và audit được commit cùng transaction; giữ contract REST v1 với
// optimistic locking và patch ngưỡng config.sensors[].
namespace RestConfigUpdater {

enum class Status { Ok, BadRequest, Conflict, UnprocessableEntity, StorageError };

struct Result {
    Status status = Status::StorageError;
    QString error;
    int revision = 0;
};

// Đọc app_config + danh sách cảm biến trong cùng snapshot transaction cho GET /api/v1/config.
bool buildConfigSnapshot(QSqlDatabase &db, QJsonObject *out);

// Caller sở hữu connection, không mở ScopedDbConnection lồng.
Result apply(QSqlDatabase &db, const QJsonObject &body, const QString &peerAddress);

} // namespace RestConfigUpdater
