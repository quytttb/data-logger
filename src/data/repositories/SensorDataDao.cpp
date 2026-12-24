#include "SensorDataDao.h"
#include "data/db/SqlBind.h"
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QDebug>

SensorDataDao::SensorDataDao(QSqlDatabase db) : m_db(std::move(db)) {}

SensorData SensorDataDao::rowToData(const QSqlRecord &r) {
    SensorData d;
    d.id        = r.value("id").toInt();
    d.sensorId  = r.value("sensor_id").toInt();
    d.rawValue  = SqlBind::readOptDouble(r.value("raw_value"));
    d.value     = SqlBind::readOptDouble(r.value("value"));
    d.status    = r.value("status").toString();
    d.isAlarm   = r.value("is_alarm").toBool();
    d.alarmType = r.value("alarm_type").toString();
    d.recordedAt= QDateTime::fromString(r.value("recorded_at").toString(), Qt::ISODateWithMs);
    if (!d.recordedAt.isValid())
        d.recordedAt = QDateTime::fromString(r.value("recorded_at").toString(), Qt::ISODate);
    if (!d.recordedAt.isValid())
        d.recordedAt = QDateTime::fromString(r.value("recorded_at").toString(),
                                             QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    return d;
}

bool SensorDataDao::insertBatch(const QList<SensorData> &records) {
    if (records.isEmpty()) return true;

    m_db.transaction();
    QSqlQuery q(m_db);
    q.prepare(R"(INSERT INTO sensor_data
        (sensor_id, raw_value, value, status, is_alarm, alarm_type, recorded_at)
        VALUES (:sid, :rv, :v, :st, :ia, :at, :ra))");

    int failures = 0;
    for (const SensorData &d : records) {
        q.bindValue(":sid", d.sensorId);
        q.bindValue(":rv",  SqlBind::optDoubleVariant(d.rawValue));
        q.bindValue(":v",   SqlBind::optDoubleVariant(d.value));
        q.bindValue(":st",  d.status);
        q.bindValue(":ia",  d.isAlarm ? 1 : 0);
        // Qt/SQLite may bind empty QString as NULL; schema requires NOT NULL.
        q.bindValue(":at",  SqlBind::nonNullText(d.alarmType));
        q.bindValue(":ra",  d.recordedAt.toString(Qt::ISODate));
        if (!q.exec()) {
            // M-4 fix: skip the bad record instead of rolling back the entire
            // batch — one corrupt row must not lose all good readings. The
            // batch still commits; failures are reported via qWarning.
            ++failures;
            qWarning() << "SensorDataDao::insertBatch skipping record sensor_id="
                       << d.sensorId << ":" << q.lastError().text();
        }
    }
    if (!m_db.commit()) {
        // Hard failure (commit error): rollback so DatabaseWorker can requeue.
        qWarning() << "SensorDataDao::insertBatch commit error:" << m_db.lastError().text();
        m_db.rollback();
        return false;
    }
    if (failures > 0)
        qWarning() << "SensorDataDao::insertBatch committed with" << failures
                   << "corrupt record(s) skipped";
    return true;
}

QList<SensorData> SensorDataDao::query(int sensorId,
                                        const QDateTime &from, const QDateTime &to,
                                        int limit) {
    QSqlQuery q(m_db);
    if (sensorId > 0) {
        q.prepare(R"(SELECT * FROM sensor_data
            WHERE sensor_id=:sid AND recorded_at BETWEEN :f AND :t
            ORDER BY recorded_at DESC LIMIT :lim)");
        q.bindValue(":sid", sensorId);
    } else {
        q.prepare(R"(SELECT * FROM sensor_data
            WHERE recorded_at BETWEEN :f AND :t
            ORDER BY recorded_at DESC LIMIT :lim)");
    }
    q.bindValue(":f",   from.toString(Qt::ISODate));
    q.bindValue(":t",   to.toString(Qt::ISODate));
    q.bindValue(":lim", limit);
    q.exec();

    // Query is ORDER BY recorded_at DESC (newest first); keep that order so the
    // History table shows newest → oldest, matching central_logger.
    QList<SensorData> result;
    while (q.next())
        result.append(rowToData(q.record()));
    return result;
}

SensorDataDao::ChartSeries SensorDataDao::queryRangeForChart(int sensorId,
                                                               const QDateTime &from,
                                                               const QDateTime &to,
                                                               int maxRows) {
    ChartSeries series;
    series.sensorId = sensorId;
    if (sensorId <= 0 || maxRows <= 0)
        return series;

    QSqlQuery q(m_db);
    // ASC để downsampler nhận đúng thứ tự thời gian; LIMIT maxRows+1 để
    // phát hiện cắt bớt (đọc thừa 1 dòng rẻ hơn COUNT(*) riêng).
    // setForwardOnly để stream từng dòng, không cache toàn bộ result set.
    q.setForwardOnly(true);
    q.prepare(R"(SELECT value, recorded_at, is_alarm FROM sensor_data
        WHERE sensor_id=:sid AND recorded_at BETWEEN :f AND :t
        ORDER BY recorded_at ASC LIMIT :lim)");
    q.bindValue(":sid", sensorId);
    q.bindValue(":f",   from.toString(Qt::ISODate));
    q.bindValue(":t",   to.toString(Qt::ISODate));
    q.bindValue(":lim", maxRows + 1);
    if (!q.exec()) {
        qWarning() << "SensorDataDao::queryRangeForChart failed:" << q.lastError().text();
        return series;
    }
    while (q.next()) {
        if (q.value(0).isNull() || q.value(1).isNull())
            continue; // bỏ điểm không có giá trị/thời gian
        const QDateTime dt = QDateTime::fromString(q.value(1).toString(), Qt::ISODate);
        if (!dt.isValid())
            continue;
        series.points.append({double(dt.toMSecsSinceEpoch()), q.value(0).toDouble()});
        series.isAlarm.append(q.value(2).toBool() ? 1 : 0);
    }
    if (series.points.size() > maxRows) {
        // Vượt trần: giữ maxRows điểm cũ nhất, báo truncated để UI cảnh báo.
        series.points.resize(maxRows);
        series.isAlarm.resize(maxRows);
        series.truncated = true;
    }
    return series;
}

SensorDataDao::WindowAggregate SensorDataDao::aggregateWindow(int sensorId,
                                                              const QDateTime &from,
                                                              const QDateTime &to) {
    WindowAggregate agg;

    // AVG + COUNT trong SQL — đúng với mọi số mẫu (audit H-6: bỏ cap 10000
    // dòng khiến cửa sổ >10000 mẫu bị tính trung bình SAI).
    {
        QSqlQuery q(m_db);
        q.prepare(R"(SELECT COUNT(value), AVG(value) FROM sensor_data
            WHERE sensor_id=:sid AND recorded_at BETWEEN :f AND :t)");
        q.bindValue(":sid", sensorId);
        q.bindValue(":f",   from.toString(Qt::ISODate));
        q.bindValue(":t",   to.toString(Qt::ISODate));
        if (q.exec() && q.next()) {
            agg.count = q.value(0).toInt();
            if (agg.count > 0 && !q.value(1).isNull())
                agg.average = q.value(1).toDouble();
        }
    }

    // Trạng thái phổ biến: tải danh sách status riêng biệt (≤5 giá trị) rồi ưu
    // tiên theo mức độ. Chỉ đọc các status khác nhau, không đọc toàn bảng.
    if (agg.count > 0) {
        QSqlQuery q(m_db);
        q.prepare(R"(SELECT DISTINCT status FROM sensor_data
            WHERE sensor_id=:sid AND recorded_at BETWEEN :f AND :t
              AND status IS NOT NULL AND status != '')");
        q.bindValue(":sid", sensorId);
        q.bindValue(":f",   from.toString(Qt::ISODate));
        q.bindValue(":t",   to.toString(Qt::ISODate));
        if (q.exec()) {
            while (q.next())
                agg.distinctStatuses.append(q.value(0).toString());
        }
    }
    return agg;
}

SensorDataDao::WindowSamples SensorDataDao::loadWindowSamples(int sensorId,
                                                              const QDateTime &from,
                                                              const QDateTime &to) {
    WindowSamples result;
    QSqlQuery q(m_db);
    // Prefilter qua chỉ mục theo biên ±1 ngày để bao mọi offset. SQLite
    // lọc mốc tuyệt đối trước khi trả dòng cho C++: không nạp cả ngày dữ liệu
    // mỗi kênh cho một kỳ vài phút. Writer kiểm tra lại biên chính xác.
    // ISO không kèm offset do Edge cũ ghi là giờ địa phương của trạm.
    const QString wideFrom = from.toUTC().addDays(-1)
                                 .toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss"));
    const QString wideTo = to.toUTC().addDays(1)
                               .toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss"));
    q.setForwardOnly(true);
    q.prepare(R"(SELECT id, sensor_id, raw_value, value, status, is_alarm,
                        alarm_type, recorded_at
                 FROM sensor_data
                  WHERE sensor_id=:sid
                    AND recorded_at >= :wideFrom
                    AND recorded_at <= :wideTo
                    AND (CASE WHEN substr(recorded_at,-1)='Z'
                                 OR substr(recorded_at,-6,1) IN ('+','-')
                              THEN julianday(recorded_at)
                              ELSE julianday(recorded_at,'utc') END)
                         BETWEEN julianday(:utcFrom) AND julianday(:utcTo)
                  ORDER BY recorded_at ASC, id ASC)");
    q.bindValue(":sid", sensorId);
    q.bindValue(":wideFrom", wideFrom);
    q.bindValue(":wideTo", wideTo);
    q.bindValue(":utcFrom", from.toUTC().addMSecs(-1).toString(Qt::ISODateWithMs));
    q.bindValue(":utcTo", to.toUTC().addMSecs(1).toString(Qt::ISODateWithMs));
    if (!q.exec()) {
        result.ok = false;
        result.error = q.lastError().text();
        return result;
    }
    while (q.next())
        result.samples.append(rowToData(q.record()));
    result.ok = true;
    return result;
}

int SensorDataDao::deleteOlderThanChunked(const QDateTime &cutoff, int chunkSize) {
    if (chunkSize <= 0) chunkSize = 50000;
    // So sánh tuổi thật: chuỗi có offset khác nhau không tăng theo mốc UTC.
    // Biên rộng giữ chỉ mục sargable và không xóa sớm ở ranh giới 60 ngày.
    const QString wideCutoff = cutoff.toUTC().addDays(1).toString(Qt::ISODate);
    const QString cutoffIso = cutoff.toUTC().addMSecs(-1).toString(Qt::ISODateWithMs);
    int total = 0;
    while (true) {
        QSqlQuery q(m_db);
        q.prepare(R"(DELETE FROM sensor_data WHERE id IN (
            SELECT id FROM sensor_data WHERE recorded_at < :wideCutoff
            AND (CASE WHEN substr(recorded_at,-1)='Z'
                         OR substr(recorded_at,-6,1) IN ('+','-')
                      THEN julianday(recorded_at)
                      ELSE julianday(recorded_at,'utc') END) < julianday(:cutoff)
            LIMIT :lim))");
        q.bindValue(":wideCutoff", wideCutoff);
        q.bindValue(":cutoff", cutoffIso);
        q.bindValue(":lim", chunkSize);
        if (!q.exec())
            break;
        const int n = q.numRowsAffected();
        total += n;
        if (n < chunkSize) break;
    }
    return total;
}
