#pragma once
#include "data/models/Sensor.h"
#include "data/models/SensorData.h"
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QList>

class SensorDataDao;

namespace Tt10ReportWriter {

// Kết quả ghi báo cáo TT10. Phân biệt rõ:
//  - Written: có ít nhất một dòng hợp lệ và file đã commit.
//  - NoData : không có cảm biến nào đủ mẫu hợp lệ; KHÔNG tạo file rỗng.
//  - Error  : lỗi DB/đọc dữ liệu hoặc lỗi ghi file — caller phải thử lại
//             đúng cửa sổ thời gian này.
struct WriteResult {
    enum Outcome { Written, NoData, Error };
    Outcome outcome = Error;
    int rows = 0;
    QStringList diagnostics; // cảnh báo theo từng cảm biến bị bỏ qua
    QString error;           // lỗi fatal (DB/file)
    bool ok() const { return outcome != Error; }
};

// Ghi mỗi cảm biến ANALOG đang hoạt động + transmit_enabled thành một dòng
// 5 trường TAB riêng. Chỉ chấp nhận mã TT10 thật 00/01/02 và mẫu có giá trị
// hữu hạn; cửa sổ phải đủ nhịp theo pollIntervalSec + jitter/DB-flush.
WriteResult write(const QString &path,
                  const QList<Sensor> &sensors,
                  SensorDataDao &dataDao,
                  const QDateTime &from,
                  const QDateTime &to,
                  int pollIntervalSec = 3);

QString dominantStatus(const QList<SensorData> &samples);
QString dominantStatusFromDistinct(const QStringList &statuses);
QString sensorSymbolForReport(const Sensor &sensor);

} // namespace Tt10ReportWriter
