# Agent instructions — Data Logger (Edge)

## Context

Ứng dụng giám sát cảm biến công nghiệp chạy trên **Raspberry Pi (ARM64, kiosk)**: đọc cảm biến qua **Modbus RTU (RS-485)**, lưu **SQLite (WAL)**, GUI cảm ứng **Qt 6.11 + QML**, xuất báo cáo **TXT** theo **Thông tư 10/2021 — Phụ lục 15 (TT10)** và đồng bộ **FTP**. Edge cũng là **Modbus TCP Server** + **REST API** để Central Logger kết nối.

- Ngôn ngữ tài liệu/comment: **tiếng Việt** (giữ nhất quán với README/CHANGELOG hiện có).
- Thiết bị chạy 24/7, phần cứng bị cắt điện đột ngột ⇒ luôn ưu tiên độ tin cậy.

## Read first

1. [`README.md`](README.md) — stack, build, register map, REST API
2. [`docs/tt10-data-format.md`](docs/tt10-data-format.md) — định dạng file báo cáo (spec chính thức)
3. [`docs/provision-qr-v1.md`](docs/provision-qr-v1.md) — schema QR ghép nối với Central
4. [`CHANGELOG.md`](CHANGELOG.md) — lịch sử thay đổi
5. [`docs/README.md`](docs/README.md) — mục lục tài liệu (plan / walkthrough / spec)

## Tài liệu đang hiệu lực

| Thư mục | Nội dung |
|---|---|
| [`docs/plan/`](docs/plan/) | Plan + TODO đang triển khai (spec công việc, không phải spec hệ thống) |
| [`docs/walkthrough/`](docs/walkthrough/) | Nhật ký thực thi: bằng chứng `file:line`, kết quả test, sai lệch |
| [`docs/ui/`](docs/ui/) | Guideline Material 3 dùng chung với Central |
| [`docs/catalogue/`](docs/catalogue/), [`docs/user-manual/`](docs/user-manual/) | Tài liệu thương mại + hướng dẫn vận hành |

Kế hoạch hiện hành: [`docs/plan/data-quality-and-io-expansion.md`](docs/plan/data-quality-and-io-expansion.md)
(chất lượng dữ liệu → Modbus TCP client → cảm biến phái sinh), tiến độ tại
[`docs/plan/data-quality-todo.md`](docs/plan/data-quality-todo.md), bằng chứng
lỗi tại [`docs/walkthrough/data-quality.md`](docs/walkthrough/data-quality.md).

Plan đã triển khai (tra cứu lịch sử): [`docs/plan/rbac-audit-calibration.md`](docs/plan/rbac-audit-calibration.md).

## Frozen contracts (chia sẻ với central_logger — KHÔNG tự ý đổi)

- **Provision QR**: `central-logger-provision/v1` — [`docs/provision-qr-v1.md`](docs/provision-qr-v1.md); bản central nằm ở `central_logger/docs/contracts/provision-qr-v1.md`.
- **REST `/api/v1/config` + `/api/v1/readings`**: edge là **Source of Truth** cấu hình và ngưỡng cảm biến (xem README mục HTTP REST API). `GET /config` xuất `thresholds_writable: true` cùng `min_threshold`/`max_threshold` (`null` khi chưa đặt) cho cảm biến ANALOG; với DI active xuất thêm `analog_ids`/`parent_id`/`di_type` (additive). `POST /config` nhận envelope v1 (`api_version`, `request_id`, `expected_revision`, `config`) để ghi app-config và/hoặc patch ngưỡng `config.sensors[]` (`sensor_id`, `min_threshold`, `max_threshold`) nguyên tử cùng `config_revision` và audit; không tạo/xóa cảm biến hay sửa các trường khác (`decimals`, scaling, liên kết DI/DO). Giữ tương thích POST phẳng cũ cho app-config (không cho đường phẳng ghi ngưỡng). **Central Logger chỉ GET** — không gửi POST, không ghi Modbus, bỏ qua `thresholds_writable`; **không được** xóa/vô hiệu hóa POST khi chưa có duyệt riêng vì client khác vẫn dùng.
- **Modbus TCP register map v2** (HR 0..10+i*8; `kMapVersion = 2`): README mục Modbus TCP Server; bản central: `central_logger/docs/contracts/modbus-map-v2.md`. Cờ chất lượng `+1` (bit0 valid, bit1 alarm, bit2 stale) **độc lập** với mã TT10 ở `+4`; `0xFFFF` ở `+4` = không có dữ liệu. Không được biến "không đọc được" thành `02`, và không biến cảnh báo ngưỡng thành lỗi thiết bị.

