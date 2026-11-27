qt_add_library(data STATIC
    db/Database.cpp
    db/Database.h
    db/SqlBind.h
    db/TimeCodec.h
    models/AppConfig.h
    models/Sensor.h
    models/SensorData.h
    models/AnalogDigitalLink.h
    models/ReportLog.h
    models/UserAccount.h
    models/AuditLogEntry.h
    models/CalibrationSession.h
    repositories/AppConfigDao.cpp
    repositories/AppConfigDao.h
    repositories/SensorDao.cpp
    repositories/SensorDao.h
    repositories/SensorDataDao.cpp
    repositories/SensorDataDao.h
    repositories/ReportLogDao.cpp
    repositories/ReportLogDao.h
    repositories/UserAccountDao.cpp
    repositories/UserAccountDao.h
    repositories/AuditLogDao.cpp
    repositories/AuditLogDao.h
    repositories/CalibrationDao.cpp
    repositories/CalibrationDao.h
)

target_include_directories(data PUBLIC ${CMAKE_SOURCE_DIR}/src)

target_link_libraries(data PUBLIC Qt6::Core Qt6::Sql utils)
