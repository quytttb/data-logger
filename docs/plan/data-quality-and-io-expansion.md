# Kế hoạch: chất lượng dữ liệu, Modbus TCP client và cảm biến phái sinh

> Trạng thái: **kế hoạch, chưa triển khai**. Chưa sửa mã nguồn.
> Nguồn gốc: rà soát read-only (báo cáo N1–N7) sau khi nghiên cứu lỗi trạng thái
> của OSG EV24 trong [`modbus_analog_bridge/docs/devices/logger-osg-ev24.md`](../../../modbus_analog_bridge/docs/devices/logger-osg-ev24.md).
> Cập nhật tiến độ tại [`../plan/data-quality-todo.md`](data-quality-todo.md), nhật ký thực thi tại
> [`../walkthrough/data-quality.md`](../walkthrough/data-quality.md).
>
> **Ranh giới contract:** kế hoạch này **không** đổi Provision QR v1, REST
> `/api/v1/config` + `/api/v1/readings`, hay Modbus TCP map v2. Phase 2.4 và
> Phase 4.2 nếu triển khai sẽ **cần user duyệt tường minh** và cập nhật tài liệu
> cả `data-logger` lẫn `central_logger`.

---

## 1. Vấn đề cần giải

Ba việc độc lập, xếp theo mức rủi ro thực tế **giảm dần**:

| # | Vấn đề | Rủi ro thực tế |
|---|---|---|
| A | Một cảm biến chết vẫn báo `00 Đang đo` vô thời hạn | **Cao** — báo cáo TT10 nộp cơ quan môi trường có số liệu sai; Central không biết để cảnh báo |
| B | Không có đầu vào Modbus TCP client | Trung bình — chỉ cần khi phải đọc thiết bị phân tích (MIR 9000e) hoặc PLC qua Ethernet |
| C | Không cấu hình được cảm biến theo công thức từ cảm biến khác | Trung bình — chỉ cần khi có đại lượng tổng hợp (NOx = NO + NO₂×1.88) |

Thứ tự triển khai **bắt buộc** là A → B → C. Lý do: B và C đều tạo ra nguồn dữ liệu
mới. Nếu làm B/C trước, chúng sẽ thừa hưởng đúng lỗi của A — đọc được giá trị nhưng
không ai đánh dấu khi nguồn mất. Đây chính là lỗi của OSG EV24.

### 1.1 Vì sao A nguy hiểm hơn B và C

B và C là **thiếu tính năng** — thiết bị vẫn chạy đúng trong phạm vi nó làm được.
A là **báo cáo sai** — thiết bị nói dối về chất lượng dữ liệu của chính nó, và
số liệu đó đi thẳng vào báo cáo pháp lý.

Bằng chứng chuỗi dữ liệu (đã xác minh từng dòng):

1. `ModbusWorker::pollAnalogAsync` — nhánh `reply->error() != NoError` chỉ
   `emit modbusError(...)` rồi `done()`; **không** phát tín hiệu nào gắn với
   `sensorId` ([`ModbusWorker.cpp:289-294`](../../src/network/modbus/ModbusWorker.cpp)).
2. `MonitorController::onModbusError` chỉ đếm lỗi toàn cục, không biết cảm biến nào
   ([`MonitorController.cpp:579-599`](../../src/core/MonitorController.cpp)).
3. `m_consecutiveErrors` bị reset về 0 ở **mọi** lần đọc thành công
   ([`MonitorController.cpp:514`](../../src/core/MonitorController.cpp)). Với trạm
   ≥2 cảm biến, một cảm biến chết không bao giờ đạt `kMaxConsecutiveErrors = 10`
   ([`:55`](../../src/core/MonitorController.cpp)) ⇒ không bao giờ kích hoạt retry.
4. `MonitorModel` giữ nguyên `status`/`value` cũ; `setSensorStatus()` **tồn tại
   nhưng không có caller nào** ([`MonitorModel.cpp:124-131`](../../src/core/MonitorModel.cpp)).
