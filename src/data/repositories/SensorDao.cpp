#include "SensorDao.h"
#include "data/db/SqlBind.h"
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QDebug>

SensorDao::SensorDao(QSqlDatabase db) : m_db(std::move(db)) {}

Sensor SensorDao::rowToSensor(const QSqlRecord &r) {
    Sensor s;
    s.id              = r.value("id").toInt();
    s.sensorType      = sensorTypeFromString(r.value("sensor_type").toString());
    s.name            = r.value("name").toString();
    s.sensorSymbol    = r.value("sensor_symbol").toString();
    s.unit            = r.value("unit").toString();
    s.slaveId         = r.value("slave_id").toInt();
    s.registerAddress = r.value("register_address").toInt();
    s.registerType    = r.value("register_type").toString();
    s.dataType        = r.value("data_type").toString();
    s.dataFormat      = r.value("data_format").toString();
    s.coefficient     = r.value("coefficient").toString();
    s.minThreshold    = SqlBind::readOptDouble(r.value("min_threshold"));
    s.maxThreshold    = SqlBind::readOptDouble(r.value("max_threshold"));
    s.reportIndex     = r.value("report_index").toInt();
    s.decimals        = r.value("decimals").toInt();
    s.transmitEnabled = r.value("transmit_enabled").toBool();
    s.active          = r.value("active").toBool();
    return s;
}

AnalogDigitalLink SensorDao::rowToLink(const QSqlRecord &r) {
    AnalogDigitalLink l;
    l.id              = r.value("id").toInt();
    l.analogSensorId  = r.value("analog_sensor_id").toInt();
    l.digitalSensorId = r.value("digital_sensor_id").toInt();
    l.diType          = r.value("di_type").toString();
    l.triggerOnMax    = r.value("trigger_on_max").toBool();
    l.triggerOnMin    = r.value("trigger_on_min").toBool();
    return l;
}

QList<Sensor> SensorDao::loadAll(bool activeOnly, bool *ok) {
    if (ok)
        *ok = false;

    QSqlQuery q(m_db);
    const bool executed = activeOnly
        ? q.exec("SELECT * FROM sensor WHERE active=1 ORDER BY id")
        : q.exec("SELECT * FROM sensor ORDER BY id");
    if (!executed) {
        qWarning() << "SensorDao::loadAll error:" << q.lastError().text();
        return {};
    }

    QList<Sensor> result;
    while (q.next())
        result.append(rowToSensor(q.record()));
    if (q.lastError().isValid()) {
        qWarning() << "SensorDao::loadAll fetch error:" << q.lastError().text();
        return {};
    }
    if (ok)
        *ok = true;
    return result;
}

Sensor SensorDao::loadById(int id) {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM sensor WHERE id=:id");
    q.bindValue(":id", id);
    q.exec();
    if (q.next()) return rowToSensor(q.record());
    return {};
}

bool SensorDao::save(Sensor &s) {
    QSqlQuery q(m_db);
    if (s.id == 0) {
        q.prepare(R"(INSERT INTO sensor
            (sensor_type, name, sensor_symbol, unit, slave_id, register_address,
             register_type, data_type, data_format, coefficient,
             min_threshold, max_threshold, report_index,
             decimals, transmit_enabled, active)
            VALUES (:st, :nm, :sym, :un, :sid, :ra,
                    :rt, :dt, :df, :co,
                    :mn, :mx, :ri,
                    :dec, :tx, :act))");
    } else {
        q.prepare(R"(UPDATE sensor SET
            sensor_type=:st, name=:nm, sensor_symbol=:sym, unit=:un, slave_id=:sid,
            register_address=:ra, register_type=:rt, data_type=:dt,
            data_format=:df, coefficient=:co, min_threshold=:mn,
            max_threshold=:mx, report_index=:ri,
            decimals=:dec, transmit_enabled=:tx, active=:act WHERE id=:id)");
        q.bindValue(":id", s.id);
    }

    q.bindValue(":st",  sensorTypeToString(s.sensorType));
    q.bindValue(":nm",  SqlBind::nonNullText(s.name));
    q.bindValue(":sym", SqlBind::nonNullText(s.sensorSymbol));
    q.bindValue(":un",  SqlBind::nonNullText(s.unit));
    q.bindValue(":sid", s.slaveId);
    q.bindValue(":ra",  s.registerAddress);
    q.bindValue(":rt",  SqlBind::nonNullText(s.registerType));
    q.bindValue(":dt",  SqlBind::nonNullText(s.dataType));
    q.bindValue(":df",  SqlBind::nonNullText(s.dataFormat));
    q.bindValue(":co",  s.coefficient);
    q.bindValue(":mn",  SqlBind::optDoubleVariant(s.minThreshold));
    q.bindValue(":mx",  SqlBind::optDoubleVariant(s.maxThreshold));
    q.bindValue(":ri",  s.reportIndex);
    q.bindValue(":dec", s.decimals);
    q.bindValue(":tx",  s.transmitEnabled ? 1 : 0);
    q.bindValue(":act", s.active ? 1 : 0);

    if (!q.exec()) {
        qWarning() << "SensorDao::save error:" << q.lastError().text();
        return false;
    }
    if (s.id == 0)
        s.id = q.lastInsertId().toInt();
    return true;
}

