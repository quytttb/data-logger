#pragma once
#include "data/models/Sensor.h"
#include "data/models/AnalogDigitalLink.h"
#include <QSqlDatabase>
#include <QList>

class SensorDao {
public:
    explicit SensorDao(QSqlDatabase db);

    // `ok` cho phép caller cần snapshot nghiêm ngặt phân biệt catalog rỗng hợp lệ
    // với lỗi exec/fetch; để nullptr nhằm giữ nguyên API cho các call-site hiện có.
    QList<Sensor> loadAll(bool activeOnly = false, bool *ok = nullptr);
    Sensor loadById(int id);
    bool save(Sensor &sensor);   // sets sensor.id on insert
    // Caller bọc transaction để xóa các bản ghi phụ thuộc và audit nguyên tử.
    bool remove(int id);

    QList<AnalogDigitalLink> loadAllLinks(bool *ok = nullptr);
    bool saveLink(AnalogDigitalLink &link);
    bool removeLink(int id);
    QList<AnalogDigitalLink> linksForAnalog(int analogSensorId);

    bool updateTransmission(int id, const QString &sensorSymbol, bool transmitEnabled);
    bool updateThresholds(int id,
                          const std::optional<double> &minThreshold,
                          const std::optional<double> &maxThreshold);

private:
    QSqlDatabase m_db;
    Sensor rowToSensor(const class QSqlRecord &r);
    AnalogDigitalLink rowToLink(const class QSqlRecord &r);
};
