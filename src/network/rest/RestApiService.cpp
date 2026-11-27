#include "RestApiService.h"
#include "RestConfigUpdater.h"
#include "data/db/Database.h"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHostAddress>
#include <QMutexLocker>
#include <QDateTime>
#include <QDebug>

IMPLEMENT_QML_SINGLETON(RestApiService)

namespace {

// Constant-time comparison over fixed-length digests to avoid leaking length or prefix via timing.
bool timingSafeEquals(const QByteArray &a, const QByteArray &b) {
    const QByteArray ha = QCryptographicHash::hash(a, QCryptographicHash::Sha256);
    const QByteArray hb = QCryptographicHash::hash(b, QCryptographicHash::Sha256);
    unsigned char diff = 0;
    for (qsizetype i = 0; i < ha.size(); ++i)
        diff |= static_cast<unsigned char>(ha.at(i) ^ hb.at(i));
    return diff == 0;
}

} // namespace

RestApiService::RestApiService(QObject *parent) : QObject(parent) {}

void RestApiService::setToken(const QString &token) {
    QMutexLocker lock(&m_mutex);
    m_token = token;
}

void RestApiService::setReadingsProvider(std::function<QVariantMap()> provider) {
    QMutexLocker lock(&m_mutex);
    m_readingsProvider = std::move(provider);
}

void RestApiService::setHealthProvider(std::function<QVariantMap()> provider) {
    QMutexLocker lock(&m_mutex);
    m_healthProvider = std::move(provider);
}

void RestApiService::start(const QString &bind, int port, const QString &token) {
    // Dừng server cũ đồng bộ trước khi bind lại, tránh TIME_WAIT/address-in-use
    // khi REST config thay đổi bind/port (đặc biệt sau POST /api/v1/config).
    if (isListening()) stop();

    m_bind  = bind.isEmpty() ? AppDefaults::bindAnyIPv4 : bind;
    m_port  = port;
    setToken(token);

    m_tcpServer = new QTcpServer(this);
    QHostAddress addr = (m_bind == AppDefaults::bindAnyIPv4) ? QHostAddress::Any : QHostAddress(m_bind);
    if (!m_tcpServer->listen(addr, quint16(m_port))) {
        setState(STATE_ERROR, QStringLiteral("Cannot bind %1:%2").arg(m_bind).arg(m_port));
        qCritical() << "RestApiService: cannot listen on" << m_bind << m_port;
        return;
    }
    m_port = static_cast<int>(m_tcpServer->serverPort());

    m_server = new QHttpServer(this);
    m_server->bind(m_tcpServer);
    setupRoutes();

    setState(STATE_LISTENING);
    qInfo() << "REST API listening" << m_bind << ":" << m_port;
}

void RestApiService::stop() {
    // QHttpServer::bind() reparents m_tcpServer into m_server; đóng socket trước
    // rồi dùng QPointer để không giải phóng hai lần sau khi xóa m_server.
    if (m_tcpServer)
        m_tcpServer->close();
    if (m_server) {
        delete m_server;
        m_server = nullptr;
    }
    if (m_tcpServer) {
        delete m_tcpServer;
        m_tcpServer = nullptr;
    }
    setState(STATE_STOPPED);
}

RestApiService::AuthStatus RestApiService::checkAuthStatus(const QHttpServerRequest &req) const {
    QMutexLocker lock(&m_mutex);
    // SECURITY: with no token configured the endpoint must be closed, not open —
    // otherwise anyone on the LAN can read/modify the device config.
    if (m_token.isEmpty()) return AuthStatus::TokenNotConfigured;
    const QByteArray provided = req.value("Authorization");
    const QByteArray expected = QStringLiteral("Bearer %1").arg(m_token).toUtf8();
    return timingSafeEquals(provided, expected) ? AuthStatus::Ok : AuthStatus::InvalidToken;
}

QHttpServerResponse RestApiService::unauthorizedResponse(AuthStatus status) {
    const QString detail = (status == AuthStatus::TokenNotConfigured)
        ? QStringLiteral("REST token not configured")
        : QStringLiteral("Invalid bearer token");
    return QHttpServerResponse(
        QJsonObject{{QStringLiteral("error"), QStringLiteral("Unauthorized")},
                    {QStringLiteral("detail"), detail}},
        QHttpServerResponse::StatusCode::Unauthorized);
}

bool RestApiService::checkRateLimit(const QString &ip) {
    // Fixed-window 1 giây: đơn giản, đủ cho LAN nội bộ (Central Logger poll
    // ~0.3 req/s; headroom 10 req/s). Vượt ngưỡng → 429, KHÔNG khóa IP để
    // không tự lock-out khi debug.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    QMutexLocker lock(&m_mutex);
    if (m_rateBuckets.size() > 256)
        m_rateBuckets.clear(); // chống phình bảng khi nhiều IP lạ quét
    auto &bucket = m_rateBuckets[ip];
    if (nowMs - bucket.first >= 1000) {
        bucket.first  = nowMs;
        bucket.second = 0;
    }
    return ++bucket.second <= kRateLimitPerSec;
}

