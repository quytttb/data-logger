# TODO — Đồng bộ Data Logger với Central chỉ đọc

> Plan: [central-read-only-alignment.md](central-read-only-alignment.md) ·
> Walkthrough: [central-read-only-alignment.md](../walkthrough/central-read-only-alignment.md)
>
> Ký hiệu: `[ ]` chưa làm · `[~]` đang làm · `[x]` xong · `[-]` bỏ (kèm lý do)

## Phase 0 — Baseline và bảo vệ WIP

- [x] 0.1 Chụp trạng thái git: HEAD `5d91023`, 101 mục chưa commit
      (3 staged · 76 modified · 10 deleted · 12 untracked).
- [x] 0.2 Xác nhận không có stash; không file nào bị reset/checkout.
- [x] 0.3 Baseline HEAD sạch (`git archive` + submodule): `rest_config_test` build
      và **5/5 PASS** — dùng làm mốc đối chứng.
- [x] 0.4 Ghi nhận nhóm lỗi build do WIP (xem Phase 1) vào walkthrough.

## Phase 1 — Vá lỗi build WIP (nhóm riêng)

- [x] 1.1 `src/app/main.cpp:34` — include `core/AppDefaultsQml.h`.
- [x] 1.2 `src/core/CMakeLists.txt:8-9` — sources `AppDefaultsQml.cpp/.h`.
- [x] 1.3 `tests/CMakeLists.txt:150-158` — gỡ block `locale_options_test`.
- [x] 1.4 `src/core/SensorListModel.cpp:101,128,198,315` — bỏ vết `Sensor::diType`.
- [x] 1.5 `src/core/MonitorController.cpp:275` — bỏ connect `recordsSaved`;
      QML không dùng `recordsCommitted` nên bỏ luôn slot + signal.
- [x] 1.6 `src/core/TesterController.cpp:32,36` — bỏ connect
      `readCompleted` + `scanResultEmitted`.
- [x] 1.7 `src/network/modbus/ModbusRtuHelper.cpp:19-26` — thêm `#include <QVariant>`.
- [x] 1.8 `tests/timezone_options_test.cpp` — helper `indexOfIana` thay API đã bỏ.
- [x] 1.9 `tests/auth_data_test.cpp` — thêm `<QSqlError>`, dùng `updateDetails`.
- [x] 1.10 `tests/calibration_dao_test.cpp` — dùng `recentSessions`, bỏ test xóa phiên
      (WIP đã bỏ `CalibrationDao::removeSession`).
- [x] 1.11 `tests/tt10_test.cpp` — thêm include `AppConfig.h`.
- [x] 1.12 `src/app/main.cpp` — icon resource thay `AppPaths::appIconPath` đã bỏ.
- [x] 1.13 `src/app/main.cpp` — `FtpWorker::heartbeat` thay `workerHeartbeat`.
- [x] 1.14 `tests/auth_service_test.cpp` — `updateUser` thay setter đã bỏ.
- [x] 1.15 `tests/calibration_test.cpp` — `recentSessions().size()` thay `countForSensor`.
- [x] 1.16 Mốc: configure + build toàn bộ + 29 target CTest (WIP đã bỏ
      `locale_options_test`) chạy được — **29/29 PASS** trên Pi 4 ARM64.

## Phase 2 — Field DI cho `GET /api/v1/config` (đã duyệt)

- [x] 2.1 `buildConfigSnapshot`: load `SensorDao::loadAllLinks()` trong cùng
      transaction với `loadAll()`.
- [x] 2.2 Xuất `analog_ids` (mảng, chỉ analog active) cho DI.
- [x] 2.3 Xuất `parent_id` (analog đầu) + `di_type` (theo link khớp `parent_id`;
      vắng link thì bỏ khoá).
