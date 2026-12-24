#pragma once
#include <QAbstractListModel>
#include <QList>
#include <QHash>
#include <QVariantMap>
#include <QtQmlIntegration/qqmlintegration.h>
#include "utils/qml/QmlSingleton.h"

// Live sensor card model for MonitorView.
class MonitorModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Roles {
        SensorIdRole  = Qt::UserRole + 1,
        NameRole, UnitRole, ValueRole, RawValueRole,
        StatusRole, LastUpdateRole, IsAlarmRole, AlarmTypeRole,
        DiStatesRole, SensorTypeRole,
        ParameterCodeRole, DisplayNameRole,
        SensorSymbolRole = ParameterCodeRole,
        StatusLabelRole = DisplayNameRole + 1,
    };

    explicit MonitorModel(QObject *parent);

    DECLARE_QML_SINGLETON(MonitorModel)

    int      rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void loadSensors(const QList<QVariantMap> &sensors);
    void updateValue(int sensorId, double value, double rawValue,
                     const QString &recordedAt, bool isAlarm = false,
                     const QString &alarmType = {},
                     const QVariantList &diStates = {},
                     const QString &statusCode = {});
    // Mất dữ liệu (sensorUnavailable): xoá value/raw về "—", status rỗng,
    // gỡ alarm + DI states hiển thị. Giữ lastUpdate (thời điểm lần cập nhật
    // tốt cuối — thông tin, không phải số đo). Không bịa 0 hay trạng thái.
    void clearSensor(int sensorId);
    void setSensorStatus(int sensorId, const QString &status);
    void setAllStatus(const QString &status);

signals:
    void countChanged();

private:
    static inline const QString kNoValue = QStringLiteral("—");

    struct Item {
        int     sensorId = 0;
        int     decimals = 4;
        QString name, unit, sensorType;
        QString sensorSymbol;
        QString value = kNoValue, rawValue = kNoValue;
        QString status, lastUpdate;
        bool    isAlarm = false;
        QString alarmType;
        QVariantList diStates;
    };

    QList<Item>      m_items;
    QHash<int, int>  m_idToRow;
};
