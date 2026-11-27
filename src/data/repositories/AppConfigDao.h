#pragma once
#include "data/models/AppConfig.h"
#include <QSqlDatabase>

class AppConfigDao {
public:
    explicit AppConfigDao(QSqlDatabase db);

    // Sinh một REST bearer token ngẫu nhiên (32 hex chars, không gạch nối).
    static QString generateRestToken();

    // Returns the single config row, or a default-constructed AppConfig if none exists.
    AppConfig load();

    // Upserts the single config row. Returns true on success.
    bool save(const AppConfig &cfg);

    // Increment config_revision and return the new value.
    // Trả revision mới, hoặc -1 khi ghi/đọc thất bại hay không có đúng một row.
    int bumpRevision();

    // Generate and persist a random REST API token.
    QString generateAndSaveToken();

private:
    QSqlDatabase m_db;
    AppConfig rowToConfig(const class QSqlRecord &rec);
};
