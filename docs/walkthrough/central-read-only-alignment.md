# Walkthrough — Đồng bộ Data Logger với Central chỉ đọc

> Plan: [central-read-only-alignment.md](../plan/central-read-only-alignment.md) ·
> TODO: [central-read-only-alignment-todo.md](../plan/central-read-only-alignment-todo.md)
>
> Trạng thái (2026-11-27): **Phase 1–6 hoàn tất** — build RC=0, 29/29 CTest
> PASS trên Raspberry Pi 4 ARM64. Không chạy app trên Pi — chỉ build và test
> offscreen. Còn nghiệm thu phần cứng H1–H5.

## 1. Phương pháp

- Đọc `AGENTS.md`, `README.md`, `CHANGELOG.md`, `docs/README.md`, toàn bộ
  `docs/plan/` + `docs/walkthrough/`, contract và plan của `central_logger`
  (`HANDOFF.md`, `docs/plan/central-read-only.md`, `docs/contracts/`).
- Đối chiếu chéo với `central_logger` commit `e6b0fcc` (git show, parser REST,
  fixture read-only) để biết Central thực sự đọc gì.
- Rà soát read-only `src/`, `tests/`, `docs/` bằng `grep`/`sed`; **không** sửa
  file mã nguồn nào trong đợt này.
- Build kiểm chứng trên **bản sao** `/tmp/opencode`, không ghi vào
  `build/`, `build-debug/`, `build-release/` của repo.

## 2. Baseline git (Phase 0)

| Mục | Giá trị |
|---|---|
| Branch / HEAD | `main` / `5d91023` |
| Thay đổi chưa commit | **101 mục**: 3 staged · 76 modified · 10 deleted · 12 untracked |
| Diff tracked | 86 file, +1749 / −1964 |
| Staged | xoá `.qtcreator/CMakeLists.txt.user`, `config/secret.key`; rename `plan.md` → `docs/plan/rbac-audit-calibration.md` |
| Submodule kit | `1cc2f59` (chưa bump theo commit) |
| Stash | không có |

Không chạy `stash`, `checkout`, `reset` hay `clean`. Mọi thay đổi của đợt này
sẽ nằm trên đầu working tree hiện tại.

## 3. Kiểm chứng build

### 3.1 Working tree hiện tại — configure fail

Lệnh (bản sao `/tmp/opencode/dl-probe`, `CMAKE_PREFIX_PATH` Qt 6.11.1, g++-15):

```
CMake Error at tests/CMakeLists.txt:151 (add_executable):
  Cannot find source file: locale_options_test.cpp
CMake Error at src/core/CMakeLists.txt:3 (qt_add_qml_module):
  Cannot find source file: AppDefaults.cpp
```

Nguyên nhân: WIP đã xoá `tests/locale_options_test.cpp`, `src/core/AppDefaults.{h,cpp}`
và thêm `src/core/AppDefaultsQml.{h,cpp}` nhưng chưa cập nhật CMake.

### 3.2 Bản sao đã vá 3 lỗi configure — build fail ở lớp core

Vá tạm **chỉ trong bản sao** (`tests/CMakeLists.txt`, `src/core/CMakeLists.txt`,
include trong `src/app/main.cpp`) để xem hết lỗi:

```
src/network/modbus/ModbusRtuHelper.cpp:19,20,21,24,26:
  cannot convert 'const QString'/'int'/'QSerialPort::Parity' to 'const QVariant&'
src/core/MonitorController.cpp:275:
  'recordsSaved' is not a member of 'DatabaseWorker'
src/core/TesterController.cpp:32:
  'readCompleted' is not a member of 'TesterWorker'
src/core/TesterController.cpp:36:
  'scanResultEmitted' is not a member of 'TesterWorker'
src/core/SensorListModel.cpp:101,128,198,315:
  'const struct Sensor' has no member named 'diType'
```

Đối chiếu nguyên nhân trong diff WIP:

- `src/data/models/Sensor.h` đã bỏ `diType` và `createdAt`.
- `DatabaseWorker.h` đã bỏ signal `recordsSaved`.
- `TesterWorker.h` chỉ còn `connectionResult`, `writeCompleted`,
  `scanResultByAddress`, `scanProgressUpdated`, `scanFinished`, `messageSent`.
- `ModbusRtuHelper.cpp` thiếu include `QVariant` nên không chọn được overload
  `setConnectionParameter(ConnectionParameter, const QVariant&)`.

Đây là **nhóm lỗi build WIP không liên quan hợp đồng Central** (5 lỗi đầu tiên,
phát sinh thêm khi build đủ target test) ⇒ xếp vào Phase 1 (nhóm riêng), không
trộn với thay đổi alignment. Danh sách đầy đủ 15 mục ở §6.1.

