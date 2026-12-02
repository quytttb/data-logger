#include "AppConfigDao.h"
#include "data/db/SqlBind.h"
#include "utils/system/DeviceId.h"
#include "utils/system/AppDefaults.h"
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QUuid>
#include <QDebug>

AppConfigDao::AppConfigDao(QSqlDatabase db) : m_db(std::move(db)) {}

QString AppConfigDao::generateRestToken()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'));
}

AppConfig AppConfigDao::rowToConfig(const QSqlRecord &r) {
    AppConfig c;
    c.id                = r.value("id").toInt();
    c.stationCode       = r.value("station_code").toString();
    c.stationName       = r.value("station_name").toString();
    c.timeFormat        = r.value("time_format").toString();
    c.dateFormat        = r.value("date_format").toString();
    c.timezone          = r.value("timezone").toString();
    c.buzzerEnable      = r.value("buzzer_enable").toBool();
    c.ftpAddress        = r.value("ftp_address").toString();
    c.ftpPort           = r.value("ftp_port").toInt();
    c.ftpUsername       = r.value("ftp_username").toString();
    c.ftpPassword       = r.value("ftp_password").toString();
    c.ftpRemotePath     = r.value("ftp_remote_path").toString();
    c.filePrefix        = r.value("file_prefix").toString();
    c.ftpProtocol       = r.value("ftp_protocol").toString();
    if (c.ftpProtocol.isEmpty())
        c.ftpProtocol = QStringLiteral("ftp");
    c.pollInterval      = r.value("poll_interval").toInt();
    c.monitorViewMode   = r.value("monitor_view_mode").toString();
    if (c.monitorViewMode.isEmpty())
        c.monitorViewMode = AppDefaults::monitorViewMode;
    c.monitorShowDigitalIO = r.value("monitor_show_digital_io").toBool();
    c.serialPort        = r.value("serial_port").toString();
    c.serialBaudrate    = r.value("serial_baudrate").toInt();
    c.serialBytesize    = r.value("serial_bytesize").toInt();
    c.serialParity      = r.value("serial_parity").toString();
    c.serialStopbits    = r.value("serial_stopbits").toInt();
    c.serverActive      = r.value("server_active").toBool();
    c.serverDeviceType  = r.value("server_device_type").toString();
    c.serverName        = r.value("server_name").toString();
    c.serverSendInterval= r.value("server_send_interval").toInt();
    c.serverStartTime   = r.value("server_start_time").toString();
    c.serverBaseFolder  = r.value("server_base_folder").toString();
    c.serverTimeFolder  = r.value("server_time_folder").toString();
    c.fileSuffix        = r.value("file_suffix").toString();
    c.modbusTcpEnabled  = r.value("modbus_tcp_enabled").toBool();
    c.modbusTcpPort     = r.value("modbus_tcp_port").toInt();
    c.modbusTcpBind     = r.value("modbus_tcp_bind").toString();
    c.modbusTcpUnitId   = r.value("modbus_tcp_unit_id").toInt();
    c.restApiEnabled    = r.value("rest_api_enabled").toBool();
    c.restApiPort       = r.value("rest_api_port").toInt();
    c.restApiBind       = r.value("rest_api_bind").toString();
    c.restApiToken      = r.value("rest_api_token").toString();
    c.configRevision    = r.value("config_revision").toInt();
    c.uiLocale          = r.value("ui_locale").toString();
    c.theme             = r.value("theme").toString();
    if (c.theme.isEmpty())
        c.theme = AppDefaults::theme;
    c.autoAddTransmit   = r.value("auto_add_transmit").toBool();
    c.alarmHysteresis   = r.value("alarm_hysteresis").toDouble();
    c.doFailSafeOnReconnect = r.value("do_failsafe_on_reconnect").toBool();
    return c;
}

bool AppConfigDao::readExisting(AppConfig *out)
{
    if (!out)
        return false;

    QSqlQuery q(m_db);
    if (!q.exec("SELECT * FROM app_config LIMIT 1")) {
        qWarning() << "AppConfigDao::readExisting error:" << q.lastError().text();
        return false;
    }
    if (!q.next()) {
        if (q.lastError().isValid())
            qWarning() << "AppConfigDao::readExisting fetch error:" << q.lastError().text();
        return false;
    }
    *out = rowToConfig(q.record());
    if (q.lastError().isValid()) {
        qWarning() << "AppConfigDao::readExisting fetch error:" << q.lastError().text();
        return false;
    }
    return true;
}