std::optional<QHttpServerResponse> RestApiService::guardRequest(
    const QHttpServerRequest &req, bool requireAuth)
{
    if (!checkRateLimit(req.remoteAddress().toString())) {
        return QHttpServerResponse(
            R"({"error":"Too Many Requests","detail":"Rate limit exceeded"})",
            QHttpServerResponse::StatusCode::TooManyRequests);
    }
    if (requireAuth) {
        if (const auto auth = checkAuthStatus(req); auth != AuthStatus::Ok)
            return unauthorizedResponse(auth);
    }
    return std::nullopt;
}

void RestApiService::setupRoutes() {
    // GET /api/v1/health — KHÔNG cần auth (Central Logger + agent debug gọi
    // nhanh không cần token). Chỉ trả thông tin tối thiểu, không lộ secret.
    m_server->route("/api/v1/health", QHttpServerRequest::Method::Get,
        [this](const QHttpServerRequest &req) -> QHttpServerResponse {
            if (auto denied = guardRequest(req, false))
                return std::move(*denied);
            QVariantMap snapshot;
            {
                QMutexLocker lock(&m_mutex);
                if (m_healthProvider) snapshot = m_healthProvider();
            }
            QJsonObject obj = QJsonObject::fromVariantMap(snapshot);
            obj["status"] = obj.value("crypto_degraded").toBool()
                                ? QStringLiteral("degraded")
                                : QStringLiteral("ok");
            QHttpServerResponse resp("application/json",
                                     QJsonDocument(obj).toJson(QJsonDocument::Compact));
            return resp;
        });

    // GET /api/v1/readings
    m_server->route("/api/v1/readings", QHttpServerRequest::Method::Get,
        [this](const QHttpServerRequest &req) -> QHttpServerResponse {
            if (auto denied = guardRequest(req, true))
                return std::move(*denied);
            QVariantMap snapshot;
            {
                QMutexLocker lock(&m_mutex);
                if (m_readingsProvider) snapshot = m_readingsProvider();
            }
            QJsonDocument doc = QJsonDocument::fromVariant(snapshot);
            QHttpServerResponse resp("application/json", doc.toJson(QJsonDocument::Compact));
            return resp;
        });

    // GET /api/v1/config
    m_server->route("/api/v1/config", QHttpServerRequest::Method::Get,
        [this](const QHttpServerRequest &req) -> QHttpServerResponse {
            if (auto denied = guardRequest(req, true))
                return std::move(*denied);

            QJsonObject obj;
            bool ok = false;
            {
                ScopedDbConnection db;
                ok = RestConfigUpdater::buildConfigSnapshot(db.get(), &obj);
            }
            if (!ok) {
                return QHttpServerResponse(
                    QJsonObject{{QStringLiteral("error"), QStringLiteral("Failed to read configuration")},
                                {QStringLiteral("detail"), QStringLiteral("Failed to read configuration")}},
                    QHttpServerResponse::StatusCode::InternalServerError);
            }

            QHttpServerResponse resp("application/json",
                                     QJsonDocument(obj).toJson(QJsonDocument::Compact));
            return resp;
        });

    // POST /api/v1/config
    m_server->route("/api/v1/config", QHttpServerRequest::Method::Post,
        [this](const QHttpServerRequest &req) -> QHttpServerResponse {
            if (auto denied = guardRequest(req, true))
                return std::move(*denied);

            QJsonParseError err;
            QJsonDocument doc = QJsonDocument::fromJson(req.body(), &err);
            if (err.error != QJsonParseError::NoError || !doc.isObject())
                return QHttpServerResponse(R"({"error":"Invalid JSON"})",
                                           QHttpServerResponse::StatusCode::BadRequest);

            RestConfigUpdater::Result result;
            {
                ScopedDbConnection db;
                result = RestConfigUpdater::apply(db.get(), doc.object(),
                                                   req.remoteAddress().toString());
            } // Đóng connection trước signal: subscriber có thể mở DB cùng thread.
            if (result.status != RestConfigUpdater::Status::Ok) {
                QHttpServerResponse::StatusCode status =
                    QHttpServerResponse::StatusCode::InternalServerError;
                switch (result.status) {
                case RestConfigUpdater::Status::BadRequest:
                    status = QHttpServerResponse::StatusCode::BadRequest;
                    break;
                case RestConfigUpdater::Status::Conflict:
                    status = QHttpServerResponse::StatusCode::Conflict;
                    break;
                case RestConfigUpdater::Status::UnprocessableEntity:
                    status = QHttpServerResponse::StatusCode::UnprocessableEntity;
                    break;
                default:
                    status = QHttpServerResponse::StatusCode::InternalServerError;
                    break;
                }
                return QHttpServerResponse(
                    QJsonObject{{QStringLiteral("error"), result.error},
                                {QStringLiteral("detail"), result.error}},
                    status);
            }

            emit configApplied(result.revision);

            QJsonObject resp;
            resp["ok"]               = true;
            resp["revision"]         = result.revision;
            resp["applied_revision"] = result.revision;
            return QHttpServerResponse("application/json",
                                       QJsonDocument(resp).toJson(QJsonDocument::Compact));
        });
}

void RestApiService::setState(const QString &s, const QString &err) {
    bool cs = (s != m_state), ce = (err != m_lastError);
    m_state = s; m_lastError = err;
    if (cs) emit stateChanged();
    if (ce) emit lastErrorChanged();
}
