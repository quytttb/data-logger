#pragma once
#include <QObject>
#include <QModbusTcpServer>
#include <QModbusDataUnit>
#include <QHash>
#include <QMutex>
#include <QList>
#include <QVector>
#include <QtQmlIntegration/qqmlintegration.h>
#include "utils/qml/QmlSingleton.h"
#include "utils/system/AppDefaults.h"

// Manages a QModbusTcpServer exposing sensor readings to SCADA / Central App.
class ModbusTcpServerService : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString state     READ state     NOTIFY stateChanged)
    Q_PROPERTY(bool isListening  READ isListening NOTIFY stateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)
    Q_PROPERTY(QString listeningEndpoint READ listeningEndpoint NOTIFY stateChanged)

public:
    static inline const QString STATE_STOPPED   = QStringLiteral("stopped");
    static inline const QString STATE_STARTING  = QStringLiteral("starting");
    static inline const QString STATE_LISTENING = QStringLiteral("listening");
    static inline const QString STATE_ERROR     = QStringLiteral("error");

    explicit ModbusTcpServerService(QObject *parent);
    ~ModbusTcpServerService();

    DECLARE_QML_SINGLETON(ModbusTcpServerService)

    QString state()             const { return m_state; }
    bool    isListening()       const { return m_state == STATE_LISTENING; }
    QString lastError()         const { return m_lastError; }
    QString listeningEndpoint() const;

    Q_INVOKABLE QString primaryIp() const;

    void setSensorMap(const QList<int> &sensorIds);
    void clearSensorMap();
    void setDiDoMap(const QHash<int,int> &diMap, const QHash<int,int> &doMap);
    void updateValue(int sensorId, float value, quint16 statusCode, bool alarm = false);
    void updateDi(int sensorId, bool state);
    void updateDo(int sensorId, bool state);
    void setLoggerStatus(bool polling, bool rtuConnected);

    // Vòng đời server do C++ quản lý, không điều khiển trực tiếp từ QML.
    void start(const QString &bind, int port, int unitId);
    void stop();

    // TT10 status code values written to the v2 sensor status register (HR+4).
    // 0="00" đang đo, 1="01" hiệu chuẩn, 2="02" báo lỗi thiết bị,
    // 3="03" maintenance, 0xFFFF = empty / stale (không có dữ liệu).
    static constexpr quint16 kStatusOk     = 0;   // "00"
    static constexpr quint16 kStatusCalib  = 1;   // "01"
    static constexpr quint16 kStatusErr    = 2;   // "02"
    static constexpr quint16 kStatusMaint  = 3;   // "03"
    static constexpr quint16 kStatusEmpty  = 0xFFFF; // "" stale/no data
    static constexpr quint16 kMapVersion = 2;
    static constexpr quint16 kQualityValid = 0x01;
    static constexpr quint16 kQualityAlarm = 0x02;
    static constexpr quint16 kQualityStale = 0x04;

signals:
    void stateChanged();
    void lastErrorChanged();

private:
    void setState(const QString &s, const QString &err = {});
    void packFloat32(float v, quint16 &hi, quint16 &lo) const;
    void packU32(quint32 v, quint16 &hi, quint16 &lo) const;
    void refreshAnyAlarmBit();

    QModbusTcpServer  *m_server = nullptr;
    // (data map is owned by m_server)
    QMutex             m_mutex;

    static inline const QString kDefaultBind    = AppDefaults::bindAnyIPv4;
    static constexpr int        kDefaultPort    = AppDefaults::modbusTcpPort;
    static constexpr int        kDefaultUnitId  = AppDefaults::modbusTcpUnitId;

    QString m_bind = kDefaultBind;
    int     m_port = kDefaultPort;
    int     m_unitId = kDefaultUnitId;
    QString m_state = STATE_STOPPED;
    QString m_lastError;

    QHash<int, int> m_sensorSlots; // sensor_id → slot index
    QHash<int, int> m_diMap;
    QHash<int, int> m_doMap;
    QList<bool>     m_diBits;
    QList<bool>     m_doBits;

    static constexpr int kHrTotal     = 1024;
    static constexpr int kSensorBase  = 10;
    static constexpr int kSensorStride= 8;
    static constexpr int kBitBlockSize= 256;

    // Register indices
    enum HrIdx { HR_VERSION=0, HR_STATUS=1, HR_TS_HI=2, HR_TS_LO=3,
                 HR_SENSOR_COUNT=4, HR_NDI=5, HR_NDO=6 };
    enum StatusFlag { FLAG_POLLING=1, FLAG_RTU=2, FLAG_ALARM=4 };
};
