#include "RestConfigUpdater.h"

#include "data/models/AuditLogEntry.h"
#include "data/repositories/AppConfigDao.h"
#include "data/repositories/AuditLogDao.h"
#include "data/repositories/SensorDao.h"
#include "utils/modbus/ModbusCodec.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <cmath>
#include <limits>
#include <optional>

namespace RestConfigUpdater {

namespace {

constexpr int kSupportedApiVersion = 1;
constexpr int kMaxRequestIdLength  = 128;

Result badRequest(const QString &error)
{
    return {Status::BadRequest, error, 0};
}

Result unprocessable(const QString &error)
{
    return {Status::UnprocessableEntity, error, 0};
}

bool parseExactInt(const QJsonValue &v, int *out)
{
    if (!v.isDouble())
        return false;
    const double d = v.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d
        || d < double(std::numeric_limits<int>::min())
        || d > double(std::numeric_limits<int>::max())) {
        return false;
    }
    *out = static_cast<int>(d);
    return true;
}

bool parseOptionalFiniteDouble(const QJsonValue &v, std::optional<double> *out)
{
    if (v.isNull()) {
        *out = std::nullopt;
        return true;
    }
    if (!v.isDouble())
        return false;
    const double d = v.toDouble();
    if (!std::isfinite(d))
        return false;
    *out = d;
    return true;
}

QJsonValue optionalDoubleToJson(const std::optional<double> &v)
{
    return v.has_value() ? QJsonValue(*v) : QJsonValue(QJsonValue::Null);
}

struct SensorThresholdPatch {
    int sensorId = 0;
    bool hasMin = false;
    std::optional<double> min;
    bool hasMax = false;
    std::optional<double> max;
};

bool isAllowedAppConfigKey(const QString &key)
{
    return key == QLatin1String("station_code")
        || key == QLatin1String("station_name")
        || key == QLatin1String("poll_interval")
        || key == QLatin1String("serial_port")
        || key == QLatin1String("serial_baudrate");
}

QString validateAppConfigFields(const QJsonObject &patch)
{
    if (patch.contains(QStringLiteral("poll_interval"))) {
        int interval = -1;
        if (!parseExactInt(patch.value(QStringLiteral("poll_interval")), &interval))
            return QStringLiteral("poll_interval must be an integer");
        if (interval < 1 || interval > 3600)
            return QStringLiteral("poll_interval must be 1..3600 seconds");
    }
    if (patch.contains(QStringLiteral("serial_baudrate"))) {
        int baudrate = -1;
        if (!parseExactInt(patch.value(QStringLiteral("serial_baudrate")), &baudrate))
            return QStringLiteral("serial_baudrate must be an integer");
        if (!ModbusCodec::isSupportedBaudrate(baudrate))
            return QStringLiteral("serial_baudrate is not supported");
    }
    if (patch.contains(QStringLiteral("serial_port"))) {
        const QJsonValue v = patch.value(QStringLiteral("serial_port"));
        if (!v.isString())
            return QStringLiteral("serial_port must be a string");
        static const QRegularExpression re(QStringLiteral("^/dev/tty[A-Za-z0-9_.-]{1,64}$"));
        if (!re.match(v.toString().trimmed()).hasMatch())
            return QStringLiteral("serial_port must be a /dev/tty* device path");
    }
    if (patch.contains(QStringLiteral("station_code"))) {
        const QJsonValue v = patch.value(QStringLiteral("station_code"));
        if (!v.isString())
            return QStringLiteral("station_code must be a string");
        if (v.toString().trimmed().isEmpty())
            return QStringLiteral("station_code must not be empty");
    }
    if (patch.contains(QStringLiteral("station_name"))
        && !patch.value(QStringLiteral("station_name")).isString()) {
        return QStringLiteral("station_name must be a string");
    }
    return {};
}

QString parseSensorPatches(const QJsonValue &sensorsVal, QList<SensorThresholdPatch> *out)
{
    if (!sensorsVal.isArray())
        return QStringLiteral("config.sensors must be an array");
    const QJsonArray arr = sensorsVal.toArray();
    if (arr.isEmpty())
        return QStringLiteral("config.sensors must not be empty");

    QSet<int> seenIds;
    out->clear();
    out->reserve(arr.size());

    for (qsizetype i = 0; i < arr.size(); ++i) {
        if (!arr.at(i).isObject())
            return QStringLiteral("config.sensors[%1] must be an object").arg(i);
        const QJsonObject item = arr.at(i).toObject();

        for (auto it = item.constBegin(); it != item.constEnd(); ++it) {
            if (it.key() != QLatin1String("sensor_id")
                && it.key() != QLatin1String("min_threshold")
                && it.key() != QLatin1String("max_threshold")) {
                return QStringLiteral("Unsupported key '%1' in config.sensors[%2]")
                    .arg(it.key()).arg(i);
            }
        }

        int sensorId = 0;
        if (!item.contains(QStringLiteral("sensor_id"))
            || !parseExactInt(item.value(QStringLiteral("sensor_id")), &sensorId)
            || sensorId <= 0) {
            return QStringLiteral("config.sensors[%1].sensor_id must be a positive integer").arg(i);
        }
        if (seenIds.contains(sensorId))
            return QStringLiteral("Duplicate sensor_id %1 in config.sensors").arg(sensorId);
        seenIds.insert(sensorId);

        SensorThresholdPatch patch;
        patch.sensorId = sensorId;
        patch.hasMin = item.contains(QStringLiteral("min_threshold"));
        patch.hasMax = item.contains(QStringLiteral("max_threshold"));
        if (!patch.hasMin && !patch.hasMax) {
            return QStringLiteral("config.sensors[%1] must specify min_threshold or max_threshold")
                .arg(i);
        }
        if (patch.hasMin
            && !parseOptionalFiniteDouble(item.value(QStringLiteral("min_threshold")), &patch.min)) {
            return QStringLiteral("config.sensors[%1].min_threshold must be a finite number or null")
                .arg(i);
        }
        if (patch.hasMax
            && !parseOptionalFiniteDouble(item.value(QStringLiteral("max_threshold")), &patch.max)) {
            return QStringLiteral("config.sensors[%1].max_threshold must be a finite number or null")
                .arg(i);
        }

        out->append(patch);
    }
    return {};
}

QJsonObject changes(const AppConfig &before, const AppConfig &after)
{
    QJsonObject fields;
    const auto add = [&fields](const QString &key, const QJsonValue &oldValue,
                               const QJsonValue &newValue) {
        if (oldValue != newValue)
            fields.insert(key, QJsonObject{{QStringLiteral("from"), oldValue},
                                           {QStringLiteral("to"), newValue}});
    };
    // Whitelist đúng các trường POST cho phép; không chép request/token/secret.
    add(QStringLiteral("stationCode"), before.stationCode, after.stationCode);
    add(QStringLiteral("stationName"), before.stationName, after.stationName);
    add(QStringLiteral("pollInterval"), before.pollInterval, after.pollInterval);
    add(QStringLiteral("serialPort"), before.serialPort, after.serialPort);
    add(QStringLiteral("serialBaudrate"), before.serialBaudrate, after.serialBaudrate);
    return {{QStringLiteral("changes"), fields}};
}

} // namespace

