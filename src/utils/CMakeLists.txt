qt_add_library(utils STATIC
    # system — paths, device identity, logging bootstrap
    system/AppPaths.cpp
    system/AppPaths.h
    system/DeviceId.cpp
    system/DeviceId.h
    system/DeviceLock.cpp
    system/DeviceLock.h
    system/LogSetup.cpp
    system/LogSetup.h
    system/AppDefaults.h
    system/TimezoneOptions.h

    # network
    network/LanIp.cpp
    network/LanIp.h

    # crypto
    crypto/Crypto.cpp
    crypto/Crypto.h

    # security — password KDF (PBKDF2-HMAC-SHA256)
    security/PasswordHasher.cpp
    security/PasswordHasher.h

    # modbus — register codec and sensor formula helpers
    modbus/Formula.cpp
    modbus/Formula.h
    modbus/ModbusCodec.cpp
    modbus/ModbusCodec.h
    modbus/ModbusPortGuard.h

    # provision — QR onboarding payload
    provision/ProvisionQr.cpp
    provision/ProvisionQr.h
    provision/third_party/qrcodegen.cpp
    provision/third_party/qrcodegen.hpp

    # qml helpers
    qml/QmlSingleton.h

    # chart — trending downsampling & axis range (pure, testable)
    chart/Downsampler.cpp
    chart/Downsampler.h
    chart/TrendAxisMath.h

    # calibration — least-squares linear fit (pure, testable)
    calc/CalibrationMath.cpp
    calc/CalibrationMath.h

    # TT10 compliance helpers
    tt10/ReportNaming.cpp
    tt10/ReportNaming.h
    tt10/SensorSymbolCatalog.h
    tt10/Tt10Status.h
)

target_include_directories(utils PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_include_directories(utils PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/provision/third_party
)

find_package(OpenSSL REQUIRED)  # audit C1: AES-256-GCM cho credential FTP

target_link_libraries(utils
    PUBLIC  Qt6::Core Qt6::SerialBus
    PRIVATE Qt6::Network Qt6::Gui Qt6::Sql OpenSSL::Crypto
)
