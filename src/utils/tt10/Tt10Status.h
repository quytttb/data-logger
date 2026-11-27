#pragma once

#include <QString>
#include <QStringList>

// Nguồn chuẩn dùng chung cho mã trạng thái TT10 ("00".."03"), thứ tự ưu tiên,
// nhãn hiển thị trên UI/card và giá trị nạp thanh ghi Modbus TCP.
namespace Tt10Status {

// Mức ưu tiên TT10: Báo lỗi (02) > Bảo trì (03) > Hiệu chuẩn (01) > Đang đo (00).
inline int priority(const QString &code)
{
    if (code == QLatin1String("02")) return 4;
    if (code == QLatin1String("03")) return 3;
    if (code == QLatin1String("01")) return 2;
    if (code == QLatin1String("00")) return 1;
    return 0;
}

// Chọn mã có ưu tiên cao hơn giữa `current` và `candidate` khi gộp các kênh DI.
inline QString pickHigher(const QString &current, const QString &candidate)
{
    const int pCur = priority(current);
    const int pCand = priority(candidate);
    if (pCand > pCur)
        return candidate;
    if (pCand == 0 && !candidate.isEmpty() && current == QLatin1String("00"))
        return candidate;
    return current;
}

// Dùng cho báo cáo TT10 từ tập các giá trị status DISTINCT đã aggregate trong SQL.
// Trống -> "02" (Báo lỗi do không có mẫu); có mẫu nhưng không có mã chuẩn -> "00".
inline QString dominantFromDistinct(const QStringList &statuses)
{
    if (statuses.isEmpty())
        return QStringLiteral("02");
    QString best = QStringLiteral("00");
    int bestPri = 0;
    for (const auto &s : statuses) {
        if (s.isEmpty())
            continue;
        const int pri = priority(s);
        if (pri > bestPri) {
            bestPri = pri;
            best = s;
        }
    }
    return (bestPri == 0) ? QStringLiteral("00") : best;
}

// Nhãn hiển thị trên thẻ Monitor (tiếng Anh, giữ nguyên ON/OFF cho kênh số).
inline QString cardStatusLabel(const QString &code)
{
    if (code == QLatin1String("00")) return QStringLiteral("Measuring");
    if (code == QLatin1String("01")) return QStringLiteral("Calibrating");
    if (code == QLatin1String("02")) return QStringLiteral("Error");
    if (code == QLatin1String("03")) return QStringLiteral("Maintenance");
    if (code == QLatin1String("ON") || code == QLatin1String("OFF")) return code;
    return QStringLiteral("Unknown");
}

// Tên nhãn cho DI state pill trên card Monitor (trả rỗng nếu mã lạ).
inline QString diStatusName(const QString &code)
{
    if (code == QLatin1String("00")) return QStringLiteral("Monitoring");
    if (code == QLatin1String("01")) return QStringLiteral("Calibrating");
    if (code == QLatin1String("02")) return QStringLiteral("Error");
    if (code == QLatin1String("03")) return QStringLiteral("Maintenance");
    return {};
}

// Thứ tự sắp xếp nhãn DI trên card: Error > Maintenance > Calibrating > Monitoring.
inline int diLabelPriority(const QString &label)
{
    if (label == QLatin1String("Error")) return 3;
    if (label == QLatin1String("Maintenance")) return 2;
    if (label == QLatin1String("Calibrating")) return 1;
    return 0;
}

// Đổi mã TT10 ("00".."03") sang mã uint16 cho thanh ghi Modbus TCP; mã không hợp
// lệ trả `emptyValue` (0xFFFF).
inline quint16 toRegisterCode(const QString &code, quint16 emptyValue = 0xFFFF)
{
    if (code == QLatin1String("00")) return 0;
    if (code == QLatin1String("01")) return 1;
    if (code == QLatin1String("02")) return 2;
    if (code == QLatin1String("03")) return 3;
    return emptyValue;
}

} // namespace Tt10Status