bool buildConfigSnapshot(QSqlDatabase &db, QJsonObject *out)
{
    if (!out || !db.isOpen() || !db.transaction())
        return false;

    AppConfigDao dao(db);
    AppConfig cfg;
    if (!dao.loadExistingReadOnly(&cfg) || cfg.id <= 0) {
        db.rollback();
        return false;
    }

    SensorDao sensorDao(db);
    bool sensorsOk = false;
    const QList<Sensor> sensors = sensorDao.loadAll(/*activeOnly=*/false, &sensorsOk);
    if (!sensorsOk) {
        db.rollback();
        return false;
    }
    // Cùng transaction với loadAll() để snapshot cấu hình và liên kết DI nhất quán.
    bool linksOk = false;
    const QList<AnalogDigitalLink> links = sensorDao.loadAllLinks(&linksOk);
    if (!linksOk) {
        db.rollback();
        return false;
    }
    if (!db.commit()) {
        db.rollback();
        return false;
    }

    // Chỉ ghép DI với analog đang active; giữ thứ tự link (ORDER BY id).
    QSet<int> activeAnalogIds;
    for (const auto &s : sensors) {
        if (s.sensorType == SensorType::Analog && s.active)
            activeAnalogIds.insert(s.id);
    }
    QHash<int, QList<AnalogDigitalLink>> diLinks;
    for (const auto &l : links) {
        if (activeAnalogIds.contains(l.analogSensorId))
            diLinks[l.digitalSensorId].append(l);
    }

    const QJsonObject cfgObj{
        {QStringLiteral("station_code"),       cfg.stationCode},
        {QStringLiteral("station_name"),       cfg.stationName},
        {QStringLiteral("poll_interval"),      cfg.pollInterval},
        {QStringLiteral("serial_port"),        cfg.serialPort},
        {QStringLiteral("serial_baudrate"),    cfg.serialBaudrate},
        {QStringLiteral("modbus_tcp_enabled"), cfg.modbusTcpEnabled},
        {QStringLiteral("modbus_tcp_bind"),    cfg.modbusTcpBind},
        {QStringLiteral("modbus_tcp_unit_id"), cfg.modbusTcpUnitId},
    };

    QJsonArray sensorArr;
    for (const auto &s : sensors) {
        QJsonObject so;
        so[QStringLiteral("sensor_id")]        = s.id;
        so[QStringLiteral("name")]             = s.name;
        so[QStringLiteral("unit")]             = s.unit;
        so[QStringLiteral("sensor_type")]      = sensorTypeToString(s.sensorType);
        so[QStringLiteral("decimals")]         = s.decimals;
        so[QStringLiteral("report_index")]     = s.reportIndex;
        so[QStringLiteral("active")]           = s.active;
        so[QStringLiteral("slave_id")]         = s.slaveId;
        so[QStringLiteral("register_address")] = s.registerAddress;
        if (s.sensorType == SensorType::Analog) {
            so[QStringLiteral("min_threshold")] = optionalDoubleToJson(s.minThreshold);
            so[QStringLiteral("max_threshold")] = optionalDoubleToJson(s.maxThreshold);
        } else if (s.sensorType == SensorType::DI && s.active) {
            // Field additive cho Central: DI active được gắn với analog nào.
            QJsonArray analogIds;
            QSet<int> seen;
            const auto linksIt = diLinks.constFind(s.id);
            if (linksIt != diLinks.constEnd()) {
                for (const auto &l : *linksIt) {
                    if (seen.contains(l.analogSensorId))
                        continue;
                    seen.insert(l.analogSensorId);
                    analogIds.append(l.analogSensorId);
                }
                if (!analogIds.isEmpty()) {
                    const int parentId = analogIds.first().toInt();
                    so[QStringLiteral("parent_id")] = parentId;
                    for (const auto &l : *linksIt) {
                        if (l.analogSensorId == parentId && !l.diType.isEmpty()) {
                            so[QStringLiteral("di_type")] = l.diType;
                            break;
                        }
                    }
                }
            }
            so[QStringLiteral("analog_ids")] = analogIds;
        }
        sensorArr.append(so);
    }

    QJsonObject root;
    root[QStringLiteral("ok")]                  = true;
    root[QStringLiteral("revision")]            = cfg.configRevision;
    root[QStringLiteral("thresholds_writable")] = true;
    root[QStringLiteral("config")]              = cfgObj;
    // Giữ cả các khóa phẳng ở root để tương thích ngược.
    for (auto it = cfgObj.constBegin(); it != cfgObj.constEnd(); ++it)
        root.insert(it.key(), it.value());
    root[QStringLiteral("sensors")]             = sensorArr;

    *out = root;
    return true;
}

