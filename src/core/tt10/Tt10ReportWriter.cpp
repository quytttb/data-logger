#include "Tt10ReportWriter.h"
#include "data/repositories/SensorDataDao.h"
#include <QSaveFile>
#include <QTextStream>
#include <QStringConverter>
#include <QVector>
#include <algorithm>
#include <cmath>

namespace {

// TT10 thật chỉ có 00 (đang đo), 01 (hiệu chuẩn), 02 (báo lỗi).
// 03 là bảo trì nội bộ, không được ghi ra báo cáo TT10.
bool isActualTt10Status(const QString &status)
{
    return status == QLatin1String("00")
        || status == QLatin1String("01")
        || status == QLatin1String("02");
}

int statusPriority(const QString &status)
{
    if (status == QLatin1String("02")) return 4;
    if (status == QLatin1String("01")) return 2;
    if (status == QLatin1String("00")) return 1;
    return 0;
}

qint64 canonicalMs(const QDateTime &dt)
{
    return dt.toMSecsSinceEpoch();
}

bool hasFieldBreakingChar(const QString &s)
{
    return s.contains(QLatin1Char('\t'))
        || s.contains(QLatin1Char('\n'))
        || s.contains(QLatin1Char('\r'));
}

struct AcceptedSample {
    qint64 atMs = 0;       // so sánh tuyệt đối (canonical), không so chuỗi ISO
    double value = 0.0;
    QString status;
};

} // namespace