### 3.3 Baseline HEAD sạch — test chuẩn

Bản `git archive HEAD` + copy submodule kit, configure bằng Qt 6.11.1/g++-15:

```
Built target rest_config_test
QT_QPA_PLATFORM=offscreen ./tests/rest_config_test
Totals: 5 passed, 0 failed, 0 skipped, 0 blacklisted, 93ms
```

Đây là mốc đối chứng: hành vi REST hiện tại (GET + POST + audit + rollback)
đang đúng; mọi thay đổi Phase 2–3 phải giữ 5/5 này và bổ sung slot mới.

## 4. Kết quả rà soát theo khu vực

Chi tiết đầy đủ ở [plan §2](../plan/central-read-only-alignment.md#2-kết-quả-rà-soát-tóm-tắt).
Các kết luận chính:

1. **Không có logic/QML/test nào giả định Central sẽ POST.** Toàn bộ `grep`
   `central|thresholds_writable|expected_revision|POST /api/v1/config` chỉ trỏ
   tới: `RestConfigUpdater` (server), `RestApiService` (route), `main.cpp`
   (reload sau khi chính edge apply), test REST, và tài liệu.
2. **`GET /api/v1/config` đã đủ cho Central chỉ đọc**: `revision`,
   `station_code/name`, `modbus_tcp_unit_id` (lồng + phẳng), catalog, ngưỡng
   số/`null`. Không có `rest_api_token` trong snapshot
   (`RestConfigUpdater.cpp:222-260`).
3. **`POST /api/v1/config` đang hoạt động đúng** (envelope v1, optimistic
   locking, patch ngưỡng, audit `RemoteDevice`, rollback). Giữ nguyên.
4. **Gap duy nhất của luồng chỉ đọc**: snapshot không xuất `analog_ids` /
   `parent_id` / `di_type` cho DI, trong khi Central đã đọc các khoá này
   (`central_logger/src/network/rest/RestConfigParser.h:93-117`). Hệ quả: nhãn
   attach-DI và mã TT10 ghép từ DI bị mất khi nguồn là data-logger.
5. **Cấu hình trực tiếp tại edge độc lập**: nhập ngưỡng trong
   `SensorScalingTab.qml`, ghi DB qua `SensorListModel`, alarm + hysteresis +
   relay trong `ModbusWorker`; không có cờ "remote-only" nào chặn.
6. **Tài liệu lỗi thời** (không phải code):
   - `README.md:157-190` chưa nêu Central chỉ đọc.
   - `docs/user-manual/build_manual.py:246` nói "POST chỉ cập nhật app-config,
     không sửa trường cảm biến" — sai với code hiện tại (đã patch ngưỡng).
   - `:238` và catalogue/datasheet còn "register map v1".
   - `SettingsConnectionTab.qml:351` comment "Remote Config cho Central App".
   - `RestConfigUpdater.h:6-8` comment "Ghi cấu hình từ thiết bị Central".

## 5. Quyết định đã chốt với user (2026-11-24)

| Chủ đề | Quyết định |
|---|---|
| Build | Vá nhóm lỗi build WIP **trong repo** (Phase 1), tách nhóm thay đổi |
| PDF | Regenerate cả catalogue, datasheet, hướng dẫn sau khi sửa nguồn |
| Field DI | **Duyệt bổ sung** `analog_ids` / `parent_id` / `di_type` (additive) |
| POST / token / schema / map | Không đổi |
| Quyền chỉ đọc phía server | Ngoài phạm vi, cần duyệt riêng |

## 6. Triển khai (2026-11-27)

### 6.1 Nhóm vá build WIP (không thuộc hợp đồng Central)

| File | Thay đổi |
|---|---|
| `src/app/main.cpp:34` | include `core/AppDefaultsQml.h` (header cũ đã xóa) |
| `src/core/CMakeLists.txt:8-9` | sources `AppDefaultsQml.cpp/.h` |
| `tests/CMakeLists.txt` | gỡ target `locale_options_test` (file đã xóa) |
| `src/core/SensorListModel.{h,cpp}` | bỏ `DiTypeRole`, `m["diType"]`, `s.diType`, audit `diType` — WIP đã chuyển sang `analog_digital_link` |
| `src/core/MonitorController.{h,cpp}` | bỏ connect `DatabaseWorker::recordsSaved`; bỏ slot/signal `recordsCommitted` (QML không dùng) |
| `src/core/TesterController.cpp:29-36` | bỏ connect `readCompleted` / `scanResultEmitted` đã gỡ khỏi worker |
| `src/network/modbus/ModbusRtuHelper.cpp` | thêm `#include <QVariant>` cho overload `setConnectionParameter` |
| `tests/timezone_options_test.cpp` | helper `indexOfIana` thay `TimezoneOptions::indexOf` đã bỏ |
| `tests/auth_data_test.cpp` | thêm `<QSqlError>`; `UserAccountDao::update` → `updateDetails` |
| `tests/calibration_dao_test.cpp` | `countForSensor` → `recentSessions().size()`; bỏ test xóa phiên vì WIP đã bỏ `removeSession` |
| `tests/tt10_test.cpp` | thêm include `data/models/AppConfig.h` |
| `tests/auth_service_test.cpp` | `setUserActive`/`setUserRole` → `updateUser` |
| `tests/calibration_test.cpp` | `countForSensor` → `recentSessions().size()` |
| `src/app/main.cpp` | icon resource thay `AppPaths::appIconPath`; `FtpWorker::heartbeat` thay `workerHeartbeat` |

Các API worker/DAO bị WIP gỡ nhưng controller vẫn còn đường gọi chuỗi
(`read_single`, `writeCoil`, `scanSlaves(int,int)`) **không** được QML gọi; giữ
nguyên để không mở rộng phạm vi, ghi nhận ở đây để xử lý cùng WIP.

### 6.2 Nhóm alignment

- `src/network/rest/RestConfigUpdater.cpp:215-231` — load `SensorDao::loadAllLinks()`
  trong cùng transaction snapshot; lọc analog active, gom link theo DI.
- `src/network/rest/RestConfigUpdater.cpp:266-286` — DI active nhận
  `analog_ids` (mảng, thứ tự link, đã dedupe), `parent_id` (phần tử đầu) và
  `di_type` (link khớp parent, chỉ khi mã không rỗng). ANALOG/DO giữ nguyên.
- `src/network/rest/RestConfigUpdater.h:7-9` — comment mô tả Central chỉ đọc,
  POST giữ cho client khác.
- `src/app/qml/views/SettingsConnectionTab.qml:351` — bỏ nhãn "Remote Config".
- `README.md` — thêm đoạn Central chỉ đọc + JSON mẫu DI.
- `AGENTS.md` *Frozen contracts* — Central chỉ GET, không xóa POST, field DI additive.
- `central_logger/docs/contracts/rest-config-contract-v1.md` — mục field DI
  (additive, fallback khi vắng khóa).

### 6.3 Test khoá hợp đồng

- `tests/rest_config_test.cpp:635` `httpGetSnapshotIsSufficientForReadOnlyClient`:
  station/unit ID (lồng + phẳng), catalog, ngưỡng số/`null`, DI không ngưỡng,
  `analog_ids`/`parent_id`/`di_type`, analog inactive bị lọc, DI chưa gắn rỗng,
  DO không có field DI, không lộ token/FTP secret.
- `tests/rest_config_test.cpp:753` `readOnlyClientDoesNotMutateDevice`: GET hai
  lần → revision và `audit_log` không đổi, không phát `configApplied`.
- 8 slot cũ giữ nguyên kỳ vọng POST/flat/envelope/409/422/rollback.

### 6.4 Tài liệu và PDF

- `docs/user-manual/build_manual.py:238,246` — map v2 + mô tả POST đúng; regenerate
  `huong-dan-su-dung.html` (20 trang) và PDF.
- `docs/catalogue/catalogue.html:260,284`, `datasheet.html:103,138` — map v2 +
  POST/GET đúng; regenerate 2 PDF.
- `docs/README.md` — mục công việc đang triển khai; `CHANGELOG.md` — entry Unreleased.

## 7. Build và test trên Raspberry Pi 4

Môi trường: `aarch64`, 4 core, Qt **6.11.1** tại `/home/pi/Qt/6.11.1/gcc_arm64`,
g++ 14.2.0 (Debian), CMake/Ninja hệ thống. Bản sao build:
`/home/pi/data-logger-build` (rsync từ working tree, không có `.git`).

```bash
cmake -B build-arm64 -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ \
  -DCMAKE_PREFIX_PATH=/home/pi/Qt/6.11.1/gcc_arm64
cmake --build build-arm64 --parallel 4
```

Không chạy `DataLogger` trên Pi (theo yêu cầu); test nếu chạy sẽ dùng
`QT_QPA_PLATFORM=offscreen`.

Kết quả (2026-11-27):

```text
BUILD_RC=0
[100%] Built target rest_config_test
[100%] Built target calibration_test
[100%] Linking CXX executable ../../bin/DataLogger
```

- `rest_config_test`: **12 passed, 0 failed** (8 slot cũ + 2 slot mới + init/cleanup).
- Nhóm test liên quan (11 mục): **11/11 PASS**.
- Full CTest: **29/29 PASS**, tổng 287.85 s (auth_service 134.7 s, audit 97.8 s,
  calibration 22.7 s, rest_config 8.3 s).
- Không chạy `DataLogger`; test chạy `QT_QPA_PLATFORM=offscreen`.

Các lỗi build WIP phát sinh thêm trong quá trình build (đã vá, xem §6.1):
`TimezoneOptions::indexOf`, `UserAccountDao::update`, `CalibrationDao::countForSensor`/
`removeSession`, thiếu `<QSqlError>`, `tt10_test` thiếu `AppConfig.h`,
`AppPaths::appIconPath`, `FtpWorker::workerHeartbeat`, `AuthService::setUserActive`/
`setUserRole`.

## 8. Bước tiếp theo

1. Nghiệm thu phần cứng H1–H5 trong TODO (relay, TT10, Central Reload,
   không có POST/FC05/06/15/16 từ Central).
2. Khi phát hành: bump submodule kit/version và commit theo quy ước repo.

## 9. Ghi chú

- Mọi kiểm chứng build dùng bản sao `/tmp/opencode` (laptop x86) hoặc
  `/home/pi/data-logger-build` (Pi ARM64); không ghi `build-*` của repo.
- Bản sao chẩn đoán trên laptop: `/tmp/opencode/dl-probe`, `/tmp/opencode/dlc`,
  `/tmp/opencode/dl-head` (baseline HEAD, `rest_config_test` 5/5).
- Không đọc/in token, không kết nối thiết bị thật trong đợt này.

## 10. Hậu kiểm hai commit đã đẩy (`25fa27e..00bf751`, 2026-12-02)

- `RestConfigUpdater::buildConfigSnapshot` chuyển sang đọc `app_config` không
  ghi bù. `SensorDao` báo lỗi đọc catalog/link cho snapshot để trả HTTP 500,
  không báo thành công với một catalog giả rỗng. Test REST cover legacy,
  cấu hình chưa khởi tạo, lỗi SQL và phục hồi.
- `ModbusReplyAwaiter::complete` ngắt `finished` cũ trước khi gọi callback
  và nhận cả reply đã hoàn tất. `TesterWorker::doStopScan` báo hoàn tất đúng
  một lần và bỏ bước quét đã hủy. Test dùng reply giả lập và PTY, không dùng
  cổng RS-485 thật. Các lời gọi Tester tới API worker đã xóa cũng được gỡ.
- `MonitorController` đánh dấu `/readings` không hợp lệ khi dừng polling
  (cả runtime và shutdown). `MonitorModel` hiển thị `—` và bỏ badge cũ. Đổi
  `tt10_test` sang Qt Test để kiểm tra thực sự chạy ở Release.
- Kiểm chứng trên Pi 4 `aarch64`, Qt 6.11.1 + g++ 14.2, bản Release:
  full build `BUILD_RC=0`; CTest offscreen **30/30 mục thành công, 0 lỗi**
  (143,27 s). Các ca REST mới, timeout/stop scan qua PTY, dừng Monitor
  runtime/shutdown và ba ca TT10 đều thực sự chạy và pass.
  `integration_modbus_test` được CTest tính pass nhưng Qt Test báo
  `QSKIP` do thiếu `modbus_rtu_simulator.py`; chưa nghiệm thu thiết bị thật.
  Không chạy `DataLogger`, không cài đặt hay deploy.
- Lượt đầu chỉ lỗi ở fixture `monitor_retry_test`: connection SQLite theo
  thread còn trỏ vào DB tạm của ca trước. Đã dọn cả các tên connection giữa
  các ca (`tests/monitor_retry_test.cpp:58`), biên dịch lại và chạy full suite.
  Log build: `/home/pi/dl-review-20261202.ibe5o0/build.log`;
  log suite cuối: `/home/pi/dl-review-verified-20261202.uNwu48/ctest.log`.
- Chưa thay chính sách chất lượng theo từng cảm biến hoặc quy tắc TT10 khi
  thiếu mẫu; xem [TODO chất lượng dữ liệu](../plan/data-quality-todo.md).
  V1 vẫn chỉ có một `di_type` cho mỗi DI; nếu từng link có mã khác nhau,
  Central có thể ghép nhãn attach-DI sai. Mã TT10 live của ANALOG vẫn đọc
  từ thanh ghi riêng Modbus map v2. Không đổi wire contract.
