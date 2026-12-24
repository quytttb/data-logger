# TODO — chất lượng dữ liệu, Modbus TCP client, cảm biến phái sinh

> Nguồn: [`data-quality-and-io-expansion.md`](data-quality-and-io-expansion.md).
> Cập nhật trạng thái tại đây; không sửa plan để đổi phạm vi.
> Chính sách TT10 dùng trong bản sửa trước nghiệm thu: không tự gán `02` khi
> mất mẫu; bỏ kênh thiếu độ phủ, ghi chẩn đoán và kiểm tra mẫu với đầu nhận.
> Ba phương án Q1 dưới đây là đề xuất lịch sử, không phải quy tắc xuất hiện hành.

Ký hiệu: `[ ]` chưa làm · `[~]` đang làm · `[x]` xong · `[-]` bỏ

## Chờ user chốt (chặn Phase 1.6 và Phase 3)

- [ ] Q1 — Chính sách TT10 khi cảm biến chết giữa kỳ: (a) count < 50% ⇒ `"02"`,
      (b) chỉ `"02"` khi 0 mẫu, (c) `"02"` khi last good read quá cũ so với cuối cửa sổ
- [ ] Q2 — Cảm biến phái sinh có `transmit_enabled` độc lập? (Bảng 34 không có `NOx`)
- [ ] Q3 — Cho phép nhiều TCP endpoint đồng thời? (đề xuất: có, giới hạn mềm 8)

## Phase 0 — Chuẩn bị

- [ ] 0.1 Baseline: build + `ctest` hiện trạng, ghi số pass (30 mục CTest)
- [ ] 0.2 Thêm `modbus_tcp_simulator.py` vào repo `modbus-simulator`
      (nhiều unit ID, bảng register từ JSON, bơm lỗi theo địa chỉ)
- [ ] 0.3 Test "chứng minh lỗi" xfail: 1/3 cảm biến lỗi vẫn `status="00"`

## Phase 1 — Chất lượng dữ liệu

- [ ] 1.1 `src/utils/quality/SensorQuality.{h,cpp}` — 6 trạng thái, `checkStale()`
- [ ] 1.1 Bảng map Quality → Modbus v2 flags + TT10 status (không bịa `"02"`)
- [ ] 1.1 `quality_test` (unit)
- [ ] 1.2 `ModbusWorker`: `sensorQualityChanged(sensorId, state)` ở mọi nhánh lỗi
- [ ] 1.2 `ModbusWorker`: không `resetConnectionAfterHang()` khi 1 slave không trả lời
- [ ] 1.2 `ModbusWorker`: DI lỗi exception → `state = QVariant()` (null), không `false`
- [ ] 1.2 `ModbusWorker`: giữ NaN thay vì `0.0`
- [ ] 1.2 `ModbusWorker`: start lại `m_heartbeatTimer` sau reconnect
- [ ] 1.2 `ModbusWorker`: `emit roundComplete(nowMs)` khi hết `due`
- [ ] 1.3 `MonitorController`: `m_qualityTimer` quét 2 s, `staleAfterMs` per sensor
- [ ] 1.3 `MonitorController`: đếm lỗi **theo cảm biến**, retry toàn trạm chỉ khi mất bus
- [ ] 1.3 `MonitorModel`: `QualityRole`; `setSensorStatus` có caller thật
- [ ] 1.4 `ModbusTcpServerService::markSensorStale(sensorId)`
- [ ] 1.4 `refreshAnyAlarmBit()`: bỏ `kStatusErr` khỏi bit alarm (lệch `modbus-map-v2.md:26`)
- [ ] 1.5 `MonitorView.qml` + `SensorValueCard`: `valid = quality === Good`, badge STALE
- [ ] 1.5 Hiển thị `lastUpdate` khi stale; badge `m_errorCount` trên taskbar
- [ ] 1.6 `Tt10ReportWriter`: chính sách theo Q1
- [ ] 1.7 `sensor_failure_test` (integration, simulator TCP)
- [ ] 1.7 Test hồi quy: DI exception ≠ `state=false`; heartbeat sống sau reconnect
- [ ] 1.7 Test 0.3 chuyển sang pass

## Phase 2 — Modbus TCP client theo device

- [ ] 2.1 Schema v2: bảng `device`, `sensor.device_id`; migration idempotent
- [ ] 2.1 Backfill: tạo device RTU từ `AppConfig`, gán cho sensor cũ
- [ ] 2.2 `DevicePoller.{h,cpp}` — 1 client + awaiter + queue + backoff mỗi device
- [ ] 2.2 `ModbusWorker` thành coordinator; `resetConnectionAfterHang()` về `DevicePoller`
- [ ] 2.2 `ModbusPortGuard` chỉ áp RTU
- [ ] 2.3 `SettingsConnectionTab.qml`: khối **Devices** (CRUD + Test connection)
- [ ] 2.3 `SensorBasicTab.qml`: combo Device thay `dSlave`
- [ ] 2.4 (Cần duyệt contract) `devices[]` read-only trong `GET /config`
- [ ] 2.6 `device_migration_test`, `multi_transport_test`

## Phase 3 — Cảm biến phái sinh Σ(gain × value)

- [ ] 3.2 Schema: bảng `sensor_term`, `sensor.sensor_kind`
- [ ] 3.2 Ràng buộc save: ≥2 term, không tự tham chiếu, không vòng, gain hữu hạn
- [ ] 3.3 `src/utils/formula/DerivedFormula.{h,cpp}` — `combine()` copy `combineTerms`
- [ ] 3.4 `MonitorController`: tính sau `roundComplete`, fail-toàn-kênh
- [ ] 3.4 `pickHigher` cho status; topo sort khi load config
- [ ] 3.5 Tab **Derived** trong `SensorConfigForm.qml` + preview giá trị
- [ ] 3.6 `derived_formula_test`, `derived_status_test`, `derived_cycle_test`
- [ ] 3.6 End-to-end: NO=12.4 + NO₂=3.1×1.88 = 18.228

## Phase 4 — Mở rộng scaling (sau khi 1–3 ổn định)

- [ ] 4.1 `stale_after_ms` per device/cảm biến
- [ ] 4.2 `raw_min`/`raw_max` + phát hiện under-range 4–20 mA (cần duyệt schema)
- [ ] 4.3 Công thức quy đổi **có tên** (mg/m³ ↔ ppm, 11% O₂) — không biểu thức tự do
- [ ] 4.4 `Formula` advanced JSON: reject key lạ (`SensorListModel.cpp:524-529`)

## Kiểm thử trên Pi (bắt buộc trước khi đóng gói)

- [ ] Chạy full `ctest` trên Pi ARM64
- [ ] Rút cáp RS-485 10 lần liên tiếp: không reconnect loop, không false alarm
- [ ] Rút mạng TCP: RTU vẫn `Good`, TCP `Stale`
- [ ] Mất điện giữa transaction: DB toàn vẹn, migration không chạy lại sai
- [ ] Kiểm tra file TT10 thực tế + FTP + Central đọc đúng flags