namespace Tt10ReportWriter {

QString sensorSymbolForReport(const Sensor &sensor)
{
    if (!sensor.sensorSymbol.trimmed().isEmpty())
        return sensor.sensorSymbol.trimmed();
    return sensor.name.trimmed();
}

QString dominantStatus(const QList<SensorData> &samples)
{
    QStringList statuses;
    statuses.reserve(samples.size());
    for (const auto &d : samples) {
        if (isActualTt10Status(d.status))
            statuses.append(d.status);
    }
    return dominantStatusFromDistinct(statuses);
}

QString dominantStatusFromDistinct(const QStringList &statuses)
{
    QString best;
    int bestPri = 0;
    for (const auto &s : statuses) {
        // Chỉ chấp nhận mã TT10 thật; 03/unknown bị bỏ qua hoàn toàn.
        if (!isActualTt10Status(s))
            continue;
        const int pri = statusPriority(s);
        if (pri > bestPri) {
            bestPri = pri;
            best = s;
        }
    }
    // Không có mã TT10 thật thì trả rỗng — KHÔNG tự bịa "00"/"02".
    return best;
}

WriteResult write(const QString &path,
                  const QList<Sensor> &sensors,
                  SensorDataDao &dataDao,
                  const QDateTime &from,
                  const QDateTime &to,
                  int pollIntervalSec)
{
    WriteResult result;
    if (!from.isValid() || !to.isValid() || from >= to) {
        result.outcome = WriteResult::Error;
        result.error = QStringLiteral("invalid report window");
        return result;
    }

    const qint64 fromMs = canonicalMs(from);
    const qint64 toMs = canonicalMs(to);
    // Half-open [from, to) theo thời gian tuyệt đối. Dung sai nhịp: 1 chu kỳ
    // poll + 1s flush DB (bounded jitter, không nới vô hạn).
    const qint64 toleranceMs = qMax(1, pollIntervalSec) * 1000LL + 1000LL;
    const QString timeStamp = to.toString(QStringLiteral("yyyyMMddHHmmss"));

    QVector<QStringList> rows;

    for (const auto &sensor : sensors) {
        if (!sensor.active || sensor.sensorType != SensorType::Analog
            || !sensor.transmitEnabled)
            continue;

        const QString symbol = sensorSymbolForReport(sensor);
        const QString unit = sensor.unit;
        if (symbol.isEmpty() || hasFieldBreakingChar(symbol)
            || hasFieldBreakingChar(unit)) {
            result.diagnostics << QStringLiteral("%1: ký hiệu/đơn vị rỗng hoặc chứa TAB/CR/LF")
                                      .arg(symbol.isEmpty() ? QStringLiteral("sensor#%1").arg(sensor.id)
                                                            : symbol);
            continue;
        }

        // DAO trả về vùng nới rộng (indexed prefilter); lọc chính xác theo
        // mốc tuyệt đối và kiểm tra mọi mẫu nằm trong cửa sổ.
        const auto window = dataDao.loadWindowSamples(sensor.id, from, to);
        if (!window.ok) {
            result.outcome = WriteResult::Error;
            result.error = window.error.isEmpty()
                ? QStringLiteral("cannot read sensor_data")
                : window.error;
            return result;
        }

        QVector<AcceptedSample> accepted;
        accepted.reserve(window.samples.size());
        int rejectedCount = 0;
        QString firstRejectReason;
        auto reject = [&](const QString &reason) {
            ++rejectedCount;
            if (firstRejectReason.isEmpty())
                firstRejectReason = reason;
        };

        for (const auto &sample : window.samples) {
            if (!sample.recordedAt.isValid()) {
                // Không xác định được mốc thời gian ⇒ không thể chứng minh
                // mẫu nằm ngoài cửa sổ: fail-closed cho cả kênh.
                reject(QStringLiteral("timestamp không hợp lệ"));
                continue;
            }
            const qint64 at = canonicalMs(sample.recordedAt);
            if (at < fromMs || at >= toMs)
                continue; // ngoài [from, to)
            if (!isActualTt10Status(sample.status)) {
                reject(QStringLiteral("mã trạng thái '%1'").arg(sample.status.left(16)));
                continue;
            }
            if (!sample.value.has_value() || !std::isfinite(*sample.value)) {
                reject(QStringLiteral("thiếu giá trị hữu hạn"));
                continue;
            }
            accepted.append({at, *sample.value, sample.status});
        }

        // Bất kỳ mẫu không hợp lệ nào trong cửa sổ ⇒ bỏ toàn bộ kênh, không
        // được bỏ qua rồi coi các mẫu xung quanh là đủ nhịp.
        if (rejectedCount > 0) {
            result.diagnostics << QStringLiteral("%1: bỏ kênh do %2 mẫu không hợp lệ (%3)")
                                      .arg(symbol)
                                      .arg(rejectedCount)
                                      .arg(firstRejectReason);
            continue;
        }
        if (accepted.isEmpty()) {
            result.diagnostics << QStringLiteral("%1: không có mẫu TT10 hợp lệ trong cửa sổ")
                                      .arg(symbol);
            continue;
        }

        std::sort(accepted.begin(), accepted.end(),
                  [](const AcceptedSample &a, const AcceptedSample &b) {
                      return a.atMs < b.atMs;
                  });

        bool cadenceOk = true;
        QString gapReason;
        // Đầu cửa sổ: mẫu đầu tiên phải nằm trong [from, from+tolerance].
        if (accepted.first().atMs - fromMs > toleranceMs) {
            cadenceOk = false;
            gapReason = QStringLiteral("thiếu mẫu đầu cửa sổ");
        } else if (toMs - accepted.last().atMs > toleranceMs) {
            cadenceOk = false;
            gapReason = QStringLiteral("thiếu mẫu cuối cửa sổ");
        } else {
            for (int i = 1; i < accepted.size(); ++i) {
                if (accepted[i].atMs - accepted[i - 1].atMs > toleranceMs) {
                    cadenceOk = false;
                    gapReason = QStringLiteral("hở mẫu %1 ms")
                                    .arg(accepted[i].atMs - accepted[i - 1].atMs);
                    break;
                }
            }
        }
        if (!cadenceOk) {
            result.diagnostics << QStringLiteral("%1: cửa sổ không đủ nhịp (%2)")
                                      .arg(symbol, gapReason);
            continue;
        }

        double sum = 0.0;
        QStringList statuses;
        statuses.reserve(accepted.size());
        for (const auto &a : accepted) {
            sum += a.value;
            statuses << a.status;
        }
        const double average = sum / double(accepted.size());
        if (!std::isfinite(average)) {
            result.diagnostics << QStringLiteral("%1: giá trị trung bình không hữu hạn")
                                      .arg(symbol);
            continue;
        }
        const QString status = dominantStatusFromDistinct(statuses);
        if (status.isEmpty()) {
            result.diagnostics << QStringLiteral("%1: không xác định được mã TT10")
                                      .arg(symbol);
            continue;
        }

        QStringList fields;
        fields << symbol
               << QString::number(average, 'f', sensor.decimals)
               << unit
               << timeStamp
               << status;
        rows.append(fields);
    }

    if (rows.isEmpty()) {
        // Không tạo/ghi file rỗng — bucket không có dữ liệu hợp lệ.
        result.outcome = WriteResult::NoData;
        result.rows = 0;
        return result;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        result.outcome = WriteResult::Error;
        result.error = QStringLiteral("cannot open report file: ") + path;
        return result;
    }

    QTextStream out(&file);
    out.setEncoding(QStringConverter::Utf8);
    for (const auto &fields : rows)
        out << fields.join(QLatin1Char('\t')) << QLatin1Char('\n');
    out.flush();
    if (out.status() != QTextStream::Ok) {
        file.cancelWriting();
        result.outcome = WriteResult::Error;
        result.error = QStringLiteral("cannot write report file: ") + path;
        return result;
    }
    if (!file.commit()) {
        result.outcome = WriteResult::Error;
        result.error = QStringLiteral("cannot commit report file: ") + path;
        return result;
    }

    result.outcome = WriteResult::Written;
    result.rows = rows.size();
    return result;
}

} // namespace Tt10ReportWriter