5. Kiosk: `valid` của card chỉ kiểm `value !== "—"`
   ([`MonitorView.qml:108`](../../src/app/qml/views/MonitorView.qml)) ⇒ card chết vẫn
   hiển thị xanh, số cũ, trạng thái `Đang đo`.
6. Modbus TCP v2: block của cảm biến chết giữ nguyên `qualityValid=1`,
   `qualityStale=0`, status `0` ([`ModbusTcpServerService.cpp:104-129`](../../src/network/modbus/ModbusTcpServerService.cpp)).
   Central chỉ bỏ qua khi `!isValid() || isStale()` nên **nhận số cũ là số thật**.
7. TT10: `dominantStatusFromDistinct` trả `"00"` nếu trong cửa sổ có **bất kỳ** mẫu
   `"00"` ([`Tt10ReportWriter.cpp:48-63`](../../src/core/tt10/Tt10ReportWriter.cpp))
   ⇒ cảm biến chết giữa kỳ vẫn xuất `00` cho cả kỳ.

Chuỗi này khép kín: **không tầng nào biết cảm biến nào đang chết**, nên không tầng
nào có thể báo đúng.

---

## 2. Nguyên tắc xuyên suốt

1. **Một nguồn sự thật cho chất lượng dữ liệu.** Thêm khái niệm `SensorQuality` và
   cho nó đi xuyên suốt worker → model → Modbus TCP → DB → báo cáo TT10. Hiện mỗi
   tầng tự suy diễn trạng thái; đó là gốc của mọi lỗi ở mục 1.1.
2. **Không giữ số cũ khi không có dữ liệu.** Nếu không đọc được thì hiển thị `—`,
   không giữ số trước đó. Nguyên văn từ
   [`modbus_analog_bridge/docs/safety-and-fail-safe.md:52-56`](../../../modbus_analog_bridge/docs/safety-and-fail-safe.md):
   *"Nếu không biết ⇒ hiển thị `Unknown`. Nếu không đọc được ⇒ hiển thị `—`, không
   giữ số cũ."*
3. **Stale tính theo lần đọc tốt cuối**, không theo "giá trị không đổi"
   ([`safety-and-fail-safe.md:68-81`](../../../modbus_analog_bridge/docs/safety-and-fail-safe.md)).
   Nồng độ khí ổn định là dấu hiệu **tốt**, không phải mất dữ liệu.
4. **Không bịa trạng thái TT10.** `central_logger/docs/contracts/modbus-map-v2.md:32-36`
   quy định rõ: *"An HTTP timeout does not prove a sensor is in error: report unknown
   and stale instead."* Mất kết nối ≠ thiết bị lỗi.
5. **Tôn trọng layer** `utils → data → network → core → components → app`
   ([`AGENTS.md`](../../AGENTS.md)). Logic thuần (quality, formula) ở `utils`;
   schema/DAO ở `data`; transport ở `network`.
6. **Chỉ tuyến tính, không biểu thức tự do** cho cảm biến phái sinh — xem 5.2.

---

## 3. Phase 0 — Chuẩn bị (0.5–1 ngày)

| # | Việc | Chi tiết |
|---|---|---|
| 0.1 | Baseline test | Chạy `ctest` hiện có, ghi lại số test pass (30 mục CTest). Không sửa gì. |
| 0.2 | Mở rộng simulator | Thêm `modbus_tcp_simulator.py` (pymodbus TCP server) vào repo `modbus-simulator`. Cần: nhiều unit ID, bảng holding register cấu hình bằng JSON, và **chế độ bơm lỗi theo từng địa chỉ** (im lặng, trả exception, ngắt kết nối). Không có chế độ này thì Phase 1 không test được. |
| 0.3 | Test "chứng minh lỗi" | Một test đánh dấu rõ là `QEXPECT_FAIL`/xfail: 1 cảm biến lỗi trong 3 → hiện vẫn `status="00"`. Test này phải **pass ngược** sau Phase 1. |