bool AppConfigDao::loadExistingReadOnly(AppConfig *out)
{
    if (!out)
        return false;

    AppConfig cfg;
    if (!readExisting(&cfg))
        return false;

    // Bảo toàn giá trị runtime trước đây cho DB legacy nhưng tuyệt đối không
    // backfill trong đường GET chỉ đọc.
    if (cfg.timezone.trimmed().isEmpty())
        cfg.timezone = AppDefaults::systemTimezone();
    if (cfg.stationCode.trimmed().isEmpty())
        cfg.stationCode = DeviceId::stationCode();
    *out = cfg;
    return true;
}

AppConfig AppConfigDao::load() {
    AppConfig cfg;
    if (readExisting(&cfg)) {
        // Các DB cũ có thể chứa giá trị rỗng do schema legacy. Khi đó dùng
        // timezone hiện tại của host thay vì rơi về một offset cố định.
        if (cfg.timezone.trimmed().isEmpty()) {
            cfg.timezone = AppDefaults::systemTimezone();
            save(cfg);
        }
        // One-time migration: existing installs whose DB row was created with the
        // legacy DEFAULT '' schema get a device-derived station code auto-assigned
        // and persisted so Central Logger always receives a non-empty identifier.
        if (cfg.stationCode.trimmed().isEmpty()) {
            cfg.stationCode = DeviceId::stationCode();
            save(cfg);
            qInfo() << "AppConfigDao: station_code was empty, assigned" << cfg.stationCode;
        }
        return cfg;
    }

    // No row yet — insert defaults using the device-derived station code.
    AppConfig def;
    def.stationCode = DeviceId::stationCode();
    def.timezone = AppDefaults::systemTimezone();
    save(def);
    AppConfig inserted;
    if (readExisting(&inserted))
        return inserted;
    return def;
}

