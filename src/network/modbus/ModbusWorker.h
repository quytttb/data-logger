#pragma once
#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include <QVariantMap>
#include <QList>
#include <QHash>
#include <QModbusRtuSerialClient>
#include <QModbusReply>
#include <functional>
#include <optional>
#include <QSet>
#include "ModbusRtuHelper.h"
#include "utils/system/AppDefaults.h"
#include "utils/modbus/ModbusPortGuard.h"

// Wraps a QModbusRtuSerialClient and polls configured sensors on a worker thread.
class ModbusWorker : public QObject {
    Q_OBJECT

public:
    explicit ModbusWorker(QObject *parent = nullptr);
    ~ModbusWorker();

    void configure(const QString &port, int baudrate, int bytesize,
                   const QString &parity, int stopbits, int timeout,
                   int defaultPollInterval);

    // Audit M5: alarm hysteresis (absolute; 0 = off) to stop relay chatter
    // around thresholds, and the DO fail-safe policy on (re)connect.
    void setAlarmBehavior(double hysteresis, bool doFailSafeOnReconnect);

    // Called before start(); list of sensor dicts with all required keys.
    void setSensors(const QList<QVariantMap> &sensors);
    void setDigitalIos(const QHash<int, QList<QVariantMap>> &ioMap);

    // Audit M5: hàm thuần xác định trạng thái alarm theo ngưỡng min/max, có
    // hysteresis khi THOÁT alarm (khi đã trong alarm thì phải vượt ngưỡng về
    // phía an toàn thêm một đoạn hysteresis mới được giải phóng). Public +
    // static để unit test trực tiếp không cần phần cứng Modbus.
    static bool evaluateAlarmWithHysteresis(double value,
                                            bool wasAlarm,
                                            const QString &prevAlarmType,
                                            bool hasMin, double minTh,
                                            bool hasMax, double maxTh,
                                            double hysteresis,
                                            QString &alarmTypeOut);

public slots:
    void start();
    void stop();

signals:
    void dataReady(QVariantMap payload);
    void modbusError(QString message);
    // Sự kiện mất dữ liệu THEO TỪNG cảm biến (silent slave, exception, giá
    // trị NaN/Inf, kênh DI liên kết không đọc được...). Bắn MỘT LẦN cho mỗi
    // lần chuyển trạng thái tốt→hỏng (latch), được arm lại khi có lần đọc
    // tốt kế tiếp. Người nhận phải xoá giá trị/status/valid hiện có — không
    // bịa 0, không bịa trạng thái, không ghi mẫu vào DB.
    void sensorUnavailable(int sensorId, const QString &reason);
    void connectionChanged(bool connected);
    void alarmChanged(QVariantMap info);
    void workerStopped();
    void heartbeat(QString workerName);

private slots:
    void onPollTimer();
    void onHeartbeatTimer();
    void tryReconnect();

private:
    bool connectToPort();
    // Stale theo lần đọc tốt cuối (AGENTS: không theo "giá trị không đổi"):
    // quá staleAfterFor(pollInterval) không có lần đọc tốt nào → unavailable.
    static qint64 staleAfterFor(qint64 pollIntervalMs) {
        return qMax(pollIntervalMs * 3, qint64(10000));
    }
    void checkStaleSensors();
    // Latch per-sensor: chỉ bắn sensorUnavailable khi chuyển trạng thái.
    void notifySensorUnavailable(int sensorId, const QString &reason);
    // Lần đọc tốt (đã xuất dataReady hoặc state xác thực) — arm lại latch.
    void notifySensorGood(int sensorId);
    // Serial op pump (Qt 6 async, không QEventLoop lồng): mọi request Modbus
    // đi qua hàng đợi FIFO, mỗi lúc 1 in-flight. Mỗi step gửi request rồi
    // trả về event loop; finished/timeout chạy continuation. Cùng thread nên
    // không cần lock; stop() hủy await + xóa queue là an toàn tuyệt đối.
    struct DoWrite { int doId = 0; int slaveId = 0; int address = 0; bool want = false; };
    using OpDone = std::function<void()>;
    void enqueueOp(std::function<void()> op);
    void pumpNextOp();
    void opDone();
    void pollSensorAt(int idx, const QList<QVariantMap> &due);
    // Một sensor poll hoàn chỉnh (analog/DI/DO) rồi gọi done().
    void pollSensorAsync(const QVariantMap &cfg, OpDone done);
    void pollAnalogAsync(const QVariantMap &cfg, OpDone done);
    void pollStandaloneDiAsync(const QVariantMap &cfg, OpDone done);
    void pollStandaloneDoAsync(const QVariantMap &cfg, OpDone done);
    // Đọc tuần tự các kênh DI liên kết. Callback nhận (states, allKnown):
    // allKnown=false nghĩa là CẢ KÊNH fail (thiếu 1 số hạng ⇒ không xuất giá
    // trị — quy tắc fail toàn kênh), không bịa state=false cho kênh hỏng.
    void readDiChain(const QList<QVariantMap> &channels, int idx,
                     QList<QVariantMap> results,
                     std::function<void(QList<QVariantMap>, bool allKnown)> done);
    void writeDoChain(const QList<DoWrite> &writes, int idx, OpDone done);
    QList<DoWrite> buildDoWrites() const;
    void resetDoCoilsAsync(OpDone done);
    void resetWriteAt(const QList<DoWrite> &writes, int idx, OpDone done);
    void ensurePollTimer();
    void resetConnectionAfterHang();
    // Single-owner cổng RS-485 (ModbusPortGuard): giữ guard trong suốt thời
    // gian connected, thả khi stop()/reset. tryLock fail → báo busy.
    bool acquirePort();
    void releasePort();