> Repo này **không** có thư mục `docs/contracts/` — bản gốc của mọi contract nằm ở
> `central_logger/docs/contracts/`. Khi sửa contract: sửa cả hai repo và ghi vào
> `docs/walkthrough/`.

Thay đổi bất kỳ contract nào cần **sự đồng ý rõ ràng của user** và update tài liệu cả 2 repo.

## Shared UI kit (`shared/logger-ui-kit` — submodule)

- Token M3 + component generic nằm trong **`LoggerKit.Theme` / `LoggerKit.Components`**
  (git submodule, static QML modules). **Cấm** copy/duplicate component về local.
- App chỉ giữ component đặc thù edge trong `DataLogger.Components` (AppSideBar,
  MainHeaderChrome, *TaskBar, MessagePopup, sensor/*). `SensorValueCard`,
  `ThemedTabButton` và `IoColors` dùng từ kit.
- Legacy singleton `Theme.*` đã **xóa** — dùng `AppColors.*` / `AppTheme.*` từ kit.
- Kiosk: bind 1 lần trong `Main.qml`: `ThemeMode.mode = "dark"`, `ThemeMode.touch = true`.
- Đổi API của kit ⇒ update cả data-logger và central_logger (commit kit trước, bump submodule pointer sau).
- UI guideline: [`docs/ui/material3-component-guidelines.md`](docs/ui/material3-component-guidelines.md).

## Build

```bash
# Qt 6.11 (Online Installer), gcc-15; override QT_DIR nếu cần
./build.sh Release          # hoặc ./build.sh Debug
./build-release/bin/DataLogger
```

CI/`cmake` thủ công: `cmake -B build -DCMAKE_BUILD_TYPE=Debug && cmake --build build`.
Target Qt: Core, Gui, Qml, Quick, QuickControls2, Sql, SerialBus, **HttpServer**, Graphs, Network (`find_package(Qt6 6.11 REQUIRED COMPONENTS ...)`).

## Test

```bash
cmake --build build-release --target tt10_test && (cd build-release && ctest --output-on-failure)
```

- Test hiện có **29** mục CTest (WIP đã bỏ `locale_options_test`; xem
  [`tests/CMakeLists.txt`](tests/CMakeLists.txt)); liên quan
  trực tiếp tới chất lượng dữ liệu: `modbus_tcp_status_test`, `monitor_retry_test`,
  `codec_formula_test`, `integration_modbus_test` (tự skip khi thiếu simulator).
- Viết test mới dùng **Qt Test + CTest** (`tests/CMakeLists.txt` mẫu), target link `utils` + `datalogger_core`.
- Code thuần logic (codec, formula, naming, DAO, quality) **bắt buộc kèm test** khi sửa.
- Simulator: `../modbus-simulator` hiện **chỉ RTU** (`modbus_rtu_simulator.py` + socat pty).
  Test TCP cần `modbus_tcp_simulator.py` (Phase 0.2 của plan hiện hành).

## Kiến trúc

### Layers (CMake, chỉ phụ thuộc xuôi)

```
utils → data → network → core → components → app
```

- `src/utils/` — tiện ích không phụ thuộc lớp trên (AppPaths, Crypto, Formula, ModbusCodec, LanIp, ProvisionQr, LogSetup, DeviceId/DeviceLock, ReportNaming)
- `src/data/` — `Database` (schema + migration + pragmas) + DAO (`SensorDao`, `SensorDataDao`, `ReportLogDao`, `AppConfigDao`) + models
- `src/network/` — `ModbusWorker` (RTU polling, QThread), `ModbusTcpServerService`, `RestApiService`, workers (`DatabaseWorker` batch insert, `FtpWorker`, `TesterWorker`)
- `src/core/` — Controllers/ViewModels cho QML (`MonitorController`, `ReportController`, `SettingsController`, `TesterController`, history/)
- `shared/logger-ui-kit`, `src/components/` — QML Material 3; `src/app/` — entry + QML shell

> **Hiện trạng transport:** chỉ có **Modbus RTU client** (`QModbusRtuSerialClient`,
> `ModbusWorker.h`) — **không** có `QModbusTcpClient` trong `src/`. "Modbus TCP" trong
> repo chỉ là **server** phục vụ Central. Thêm TCP client là Phase 2 của
> `docs/plan/data-quality-and-io-expansion.md`.

### Quy tắc

1. **MVVM**: business logic ở C++ Controller/Worker — **không** để logic nghiệp vụ trong QML hay `.js`.
2. **Threading**: Modbus RTU, DB batch, FTP, Tester chạy trên QThread riêng (`moveToThread` + `QThread::finished→deleteLater`). Cross-thread chỉ qua signal/slot (mặc nhiên queued). **Không** blocking I/O trên UI thread.
3. **SQLite**: mọi truy cập qua `Database::openConnection`/`ScopedDbConnection` (RAII, đặt tên connection theo thread) và DAO — không mở `QSqlDatabase` trực tiếp ở nơi khác. Schema thay đổi ⇒ **migration idempotent** trong `Database::migrate` (kiểm tra `PRAGMA table_info` trước khi ALTER).
4. **QML module**: `qt_add_qml_module`, register type bằng `QML_ELEMENT`/`QML_SINGLETON`; singleton helper: `src/utils/qml/QmlSingleton.h`.
5. **Prepared statements + bind value** cho mọi query — không ghép string SQL.
6. **Secret**: token REST tự sinh, **không** log token/password FTP, không hardcode secret. (Lưu ý: `Crypto` hiện là obfuscation Base64, không phải encryption — xem audit report ở thư mục cha.)

## Edge-specific rules

- Mọi chờ I/O (`QEventLoop`, `BlockingQueuedConnection`, `waitForFinished`) **phải có timeout**; không xóa `QThread` khi `wait()` timeout.
- Batch insert sensor_data luôn trong transaction; flush định kỳ qua `DatabaseWorker`.
- Báo cáo TT10: tên file/remote path theo `docs/tt10-data-format.md`; chỉ gửi ANALOG active có `transmit_enabled`; ký hiệu cảm biến theo Bảng 34 (`SensorSymbolCatalog.h`).
- Kiosk/Pi: thay đổi liên quan display/service ⇒ tham khảo `packaging/` (CPack deb, systemd, polkit) trong `cmake/CPackOptions.cmake` và `docs/raspberry-pi-waveshare-display.md`.

## Chất lượng dữ liệu (bắt buộc — xem `docs/walkthrough/data-quality.md`)

Đây là lớp lỗi nghiêm trọng nhất của repo: một cảm biến chết vẫn báo `00 Đang đo`
vô thời hạn, và số đo cũ đi thẳng vào báo cáo TT10.

1. **Không giữ số cũ khi không có dữ liệu.** Không đọc được ⇒ hiển thị `—`, phát
   trạng thái stale. Không bao giờ để giá trị lần cuối tiếp tục được coi là hợp lệ.
2. **Stale theo lần đọc tốt cuối** (`now - lastGoodReadAt > staleAfterMs`), **không**
   theo "giá trị không đổi". Nồng độ khí ổn định là dấu hiệu tốt, không phải mất dữ liệu.
3. **Không bịa trạng thái TT10.** Mất kết nối/timeout **không phải** `"02"` — `"02"`
   nghĩa là thiết bị báo lỗi. Mất liên lạc = không có dữ liệu (`0xFFFF` / rỗng).
4. **Không nuốt NaN thành `0.0`.** `0.0` là một giá trị đo hợp lệ; gán nó cho NaN là
   bịa số liệu. NaN phải đi xuyên suốt thành `InvalidData`.
5. **Lỗi phải gắn với `sensorId`.** `emit modbusError(QString)` là chưa đủ — mọi nhánh
   lỗi của `ModbusWorker` phải phát chất lượng theo từng cảm biến.
6. **Một slave không trả lời không phải lý do reset cả bus.** `resetConnectionAfterHang()`
   chỉ dành cho lỗi tầng transport (client null, connect fail).
7. **Cảm biến phái sinh: fail toàn kênh.** Thiếu 1 số hạng ⇒ cả kênh stale, **không**
   xuất giá trị. Cộng thiếu một nửa NOx nguy hiểm hơn không xuất gì. Chỉ tổng tuyến
   tính `Σ(gain × value)` — không biểu thức tự do.

Mọi thay đổi ở lớp này **bắt buộc kèm test** (`quality_test`, `sensor_failure_test`).

## CMake

- `cmake_minimum_required(3.16)`, `qt_standard_project_setup(REQUIRES 6.11)`, `QTP0004 NEW`, C++20, `CMAKE_AUTOMOC`/`CMAKE_AUTORCC` ON.
- Thêm lớp C++ mới ⇒ thêm file vào `CMakeLists.txt` của layer tương ứng; thêm thư viện mới phải respect thứ tự layers.
- Version: sửa `project(... VERSION)` trong `CMakeLists.txt` gốc (release sync bởi `sync_cmake_version.py`).