**Nghiệm thu:** simulator TCP chạy được, bơm lỗi được theo từng địa chỉ; test 0.3
fail đúng như mong đợi.

---

## 4. Phase 1 — Chất lượng dữ liệu (ưu tiên cao nhất)

### 4.1 Thêm `SensorQuality` (utils)

**File mới:** `src/utils/quality/SensorQuality.{h,cpp}`

Mô hình rút gọn từ `QualityMonitor` của bridge
([`modbus_analog_bridge/src/core/QualityMonitor.h`](../../../modbus_analog_bridge/src/core/QualityMonitor.h)),
chỉ giữ trạng thái data-logger thực sự phân biệt được:

| Trạng thái | Nghĩa | Nguồn phát hiện |
|---|---|---|
| `Good` | đọc + giải mã OK, hữu hạn | nhánh thành công |
| `Timeout` | không phản hồi trong `replyWaitMs()` | awaiter timeout |
| `ReadError` | `reply->error() != NoError` | nhánh lỗi reply |
| `InvalidData` | đọc được nhưng NaN/Inf | sau `decodeDataUnit` |
| `Stale` | `now - lastGoodReadAt > staleAfterMs` | timer quét |
| `Unknown` | chưa đủ thông tin | mặc định |

API thuần, test được không cần phần cứng:

```cpp
class SensorQuality {
public:
    void feedReadOk(qint64 nowMs);
    void feedError(ReadErrorKind kind, qint64 nowMs);
    SensorQuality::State checkStale(qint64 nowMs) const;
    qint64 lastGoodReadAtMs() const;
    SensorQuality::State state() const;
};
```

**Quy tắc map sang TT10** (bắt buộc, tránh bịa trạng thái):

| Quality | Modbus TCP v2 | TT10 report |
|---|---|---|
| `Good` | `+1 = 0x01`, `+4 = 0..3` (status thật) | status thật từ `sensor_data.status` |
| `Stale` | `+1 = 0x04`, `+4 = 0xFFFF`, value = NaN | `""` (không có mẫu) hoặc `"02"` theo 4.6 |
| `Timeout` / `ReadError` / `InvalidData` | `+1 = 0x04`, `+4 = 0xFFFF`, value = NaN | như `Stale` |
| `Unknown` | `+1 = 0`, `+4 = 0xFFFF` | `""` |

Lưu ý quan trọng: **không** map `Timeout`/`Stale` thành `"02"`. `"02"` nghĩa là
*"thiết bị báo lỗi"*. Mất liên lạc phải là *không có dữ liệu*.

`Tt10Status::pickHigher` ([`Tt10Status.h:21-30`](../../src/utils/tt10/Tt10Status.h))
đã có sẵn đúng ngữ nghĩa ưu tiên `02 > 03 > 01 > 00`, dùng lại được cho việc gộp
trạng thái DI và cho cảm biến phái sinh.

### 4.2 `ModbusWorker` phát lỗi theo từng cảm biến

**File:** [`src/network/modbus/ModbusWorker.{h,cpp}`](../../src/network/modbus/ModbusWorker.cpp)