- [x] 2.4 Không thêm khoá cho ANALOG/DO; không đổi thứ tự `sensors[]`; không đổi POST.
- [x] 2.5 Cập nhật JSON mẫu `README.md`.
- [x] 2.6 Cập nhật `central_logger/docs/contracts/rest-config-contract-v1.md`
      (additive + fallback khi vắng khoá).

## Phase 3 — Test khoá hợp đồng đọc

- [x] 3.1 `httpGetSnapshotIsSufficientForReadOnlyClient`:
      revision, station_code/name, unit ID (lồng + phẳng), catalog, ngưỡng
      số/`null`, DI không ngưỡng, không `rest_api_token`.
- [x] 3.2 Assertion field DI mới (`analog_ids`/`parent_id`/`di_type`).
- [x] 3.3 `readOnlyClientDoesNotMutateDevice`: GET 2 lần → revision và audit không đổi.
- [x] 3.4 Giữ nguyên 10 slot cũ (POST/flat/envelope/409/422/rollback) — không sửa kỳ vọng.

## Phase 4 — Comment, tài liệu, PDF

- [x] 4.1 `src/app/qml/views/SettingsConnectionTab.qml:351` — bỏ "Remote Config".
- [x] 4.2 `src/network/rest/RestConfigUpdater.h:6-8` — mô tả đúng vai trò endpoint.
- [x] 4.3 `README.md` — luồng Central chỉ đọc, `thresholds_writable`, field DI.
- [x] 4.4 `AGENTS.md` *Frozen contracts* — ràng buộc chỉ đọc, cấm tự vô hiệu hoá POST.
- [x] 4.5 `docs/user-manual/build_manual.py:238,246` — map v2 + mô tả POST đúng.
- [x] 4.6 Regenerate `huong-dan-su-dung.html` + PDF hướng dẫn.
- [x] 4.7 `docs/catalogue/catalogue.html:260,284`, `datasheet.html:103,138`.
- [x] 4.8 Regenerate 2 PDF catalogue/datasheet.

## Phase 5 — Mục lục và CHANGELOG

- [x] 5.1 Tạo plan + TODO + walkthrough (tài liệu này).
- [x] 5.2 `docs/README.md` — thêm mục công việc đang triển khai ngay khi tạo tài liệu.
- [x] 5.3 `CHANGELOG.md` — entry `Unreleased` khi kết thúc.

## Phase 6 — Build, test, báo cáo

- [x] 6.1 Build Qt 6.11.1 + g++ 14.2 trên Pi 4 ARM64 (`build-arm64`) — **RC=0**.
- [x] 6.2 Chạy `rest_config_test`, `alarm_hysteresis_test`, `sensor_form_test`,
      `monitor_retry_test`, `modbus_tcp_status_test` + auth/calibration/timezone/tt10
      — **11/11 PASS**; `rest_config_test` **12/12**.
- [x] 6.3 Chạy full 29 CTest — **29/29 PASS** (287.85 s).
- [x] 6.4 Báo cáo file đã sửa theo 2 nhóm + kết quả test.

## Nghiệm thu phần cứng (còn mở)

- [ ] H1 Đổi ngưỡng tại kiosk → cảnh báo, relay DO, hysteresis hoạt động như cũ.
- [ ] H2 Báo cáo TT10 sau đổi ngưỡng giữ đúng mã trạng thái (không bịa `02`).
- [ ] H3 Central Reload sau khi edge đổi ngưỡng → thấy bản sao mới, kể cả `null`.
- [ ] H4 Log REST/Modbus của Central không có POST và không có FC05/06/15/16.
- [ ] H5 DI hiển thị đúng nhãn attach-DI/TT10 nhờ field mới (sau Phase 2).

## Việc cần duyệt riêng (không làm trong đợt này)

- [ ] P1 Quyền chỉ đọc phía server cho token của Central (chặn POST theo token/role).
- [ ] P2 Bổ sung `devices[]` read-only vào `GET /config` (Phase 2.4 của plan
      data-quality) — vẫn chờ duyệt contract riêng.
