#pragma once
#include <QString>
#include <QDateTime>

struct ReportLog {
    int id = 0;
    QString filePath;
    QString remotePath;
    QString status = "pending";  // "pending" | "success" | "failed" | "nodata"
    int retryCount = 0;
    // 0 = định dạng cũ (trước khi sửa fail-closed TT10); 1 = dòng TT10 mới.
    // Giữ mặc định 0 để file lịch sử đang chờ không tự động bị gửi sau khi
    // nâng cap FTP — tránh đẩy TXT sai lên Sở.
    int formatVersion = 0;
    QDateTime createdAt;
    // Mốc cuối cửa sổ báo cáo (bucket). Dùng làm anchor scheduler; NULL với
    // bản ghi cũ (khi đó fallback created_at).
    QDateTime windowEnd;
};
