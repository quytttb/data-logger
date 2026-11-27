#pragma once
#include "data/models/Sensor.h"
#include "data/models/AnalogDigitalLink.h"
#include <QSqlDatabase>
#include <QList>

class SensorDao {
public:
    explicit SensorDao(QSqlDatabase db);

    QList<Sensor> loadAll(bool activeOnly = false);
    Sensor loadById(int id);
    bool save(Sensor &sensor);   // sets sensor.id on insert
    // Caller bọc transaction để xóa các bản ghi phụ thuộc và audit nguyên tử.
    bool remove(int id);

    QList<AnalogDigitalLink> loadAllLinks();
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
