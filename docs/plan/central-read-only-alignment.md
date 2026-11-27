# Plan — Đồng bộ Data Logger với quyết định "Central chỉ đọc"

> Trạng thái: **hoàn tất Phase 1–6** (2026-11-27) — build + 29/29 CTest trên
> Raspberry Pi 4 ARM64; còn nghiệm thu phần cứng H1–H5. Theo dõi tiến độ tại
> [TODO](central-read-only-alignment-todo.md); nhật ký thực thi và bằng chứng
> `file:line` tại [walkthrough](../walkthrough/central-read-only-alignment.md).
>
> Bối cảnh: `central_logger` commit `e6b0fcc` — Central chỉ `GET /api/v1/config`,
> live bằng Modbus FC03/FC02/FC01, Save chỉ ghi cài đặt theo dõi của Central.
>
> Contract gốc vẫn nằm ở `central_logger/docs/contracts/`. Thay đổi wire contract
> (duy nhất: bổ sung field DI **additive** cho `GET /config`) phải sửa cả hai repo.

## 1. Quyết định áp dụng

- Central **không** gửi lệnh thay đổi cấu hình, không điều khiển thiết bị, không
  `POST /api/v1/config`, không ghi Modbus — kể cả khi edge trả `thresholds_writable: true`.
- Data Logger là **nguồn sự thật** cho cấu hình đo, ngưỡng cảnh báo và điều khiển relay.
  Người vận hành cấu hình trực tiếp trên màn hình kiosk như cũ.
- Data Logger **giữ nguyên** `POST /api/v1/config`, token, phân quyền, schema DB và
  Modbus map v1/v2. Các client khác có thể còn phụ thuộc đường ghi.
- Không triển khai "chỉ đọc phía server" (403 cho POST) trong đợt này; nếu cần,
  phải được duyệt riêng và thiết kế như contract mới.
- Bổ sung field DI cho `GET /config` đã được duyệt: `analog_ids`, `parent_id`,
  `di_type` — additive, không phá client cũ.

## 2. Kết quả rà soát (tóm tắt)

Rà soát read-only toàn bộ `src/`, `tests/`, `docs/`. Kết luận: **không có logic,
UI hay test nào giả định Central sẽ POST**; chỉ có comment và tài liệu lỗi thời.

| Khu vực | Bằng chứng | Kết luận |
|---|---|---|
| `GET /api/v1/config` | `src/network/rest/RestConfigUpdater.cpp:203-264` — `revision` (:254), `thresholds_writable: true` (:255), `config{}` lồng + khoá phẳng (:256-259), `min/max_threshold` số hoặc `null` (:245-248), catalog `sensor_id`/`sensor_type`/`name`/`unit`/`active`/`decimals`/`register_address`/`slave_id` | Đủ cho Central chỉ đọc. Không sửa phần đang có. |
| `POST /api/v1/config` | `src/network/rest/RestApiService.cpp:198-247`, `RestConfigUpdater.cpp:266+`, audit `settings.remote_save` / `sensor.remote_thresholds` (`:441`, `:458`) | Giữ nguyên cho client khác. |
| `thresholds_writable` | `RestConfigUpdater.cpp:255` | Giữ `true`; Central bỏ qua cờ theo contract mới. |
| Token / rate-limit / quyền | `RestApiService.cpp` `guardRequest`, `checkRateLimit` | Không đụng. |
| Schema / migration | `src/data/db/Database.cpp` | Không đụng. |
| Modbus TCP map | `src/network/modbus/ModbusTcpServerService.cpp:40-95` (`kMapVersion = 2`) | Không đụng. Edge phát v2; Central mới đọc cả v1/v2, Central cũ chỉ đọc v1 sẽ từ chối v2 (đã ghi ở `README.md:138-141`). |
| Cấu hình ngưỡng trực tiếp tại edge | `src/components/sensor/SensorScalingTab.qml:38-41`, `src/core/SensorListModel.cpp:190-193`, `ModbusWorker.cpp:304-330` | Hoạt động độc lập với Central; không bị chặn bởi quyết định chỉ đọc. |
| Relay DO + hysteresis | `ModbusWorker.cpp:372-430`, `alarm_hysteresis_test.cpp` | Không đổi hành vi. |
| Field DI cho Central | `RestConfigUpdater.cpp:233-250` **không** xuất `parent_id`/`di_type`/`analog_ids`; Central đã đọc sẵn (`central_logger/src/network/rest/RestConfigParser.h:93-117`) | Gap thật của luồng chỉ đọc ⇒ bổ sung ở Phase 2. |
| Comment/QML | `SettingsConnectionTab.qml:351` ("Remote Config cho Central App") | Sửa chữ. |
| Comment/C++ | `RestConfigUpdater.h:6-8` ("Ghi cấu hình từ thiết bị Central") | Sửa chữ. |
| README | `README.md:157-190` chưa nêu Central chỉ đọc | Bổ sung. |
| AGENTS frozen contracts | `AGENTS.md:34-39` chưa có ràng buộc chỉ đọc | Bổ sung. |
| Hướng dẫn sử dụng | `docs/user-manual/build_manual.py:238` ("register map v1"), `:246` (mô tả POST sai so với code: POST đã patch được ngưỡng) | Sửa nguồn + regenerate. |
| Catalogue/datasheet | `docs/catalogue/catalogue.html:260,284`, `datasheet.html:103,138` (map v1; POST chỉ app-config) | Sửa nguồn + regenerate PDF. |
| Provision QR | `docs/provision-qr-v1.md` | Không giả định ghi ⇒ để nguyên. |