bool AppConfigDao::save(const AppConfig &c) {
    QSqlQuery q(m_db);
    if (c.id == 0) {
        q.prepare(R"(INSERT INTO app_config (
            station_code, station_name, time_format, date_format, timezone,
            buzzer_enable, ftp_address, ftp_port, ftp_username,
            ftp_password, ftp_remote_path, file_prefix, ftp_protocol, poll_interval,
            monitor_view_mode, monitor_show_digital_io,
            serial_port, serial_baudrate, serial_bytesize, serial_parity, serial_stopbits,
            server_active, server_device_type, server_name, server_send_interval,
            server_start_time, server_base_folder, server_time_folder, file_suffix,
            modbus_tcp_enabled, modbus_tcp_port, modbus_tcp_bind, modbus_tcp_unit_id,
            rest_api_enabled, rest_api_port, rest_api_bind, rest_api_token,
            config_revision, ui_locale, theme, auto_add_transmit,
            alarm_hysteresis, do_failsafe_on_reconnect
        ) VALUES (
            :sc, :sn, :tf, :df, :tz,
            :be, :fa, :fp, :fu,
            :fpw, :frp, :fpfx, :fprot, :pi,
            :mvm, :msdi,
            :sp, :sb, :sbs, :spar, :ssb,
            :sact, :sdt, :snm, :ssi,
            :sst, :sbf, :stf, :ssf,
            :mte, :mtp, :mtb, :mtui,
            :rae, :rap, :rab, :rat,
            :cr, :ul, :th, :aat,
            :ah, :dfr
        ))");
    } else {
        q.prepare(R"(UPDATE app_config SET
            station_code=:sc, station_name=:sn, time_format=:tf, date_format=:df,
            timezone=:tz, buzzer_enable=:be, ftp_address=:fa,
            ftp_port=:fp, ftp_username=:fu, ftp_password=:fpw, ftp_remote_path=:frp,
            file_prefix=:fpfx, ftp_protocol=:fprot, poll_interval=:pi, monitor_view_mode=:mvm, monitor_show_digital_io=:msdi, serial_port=:sp, serial_baudrate=:sb,
            serial_bytesize=:sbs, serial_parity=:spar, serial_stopbits=:ssb,
            server_active=:sact, server_device_type=:sdt, server_name=:snm,
            server_send_interval=:ssi, server_start_time=:sst, server_base_folder=:sbf,
            server_time_folder=:stf, file_suffix=:ssf,
            modbus_tcp_enabled=:mte, modbus_tcp_port=:mtp, modbus_tcp_bind=:mtb,
            modbus_tcp_unit_id=:mtui, rest_api_enabled=:rae, rest_api_port=:rap,
            rest_api_bind=:rab, rest_api_token=:rat, config_revision=:cr, ui_locale=:ul,
            theme=:th, auto_add_transmit=:aat,
            alarm_hysteresis=:ah, do_failsafe_on_reconnect=:dfr
            WHERE id=:id)");
        q.bindValue(":id", c.id);
    }

    q.bindValue(":sc",   SqlBind::nonNullText(c.stationCode));
    q.bindValue(":sn",   SqlBind::nonNullText(c.stationName));
    q.bindValue(":tf",   SqlBind::nonNullText(c.timeFormat));
    q.bindValue(":df",   SqlBind::nonNullText(c.dateFormat));
    q.bindValue(":tz",   SqlBind::nonNullText(c.timezone));
    q.bindValue(":be",   c.buzzerEnable ? 1 : 0);
    q.bindValue(":fa",   SqlBind::nonNullText(c.ftpAddress));
    q.bindValue(":fp",   c.ftpPort);
    q.bindValue(":fu",   SqlBind::nonNullText(c.ftpUsername));
    q.bindValue(":fpw",  SqlBind::nonNullText(c.ftpPassword));
    q.bindValue(":frp",  SqlBind::nonNullText(c.ftpRemotePath));
    q.bindValue(":fpfx", SqlBind::nonNullText(c.filePrefix));
    q.bindValue(":fprot", SqlBind::nonNullText(c.ftpProtocol.isEmpty() ? QStringLiteral("ftp") : c.ftpProtocol));
    q.bindValue(":pi",   c.pollInterval);
    q.bindValue(":mvm",  SqlBind::nonNullText(c.monitorViewMode.isEmpty() ? AppDefaults::monitorViewMode : c.monitorViewMode));
    q.bindValue(":msdi", c.monitorShowDigitalIO ? 1 : 0);
    q.bindValue(":sp",   SqlBind::nonNullText(c.serialPort));
    q.bindValue(":sb",   c.serialBaudrate);
    q.bindValue(":sbs",  c.serialBytesize);
    q.bindValue(":spar", SqlBind::nonNullText(c.serialParity));
    q.bindValue(":ssb",  c.serialStopbits);
    q.bindValue(":sact", c.serverActive ? 1 : 0);
    q.bindValue(":sdt",  SqlBind::nonNullText(c.serverDeviceType));
    q.bindValue(":snm",  SqlBind::nonNullText(c.serverName));
    q.bindValue(":ssi",  c.serverSendInterval);
    q.bindValue(":sst",  SqlBind::nonNullText(c.serverStartTime));
    q.bindValue(":sbf",  SqlBind::nonNullText(c.serverBaseFolder));
    q.bindValue(":stf",  SqlBind::nonNullText(c.serverTimeFolder));
    q.bindValue(":ssf",  SqlBind::nonNullText(c.fileSuffix));
    q.bindValue(":mte",  c.modbusTcpEnabled ? 1 : 0);
    q.bindValue(":mtp",  c.modbusTcpPort);
    q.bindValue(":mtb",  SqlBind::nonNullText(c.modbusTcpBind));
    q.bindValue(":mtui", c.modbusTcpUnitId);
    q.bindValue(":rae",  c.restApiEnabled ? 1 : 0);
    q.bindValue(":rap",  c.restApiPort);
    q.bindValue(":rab",  SqlBind::nonNullText(c.restApiBind));
    q.bindValue(":rat",  SqlBind::nonNullText(c.restApiToken));
    q.bindValue(":cr",   c.configRevision);
    q.bindValue(":ul",   SqlBind::nonNullText(c.uiLocale));
    q.bindValue(":th",   SqlBind::nonNullText(c.theme));
    q.bindValue(":aat",  c.autoAddTransmit ? 1 : 0);
    q.bindValue(":ah",   c.alarmHysteresis);
    q.bindValue(":dfr",  c.doFailSafeOnReconnect ? 1 : 0);

    if (!q.exec()) {
        qWarning() << "AppConfigDao::save error:" << q.lastError().text();
        return false;
    }
    return true;
}

int AppConfigDao::bumpRevision() {
    QSqlQuery q(m_db);
    q.prepare(QStringLiteral("UPDATE app_config SET config_revision = config_revision + 1 "
                             "WHERE config_revision < 2147483647"));
    if (!q.exec() || q.numRowsAffected() != 1) {
        qWarning() << "AppConfigDao::bumpRevision update failed:" << q.lastError().text();
        return -1;
    }
    q.prepare(QStringLiteral("SELECT config_revision FROM app_config LIMIT 1"));
    if (!q.exec() || !q.next()) {
        qWarning() << "AppConfigDao::bumpRevision read failed:" << q.lastError().text();
        return -1;
    }
    return q.value(0).toInt();
}

QString AppConfigDao::generateAndSaveToken() {
    const QString token = generateRestToken();
    QSqlQuery q(m_db);
    q.prepare("UPDATE app_config SET rest_api_token = :t");
    q.bindValue(":t", token);
    if (!q.exec() || q.numRowsAffected() != 1) {
        qWarning() << "AppConfigDao::generateAndSaveToken failed:" << q.lastError().text();
        return {};
    }
    return token;
}
