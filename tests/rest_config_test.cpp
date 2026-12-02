#include "core/AuthService.h"
#include "core/SensorListModel.h"
#include "data/db/Database.h"
#include "data/repositories/AppConfigDao.h"
#include "data/repositories/AuditLogDao.h"
#include "data/repositories/SensorDao.h"
#include "data/repositories/UserAccountDao.h"
#include "network/rest/RestApiService.h"
#include "network/rest/RestConfigUpdater.h"
#include "utils/security/PasswordHasher.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalSpy>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

namespace {

void closeConnections()
{
    const QStringList names = QSqlDatabase::connectionNames();
    for (const auto &name : names) {
        QSqlDatabase db = QSqlDatabase::database(name, false);
        db.close();
    }
    for (const auto &name : names)
        QSqlDatabase::removeDatabase(name);
}

QJsonObject makeEnvelope(int expectedRevision,
                         const QJsonObject &config,
                         const QString &requestId = QStringLiteral("central-test-req-1"),
                         int apiVersion = 1)
{
    return QJsonObject{
        {QStringLiteral("api_version"), apiVersion},
        {QStringLiteral("request_id"), requestId},
        {QStringLiteral("expected_revision"), expectedRevision},
        {QStringLiteral("config"), config},
    };
}

int insertAnalogSensor(QSqlDatabase &db,
                       const QString &name,
                       std::optional<double> minThreshold = std::nullopt,
                       std::optional<double> maxThreshold = std::nullopt,
                       bool active = true,
                       int registerAddress = 0)
{
    Sensor s;
    s.sensorType = SensorType::Analog;
    s.name = name;
    s.sensorSymbol = QStringLiteral("");
    s.unit = QStringLiteral("mg/L");
    s.slaveId = 1;
    s.registerAddress = registerAddress;
    s.minThreshold = minThreshold;
    s.maxThreshold = maxThreshold;
    s.active = active;
    SensorDao dao(db);
    if (!dao.save(s))
        return 0;
    return s.id;
}

int insertDigitalSensor(QSqlDatabase &db, SensorType type, const QString &name,
                         bool active = true, int registerAddress = 0)
{
    Sensor s;
    s.sensorType = type;
    s.name = name;
    s.sensorSymbol = QStringLiteral("");
    s.unit = QStringLiteral("");
    s.slaveId = 1;
    s.registerAddress = registerAddress;
    s.active = active;
    SensorDao dao(db);
    if (!dao.save(s))
        return 0;
    return s.id;
}

int attachDiLink(QSqlDatabase &db, int analogId, int diId, const QString &diType)
{
    AnalogDigitalLink link;
    link.analogSensorId = analogId;
    link.digitalSensorId = diId;
    link.diType = diType;
    link.triggerOnMax = false;
    link.triggerOnMin = false;
    SensorDao dao(db);
    if (!dao.saveLink(link))
        return 0;
    return link.id;
}

} // namespace