## 3. Phạm vi

**Trong phạm vi**

1. Vá các lỗi build đang có trong working tree (WIP không liên quan hợp đồng) để
   chạy được toàn bộ test — tách thành nhóm thay đổi riêng, ghi rõ trong walkthrough.
2. Bổ sung `analog_ids` / `parent_id` / `di_type` cho cảm biến **DI** trong
   `GET /api/v1/config` (additive, trong cùng snapshot transaction).
3. Test khoá hợp đồng đọc: snapshot đủ trường và GET không gây ghi.
4. Đồng bộ comment, README, hướng dẫn, catalogue; regenerate HTML/PDF.
5. Plan + TODO + walkthrough theo quy ước repo; cập nhật mục lục `docs/README.md`
   và `CHANGELOG.md`.

**Ngoài phạm vi (không tự đổi)**

- `POST /api/v1/config` (envelope + POST phẳng), mã lỗi 409/422, audit remote.
- Token REST, rate-limit, RBAC kiosk, QR provisioning.
- Schema SQLite, migration, Modbus map v1/v2, công thức scaling, hysteresis.
- Quyền chỉ đọc phía server (chặn POST) — cần duyệt riêng.
- Adapter OSG và repo `central_logger` (chỉ sửa duy nhất tài liệu contract khi
  Phase 2 hoàn tất).

## 4. Các phase

### Phase 0 — Baseline và bảo vệ WIP

- Chụp `git rev-parse HEAD`, `git status --porcelain`, `git diff --stat` trước khi sửa.
- Không `stash`, không `checkout`, không `reset` bất kỳ file nào thuộc WIP.
- Baseline đối chứng: bản `git archive HEAD` build riêng, chạy `rest_config_test`
  để biết hành vi chuẩn trước khi sửa.

### Phase 1 — Vá lỗi build WIP (nhóm riêng)