| Hành vi hiện tại | Hành vi mong muốn |
|---|---|
| Lỗi chỉ `emit modbusError(QString)` — không nói cảm biến nào (`:275`, `:283`, `:289`) | Thêm `emit sensorQualityChanged(int sensorId, SensorQuality::State)` ở **mọi** nhánh lỗi |
| Awaiter timeout → `resetConnectionAfterHang()` xoá trắng cả trạm (`:284-286`, `:464-466`, `:511-513`, `:551-553`) | Chỉ reset khi lỗi **tầng transport** (client null, connect fail). Một slave không trả lời không phải lý do reset toàn bus |
| DI lỗi non-timeout → `bool state = false` im lặng (`:469-471`, `:516-518`) | Không ghi state giả. Phát `InvalidData` cho kênh DI đó; giá trị `state` để `QVariant()` (null) |
| NaN → `0.0` (`:299-302`) | Giữ NaN tới `MonitorController`, map thành `InvalidData`. `0.0` là một giá trị đo hợp lệ — gán nó cho NaN là bịa số liệu |
| `m_heartbeatTimer` dừng trong `resetConnectionAfterHang()` (`:479`) và không start lại trong `connectToPort()` (`:164-209`) | Start lại sau reconnect. Hiện tại watchdog báo động giả ~25 s sau mỗi lần awaiter timeout |
| Không có tín hiệu "round xong" | Thêm `emit roundComplete(qint64 nowMs)` khi `pollSensorAt` cạn `due` (`:240-244`) — mắt xích cho stale timer và Phase 3 |

**Vì sao giữ awaiter timeout reset:** nó chỉ xảy ra khi Qt không phát tín hiệu nào,
tức transport treo thật. Nhưng cần phân biệt với trường hợp "slave không trả lời
nhưng bus vẫn sống" — Qt trả `reply->error() == TimeoutError` cho trường hợp này,
đi vào nhánh `:289`, không phải nhánh awaiter. Ghi rõ khác biệt này trong code.

### 4.3 Stale timer theo từng cảm biến (core)

**File:** [`src/core/MonitorController.{h,cpp}`](../../src/core/MonitorController.cpp)

| Hành vi hiện tại | Hành vi mong muốn |
|---|---|
| Không có TTL. `setSensorStatus()` tồn tại nhưng **không caller** | Thêm `m_qualityTimer` quét mỗi 2 s; cảm biến quá `staleAfterMs` → `m_model->setSensorStatus(id, "")` + `m_mbtcp->markSensorStale(id)` |
| `checkWatchdog()` chỉ phát hiện **worker** chết, không phát hiện 1 cảm biến chết (`:634-664`) | Giữ watchdog worker; thêm watchdog **dữ liệu** theo từng cảm biến |
| `m_consecutiveErrors` reset ở mọi `dataReady` (`:514`) | Đếm lỗi **theo cảm biến**; auto-retry toàn trạm chỉ khi **tất cả** cảm biến cùng lỗi (mất bus thật) |
| Card chết vẫn `valid` | Thêm role `QualityRole` vào `MonitorModel`; `valid = (quality == Good)` |

`staleAfterMs` mặc định = `max(3 × pollInterval, 15 s)`. Per-sensor override để Phase 4.1.

### 4.4 Modbus TCP Server đánh dấu stale từng cảm biến

**File:** [`src/network/modbus/ModbusTcpServerService.{h,cpp}`](../../src/network/modbus/ModbusTcpServerService.cpp)

Thêm API — hiện chỉ có đường set stale **toàn bộ** (`setLoggerStatus`, `:147-165`):

```cpp
void markSensorStale(int sensorId);  // +1 = kQualityStale, +4 = kStatusEmpty, value = NaN
```

Giữ `updateValue()` (`:104-129`) làm đường ghi "good". Không đổi map v2 ⇒ **không
phá contract**.

**Sửa kèm:** `refreshAnyAlarmBit()` ([`:167-181`](../../src/network/modbus/ModbusTcpServerService.cpp))
đang trộn `status == kStatusErr` vào bit "any alarm", lệch với
`modbus-map-v2.md:26` (*"An alarm is not a device error"*). Tách riêng: bit2 chỉ
phản ánh `kQualityAlarm`.

### 4.5 Hiển thị trên kiosk

| Hiện tại | Mong muốn |
|---|---|
| `valid` chỉ kiểm `value !== "—"` (`MonitorView.qml:108`) | `valid = (quality === Good)`; card stale hiện `—`, mờ, badge `STALE` |
| `lastUpdate` có trong model nhưng **không QML nào render** | Hiện "Last update HH:mm:ss" khi stale — cho người vận hành biết số cũ bao lâu |
| `m_errorCount` có property, không UI bind | Badge lỗi trên taskbar |