// REST v1 dùng credential thiết bị: giữ tương thích POST phẳng cho app-config
// (không ghi ngưỡng), đồng thời hỗ trợ envelope v1 có optimistic locking và
// patch ngưỡng config.sensors[] nguyên tử cùng audit whitelist.
class RestConfigTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        m_path = m_dir.path() + QStringLiteral("/rest-config.db");
    }

    void init()
    {
        AuthService::setInstance(nullptr);
        SensorListModel::setInstance(nullptr);
        closeConnections();
        QFile::remove(m_path);
        QVERIFY(Database::init(m_path));
        ScopedDbConnection db;
        AppConfigDao dao(db);
        AppConfig config = dao.load();
        QVERIFY(config.id > 0);
        config.restApiToken = QStringLiteral("original-token-secret");
        config.ftpPassword = QStringLiteral("encrypted-ftp-secret");
        QVERIFY(dao.save(config));
    }

    void cleanup()
    {
        AuthService::setInstance(nullptr);
        SensorListModel::setInstance(nullptr);
        closeConnections();
    }

    void successfulWriteIsDeviceAudited()
    {
        ScopedDbConnection db;
        AppConfigDao dao(db);
        const AppConfig before = dao.load();
        const int sId = insertAnalogSensor(db.get(), QStringLiteral("original"), 10.0, 90.0);
        QVERIFY(sId > 0);

        // Đường POST phẳng cũ: bỏ qua rest_api_token và sensors (kể cả khi gửi min_threshold).
        QJsonObject body{
            {QStringLiteral("station_name"), QStringLiteral("Remote station")},
            {QStringLiteral("poll_interval"), 10},
            {QStringLiteral("serial_port"), QStringLiteral("/dev/ttyUSB0")},
            {QStringLiteral("rest_api_token"), QStringLiteral("forbidden-new-secret")},
            {QStringLiteral("sensors"), QJsonArray{
                QJsonObject{{QStringLiteral("sensor_id"), sId},
                            {QStringLiteral("name"), QStringLiteral("changed")},
                            {QStringLiteral("min_threshold"), 1.0}},
            }},
        };
        const auto result = RestConfigUpdater::apply(db.get(), body, QStringLiteral("192.0.2.4"));
        QCOMPARE(result.status, RestConfigUpdater::Status::Ok);
        const AppConfig after = dao.load();
        QCOMPARE(result.revision, before.configRevision + 1);
        QCOMPARE(after.configRevision, result.revision);
        QCOMPARE(after.stationName, QStringLiteral("Remote station"));
        QCOMPARE(after.pollInterval, 10);
        QCOMPARE(after.restApiToken, before.restApiToken);
        QCOMPARE(after.ftpPassword, before.ftpPassword);

        const Sensor savedSensor = SensorDao(db).loadById(sId);
        QCOMPARE(savedSensor.name, QStringLiteral("original"));
        QCOMPARE(savedSensor.minThreshold, std::optional<double>(10.0));
        QCOMPARE(savedSensor.maxThreshold, std::optional<double>(90.0));

        AuditLogQuery filter;
        filter.actionPrefix = QStringLiteral("settings.remote_save");
        const auto entries = AuditLogDao(db).query(filter);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().actorKind, AuditActorKind::RemoteDevice);
        QCOMPARE(entries.first().actorUsername, QStringLiteral("192.0.2.4"));
        QVERIFY(entries.first().detailJson.contains(QStringLiteral("Remote station")));
        QVERIFY(!entries.first().detailJson.contains(QStringLiteral("secret")));
        QVERIFY(!entries.first().detailJson.contains(QStringLiteral("sensors")));
    }

    void badInputDoesNotWrite()
    {
        ScopedDbConnection db;
        AppConfigDao dao(db);
        const AppConfig before = dao.load();
        const auto result = RestConfigUpdater::apply(
            db.get(), {{QStringLiteral("poll_interval"), 0}}, QStringLiteral("192.0.2.4"));
        QCOMPARE(result.status, RestConfigUpdater::Status::BadRequest);
        QCOMPARE(dao.load().configRevision, before.configRevision);
        QCOMPARE(AuditLogDao(db).count({}), 0);

        const auto emptyBody = RestConfigUpdater::apply(
            db.get(), QJsonObject{}, QStringLiteral("192.0.2.4"));
        QCOMPARE(emptyBody.status, RestConfigUpdater::Status::BadRequest);

        const auto unknownKey = RestConfigUpdater::apply(
            db.get(), {{QStringLiteral("unknown_key"), 1}}, QStringLiteral("192.0.2.4"));
        QCOMPARE(unknownKey.status, RestConfigUpdater::Status::BadRequest);

        const auto unEnvelopedSensors = RestConfigUpdater::apply(
            db.get(),
            QJsonObject{{QStringLiteral("sensors"),
                         QJsonArray{QJsonObject{{QStringLiteral("sensor_id"), 1},
                                                {QStringLiteral("min_threshold"), 5.0}}}}},
            QStringLiteral("192.0.2.4"));
        QCOMPARE(unEnvelopedSensors.status, RestConfigUpdater::Status::BadRequest);

        const auto floatInterval = RestConfigUpdater::apply(
            db.get(), {{QStringLiteral("poll_interval"), 10.7}}, QStringLiteral("192.0.2.4"));
        QCOMPARE(floatInterval.status, RestConfigUpdater::Status::BadRequest);

        QCOMPARE(dao.load().configRevision, before.configRevision);
        QCOMPARE(AuditLogDao(db).count({}), 0);
    }

    void auditFailureRollsBack()
    {
        ScopedDbConnection db;
        AppConfigDao dao(db);
        const AppConfig before = dao.load();
        const int sId = insertAnalogSensor(db.get(), QStringLiteral("COD"), 5.0, 80.0);
        QVERIFY(sId > 0);

        QSqlQuery trigger(db);
        QVERIFY(trigger.exec(QStringLiteral("CREATE TRIGGER fail_remote_audit BEFORE INSERT ON audit_log "
                                            "BEGIN SELECT RAISE(ABORT,'test'); END")));

        const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
            {QStringLiteral("station_name"), QStringLiteral("must roll back")},
            {QStringLiteral("sensors"), QJsonArray{
                QJsonObject{{QStringLiteral("sensor_id"), sId},
                            {QStringLiteral("min_threshold"), 12.0},
                            {QStringLiteral("max_threshold"), 60.0}},
            }},
        });
        const auto result = RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.4"));
        QCOMPARE(result.status, RestConfigUpdater::Status::StorageError);
        const AppConfig after = dao.load();
        QCOMPARE(after.stationName, before.stationName);
        QCOMPARE(after.configRevision, before.configRevision);
        const Sensor sAfter = SensorDao(db).loadById(sId);
        QCOMPARE(sAfter.minThreshold, std::optional<double>(5.0));
        QCOMPARE(sAfter.maxThreshold, std::optional<double>(80.0));
        QCOMPARE(AuditLogDao(db).count({}), 0);
    }

    void validSensorThresholdPatchUpdatesDbRevisionAndAudit()
    {
        ScopedDbConnection db;
        AppConfigDao cfgDao(db);
        const AppConfig before = cfgDao.load();

        const int s1 = insertAnalogSensor(db.get(), QStringLiteral("pH"), 2.0, 12.0);
        const int s2 = insertAnalogSensor(db.get(), QStringLiteral("TSS"), 0.0, 150.0);
        QVERIFY(s1 > 0 && s2 > 0);

        // s1: cập nhật cả min và max; s2: xóa min bằng null, vắng mặt max giữ nguyên 150.0.
        const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
            {QStringLiteral("sensors"), QJsonArray{
                QJsonObject{{QStringLiteral("sensor_id"), s1},
                            {QStringLiteral("min_threshold"), 6.5},
                            {QStringLiteral("max_threshold"), 8.5}},
                QJsonObject{{QStringLiteral("sensor_id"), s2},
                            {QStringLiteral("min_threshold"), QJsonValue(QJsonValue::Null)}},
            }},
        });

        const auto result = RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10"));
        QCOMPARE(result.status, RestConfigUpdater::Status::Ok);
        QCOMPARE(result.revision, before.configRevision + 1);
        QCOMPARE(cfgDao.load().configRevision, before.configRevision + 1);

        SensorDao sDao(db);
        const Sensor after1 = sDao.loadById(s1);
        const Sensor after2 = sDao.loadById(s2);
        QCOMPARE(after1.minThreshold, std::optional<double>(6.5));
        QCOMPARE(after1.maxThreshold, std::optional<double>(8.5));
        QVERIFY(!after2.minThreshold.has_value());
        QCOMPARE(after2.maxThreshold, std::optional<double>(150.0));

        AuditLogQuery filter;
        filter.actionPrefix = QStringLiteral("sensor.remote_thresholds");
        const auto entries = AuditLogDao(db).query(filter);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().actorKind, AuditActorKind::RemoteDevice);
        QCOMPARE(entries.first().actorUsername, QStringLiteral("192.0.2.10"));
        QCOMPARE(entries.first().entity, QStringLiteral("sensor"));

        const QJsonObject detail = QJsonDocument::fromJson(entries.first().detailJson.toUtf8()).object();
        QCOMPARE(detail.keys(), QStringList{QStringLiteral("sensors")});
        const QJsonArray audited = detail.value(QStringLiteral("sensors")).toArray();
        QCOMPARE(audited.size(), 2);

        const QJsonObject a0 = audited.at(0).toObject();
        QCOMPARE(a0.keys().size(), 3);
        QCOMPARE(a0.value(QStringLiteral("sensor_id")).toInt(), s1);
        QCOMPARE(a0.value(QStringLiteral("from")).toObject().value(QStringLiteral("min_threshold")).toDouble(), 2.0);
        QCOMPARE(a0.value(QStringLiteral("to")).toObject().value(QStringLiteral("max_threshold")).toDouble(), 8.5);
        QVERIFY(!entries.first().detailJson.contains(QStringLiteral("central-test-req-1")));
        QVERIFY(!entries.first().detailJson.contains(QStringLiteral("secret")));

        const QJsonObject a1 = audited.at(1).toObject();
        QCOMPARE(a1.value(QStringLiteral("sensor_id")).toInt(), s2);
        QVERIFY(a1.value(QStringLiteral("to")).toObject().value(QStringLiteral("min_threshold")).isNull());
        QCOMPARE(a1.value(QStringLiteral("to")).toObject().value(QStringLiteral("max_threshold")).toDouble(), 150.0);
    }

    void unknownInactiveOrDigitalSensorRollsBack422()
    {
        ScopedDbConnection db;
        AppConfigDao cfgDao(db);
        const AppConfig before = cfgDao.load();

        const int validId = insertAnalogSensor(db.get(), QStringLiteral("Temp"), 0.0, 50.0);
        const int inactiveId = insertAnalogSensor(db.get(), QStringLiteral("Disabled"), 0.0, 50.0, /*active=*/false);
        const int diId = insertDigitalSensor(db.get(), SensorType::DI, QStringLiteral("Door"));
        QVERIFY(validId > 0 && inactiveId > 0 && diId > 0);

        // 1) sensor_id lạ sau một sensor hợp lệ -> 422 và rollback cả sensor đầu tiên
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), validId},
                                {QStringLiteral("min_threshold"), 5.0},
                                {QStringLiteral("max_threshold"), 40.0}},
                    QJsonObject{{QStringLiteral("sensor_id"), 99999},
                                {QStringLiteral("max_threshold"), 100.0}},
                }},
            });
            const auto res = RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10"));
            QCOMPARE(res.status, RestConfigUpdater::Status::UnprocessableEntity);
            QCOMPARE(SensorDao(db).loadById(validId).minThreshold, std::optional<double>(0.0));
            QCOMPARE(cfgDao.load().configRevision, before.configRevision);
            QCOMPARE(AuditLogDao(db).count({}), 0);
        }

        // 2) sensor ANALOG nhưng inactive -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), inactiveId},
                                {QStringLiteral("max_threshold"), 45.0}},
                }},
            });
            const auto res = RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10"));
            QCOMPARE(res.status, RestConfigUpdater::Status::UnprocessableEntity);
            QCOMPARE(cfgDao.load().configRevision, before.configRevision);
        }

        // 3) sensor DI -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), diId},
                                {QStringLiteral("max_threshold"), 1.0}},
                }},
            });
            const auto res = RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10"));
            QCOMPARE(res.status, RestConfigUpdater::Status::UnprocessableEntity);
            QCOMPARE(cfgDao.load().configRevision, before.configRevision);
        }
    }

    void minGreaterOrEqualMaxAndInvalidSchemaReturn422()
    {
        ScopedDbConnection db;
        AppConfigDao cfgDao(db);
        const AppConfig before = cfgDao.load();
        const int sId = insertAnalogSensor(db.get(), QStringLiteral("Flow"), 10.0, 50.0);
        QVERIFY(sId > 0);

        // min == max trực tiếp -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("min_threshold"), 30.0},
                                {QStringLiteral("max_threshold"), 30.0}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
        }

        // Chỉ gửi min_threshold = 60, ghép với max hiện tại (50) -> 60 >= 50 -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("min_threshold"), 60.0}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
        }

        // Key lạ trong sensors[] (vd. name / decimals) -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("min_threshold"), 12.0},
                                {QStringLiteral("name"), QStringLiteral("Forbidden")}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
        }

        // Trùng sensor_id -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("min_threshold"), 12.0}},
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("max_threshold"), 45.0}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
        }

        // Thiếu cả min_threshold và max_threshold -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
        }

        // Kiểu không phải số hữu hạn / null -> 422
        {
            const QJsonObject env = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("min_threshold"), QStringLiteral("10")}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), env, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
        }

        QCOMPARE(SensorDao(db).loadById(sId).minThreshold, std::optional<double>(10.0));
        QCOMPARE(SensorDao(db).loadById(sId).maxThreshold, std::optional<double>(50.0));
        QCOMPARE(cfgDao.load().configRevision, before.configRevision);
        QCOMPARE(AuditLogDao(db).count({}), 0);
    }

    void combinedEnvelopeWritesAppConfigAndSensorsAtomically()
    {
        ScopedDbConnection db;
        AppConfigDao cfgDao(db);
        const AppConfig before = cfgDao.load();
        const int sId = insertAnalogSensor(db.get(), QStringLiteral("NH4"), std::nullopt, 25.0);
        QVERIFY(sId > 0);

        // Nếu sensors[] lỗi (min >= max), cả thay đổi station_name cũng phải rollback.
        {
            const QJsonObject badEnv = makeEnvelope(before.configRevision, QJsonObject{
                {QStringLiteral("station_name"), QStringLiteral("Should Not Persist")},
                {QStringLiteral("sensors"), QJsonArray{
                    QJsonObject{{QStringLiteral("sensor_id"), sId},
                                {QStringLiteral("min_threshold"), 30.0}},
                }},
            });
            QCOMPARE(RestConfigUpdater::apply(db.get(), badEnv, QStringLiteral("192.0.2.10")).status,
                     RestConfigUpdater::Status::UnprocessableEntity);
            QCOMPARE(cfgDao.load().stationName, before.stationName);
            QCOMPARE(cfgDao.load().configRevision, before.configRevision);
        }

        // Hợp lệ: cả app_config và sensor cùng ghi trong 1 transaction, revision chỉ tăng +1.
        const QJsonObject goodEnv = makeEnvelope(before.configRevision, QJsonObject{
            {QStringLiteral("station_name"), QStringLiteral("Combined Station")},
            {QStringLiteral("poll_interval"), 12},
            {QStringLiteral("sensors"), QJsonArray{
                QJsonObject{{QStringLiteral("sensor_id"), sId},
                            {QStringLiteral("min_threshold"), 1.5},
                            {QStringLiteral("max_threshold"), 20.0}},
            }},
        });
        const auto res = RestConfigUpdater::apply(db.get(), goodEnv, QStringLiteral("192.0.2.10"));
        QCOMPARE(res.status, RestConfigUpdater::Status::Ok);
        QCOMPARE(res.revision, before.configRevision + 1);

        const AppConfig afterCfg = cfgDao.load();
        QCOMPARE(afterCfg.stationName, QStringLiteral("Combined Station"));
        QCOMPARE(afterCfg.pollInterval, 12);
        QCOMPARE(afterCfg.configRevision, before.configRevision + 1);

        const Sensor afterSensor = SensorDao(db).loadById(sId);
        QCOMPARE(afterSensor.minThreshold, std::optional<double>(1.5));
        QCOMPARE(afterSensor.maxThreshold, std::optional<double>(20.0));
        QCOMPARE(AuditLogDao(db).count({}), 2);
    }

    void httpGetAndPostEndToEndAndKioskRevisionConflict()
    {
        int analogWithLimits = 0;
        int analogUnset = 0;
        int diId = 0;
        {
            ScopedDbConnection db;
            analogWithLimits = insertAnalogSensor(db.get(), QStringLiteral("O2"), 2.0, 21.0);
            analogUnset = insertAnalogSensor(db.get(), QStringLiteral("CO"), std::nullopt, std::nullopt);
            diId = insertDigitalSensor(db.get(), SensorType::DI, QStringLiteral("PumpDI"));
            QVERIFY(analogWithLimits > 0 && analogUnset > 0 && diId > 0);
        }

        RestApiService rest(nullptr);
        rest.start(QStringLiteral("127.0.0.1"), 0, QStringLiteral("edge-secret-token"));
        QVERIFY(rest.isListening());
        const int port = rest.listeningPort();
        QVERIFY(port > 0);
        QSignalSpy appliedSpy(&rest, &RestApiService::configApplied);

        QNetworkAccessManager nam;
        nam.setProxy(QNetworkProxy::NoProxy);
        const QUrl configUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/config").arg(port));

        auto sendGet = [&]() -> std::pair<int, QJsonObject> {
            QNetworkRequest req(configUrl);
            req.setRawHeader("Authorization", "Bearer edge-secret-token");
            QNetworkReply *reply = nam.get(req);
            QSignalSpy done(reply, &QNetworkReply::finished);
            if (!reply->isFinished())
                done.wait(3000);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
            reply->deleteLater();
            return {status, obj};
        };

        auto sendPost = [&](const QJsonObject &payload) -> std::pair<int, QJsonObject> {
            QNetworkRequest req(configUrl);
            req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
            req.setRawHeader("Authorization", "Bearer edge-secret-token");
            QNetworkReply *reply = nam.post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));
            QSignalSpy done(reply, &QNetworkReply::finished);
            if (!reply->isFinished())
                done.wait(3000);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
            reply->deleteLater();
            return {status, obj};
        };

        // 1) GET /config trả thresholds_writable=true, min/max số cho O2, null rõ ràng cho CO,
        // và không gắn min/max vào DI.
        const auto [getStatus1, getObj1] = sendGet();
        QCOMPARE(getStatus1, 200);
        QCOMPARE(getObj1.value(QStringLiteral("thresholds_writable")).toBool(), true);
        const int initialRev = getObj1.value(QStringLiteral("revision")).toInt(-1);
        QVERIFY(initialRev >= 1);

        const QJsonArray sensors1 = getObj1.value(QStringLiteral("sensors")).toArray();
        QCOMPARE(sensors1.size(), 3);
        const QJsonObject sO2 = sensors1.at(0).toObject();
        const QJsonObject sCO = sensors1.at(1).toObject();
        const QJsonObject sDI = sensors1.at(2).toObject();
        QCOMPARE(sO2.value(QStringLiteral("min_threshold")).toDouble(), 2.0);
        QCOMPARE(sO2.value(QStringLiteral("max_threshold")).toDouble(), 21.0);
        QVERIFY(sCO.contains(QStringLiteral("min_threshold")));
        QVERIFY(sCO.value(QStringLiteral("min_threshold")).isNull());
        QVERIFY(sCO.contains(QStringLiteral("max_threshold")));
        QVERIFY(sCO.value(QStringLiteral("max_threshold")).isNull());
        QVERIFY(!sDI.contains(QStringLiteral("min_threshold")));
        QVERIFY(!sDI.contains(QStringLiteral("max_threshold")));

        // 2) Kiosk sửa cảm biến qua SensorListModel::updateSensor -> tăng config_revision
        UserAccount admin;
        admin.username = QStringLiteral("admin");
        admin.displayName = QStringLiteral("Admin");
        admin.role = UserRole::Admin;
        admin.active = true;
        admin.passwordHash = PasswordHasher::hash(QStringLiteral("AdminPass123"));
        {
            ScopedDbConnection db;
            QVERIFY(UserAccountDao(db).insert(admin));
        }
        AuthService auth;
        AuthService::setInstance(&auth);
        auth.login(QStringLiteral("admin"), QStringLiteral("AdminPass123"));
        QVERIFY(QTest::qWaitFor([&auth]() { return !auth.busy(); }, 30000));
        QVERIFY(auth.authenticated());

        SensorListModel sensorList(nullptr);
        SensorListModel::setInstance(&sensorList);
        QVariantMap updatedProps = sensorList.sensorAt(0);
        updatedProps[QStringLiteral("maxThreshold")] = 19.5;
        QVERIFY(sensorList.updateSensor(analogWithLimits, updatedProps));

        // 3) Central gửi POST với expected_revision cũ (initialRev) -> nhận 409 Conflict
        const auto [conflictStatus, conflictObj] = sendPost(makeEnvelope(initialRev, QJsonObject{
            {QStringLiteral("sensors"), QJsonArray{
                QJsonObject{{QStringLiteral("sensor_id"), analogUnset},
                            {QStringLiteral("max_threshold"), 100.0}},
            }},
        }));
        QCOMPARE(conflictStatus, 409);
        QVERIFY(!conflictObj.value(QStringLiteral("detail")).toString().isEmpty());
        QCOMPARE(appliedSpy.count(), 0);

        // 4) Central GET lại revision mới rồi POST hợp lệ -> 200 + applied_revision + configApplied
        const auto [getStatus2, getObj2] = sendGet();
        QCOMPARE(getStatus2, 200);
        const int revAfterKiosk = getObj2.value(QStringLiteral("revision")).toInt(-1);
        QCOMPARE(revAfterKiosk, initialRev + 1);

        const auto [okStatus, okObj] = sendPost(makeEnvelope(revAfterKiosk, QJsonObject{
            {QStringLiteral("sensors"), QJsonArray{
                QJsonObject{{QStringLiteral("sensor_id"), analogUnset},
                            {QStringLiteral("min_threshold"), 0.0},
                            {QStringLiteral("max_threshold"), 100.0}},
            }},
        }));
        QCOMPARE(okStatus, 200);
        QCOMPARE(okObj.value(QStringLiteral("ok")).toBool(), true);
        QCOMPARE(okObj.value(QStringLiteral("applied_revision")).toInt(), revAfterKiosk + 1);
        QCOMPARE(appliedSpy.count(), 1);
        QCOMPARE(appliedSpy.first().at(0).toInt(), revAfterKiosk + 1);

        rest.stop();
    }

    void httpGetSnapshotIsSufficientForReadOnlyClient()
    {
        int analogA = 0, analogB = 0, analogInactive = 0;
        int diLinked = 0, diUnlinked = 0, diInactive = 0, doId = 0;
        {
            ScopedDbConnection db;
            analogA = insertAnalogSensor(db.get(), QStringLiteral("pH"), 6.0, 9.0);
            analogB = insertAnalogSensor(db.get(), QStringLiteral("TSS"), std::nullopt, 150.0);
            analogInactive = insertAnalogSensor(db.get(), QStringLiteral("Disabled"),
                                                0.0, 10.0, /*active=*/false);
            diLinked = insertDigitalSensor(db.get(), SensorType::DI,
                                           QStringLiteral("Pump fault"), true, 470);
            diUnlinked = insertDigitalSensor(db.get(), SensorType::DI, QStringLiteral("Door"));
            diInactive = insertDigitalSensor(db.get(), SensorType::DI,
                                             QStringLiteral("Disabled DI"), false, 471);
            doId = insertDigitalSensor(db.get(), SensorType::DO, QStringLiteral("Relay"));
            QVERIFY(analogA > 0 && analogB > 0 && analogInactive > 0);
            QVERIFY(diLinked > 0 && diUnlinked > 0 && diInactive > 0 && doId > 0);

            // Thứ tự link = thứ tự analog_ids; parent_id lấy link đầu tiên.
            QVERIFY(attachDiLink(db.get(), analogA, diLinked, QStringLiteral("02")) > 0);
            QVERIFY(attachDiLink(db.get(), analogB, diLinked, QStringLiteral("03")) > 0);
            // Analog inactive không được xuất hiện trong analog_ids.
            QVERIFY(attachDiLink(db.get(), analogInactive, diLinked, QStringLiteral("04")) > 0);
            // DI inactive vẫn có thể tồn tại trong DB nhưng không nhận field liên kết trên wire.
            QVERIFY(attachDiLink(db.get(), analogA, diInactive, QStringLiteral("05")) > 0);
        }

        RestApiService rest(nullptr);
        rest.start(QStringLiteral("127.0.0.1"), 0, QStringLiteral("edge-secret-token"));
        QVERIFY(rest.isListening());
        const int port = rest.listeningPort();
        QVERIFY(port > 0);

        QNetworkAccessManager nam;
        nam.setProxy(QNetworkProxy::NoProxy);
        QNetworkRequest req(QUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/config").arg(port)));
        req.setRawHeader("Authorization", "Bearer edge-secret-token");
        QNetworkReply *reply = nam.get(req);
        QSignalSpy done(reply, &QNetworkReply::finished);
        if (!reply->isFinished())
            done.wait(3000);
        QCOMPARE(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), 200);
        const QByteArray body = reply->readAll();
        reply->deleteLater();
        rest.stop();

        const QJsonObject root = QJsonDocument::fromJson(body).object();
        QCOMPARE(root.value(QStringLiteral("ok")).toBool(), true);
        QVERIFY(root.value(QStringLiteral("revision")).toInt(-1) >= 1);
        QCOMPARE(root.value(QStringLiteral("thresholds_writable")).toBool(), true);

        // Không lộ secret trong snapshot.
        QVERIFY(!root.contains(QStringLiteral("rest_api_token")));
        QVERIFY(!body.contains("original-token-secret"));
        QVERIFY(!body.contains("encrypted-ftp-secret"));

        // Thông tin trạm: có cả trong config{} lẫn khóa phẳng, giá trị khớp nhau.
        const QJsonObject config = root.value(QStringLiteral("config")).toObject();
        QVERIFY(config.contains(QStringLiteral("station_code")));
        QVERIFY(!config.value(QStringLiteral("station_code")).toString().trimmed().isEmpty());
        QVERIFY(!config.value(QStringLiteral("station_name")).toString().trimmed().isEmpty());
        QCOMPARE(root.value(QStringLiteral("station_code")).toString(),
                 config.value(QStringLiteral("station_code")).toString());
        QCOMPARE(root.value(QStringLiteral("station_name")).toString(),
                 config.value(QStringLiteral("station_name")).toString());
        QVERIFY(root.contains(QStringLiteral("station_code")));
        QVERIFY(root.contains(QStringLiteral("station_name")));
        QVERIFY(config.contains(QStringLiteral("modbus_tcp_unit_id")));
        QVERIFY(root.contains(QStringLiteral("modbus_tcp_unit_id")));
        QCOMPARE(root.value(QStringLiteral("modbus_tcp_unit_id")).toInt(),
                 config.value(QStringLiteral("modbus_tcp_unit_id")).toInt());

        const QJsonArray sensors = root.value(QStringLiteral("sensors")).toArray();
        QCOMPARE(sensors.size(), 7);
        auto sensorById = [&sensors](int id) -> QJsonObject {
            for (const QJsonValue &v : sensors) {
                const QJsonObject o = v.toObject();
                if (o.value(QStringLiteral("sensor_id")).toInt() == id)
                    return o;
            }
            return {};
        };

        // ANALOG: đủ catalog + ngưỡng số/null rõ ràng (không vắng khóa).
        const QJsonObject a = sensorById(analogA);
        QCOMPARE(a.value(QStringLiteral("sensor_type")).toString(), QStringLiteral("ANALOG"));
        QCOMPARE(a.value(QStringLiteral("name")).toString(), QStringLiteral("pH"));
        QVERIFY(a.value(QStringLiteral("active")).toBool());
        QCOMPARE(a.value(QStringLiteral("min_threshold")).toDouble(), 6.0);
        QCOMPARE(a.value(QStringLiteral("max_threshold")).toDouble(), 9.0);

        const QJsonObject b = sensorById(analogB);
        QVERIFY(b.contains(QStringLiteral("min_threshold")));
        QVERIFY(b.value(QStringLiteral("min_threshold")).isNull());
        QCOMPARE(b.value(QStringLiteral("max_threshold")).toDouble(), 150.0);

        // DI có link: analog_ids đủ các analog active theo thứ tự link,
        // parent_id là analog đầu, di_type lấy theo link của parent.
        const QJsonObject linked = sensorById(diLinked);
        QCOMPARE(linked.value(QStringLiteral("sensor_type")).toString(), QStringLiteral("DI"));
        QCOMPARE(linked.value(QStringLiteral("name")).toString(), QStringLiteral("Pump fault"));
        QVERIFY(linked.contains(QStringLiteral("unit")));
        QVERIFY(linked.value(QStringLiteral("active")).toBool());
        QVERIFY(linked.contains(QStringLiteral("register_address")));
        QCOMPARE(linked.value(QStringLiteral("register_address")).toInt(), 470);
        QVERIFY(linked.value(QStringLiteral("register_address")).toInt() != analogA);
        QVERIFY(linked.contains(QStringLiteral("slave_id")));
        QVERIFY(!linked.contains(QStringLiteral("min_threshold")));
        QVERIFY(!linked.contains(QStringLiteral("max_threshold")));
        const QJsonArray ids = linked.value(QStringLiteral("analog_ids")).toArray();
        QCOMPARE(ids.size(), 2);
        QCOMPARE(ids.at(0).toInt(), analogA);
        QCOMPARE(ids.at(1).toInt(), analogB);
        QCOMPARE(linked.value(QStringLiteral("parent_id")).toInt(), analogA);
        QCOMPARE(linked.value(QStringLiteral("di_type")).toString(), QStringLiteral("02"));

        // DI chưa gắn: analog_ids rỗng, không có parent_id/di_type.
        const QJsonObject unlinked = sensorById(diUnlinked);
        QVERIFY(unlinked.value(QStringLiteral("analog_ids")).isArray());
        QCOMPARE(unlinked.value(QStringLiteral("analog_ids")).toArray().size(), 0);
        QVERIFY(!unlinked.contains(QStringLiteral("parent_id")));
        QVERIFY(!unlinked.contains(QStringLiteral("di_type")));

        // DI inactive không xuất các field DI additive, dù bảng link có bản ghi.
        const QJsonObject inactiveDi = sensorById(diInactive);
        QVERIFY(!inactiveDi.value(QStringLiteral("active")).toBool());
        QCOMPARE(inactiveDi.value(QStringLiteral("register_address")).toInt(), 471);
        QVERIFY(!inactiveDi.contains(QStringLiteral("analog_ids")));
        QVERIFY(!inactiveDi.contains(QStringLiteral("parent_id")));
        QVERIFY(!inactiveDi.contains(QStringLiteral("di_type")));

        // DO không nhận field DI và không có ngưỡng.
        const QJsonObject out = sensorById(doId);
        QCOMPARE(out.value(QStringLiteral("sensor_type")).toString(), QStringLiteral("DO"));
        QVERIFY(!out.contains(QStringLiteral("analog_ids")));
        QVERIFY(!out.contains(QStringLiteral("parent_id")));
        QVERIFY(!out.contains(QStringLiteral("di_type")));
        QVERIFY(!out.contains(QStringLiteral("min_threshold")));
        QVERIFY(!out.contains(QStringLiteral("max_threshold")));
    }

    void httpGetReturns500WhenSensorCatalogQueryFailsAndRecovers()
    {
        QString sensorSchema;
        QString linkSchema;
        {
            ScopedDbConnection db;
            QSqlQuery schema(db);
            schema.prepare(QStringLiteral(
                "SELECT sql FROM sqlite_master WHERE type='table' AND name=:name"));

            schema.bindValue(QStringLiteral(":name"), QStringLiteral("sensor"));
            QVERIFY(schema.exec());
            QVERIFY(schema.next());
            sensorSchema = schema.value(0).toString();
            QVERIFY(!sensorSchema.isEmpty());

            schema.finish();
            schema.bindValue(QStringLiteral(":name"), QStringLiteral("analog_digital_link"));
            QVERIFY(schema.exec());
            QVERIFY(schema.next());
            linkSchema = schema.value(0).toString();
            QVERIFY(!linkSchema.isEmpty());
        }

        RestApiService rest(nullptr);
        rest.start(QStringLiteral("127.0.0.1"), 0, QStringLiteral("edge-secret-token"));
        QVERIFY(rest.isListening());

        QNetworkAccessManager nam;
        nam.setProxy(QNetworkProxy::NoProxy);
        const QUrl configUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/config")
                                 .arg(rest.listeningPort()));
        auto getStatus = [&]() -> int {
            QNetworkRequest req(configUrl);
            req.setRawHeader("Authorization", "Bearer edge-secret-token");
            QNetworkReply *reply = nam.get(req);
            QSignalSpy done(reply, &QNetworkReply::finished);
            if (!reply->isFinished())
                done.wait(3000);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            return status;
        };

        // Catalog rỗng là snapshot hợp lệ, không được nhầm với lỗi SELECT.
        QCOMPARE(getStatus(), 200);

        // Ưu tiên cả hai nhánh đọc strict: lỗi link và lỗi sensor đều giữ đường HTTP 500.
        {
            ScopedDbConnection db;
            QSqlQuery ddl(db);
            QVERIFY(ddl.exec(QStringLiteral("DROP TABLE analog_digital_link")));
        }
        QCOMPARE(getStatus(), 500);
        {
            ScopedDbConnection db;
            QSqlQuery ddl(db);
            QVERIFY2(ddl.exec(linkSchema), qPrintable(ddl.lastError().text()));
        }
        QCOMPARE(getStatus(), 200);

        {
            ScopedDbConnection db;
            QSqlQuery ddl(db);
            QVERIFY(ddl.exec(QStringLiteral("DROP TABLE sensor")));
        }
        QCOMPARE(getStatus(), 500);
        {
            ScopedDbConnection db;
            QSqlQuery ddl(db);
            QVERIFY2(ddl.exec(sensorSchema), qPrintable(ddl.lastError().text()));
        }
        QCOMPARE(getStatus(), 200);

        rest.stop();
    }

    void httpGetDoesNotBackfillLegacyConfigOrCreateMissingRow()
    {
        int revisionBefore = -1;
        {
            ScopedDbConnection db;
            QSqlQuery raw(db);
            QVERIFY(raw.exec(QStringLiteral(
                "UPDATE app_config SET station_code='', timezone=''")));
            QCOMPARE(raw.numRowsAffected(), 1);
            QVERIFY(raw.exec(QStringLiteral(
                "SELECT station_code, timezone, config_revision FROM app_config LIMIT 1")));
            QVERIFY(raw.next());
            QCOMPARE(raw.value(0).toString(), QString{});
            QCOMPARE(raw.value(1).toString(), QString{});
            revisionBefore = raw.value(2).toInt();
        }

        RestApiService rest(nullptr);
        rest.start(QStringLiteral("127.0.0.1"), 0, QStringLiteral("edge-secret-token"));
        QVERIFY(rest.isListening());

        QNetworkAccessManager nam;
        nam.setProxy(QNetworkProxy::NoProxy);
        const QUrl configUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/config")
                                 .arg(rest.listeningPort()));
        auto sendGet = [&]() -> std::pair<int, QByteArray> {
            QNetworkRequest req(configUrl);
            req.setRawHeader("Authorization", "Bearer edge-secret-token");
            QNetworkReply *reply = nam.get(req);
            QSignalSpy done(reply, &QNetworkReply::finished);
            if (!reply->isFinished())
                done.wait(3000);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray body = reply->readAll();
            reply->deleteLater();
            return {status, body};
        };

        const auto [legacyStatus, legacyBody] = sendGet();
        QCOMPARE(legacyStatus, 200);
        const QJsonObject legacyRoot = QJsonDocument::fromJson(legacyBody).object();
        QCOMPARE(legacyRoot.value(QStringLiteral("revision")).toInt(-1), revisionBefore);
        QVERIFY(!legacyRoot.value(QStringLiteral("station_code")).toString().trimmed().isEmpty());
        QVERIFY(!legacyBody.contains("original-token-secret"));
        QVERIFY(!legacyBody.contains("encrypted-ftp-secret"));
        QVERIFY(!legacyBody.contains("edge-secret-token"));

        // Đo trực tiếp bằng SQL: không gọi load(), vì load() được phép backfill legacy.
        {
            ScopedDbConnection db;
            QSqlQuery raw(db);
            QVERIFY(raw.exec(QStringLiteral(
                "SELECT station_code, timezone, config_revision FROM app_config LIMIT 1")));
            QVERIFY(raw.next());
            QCOMPARE(raw.value(0).toString(), QString{});
            QCOMPARE(raw.value(1).toString(), QString{});
            QCOMPARE(raw.value(2).toInt(), revisionBefore);
            QVERIFY(raw.exec(QStringLiteral("SELECT COUNT(*) FROM audit_log")));
            QVERIFY(raw.next());
            QCOMPARE(raw.value(0).toInt(), 0);

            QVERIFY(raw.exec(QStringLiteral("DELETE FROM app_config")));
            QCOMPARE(raw.numRowsAffected(), 1);
        }

        const auto [missingStatus, missingBody] = sendGet();
        QCOMPARE(missingStatus, 500);
        QVERIFY(!missingBody.contains("edge-secret-token"));
        {
            ScopedDbConnection db;
            QSqlQuery raw(db);
            QVERIFY(raw.exec(QStringLiteral("SELECT COUNT(*) FROM app_config")));
            QVERIFY(raw.next());
            QCOMPARE(raw.value(0).toInt(), 0);
            QVERIFY(raw.exec(QStringLiteral("SELECT COUNT(*) FROM audit_log")));
            QVERIFY(raw.next());
            QCOMPARE(raw.value(0).toInt(), 0);
        }

        rest.stop();
    }

    void readOnlyClientDoesNotMutateDevice()
    {
        {
            ScopedDbConnection db;
            QVERIFY(insertAnalogSensor(db.get(), QStringLiteral("O2"), 2.0, 21.0) > 0);
        }

        RestApiService rest(nullptr);
        rest.start(QStringLiteral("127.0.0.1"), 0, QStringLiteral("edge-secret-token"));
        QVERIFY(rest.isListening());
        const int port = rest.listeningPort();
        QVERIFY(port > 0);
        QSignalSpy appliedSpy(&rest, &RestApiService::configApplied);

        QNetworkAccessManager nam;
        nam.setProxy(QNetworkProxy::NoProxy);
        const QUrl configUrl(QStringLiteral("http://127.0.0.1:%1/api/v1/config").arg(port));
        auto sendGet = [&]() -> QJsonObject {
            QNetworkRequest req(configUrl);
            req.setRawHeader("Authorization", "Bearer edge-secret-token");
            QNetworkReply *reply = nam.get(req);
            QSignalSpy done(reply, &QNetworkReply::finished);
            if (!reply->isFinished())
                done.wait(3000);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray body = reply->readAll();
            reply->deleteLater();
            if (status != 200)
                return {};
            return QJsonDocument::fromJson(body).object();
        };

        const QJsonObject first = sendGet();
        const QJsonObject second = sendGet();
        rest.stop();

        QVERIFY(!first.isEmpty());
        QCOMPARE(first.value(QStringLiteral("revision")).toInt(-1),
                 second.value(QStringLiteral("revision")).toInt(-2));

        ScopedDbConnection db;
        const AppConfig cfg = AppConfigDao(db).load();
        QCOMPARE(cfg.configRevision, first.value(QStringLiteral("revision")).toInt());
        QCOMPARE(AuditLogDao(db).count({}), 0);
        QCOMPARE(appliedSpy.count(), 0);
    }

private:
    QTemporaryDir m_dir;
    QString m_path;
};

QTEST_GUILESS_MAIN(RestConfigTest)
#include "rest_config_test.moc"
