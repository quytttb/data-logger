#pragma once
#include <QString>

struct ReportLog {
    int id = 0;
    QString filePath;
    QString remotePath;
    QString status = "pending";  // "pending" | "success" | "failed"
    int retryCount = 0;
};
