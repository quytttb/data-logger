#pragma once

#include <QModbusReply>
#include <QModbusRtuSerialClient>
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>

namespace ModbusRtuHelper {

void configureRtuClient(QModbusRtuSerialClient *client,
                        const QString &port,
                        int baudrate,
                        int bytesize,
                        const QString &parity,
                        int stopbits,
                        int timeoutMs,
                        int numberOfRetries = 1);

} // namespace ModbusRtuHelper

// Helper async chờ 1 QModbusReply với timeout (không QEventLoop lồng) — dùng chung
// cho ModbusWorker và TesterWorker.
class ModbusReplyAwaiter : public QObject {
    Q_OBJECT

public:
    using ReplyCont = std::function<void(QModbusReply *reply, bool timedOut)>;

    explicit ModbusReplyAwaiter(QObject *parent = nullptr);

    bool isBusy() const { return m_reply != nullptr; }
    void sendAndAwait(QModbusReply *reply, int timeoutMs, ReplyCont cont);
    void abort();

private slots:
    void onFinished();
    void onTimeout();

private:
    QTimer       *m_timer = nullptr;
    QModbusReply *m_reply = nullptr;
    ReplyCont     m_cont;
};