### 4.6 Báo cáo TT10 không được nói dối

**File:** [`src/core/tt10/Tt10ReportWriter.cpp`](../../src/core/tt10/Tt10ReportWriter.cpp),
[`src/data/repositories/SensorDataDao.cpp:133-171`](../../src/data/repositories/SensorDataDao.cpp)

Hiện `dominantStatusFromDistinct` trả `"00"` nếu có bất kỳ mẫu `"00"`
(`Tt10ReportWriter.cpp:48-63`). Cần chọn chính sách — xem **câu hỏi 1** ở mục 8.

Đề xuất: thêm cột độ phủ mẫu nội bộ (không đổi format 5 cột TT10), dùng
`windowSeconds / pollInterval` làm kỳ vọng; nếu `count` thấp hơn 50% kỳ vọng thì
status = `"02"`, ngược lại giữ nguyên logic hiện tại.

### 4.7 Nghiệm thu Phase 1

- `quality_test` (unit): state machine, biên stale, NaN.
- `sensor_failure_test` (integration, simulator TCP): 3 cảm biến, 1 im lặng →
  cảm biến đó `Stale`, 2 kia `Good`; Modbus TCP `+1 & 0x04`, `+4 = 0xFFFF`.
- Hồi quy: DI exception **không** được thành `state=false`.
- Hồi quy: heartbeat còn chạy sau reconnect.
- Test 0.3 chuyển sang pass.

---

## 5. Phase 2 — Modbus TCP client theo device/endpoint

### 5.1 Mô hình

Tách **device** (endpoint) khỏi **sensor**. Một MIR 9000e phơi nhiều thanh ghi; cấu
hình host/port một lần, mọi cảm biến trỏ vào. Không lặp host/port cho từng cảm biến,
không dùng một endpoint TCP toàn cục.

```
sensor.device_id ──▶ device(transport='rtu'|'tcp', host, port, unit_id, …)
```

### 5.2 Schema (data)

`Database.h:11` `kSchemaVersion = 1` → **2**. Migration idempotent trong
`Database::migrate` ([`Database.cpp:338`](../../src/data/db/Database.cpp)), dùng
`hasColumn`/`addColumnIfMissing` đã có ([`:449-470`](../../src/data/db/Database.cpp)).

```sql
CREATE TABLE IF NOT EXISTS device (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT NOT NULL,
    transport   TEXT NOT NULL DEFAULT 'rtu',   -- 'rtu' | 'tcp'
    unit_id     INTEGER NOT NULL DEFAULT 1,
    serial_port TEXT, baudrate INTEGER, bytesize INTEGER,
    parity      TEXT, stopbits INTEGER,
    host        TEXT, tcp_port INTEGER,
    timeout_ms  INTEGER NOT NULL DEFAULT 1000,
    retries     INTEGER NOT NULL DEFAULT 1,
    active      INTEGER NOT NULL DEFAULT 1
);
ALTER TABLE sensor ADD COLUMN device_id INTEGER;
```

**Backfill bắt buộc:** nếu `device` rỗng, tạo 1 device RTU từ `AppConfig` hiện tại
(`serial_port`/`serial_baudrate`) rồi `UPDATE sensor SET device_id = <id>`.
Idempotent; DB trạm đang chạy mở lên vẫn chạy. Giữ `sensor.slave_id` làm override
per-sensor (`NULL` = dùng `device.unit_id`).

### 5.3 Transport abstraction (network)

**File mới:** `src/network/modbus/DevicePoller.{h,cpp}`

```
ModbusWorker (coordinator, 1 thread)
 ├─ DevicePoller(device 1, RTU)  ── client + awaiter + queue + backoff
 ├─ DevicePoller(device 2, TCP)  ── client + awaiter + queue + backoff
 └─ DevicePoller(device N, TCP)
```

