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
    Q_ASSERT(!m_reply);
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
    m_timer->start(timeoutMs);
}

void ModbusReplyAwaiter::onFinished()
{
    auto *reply = qobject_cast<QModbusReply *>(sender());
    if (m_timer)
        m_timer->stop();
    auto cont = std::move(m_cont);
    m_reply = nullptr;
    m_cont = {};
    if (cont)
        cont(reply, false);
}

void ModbusReplyAwaiter::onTimeout()
{
    auto *reply = m_reply;
    auto cont = std::move(m_cont);
    m_reply = nullptr;
    m_cont = {};
    if (cont)
        cont(reply, true);
}

void ModbusReplyAwaiter::abort()
{
    if (m_timer)
        m_timer->stop();
    if (m_reply) {
        disconnect(m_reply, &QModbusReply::finished,
                   this, &ModbusReplyAwaiter::onFinished);
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    m_cont = {};
}