bool SensorDao::remove(int id) {
    // Caller chịu trách nhiệm transaction chung với config_revision và audit.
    // Không tự commit: SQLite không hỗ trợ transaction lồng và có thể commit
    // nhầm transaction của caller trước khi audit được ghi.
    QSqlQuery dep(m_db);
    dep.prepare("DELETE FROM sensor_data WHERE sensor_id=:id");
    dep.bindValue(":id", id);
    if (!dep.exec()) return false;

    dep.prepare("DELETE FROM analog_digital_link WHERE analog_sensor_id=:id OR digital_sensor_id=:id");
    dep.bindValue(":id", id);
    if (!dep.exec()) return false;

    QSqlQuery q(m_db);
    q.prepare("DELETE FROM sensor WHERE id=:id");
    q.bindValue(":id", id);
    return q.exec() && q.numRowsAffected() == 1;
}

QList<AnalogDigitalLink> SensorDao::loadAllLinks(bool *ok) {
    if (ok)
        *ok = false;

    QSqlQuery q(m_db);
    if (!q.exec("SELECT * FROM analog_digital_link ORDER BY id")) {
        qWarning() << "SensorDao::loadAllLinks error:" << q.lastError().text();
        return {};
    }
    QList<AnalogDigitalLink> result;
    while (q.next())
        result.append(rowToLink(q.record()));
    if (q.lastError().isValid()) {
        qWarning() << "SensorDao::loadAllLinks fetch error:" << q.lastError().text();
        return {};
    }
    if (ok)
        *ok = true;
    return result;
}

bool SensorDao::saveLink(AnalogDigitalLink &l) {
    QSqlQuery q(m_db);
    if (l.id == 0) {
        q.prepare(R"(INSERT INTO analog_digital_link
            (analog_sensor_id, digital_sensor_id, di_type, trigger_on_max, trigger_on_min)
            VALUES (:a, :d, :dt, :tm, :tmin))");
    } else {
        q.prepare(R"(UPDATE analog_digital_link SET
            analog_sensor_id=:a, digital_sensor_id=:d,
            di_type=:dt, trigger_on_max=:tm, trigger_on_min=:tmin
            WHERE id=:id)");
        q.bindValue(":id", l.id);
    }
    q.bindValue(":a",    l.analogSensorId);
    q.bindValue(":d",    l.digitalSensorId);
    q.bindValue(":dt",   SqlBind::nullableText(l.diType));
    q.bindValue(":tm",   l.triggerOnMax ? 1 : 0);
    q.bindValue(":tmin", l.triggerOnMin ? 1 : 0);
    if (!q.exec()) return false;
    if (l.id == 0) l.id = q.lastInsertId().toInt();
    return true;
}

bool SensorDao::removeLink(int id) {
    QSqlQuery q(m_db);
    q.prepare("DELETE FROM analog_digital_link WHERE id=:id");
    q.bindValue(":id", id);
    return q.exec();
}

QList<AnalogDigitalLink> SensorDao::linksForAnalog(int analogSensorId) {
    QSqlQuery q(m_db);
    q.prepare("SELECT * FROM analog_digital_link WHERE analog_sensor_id=:a ORDER BY id");
    q.bindValue(":a", analogSensorId);
    q.exec();
    QList<AnalogDigitalLink> result;
    while (q.next())
        result.append(rowToLink(q.record()));
    return result;
}

bool SensorDao::updateTransmission(int id, const QString &sensorSymbol, bool transmitEnabled)
{
    QSqlQuery q(m_db);
    q.prepare("UPDATE sensor SET sensor_symbol=:sym, transmit_enabled=:tx WHERE id=:id");
    q.bindValue(":sym", sensorSymbol);
    q.bindValue(":tx", transmitEnabled ? 1 : 0);
    q.bindValue(":id", id);
    return q.exec();
}

bool SensorDao::updateThresholds(int id,
                                 const std::optional<double> &minThreshold,
                                 const std::optional<double> &maxThreshold)
{
    QSqlQuery q(m_db);
    q.prepare(R"(UPDATE sensor
                 SET min_threshold = :mn, max_threshold = :mx
                 WHERE id = :id AND sensor_type = 'ANALOG' AND active = 1)");
    q.bindValue(":mn", SqlBind::optDoubleVariant(minThreshold));
    q.bindValue(":mx", SqlBind::optDoubleVariant(maxThreshold));
    q.bindValue(":id", id);
    if (!q.exec()) {
        qWarning() << "SensorDao::updateThresholds error:" << q.lastError().text();
        return false;
    }
    return q.numRowsAffected() == 1;
}
