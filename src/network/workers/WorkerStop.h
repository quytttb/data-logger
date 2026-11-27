#pragma once

#include <QMetaObject>
#include <QObject>
#include <QSemaphore>
#include <QThread>
#include <QtDebug>
#include <memory>

namespace WorkerStop {

// H-1: gọi slot "stop" kiểu queued rồi chờ semaphore có timeout thay cho
// BlockingQueuedConnection — không bao giờ treo UI/shutdown nếu worker thread
// đang kẹt. Semaphore nằm trên heap (shared_ptr) tránh UAF khi timeout.
inline bool stopBounded(QObject *worker, int timeoutMs)
{
    if (!worker)
        return true;
    QThread *t = worker->thread();
    if (!t || !t->isRunning()) {
        QMetaObject::invokeMethod(worker, "stop", Qt::QueuedConnection);
        return true;
    }
    auto sem = std::make_shared<QSemaphore>();
    QMetaObject::invokeMethod(worker, "stop", Qt::QueuedConnection);
    QMetaObject::invokeMethod(worker, [sem]() { sem->release(); }, Qt::QueuedConnection);
    const bool done = sem->tryAcquire(1, timeoutMs);
    if (!done)
        qWarning() << "WorkerStop: stop did not complete within" << timeoutMs << "ms";
    return done;
}

// Dừng worker bounded rồi thoát và chờ thread kết thúc (không delete nếu timeout).
inline void stopAndJoinThread(QObject *worker, QThread *thread, int timeoutMs)
{
    if (!worker || !thread)
        return;
    stopBounded(worker, timeoutMs);
    thread->quit();
    if (!thread->wait(timeoutMs)) {
        qWarning() << "WorkerStop: thread did not finish during shutdown (abandoned — will delete on finished)";
        return;
    }
}

} // namespace WorkerStop