| # | File | Sửa |
|---|---|---|
| 1.1 | `src/app/main.cpp:34` | `#include "core/AppDefaultsQml.h"` thay header đã xoá |
| 1.2 | `src/core/CMakeLists.txt:8-9` | sources `AppDefaultsQml.cpp/.h` |
| 1.3 | `tests/CMakeLists.txt:150-158` | gỡ block `locale_options_test` (file đã xoá) |
| 1.4 | `src/core/SensorListModel.cpp:101,128,198,315` | bỏ vết `Sensor::diType` (WIP đã chuyển sang `analog_digital_link`) |
| 1.5 | `src/core/MonitorController.cpp:275` | bỏ connect `DatabaseWorker::recordsSaved` đã gỡ (kiểm tra QML dùng `recordsCommitted` trước) |
| 1.6 | `src/core/TesterController.cpp:32,36` | bỏ connect `readCompleted` / `scanResultEmitted` đã gỡ (hoặc rewire nếu có signal thay thế) |
| 1.7 | `src/network/modbus/ModbusRtuHelper.cpp:19-26` | thêm `#include <QVariant>` |
| 1.8 | `tests/timezone_options_test.cpp:23-31` | thay `TimezoneOptions::indexOf` (WIP đã bỏ) bằng helper tra cứu cục bộ |
| 1.9 | `tests/auth_data_test.cpp:87,143` | thêm `<QSqlError>`; `UserAccountDao::update` → `updateDetails` |
| 1.10 | `tests/calibration_dao_test.cpp` | `countForSensor` → `recentSessions().size()`; bỏ test `deleteSessionCascadesPoints` (WIP đã bỏ `removeSession`) |
| 1.11 | `tests/tt10_test.cpp:1-5` | thêm include `data/models/AppConfig.h` (không còn include gián tiếp) |
| 1.12 | `src/app/main.cpp:160` | thay `AppPaths::appIconPath` (đã bỏ) bằng kiểm tra resource cạnh binary |
| 1.13 | `src/app/main.cpp:219` | `FtpWorker::workerHeartbeat` → `FtpWorker::heartbeat` |
| 1.14 | `tests/auth_service_test.cpp:319-373` | `setUserActive`/`setUserRole` (đã bỏ) → `updateUser` |
| 1.15 | `tests/calibration_test.cpp:77` | `countForSensor` (đã bỏ) → `recentSessions().size()` |

Mốc đạt: configure + full build `DataLogger` và 29 target CTest (WIP đã bỏ
`locale_options_test`) thành công.

### Phase 2 — Field DI cho `GET /api/v1/config` (additive)

- Trong `RestConfigUpdater::buildConfigSnapshot`, mở rộng transaction đang có:
  load `SensorDao::loadAllLinks()` cùng lúc với `loadAll()` để snapshot nhất quán.
- Với mỗi sensor `DI` active, thêm:
  - `analog_ids`: mảng id analog active mà DI được gắn (đủ mọi link).
  - `parent_id`: analog đầu tiên trong `analog_ids` (khớp cách Central chọn cha).
  - `di_type`: mã lấy từ link tương ứng `parent_id`; nếu không có link khớp thì bỏ khoá.
- Không thêm khoá cho ANALOG/DO; không đổi `POST`; không đổi thứ tự `sensors[]`.
- Cập nhật JSON mẫu trong `README.md` và
  `central_logger/docs/contracts/rest-config-contract-v1.md` (mô tả additive,
  fallback khi vắng khoá).

### Phase 3 — Test khoá hợp đồng đọc

Thêm slot mới trong `tests/rest_config_test.cpp`, **giữ nguyên** 10 slot cũ:

1. `httpGetSnapshotIsSufficientForReadOnlyClient`
   - `revision >= 1`; `station_code`, `station_name`, `modbus_tcp_unit_id` có cả
     trong `config{}` và khoá phẳng.
   - `sensors[]` đủ `sensor_id`, `sensor_type`, `name`, `unit`, `active`;
     ANALOG có `decimals` + `min/max_threshold` là số hữu hạn hoặc `null`
     (không vắng khoá); DI không có ngưỡng.
   - DI có `analog_ids`/`parent_id`/`di_type` đúng dữ liệu link.
   - Không có `rest_api_token` trong body.
2. `readOnlyClientDoesNotMutateDevice`
   - Gọi GET hai lần: `revision` và số dòng `audit_log` không đổi.

### Phase 4 — Comment, tài liệu, PDF

- `src/app/qml/views/SettingsConnectionTab.qml:351`: bỏ "Remote Config", ghi
  "REST server — read-only đối với Central".
- `src/network/rest/RestConfigUpdater.h:6-8`: mô tả đúng (endpoint ghi giữ cho
  client khác; Central chỉ đọc).