Result apply(QSqlDatabase &db, const QJsonObject &body, const QString &peerAddress)
{
    const bool isEnvelope = body.contains(QStringLiteral("api_version"))
        || body.contains(QStringLiteral("request_id"))
        || body.contains(QStringLiteral("expected_revision"))
        || body.contains(QStringLiteral("config"));

    int expectedRevision = -1;
    QJsonObject appPatch;
    bool hasAppConfigPatch = false;
    QList<SensorThresholdPatch> sensorPatches;

    if (isEnvelope) {
        for (auto it = body.constBegin(); it != body.constEnd(); ++it) {
            if (it.key() != QLatin1String("api_version")
                && it.key() != QLatin1String("request_id")
                && it.key() != QLatin1String("expected_revision")
                && it.key() != QLatin1String("config")) {
                return unprocessable(
                    QStringLiteral("Unsupported envelope key '%1'").arg(it.key()));
            }
        }

        int apiVersion = -1;
        if (!body.contains(QStringLiteral("api_version"))
            || !parseExactInt(body.value(QStringLiteral("api_version")), &apiVersion)
            || apiVersion != kSupportedApiVersion) {
            return unprocessable(QStringLiteral("api_version must be 1"));
        }

        const QJsonValue reqIdVal = body.value(QStringLiteral("request_id"));
        if (!reqIdVal.isString() || reqIdVal.toString().trimmed().isEmpty()
            || reqIdVal.toString().size() > kMaxRequestIdLength) {
            return unprocessable(QStringLiteral("request_id must be a non-empty string (<=128 chars)"));
        }

        if (!body.contains(QStringLiteral("expected_revision"))
            || !parseExactInt(body.value(QStringLiteral("expected_revision")), &expectedRevision)
            || expectedRevision < 0) {
            return unprocessable(QStringLiteral("expected_revision must be a non-negative integer"));
        }

        const QJsonValue cfgVal = body.value(QStringLiteral("config"));
        if (!cfgVal.isObject())
            return unprocessable(QStringLiteral("config must be an object"));
        const QJsonObject cfgObj = cfgVal.toObject();

        for (auto it = cfgObj.constBegin(); it != cfgObj.constEnd(); ++it) {
            if (it.key() == QLatin1String("sensors"))
                continue;
            if (!isAllowedAppConfigKey(it.key())) {
                return unprocessable(
                    QStringLiteral("Unsupported config key '%1'").arg(it.key()));
            }
            appPatch.insert(it.key(), it.value());
            hasAppConfigPatch = true;
        }

        const QString appErr = validateAppConfigFields(appPatch);
        if (!appErr.isEmpty())
            return unprocessable(appErr);

        if (cfgObj.contains(QStringLiteral("sensors"))) {
            const QString sensorErr =
                parseSensorPatches(cfgObj.value(QStringLiteral("sensors")), &sensorPatches);
            if (!sensorErr.isEmpty())
                return unprocessable(sensorErr);
        }

        if (!hasAppConfigPatch && sensorPatches.isEmpty())
            return unprocessable(QStringLiteral("config patch must not be empty"));
    } else {
        // Đường POST phẳng cũ: chỉ trích lọc các khóa app-config được phép (bỏ qua
        // khóa lạ / rest_api_token / sensors), nhưng từ chối nếu không có khóa hợp lệ nào.
        for (auto it = body.constBegin(); it != body.constEnd(); ++it) {
            if (isAllowedAppConfigKey(it.key())) {
                appPatch.insert(it.key(), it.value());
            }
        }
        if (appPatch.isEmpty()) {
            return badRequest(QStringLiteral(
                "Configuration body must include at least one supported app-config field"));
        }
        const QString appErr = validateAppConfigFields(appPatch);
        if (!appErr.isEmpty())
            return badRequest(appErr);
        hasAppConfigPatch = true;
    }

    const Result storageError{Status::StorageError, QStringLiteral("Configuration save failed"), 0};
    if (!db.isOpen() || !db.transaction())
        return storageError;

    AppConfigDao configDao(db);
    const AppConfig before = configDao.load();
    if (before.id <= 0 || before.configRevision == std::numeric_limits<int>::max()) {
        db.rollback();
        return storageError;
    }

    if (isEnvelope && before.configRevision != expectedRevision) {
        db.rollback();
        return {Status::Conflict,
                QStringLiteral("Revision mismatch; reload config and try again"),
                before.configRevision};
    }

    QJsonArray sensorAuditItems;
    if (!sensorPatches.isEmpty()) {
        SensorDao sensorDao(db);
        for (const auto &patch : sensorPatches) {
            const Sensor existing = sensorDao.loadById(patch.sensorId);
            if (existing.id <= 0 || !existing.active || existing.sensorType != SensorType::Analog) {
                db.rollback();
                return unprocessable(
                    QStringLiteral("sensor_id %1 must reference an active ANALOG sensor")
                        .arg(patch.sensorId));
            }

            const std::optional<double> mergedMin = patch.hasMin ? patch.min : existing.minThreshold;
            const std::optional<double> mergedMax = patch.hasMax ? patch.max : existing.maxThreshold;
            if (mergedMin.has_value() && mergedMax.has_value() && *mergedMin >= *mergedMax) {
                db.rollback();
                return unprocessable(
                    QStringLiteral("sensor_id %1: min_threshold must be less than max_threshold")
                        .arg(patch.sensorId));
            }

            if (!sensorDao.updateThresholds(patch.sensorId, mergedMin, mergedMax)) {
                db.rollback();
                return storageError;
            }

            sensorAuditItems.append(QJsonObject{
                {QStringLiteral("sensor_id"), patch.sensorId},
                {QStringLiteral("from"), QJsonObject{
                    {QStringLiteral("min_threshold"), optionalDoubleToJson(existing.minThreshold)},
                    {QStringLiteral("max_threshold"), optionalDoubleToJson(existing.maxThreshold)},
                }},
                {QStringLiteral("to"), QJsonObject{
                    {QStringLiteral("min_threshold"), optionalDoubleToJson(mergedMin)},
                    {QStringLiteral("max_threshold"), optionalDoubleToJson(mergedMax)},
                }},
            });
        }
    }

    AppConfig after = before;
    if (appPatch.contains(QStringLiteral("poll_interval")))
        after.pollInterval = appPatch.value(QStringLiteral("poll_interval")).toInt();
    if (appPatch.contains(QStringLiteral("serial_baudrate")))
        after.serialBaudrate = appPatch.value(QStringLiteral("serial_baudrate")).toInt();
    if (appPatch.contains(QStringLiteral("station_name")))
        after.stationName = appPatch.value(QStringLiteral("station_name")).toString();
    if (appPatch.contains(QStringLiteral("serial_port")))
        after.serialPort = appPatch.value(QStringLiteral("serial_port")).toString().trimmed();
    if (appPatch.contains(QStringLiteral("station_code")))
        after.stationCode = appPatch.value(QStringLiteral("station_code")).toString().trimmed();
    ++after.configRevision;

    if (!configDao.save(after)) {
        db.rollback();
        return storageError;
    }

    AuditLogDao auditDao(db);
    const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
    const QString actorUser = peerAddress.isNull() ? QStringLiteral("") : peerAddress;

    if (!isEnvelope || hasAppConfigPatch) {
        AuditLogEntry appEntry;
        appEntry.occurredAt = nowUtc;
        appEntry.actorKind = AuditActorKind::RemoteDevice;
        appEntry.actorUsername = actorUser;
        appEntry.actorDisplayName = QStringLiteral("REST device");
        appEntry.action = QStringLiteral("settings.remote_save");
        appEntry.entity = QStringLiteral("app_config");
        appEntry.entityId = QString::number(before.id);
        appEntry.detailJson = QString::fromUtf8(
            QJsonDocument(changes(before, after)).toJson(QJsonDocument::Compact));
        if (!auditDao.append(appEntry)) {
            db.rollback();
            return storageError;
        }
    }

    if (!sensorPatches.isEmpty()) {
        AuditLogEntry sensorEntry;
        sensorEntry.occurredAt = nowUtc;
        sensorEntry.actorKind = AuditActorKind::RemoteDevice;
        sensorEntry.actorUsername = actorUser;
        sensorEntry.actorDisplayName = QStringLiteral("REST device");
        sensorEntry.action = QStringLiteral("sensor.remote_thresholds");
        sensorEntry.entity = QStringLiteral("sensor");
        sensorEntry.entityId = (sensorPatches.size() == 1)
            ? QString::number(sensorPatches.first().sensorId)
            : QString{};
        sensorEntry.detailJson = QString::fromUtf8(
            QJsonDocument(QJsonObject{{QStringLiteral("sensors"), sensorAuditItems}})
                .toJson(QJsonDocument::Compact));
        if (!auditDao.append(sensorEntry)) {
            db.rollback();
            return storageError;
        }
    }

    if (!db.commit()) {
        db.rollback();
        return storageError;
    }
    return {Status::Ok, {}, after.configRevision};
}

} // namespace RestConfigUpdater
