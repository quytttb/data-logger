#include "MonitorModel.h"
#include <QDateTime>
#include <QQmlEngine>
#include "tt10/SensorSymbols.h"

namespace {
QString statusLabel(const QString &code)
{
    if (code == QLatin1String("00")) return QStringLiteral("Measuring");
    if (code == QLatin1String("01")) return QStringLiteral("Calibrating");
    if (code == QLatin1String("02")) return QStringLiteral("Error");
    if (code == QLatin1String("03")) return QStringLiteral("Maintenance");
    if (code == QLatin1String("ON") || code == QLatin1String("OFF")) return code;
    return QStringLiteral("Unknown");
}
}

IMPLEMENT_QML_SINGLETON(MonitorModel)

MonitorModel::MonitorModel(QObject *parent) : QAbstractListModel(parent) {}

int MonitorModel::rowCount(const QModelIndex &) const { return m_items.size(); }

QHash<int, QByteArray> MonitorModel::roleNames() const {
    return {
        {SensorIdRole,  "sensorId"},
        {NameRole,      "name"},
        {UnitRole,      "unit"},
        {ValueRole,     "value"},
        {RawValueRole,  "rawValue"},
        {StatusRole,    "status"},
        {LastUpdateRole,"lastUpdate"},
        {IsAlarmRole,   "isAlarm"},
        {AlarmTypeRole, "alarmType"},
        {DiStatesRole,  "diStates"},
        {SensorTypeRole,"sensorType"},
        {SensorSymbolRole, "sensorSymbol"},
        {DisplayNameRole,   "displayName"},
        {StatusLabelRole,   "statusLabel"},
    };
}

QVariant MonitorModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_items.size()) return {};
    const Item &it = m_items[index.row()];
    switch (role) {
    case SensorIdRole:   return it.sensorId;
    case NameRole:       return it.name;
    case UnitRole:       return it.unit;
    case ValueRole:      return it.value;
    case RawValueRole:   return it.rawValue;
    case StatusRole:     return it.status;
    case LastUpdateRole: return it.lastUpdate;
    case IsAlarmRole:    return it.isAlarm;
    case AlarmTypeRole:  return it.alarmType;
    case DiStatesRole:   return it.diStates;
    case SensorTypeRole: return it.sensorType;
    case SensorSymbolRole: return it.sensorSymbol;
    case DisplayNameRole:   return SensorSymbols::displayLabel(it.sensorSymbol, it.name);
    case StatusLabelRole:   return statusLabel(it.status);
    default:             return {};
    }
}

void MonitorModel::loadSensors(const QList<QVariantMap> &sensors) {
    beginResetModel();
    m_items.clear();
    m_idToRow.clear();
    for (int i = 0; i < sensors.size(); ++i) {
        const auto &s = sensors[i];
        Item it;
        it.sensorId   = s["id"].toInt();
        it.name       = s["name"].toString();
        it.sensorSymbol = s.value("sensor_symbol").toString();
        it.unit       = s["unit"].toString();
        it.decimals   = s.value("decimals", 4).toInt();
        it.sensorType = s.value("sensor_type", "ANALOG").toString();
        m_items.append(it);
        m_idToRow[it.sensorId] = i;
    }
    endResetModel();
    emit countChanged();
}

void MonitorModel::updateValue(int sensorId, double value, double rawValue,
                                const QString &recordedAt, bool isAlarm,
                                const QString &alarmType, const QVariantList &diStates,
                                const QString &statusCode) {
    auto rowIt = m_idToRow.find(sensorId);
    if (rowIt == m_idToRow.end()) return;
    int row = rowIt.value();
    Item &it = m_items[row];

    if (it.sensorType == "DI" || it.sensorType == "DO") {
        bool on = value >= 0.5;
        it.value    = on ? "1" : "0";
        it.rawValue = it.value;
        it.status   = on ? "ON" : "OFF";
        it.isAlarm  = false;
        it.alarmType.clear();
    } else {
        it.value    = QString::number(value, 'f', it.decimals);
        // RAW is the unscaled register reading — show it faithfully (no rounding):
        // integer register types as integers, float32 at full single-precision.
        const qint64 rawAsInt = static_cast<qint64>(rawValue);
        it.rawValue = (static_cast<double>(rawAsInt) == rawValue)
                          ? QString::number(rawAsInt)
                          : QString::number(rawValue, 'g', 7);
        it.status   = statusCode;
        it.isAlarm  = isAlarm;
        it.alarmType= alarmType;
    }

    it.diStates = diStates;

    // Parse time component
    QDateTime dt = QDateTime::fromString(recordedAt, Qt::ISODate);
    it.lastUpdate = dt.isValid() ? dt.toString("HH:mm:ss") : recordedAt;

    auto idx = index(row, 0);
    emit dataChanged(idx, idx, {});
}

void MonitorModel::setSensorStatus(int sensorId, const QString &status) {
    auto rowIt = m_idToRow.find(sensorId);
    if (rowIt == m_idToRow.end()) return;
    int row = rowIt.value();
    m_items[row].status = status;
    auto idx = index(row, 0);
    emit dataChanged(idx, idx, {StatusRole, StatusLabelRole});
}

void MonitorModel::setAllStatus(const QString &status) {
    if (m_items.isEmpty()) return;
    for (auto &it : m_items) {
        it.status = status;
        if (status.isEmpty()) {
            it.value = QStringLiteral("---");
            it.rawValue = QStringLiteral("---");
            it.isAlarm = false;
            it.alarmType.clear();
        }
    }
    emit dataChanged(index(0, 0), index(m_items.size() - 1, 0), {});
}
