#include "ModbusRtuHelper.h"

#include <QSerialPort>
#include <QVariant>
#include <utility>

namespace ModbusRtuHelper {

void configureRtuClient(QModbusRtuSerialClient *client,
                        const QString &port,
                        int baudrate,
                        int bytesize,
                        const QString &parity,
                        int stopbits,
                        int timeoutMs,
                        int numberOfRetries)
{
    if (!client)
        return;
    client->setConnectionParameter(QModbusDevice::SerialPortNameParameter, port);
    client->setConnectionParameter(QModbusDevice::SerialBaudRateParameter, baudrate);
    client->setConnectionParameter(QModbusDevice::SerialDataBitsParameter, bytesize);
    client->setConnectionParameter(
        QModbusDevice::SerialParityParameter,
        parity == QLatin1String("E") ? QSerialPort::EvenParity :
        parity == QLatin1String("O") ? QSerialPort::OddParity  : QSerialPort::NoParity);
    client->setConnectionParameter(QModbusDevice::SerialStopBitsParameter, stopbits);
    client->setTimeout(timeoutMs);
    client->setNumberOfRetries(numberOfRetries);
}

} // namespace ModbusRtuHelper

ModbusReplyAwaiter::ModbusReplyAwaiter(QObject *parent) : QObject(parent) {}

void ModbusReplyAwaiter::sendAndAwait(QModbusReply *reply, int timeoutMs, ReplyCont cont)
{
    Q_ASSERT(!isBusy());
    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setSingleShot(true);
        connect(m_timer, &QTimer::timeout, this, &ModbusReplyAwaiter::onTimeout);
    }
    if (!reply) {
        if (cont)
            cont(nullptr, true);
        return;
    }
    // Reply tự deleteLater khi finished — handler chỉ đọc result trong slot.
    connect(reply, &QModbusReply::finished, reply, &QObject::deleteLater);
    m_reply = reply;
    m_cont = std::move(cont);
    connect(reply, &QModbusReply::finished, this, &ModbusReplyAwaiter::onFinished);
    // Broadcast reply (và một số fake/test reply) có thể hoàn tất đồng bộ trước
    // khi caller kịp gắn signal. Không chờ timeout trong trường hợp đó.
    if (reply->isFinished()) {
        // Signal finished đã trôi qua nên connection deleteLater ở trên không
        // chạy; lên lịch dọn trước callback nhưng object vẫn sống hết event này.
        reply->deleteLater();
        complete(reply, false);
        return;
    }
    m_timer->start(timeoutMs);
}

void ModbusReplyAwaiter::onFinished()
{
    auto *reply = qobject_cast<QModbusReply *>(sender());
    // Chỉ reply đang được chờ mới được phép hoàn tất continuation. Đây là lớp
    // bảo vệ thứ hai nếu một queued finished cũ đến sau timeout/request mới.
    if (!reply || reply != m_reply)
        return;
    complete(reply, false);
}

void ModbusReplyAwaiter::complete(QModbusReply *reply, bool timedOut)
{
    if (m_timer)
        m_timer->stop();
    if (reply)
        disconnect(reply, &QModbusReply::finished,
                   this, &ModbusReplyAwaiter::onFinished);
    auto cont = std::move(m_cont);
    // Gỡ state/signal trước callback: callback được phép bắt đầu request kế
    // tiếp mà reply cũ không thể kết thúc nhầm request mới.
    m_reply.clear();
    m_cont = {};
    if (cont)
        cont(reply, timedOut);
}

void ModbusReplyAwaiter::onTimeout()
{
    complete(m_reply.data(), true);
}

void ModbusReplyAwaiter::abort()
{
    if (m_timer)
        m_timer->stop();
    if (m_reply) {
        disconnect(m_reply, &QModbusReply::finished,
                   this, &ModbusReplyAwaiter::onFinished);
        m_reply->deleteLater();
        m_reply.clear();
    }
    m_cont = {};
}
