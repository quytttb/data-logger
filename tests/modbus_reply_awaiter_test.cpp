#include <QtTest>
#include <QSignalSpy>

#include "network/modbus/ModbusRtuHelper.h"
#include "network/workers/TesterWorker.h"

#ifdef Q_OS_LINUX
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

namespace {

class PseudoTerminal final {
public:
    PseudoTerminal()
    {
        m_masterFd = ::posix_openpt(O_RDWR | O_NOCTTY);
        if (m_masterFd < 0)
            return;
        if (::grantpt(m_masterFd) != 0 || ::unlockpt(m_masterFd) != 0) {
            close();
            return;
        }
        const char *name = ::ptsname(m_masterFd);
        if (!name) {
            close();
            return;
        }
        m_slaveName = QString::fromLocal8Bit(name);
    }

    ~PseudoTerminal() { close(); }

    PseudoTerminal(const PseudoTerminal &) = delete;
    PseudoTerminal &operator=(const PseudoTerminal &) = delete;

    bool isValid() const { return m_masterFd >= 0 && !m_slaveName.isEmpty(); }
    QString slaveName() const { return m_slaveName; }

private:
    void close()
    {
        if (m_masterFd >= 0) {
            ::close(m_masterFd);
            m_masterFd = -1;
        }
        m_slaveName.clear();
    }

    int m_masterFd = -1;
    QString m_slaveName;
};

} // namespace
#endif

class ModbusReplyAwaiterTest : public QObject {
    Q_OBJECT

private slots:
    void lateFinishedDoesNotCompleteNextRequest();
    void alreadyFinishedCompletesImmediately();
    void destroyedReplyStillExpires();
    void abortDropsContinuation();
    void rejectedScanWithoutClientStillFinishes();
    void stopScanWhileWaitingFinishesExactlyOnce();
};

void ModbusReplyAwaiterTest::lateFinishedDoesNotCompleteNextRequest()
{
    ModbusReplyAwaiter awaiter;
    auto *replyA = new QModbusReply(QModbusReply::Common, 1);
    auto *replyB = new QModbusReply(QModbusReply::Common, 2);
    int aCalls = 0;
    int bCalls = 0;
    bool aTimedOut = false;
    bool bTimedOut = true;

    awaiter.sendAndAwait(replyA, 1, [&](QModbusReply *reply, bool timedOut) {
        ++aCalls;
        QCOMPARE(reply, replyA);
        aTimedOut = timedOut;
        awaiter.sendAndAwait(replyB, 1000, [&](QModbusReply *next, bool nextTimedOut) {
            ++bCalls;
            QCOMPARE(next, replyB);
            bTimedOut = nextTimedOut;
        });
    });

    QTRY_COMPARE(aCalls, 1);
    QVERIFY(aTimedOut);
    QVERIFY(awaiter.isBusy());

    // Reply A đến muộn không được dừng timer/chạy continuation của reply B.
    replyA->setFinished(true);
    QCoreApplication::processEvents();
    QCOMPARE(bCalls, 0);
    QVERIFY(awaiter.isBusy());

    replyB->setFinished(true);
    QTRY_COMPARE(bCalls, 1);
    QVERIFY(!bTimedOut);
    QVERIFY(!awaiter.isBusy());
}

void ModbusReplyAwaiterTest::alreadyFinishedCompletesImmediately()
{
    ModbusReplyAwaiter awaiter;
    auto *reply = new QModbusReply(QModbusReply::Broadcast, 0);
    reply->setFinished(true);
    int calls = 0;

    awaiter.sendAndAwait(reply, 1000, [&](QModbusReply *completed, bool timedOut) {
        ++calls;
        QCOMPARE(completed, reply);
        QVERIFY(!timedOut);
    });

    QCOMPARE(calls, 1);
    QVERIFY(!awaiter.isBusy());
}

