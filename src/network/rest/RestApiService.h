#pragma once
#include <QObject>
#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponse>
#include <QPointer>
#include <QTcpServer>
#include <QVariantMap>
#include <QMutex>
#include <functional>
#include <optional>
#include <QtQmlIntegration/qqmlintegration.h>
#include "utils/qml/QmlSingleton.h"
#include "utils/system/AppDefaults.h"

// Embeds a QHttpServer to serve the REST API on the LAN.
class RestApiService : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString state     READ state     NOTIFY stateChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)

public:
    static inline const QString STATE_STOPPED   = QStringLiteral("stopped");
    static inline const QString STATE_LISTENING = QStringLiteral("listening");
    static inline const QString STATE_ERROR     = QStringLiteral("error");

    explicit RestApiService(QObject *parent);

    DECLARE_QML_SINGLETON(RestApiService)

    QString state()             const { return m_state; }
    bool    isListening()       const { return m_state == STATE_LISTENING; }
    QString lastError()         const { return m_lastError; }
    int     listeningPort()     const { return m_port; }

    void setReadingsProvider(std::function<QVariantMap()> provider);
    // Health snapshot (uptime, modbus_connected, ...) — gọi từ main.cpp.
    void setHealthProvider(std::function<QVariantMap()> provider);

    // Chỉ cấu hình từ C++ sau khi lưu settings có kiểm tra quyền.
    void start(const QString &bind, int port, const QString &token);
    void stop();

signals:
    void stateChanged();
    void lastErrorChanged();
    void configApplied(int revision);

private:
    enum class AuthStatus { Ok, TokenNotConfigured, InvalidToken };

    void setToken(const QString &token);
    AuthStatus checkAuthStatus(const QHttpServerRequest &req) const;
    static QHttpServerResponse unauthorizedResponse(AuthStatus status);
    // Token-bucket đơn giản per IP: quá kRateLimitPerSec req/s → 429.
    bool checkRateLimit(const QString &ip);
    std::optional<QHttpServerResponse> guardRequest(const QHttpServerRequest &req, bool requireAuth);
    void setupRoutes();
    void setState(const QString &s, const QString &err = {});

    QPointer<QHttpServer> m_server;
    QPointer<QTcpServer>  m_tcpServer;

    QString m_bind  = AppDefaults::bindAnyIPv4;
    int     m_port  = AppDefaults::restApiPort;
    QString m_token;
    QString m_state = STATE_STOPPED;
    QString m_lastError;
    mutable QMutex m_mutex;

    std::function<QVariantMap()> m_readingsProvider;
    std::function<QVariantMap()> m_healthProvider;

    // Rate-limit state: ip → (windowStartMs, count). Guarded by m_mutex.
    QHash<QString, QPair<qint64, int>> m_rateBuckets;
    static constexpr int kRateLimitPerSec = 10;
};