- `README.md`: mục HTTP REST API nêu rõ luồng chỉ đọc, lý do `thresholds_writable`
  vẫn `true`, field DI mới.
- `AGENTS.md`: bổ sung ràng buộc vào *Frozen contracts* — Central chỉ GET; không
  xoá/vô hiệu hoá POST khi chưa duyệt.
- `docs/user-manual/build_manual.py:238,246` + regenerate
  `huong-dan-su-dung.html` và PDF.
- `docs/catalogue/catalogue.html:260,284`, `datasheet.html:103,138` + regenerate PDF.
- `central_logger/docs/contracts/rest-config-contract-v1.md`: mục field DI.

### Phase 5 — Plan/TODO/walkthrough và CHANGELOG

- Ba tài liệu này là nguồn theo dõi; cập nhật checkbox và nhật ký sau mỗi phase.
- `docs/README.md`: thêm mục công việc đang triển khai.
- `CHANGELOG.md`: entry `Unreleased`.

### Phase 6 — Build, test, báo cáo

- Build Qt 6.11.1 + g++ 14.2 trên Pi 4 ARM64; chạy tối thiểu `rest_config_test`,
  `alarm_hysteresis_test`, `sensor_form_test`, `monitor_retry_test`,
  `modbus_tcp_status_test`; lý tưởng full 29 CTest (WIP đã bỏ `locale_options_test`).
- Báo cáo: file đã sửa theo 2 nhóm (WIP-fix / alignment), kết quả test, phần còn
  cần nghiệm thu phần cứng.

## 5. Hợp đồng sau thay đổi (DI)

```json
{
  "sensor_id": 7,
  "sensor_type": "DI",
  "name": "Bơm lỗi",
  "unit": "",
  "active": true,
  "register_address": 3,
  "analog_ids": [3],
  "parent_id": 3,
  "di_type": "02"
}
```

- `parent_id`, `di_type` chỉ xuất khi có link tương ứng; `analog_ids` luôn là mảng
  (có thể rỗng nếu DI chưa gắn analog nào).
- Central cũ bỏ qua khoá lạ; Central mới dùng để ghép trạng thái TT10 và nhãn attach-DI.

## 6. Tiêu chí nghiệm thu

1. GET `/config` trả đủ revision, station code/name, Modbus unit ID, catalog và
   ngưỡng số/`null`; có field DI mới; không lộ token.
2. GET lặp lại không làm tăng `config_revision` và không sinh `audit_log`.
3. POST `/config` vẫn hoạt động y như trước (test cũ xanh) — không bị vô hiệu hoá.
4. Đổi ngưỡng tại kiosk vẫn cập nhật cảnh báo, relay DO và TT10 như cũ.
5. Toàn bộ test liên quan xanh; tài liệu/PDF khớp nguồn.

## 7. Rủi ro và cách xử lý

| Rủi ro | Xử lý |
|---|---|
| Working tree có 101 mục WIP, configure fail vì file đã xoá | Phase 1 vá tối thiểu, tách nhóm, ghi rõ trong walkthrough; không đụng phần WIP khác |
| Regenerate PDF tạo diff nhị phân lớn | Chỉ regenerate sau khi sửa nguồn; ghi danh sách file PDF vào walkthrough |
| Sửa contract ảnh hưởng Central | Chỉ additive; cập nhật tài liệu cả hai repo; không đổi hành vi POST |
| Nhầm "chỉ đọc" thành chặn POST phía server | Ghi rõ ngoài phạm vi; cần duyệt riêng |

## 8. Liên kết

- [TODO](central-read-only-alignment-todo.md)
- [Walkthrough](../walkthrough/central-read-only-alignment.md)
- `central_logger/docs/plan/central-read-only.md` · `central-read-only-todo.md` ·
  `docs/walkthrough/central-read-only.md`
- [`../../AGENTS.md`](../../AGENTS.md) — frozen contracts
- [`../provision-qr-v1.md`](../provision-qr-v1.md) — không đổi