    QModbusRtuSerialClient  *m_client = nullptr;
    QTimer                  *m_pollTimer = nullptr;
    QTimer                  *m_heartbeatTimer = nullptr;

    static constexpr int kDefaultBaudrate       = AppDefaults::serialBaudrate;
    static constexpr int kDefaultBytesize       = AppDefaults::serialBytesize;
    static constexpr int kDefaultStopbits       = AppDefaults::serialStopbits;
    static constexpr int kDefaultTimeoutMs      = 1000;
    static constexpr int kDefaultPollIntervalMs = 3000;
    static constexpr int kInitialBackoffMs      = 1000;
    static constexpr int kBackoffMax            = 30000;

    QString  m_port;
    int      m_baudrate = kDefaultBaudrate;
    int      m_bytesize = kDefaultBytesize;
    QString  m_parity   = AppDefaults::serialParity;
    int      m_stopbits = kDefaultStopbits;
    int      m_timeout  = kDefaultTimeoutMs;            // ms
    int      m_defaultPollInterval = kDefaultPollIntervalMs; // ms

    // H-4 fix: mọi chờ reply Modbus phải có timeout (cáp có thể rút giữa request).
    int replyWaitMs() const { return m_timeout * 2 + 500; }

    bool     m_running = false;
    bool     m_connected = false;
    int      m_backoffMs = kInitialBackoffMs;
    // Async pump state (chỉ chạm trên worker thread — không cần lock).
    ModbusReplyAwaiter           m_awaiter{this};
    QList<std::function<void()>> m_opQueue;
    bool                         m_pumpActive = false;
    // Transient: danh sách radical DO writes đang chain (tham số explicit
    // qua các chain step, không dùng member để tránh state treo).
    // Giữ ModbusPortGuard trong lúc connected (RAII: reset() là unlock).
    std::optional<ModbusPortGuard::Guard> m_portGuard;

    // Audit M5
    double   m_alarmHysteresis = 0.0;
    bool     m_doFailSafeOnReconnect = true;

    QList<QVariantMap>           m_sensors;
    QHash<int, QList<QVariantMap>> m_digitalIos;
    QHash<int, bool>             m_alarmStates;
    QHash<int, QString>          m_alarmTypes;  // sensor_id -> current alarm type ("min"/"max"/...)
    QHash<int, bool>             m_doStates;
    // Chất lượng dữ liệu per-sensor: lần đọc tốt cuối + latch unavailable đã
    // bắn. Thời gian dùng QElapsedTimer (monotonic) — không bị NTP/giờ hệ
    // thống chỉnh lùi-tiến kéo mẫu cũ thành "còn hạn" vô thời hạn. Xoá khi
    // start() (phiên polling mới).
    QElapsedTimer                m_uptime;     // start() → mốc monotonic
    QHash<int, qint64>           m_lastGoodMs; // ms theo m_uptime
    QSet<int>                    m_unavailableLatched;
};