- Mỗi `DevicePoller` sở hữu **một** `QModbusClient*` (`QModbusRtuSerialClient` hoặc
  `QModbusTcpClient`), một `ModbusReplyAwaiter` riêng, queue riêng, backoff riêng.
- `ModbusWorker` còn lại: `setDevices()`, gom `dataReady`/`sensorQualityChanged`,
  phát `roundComplete`.
- **Không thêm thread.** Tất cả async — vẫn đúng rule "không blocking I/O"
  ([`AGENTS.md`](../../AGENTS.md) mục Threading).
- `ModbusPortGuard` giữ nguyên, chỉ áp cho RTU (2 device RTU trên cùng cổng vẫn bị
  chặn đúng).
- `resetConnectionAfterHang()` chuyển vào `DevicePoller` ⇒ lỗi 1 device **không**
  ảnh hưởng device khác.

### 5.4 UI

`SettingsConnectionTab.qml` hiện có 2 khối: Modbus RTU (`:87`) và Modbus TCP
**Server** (`:227`). Thêm khối thứ ba **Devices** — bảng CRUD endpoint (RTU/TCP),
nút Test connection.

`SensorBasicTab.qml`: thay `dSlave` (`:129`) bằng combo **Device** + ô Slave override.

### 5.5 REST (cần user duyệt — không nằm trong phase này)

`RestConfigUpdater.cpp:76-83` whitelist 4 key. Đề xuất **chỉ** thêm `devices[]`
read-only vào `GET /config` để Central biết topology. Không cho `POST` ghi device
qua REST (giảm bề mặt tấn công). Việc này **đổi contract** ⇒ cần duyệt riêng.

### 5.6 Nghiệm thu Phase 2

- 1 RTU + 1 TCP cùng lúc, dữ liệu về đúng cả hai.
- Rút TCP → chỉ cảm biến TCP `Stale`, RTU vẫn `Good`.
- Migration: DB v1 mở lên vẫn chạy, cảm biến cũ trỏ về device RTU mặc định.
- `device_migration_test`, `multi_transport_test` (dùng simulator).

---

## 6. Phase 3 — Cảm biến phái sinh Σ(gain × value)

### 6.1 Vì sao chỉ tuyến tính

`Formula::applyFormula` hiện chỉ affine `a*x + b`
([`Formula.cpp:19-27`](../../src/utils/modbus/Formula.cpp)). Mở rộng theo mô hình
`sourceTerms` của bridge
([`BridgeConfig.h:24-33`](../../../modbus_analog_bridge/src/core/BridgeConfig.h)),
không theo mô hình `calibration.formula` JavaScript của OSG.

Lý do (nguyên văn
[`modbus_analog_bridge/docs/user-guide.md:150-151`](../../../modbus_analog_bridge/docs/user-guide.md)):
*"**Không** có biểu thức tuỳ ý — cố ý giới hạn để cấu hình còn kiểm chứng được bằng
mắt."* Biểu thức tự do biến cấu hình thành mã chương trình không ai audit được, và
đó là gốc lỗi của OSG.

### 6.2 Schema (data)

```sql
CREATE TABLE IF NOT EXISTS sensor_term (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    sensor_id        INTEGER NOT NULL,   -- cảm biến phái sinh
    source_sensor_id INTEGER NOT NULL,   -- số hạng
    gain             REAL NOT NULL DEFAULT 1.0,
    UNIQUE(sensor_id, source_sensor_id),
    FOREIGN KEY (sensor_id) REFERENCES sensor(id) ON DELETE CASCADE,
    FOREIGN KEY (source_sensor_id) REFERENCES sensor(id)
);
ALTER TABLE sensor ADD COLUMN sensor_kind TEXT NOT NULL DEFAULT 'DIRECT'; -- 'DIRECT' | 'DERIVED'
```