void ModbusReplyAwaiterTest::destroyedReplyStillExpires()
{
    ModbusReplyAwaiter awaiter;
    auto *reply = new QModbusReply(QModbusReply::Common, 1);
    bool expired = false;
    awaiter.sendAndAwait(reply, 20, [&](QModbusReply *completed, bool timedOut) {
        QVERIFY(completed == nullptr);
        QVERIFY(timedOut);
        expired = true;
    });

    delete reply;
    QVERIFY(awaiter.isBusy());
    QTRY_VERIFY(expired);
    QVERIFY(!awaiter.isBusy());
}

void ModbusReplyAwaiterTest::abortDropsContinuation()
{
    ModbusReplyAwaiter awaiter;
    auto *reply = new QModbusReply(QModbusReply::Common, 1);
    QPointer<QModbusReply> guardedReply(reply);
    int calls = 0;
    awaiter.sendAndAwait(reply, 1000,
                         [&](QModbusReply *, bool) { ++calls; });

    awaiter.abort();
    QVERIFY(!awaiter.isBusy());
    reply->setFinished(true);
    QCoreApplication::processEvents();
    QCOMPARE(calls, 0);
    QTRY_VERIFY(guardedReply.isNull());
}

void ModbusReplyAwaiterTest::rejectedScanWithoutClientStillFinishes()
{
    TesterWorker worker;
    QSignalSpy finishedSpy(&worker, &TesterWorker::scanFinished);
    QSignalSpy progressSpy(&worker, &TesterWorker::scanProgressUpdated);
    QSignalSpy resultSpy(&worker, &TesterWorker::scanResultByAddress);

    worker.doScanSlavesByAddr(0, 10, 1, QStringLiteral("holding_register"),
                              QStringLiteral("uint16"), 1, QStringLiteral("AB"));

    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(progressSpy.count(), 0);
    QCOMPARE(resultSpy.count(), 0);
}

void ModbusReplyAwaiterTest::stopScanWhileWaitingFinishesExactlyOnce()
{
#ifndef Q_OS_LINUX
    QSKIP("Test PTY chỉ hỗ trợ Linux (posix_openpt).");
#else
    PseudoTerminal pty;
    if (!pty.isValid())
        QSKIP("Không thể tự cấp cặp PTY Linux.");

    TesterWorker worker;
    QSignalSpy connectionSpy(&worker, &TesterWorker::connectionResult);
    QSignalSpy finishedSpy(&worker, &TesterWorker::scanFinished);
    QSignalSpy progressSpy(&worker, &TesterWorker::scanProgressUpdated);
    QSignalSpy resultSpy(&worker, &TesterWorker::scanResultByAddress);

    worker.doConnect(pty.slaveName(), 9600, 8, QStringLiteral("N"), 1);
    QCOMPARE(connectionSpy.count(), 1);
    QVERIFY(connectionSpy.at(0).at(0).toBool());

    // Master PTY được giữ mở nhưng không trả lời: request đầu tiên phải còn
    // pending để kiểm tra stop hủy await/continuation, không cần simulator.
    worker.doScanSlavesByAddr(0, 10, 1, QStringLiteral("holding_register"),
                              QStringLiteral("uint16"), 1, QStringLiteral("AB"));
    QCOMPARE(progressSpy.count(), 1);
    QCOMPARE(finishedSpy.count(), 0);
    QCOMPARE(resultSpy.count(), 0);

    worker.doStopScan();
    QCOMPARE(finishedSpy.count(), 1);
    const int progressAfterStop = progressSpy.count();
    const int resultsAfterStop = resultSpy.count();

    // Gọi stop thừa là no-op; đồng thời xả deleteLater/queued continuation cũ
    // để phát hiện signal rò sau khi scan đã bị hủy mà không chờ timeout I/O.
    worker.doStopScan();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(progressSpy.count(), progressAfterStop);
    QCOMPARE(resultSpy.count(), resultsAfterStop);

    worker.doDisconnect();
#endif
}

QTEST_MAIN(ModbusReplyAwaiterTest)
#include "modbus_reply_awaiter_test.moc"