Ràng buộc kiểm ở tầng save (không chỉ DB):
- `DERIVED` phải có **≥ 2** term (1 term là vô nghĩa — dùng `DIRECT`).
- `source_sensor_id != sensor_id`.
- Không tạo **vòng** — topo sort khi load, reject cycle.
- `gain` hữu hạn (`std::isfinite`).
- Term chỉ trỏ tới cảm biến `ANALOG` active.

### 6.3 Engine (utils)

**File mới:** `src/utils/formula/DerivedFormula.{h,cpp}`

```cpp
struct Term { double value; double gain; };
bool combine(const QVector<Term>& terms, double& out, QString& error);
```

Copy nguyên `ScalingEngine::combineTerms`
([`modbus_analog_bridge/src/core/ScalingEngine.cpp:30-56`](../../../modbus_analog_bridge/src/core/ScalingEngine.cpp)):
cộng theo thứ tự khai báo, **mọi** term phải hữu hạn, tổng phải hữu hạn.

### 6.4 Luồng tính toán (core)

Cảm biến `DERIVED` **không được poll**. Sau `roundComplete`:

1. `ModbusWorker` phát `roundComplete`.
2. `MonitorController`: lấy giá trị + quality của từng term từ cache.
3. Term nào thiếu / không `Good` → kênh phái sinh = `Stale`, **không** xuất giá trị.
4. Đủ hết → `combine()` → `updateValue()` như cảm biến thường.
5. Status = `pickHigher(...)` trên status của mọi term
   ([`Tt10Status.h:21-30`](../../src/utils/tt10/Tt10Status.h)).

**Luật fail-toàn-kênh** (đã chốt): thiếu 1 term → cả kênh `Stale`, không xuất số.
Ghi rõ trong code: *"cộng thiếu một nửa NOx nguy hiểm hơn không xuất gì"*
([`user-guide.md:155-156`](../../../modbus_analog_bridge/docs/user-guide.md)).
Đây chính là điều OSG làm sai
(`BridgeEngine.cpp:57-90` làm đúng, `ScalingEngine` trả `false` khi có term lỗi).

### 6.5 UI

`SensorScalingTab.qml` hiện có 3 mode: `No scaling`, `Linear`, `Advanced JSON`
([`:49-74`](../../src/components/sensor/SensorScalingTab.qml)). Thêm tab riêng
**Derived** trong `SensorConfigForm.qml`:
- Chọn cảm biến nguồn + gain, nút thêm/xoá số hạng.
- Preview: `NOx = 12.4×1.0 + 3.1×1.88 = 18.23`.
- Cảnh báo khi term đang `Stale`.
- Ô `Source register`/`Device` disable khi `DERIVED`.

### 6.6 Nghiệm thu Phase 3

- `derived_formula_test`: 2/3/4 term, NaN, overflow, thứ tự cộng.
- `derived_status_test`: NO `Stale` → NOx `Stale`, **không** xuất số.
- `derived_cycle_test`: A→B→A bị reject khi save.
- End-to-end với simulator: NO=12.4, NO₂=3.1 → NOx=18.228.

---

## 7. Phase 4 — Mở rộng scaling (tùy chọn, sau khi 1–3 ổn định)

| # | Việc | Ghi chú |
|---|---|---|
| 4.1 | `stale_after_ms` cấu hình per device/cảm biến | Mặc định `max(3×pollInterval, 15 s)` |
| 4.2 | Phát hiện under-range 4–20 mA | Cần thêm `raw_min`/`raw_max` optional; dưới ngưỡng → `ReadError`. Đây là cách **duy nhất** để tín hiệu analog tự báo lỗi. Đổi schema ⇒ cần duyệt |
| 4.3 | Quy đổi đơn vị có kiểm soát (mg/m³ ↔ ppm, quy về 11% O₂) | **Không** dùng biểu thức tự do; dùng công thức **có tên**, tham số hoá |
| 4.4 | `Formula` advanced JSON: reject key lạ | Hiện `{"a":1,"c":1.88}` được lưu im lặng rồi bị bỏ qua (`SensorListModel.cpp:524-529`). Cấu hình "trông như đã làm gì đó" nhưng không có tác dụng — phải reject |

---

## 8. Câu hỏi cần user chốt

1. **TT10 khi cảm biến chết giữa kỳ** — chọn cách nào?
   - (a) `count` < 50% kỳ vọng → status `"02"` (trung thực; có thể báo `02` khi mất mạng ngắn)
   - (b) Chỉ `"02"` khi **không có mẫu nào** trong cửa sổ (giữ nguyên hành vi hiện tại, ít thay đổi)
   - (c) `"02"` nếu lần đọc tốt cuối cách cuối cửa sổ > `staleAfterMs`

2. **Cảm biến phái sinh có `transmit_enabled` độc lập?** Đề xuất: **có**. TT10 Bảng 34
   có `NO` và `NO2` ([`SensorSymbolCatalog.h:26-27`](../../src/utils/tt10/SensorSymbolCatalog.h))
   nhưng **không** có `NOx` (đã kiểm: 0 kết quả). Nghĩa là NOx phải gửi dưới một
   ký hiệu khác, hoặc không gửi. Cần user quyết vì ảnh hưởng tính hợp lệ của báo cáo.

3. **Cho phép nhiều TCP endpoint cùng lúc?** Đề xuất: **có**, giới hạn mềm 8 device.

---

## 9. Test plan tổng

| Target | Loại | Nội dung |
|---|---|---|
| `quality_test` | unit | state machine, biên stale, NaN |
| `derived_formula_test` | unit | combine, NaN, overflow, thứ tự |
| `device_migration_test` | unit | DB v1 → v2, backfill `device_id` |
| `sensor_failure_test` | integration | 1 cảm biến lỗi trong N, simulator TCP |
| `multi_transport_test` | integration | RTU + TCP đồng thời |
| `derived_status_test` | integration | lan truyền trạng thái, fail-toàn-kênh |
| `tt10_status_honesty_test` | unit | cửa sổ có dữ liệu trước lúc chết |

Chạy: `cmake --build build-release --target tt10_test && (cd build-release && ctest --output-on-failure)`
(đúng [`AGENTS.md`](../../AGENTS.md) mục Test).

---

## 10. Rủi ro

| Rủi ro | Giảm thiểu |
|---|---|
| Migration làm hỏng DB trạm đang chạy | Backup tự động trước migrate; `hasColumn`/`addColumnIfMissing` trước mỗi ALTER; test trên **bản copy** DB thật |
| Refactor `ModbusWorker` → `DevicePoller` phá DO fail-safe/coil reset | Giữ nguyên thứ tự thao tác (`ModbusWorker.cpp:189-201`); test hồi quy DO |
| Stale timer báo động giả khi poll chậm | Ngưỡng ≥ 3×pollInterval; test với poll 3 s và simulator trễ |
| Heartbeat restart gây reconnect loop | Backoff hiện có giữ nguyên; test rút cáp 10 lần liên tiếp |
| Đổi REST contract | Cần duyệt riêng; cập nhật `central_logger/docs/contracts/` + README cả 2 repo |
| Cảm biến phái sinh làm chậm round | Chỉ tính sau `roundComplete`, O(số term) |

---

## 11. Việc **không** làm (và vì sao)

- **Không** port `sourceTerms` vào data-logger trước Phase 1. data-logger hiện chỉ
  RTU nên chưa có nguồn nào để cộng; thêm lúc này chỉ tạo bề mặt lỗi mới.
- **Không** dùng biểu thức tự do kiểu `calibration.formula` JavaScript của OSG.
- **Không** coi `"02"` là kết quả mặc định của "không đọc được". Xem nguyên tắc 4.
- **Không** đổi Modbus TCP map v2. Map hiện tại đã đủ biểu diễn stale
  (`+1` bit2, `+4 = 0xFFFF`); chỉ thiếu phía **ghi** các bit đó.
