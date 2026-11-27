# Walkthrough — rà soát chất lượng dữ liệu và lỗi trạng thái

> Trạng thái: **rà soát hoàn tất, chưa sửa mã nguồn**. Không có thay đổi code nào trong đợt này.
> Plan: [`../plan/data-quality-and-io-expansion.md`](../plan/data-quality-and-io-expansion.md) ·
> TODO: [`../plan/data-quality-todo.md`](../plan/data-quality-todo.md)

Mỗi mục ghi: khẳng định được kiểm, bằng chứng `file:line`, kết luận.

---

## 0. Phương pháp

Rà soát **read-only**: chỉ đọc file, chạy `grep`/`sed`. Không sửa code, không sửa
config, không build ghi đè thư mục build, không kết nối thiết bị thật.

Xuất phát từ một lỗi cụ thể của OSG EV24 (đọc trong
[`modbus_analog_bridge/docs/devices/logger-osg-ev24.md`](../../../modbus_analog_bridge/docs/devices/logger-osg-ev24.md)):
*cảm biến có giá trị tính từ cảm biến khác vẫn báo `00 Đang đo` khi nguồn chết*.
Câu hỏi đặt ra: data-logger có cùng lớp lỗi đó không, ở đâu, nặng cỡ nào.

---

## 1. Kết luận tổng hợp N1–N7

| # | Khẳng định | Kết luận | Ghi chú |
|---|---|---|---|
| N1 | Registry cảm biến là 1 thanh ghi / 1 cảm biến, không có phép toán giữa cảm biến | **ĐÚNG** | Chỉnh nhỏ: kiểu 32-bit chiếm **2** thanh ghi. `analog_digital_link` là quan hệ thật giữa cảm biến, nhưng DI chỉ ảnh hưởng **status**, không bao giờ ảnh hưởng **value** |
| N2 | Scaling chỉ affine `a*x+b` | **ĐÚNG** | [`Formula.cpp:19-27`](../../src/utils/modbus/Formula.cpp) |
| N3 | Tín hiệu analog chỉ đọc được giá trị, không tự báo lỗi | **ĐÚNG**, và nặng hơn mô tả | Lỗi DI non-timeout **cũng** bị ép thành `state=false` ⇒ `"00"` |
| N4 | Một cảm biến chết không làm cảnh báo, giá trị cũ tiếp tục được coi là hợp lệ | **ĐÚNG** về bản chất, nhưng chỉ đúng nhánh `reply->error()` | Nhánh awaiter timeout **có** gọi `resetConnectionAfterHang()` và xoá trắng toàn trạm |
| N5 | Auto-stop sau N lỗi liên tiếp không bao giờ kích hoạt khi trạm có ≥2 cảm biến | **ĐÚNG** | Trạm 1 cảm biến **thì** đạt ngưỡng |
| N6 | Không có TTL/stale theo từng cảm biến ở bất kỳ tầng nào | **ĐÚNG** | `setSensorStatus()` tồn tại nhưng không có caller |
| N7 | Vi phạm ngữ nghĩa contract Modbus v2 | **MỘT PHẦN** | Không có stale-timeout trong contract, nhưng có vi phạm ngữ nghĩa thật. `docs/contracts/` **không tồn tại** trong data-logger; `AGENTS.md` vẫn ghi map v1 trong khi code phát v2 |

---

## 2. N4 — đường đi của dữ liệu khi một cảm biến chết

Đây là chuỗi quyết định mức độ nghiêm trọng, nên ghi đầy đủ 7 chặng.

**Chặng 1 — `ModbusWorker::pollAnalogAsync`.** Hai nhánh lỗi khác nhau hoàn toàn:

- `reply->error() != NoError` → chỉ `emit modbusError(...)` rồi `done()`
  ([`ModbusWorker.cpp:289-294`](../../src/network/modbus/ModbusWorker.cpp)).
  **Không** có thông tin cảm biến nào. Trạm tiếp tục poll cảm biến kế tiếp.
- awaiter timeout (`timedOut`) → `resetConnectionAfterHang()`
  ([`:284-286`](../../src/network/modbus/ModbusWorker.cpp)) — dừng poll, huỷ client,
  nhả cổng, phát `connectionChanged(false)`, hẹn reconnect.

Nhánh nào thắng trong thực tế: `replyWaitMs() = m_timeout*2 + 500 = 2500 ms`
([`ModbusWorker.h:116`](../../src/network/modbus/ModbusWorker.h)), còn RTU client
timeout 1000 ms + 1 retry ≈ 2000 ms. Vậy `reply->error()` về trước — **nhánh freeze
thắng**, nhánh xoá-trắng chỉ xảy ra khi Qt treo hẳn.

**Chặng 2 — `MonitorController::onModbusError`.** Chỉ `++m_errorCount`,
`++m_consecutiveErrors`, log warning ([`:579-599`](../../src/core/MonitorController.cpp)).
Không map về `sensorId`, không đụng `MonitorModel`.

**Chặng 3 — reset bộ đếm.** `onDataReady` đặt `m_consecutiveErrors = 0`
([`:514`](../../src/core/MonitorController.cpp)) ở **mọi** lần đọc thành công. Với
trạm N≥2 cảm biến, cảm biến còn sống liên tục reset bộ đếm ⇒ `kMaxConsecutiveErrors = 10`
([`:55`](../../src/core/MonitorController.cpp)) không bao giờ đạt ⇒ **auto-retry không
bao giờ chạy**.

**Chặng 4 — `MonitorModel`.** Không có đường nào ghi "cảm biến này không còn dữ liệu".
`setSensorStatus()` tồn tại nhưng **không caller**
([`MonitorModel.cpp:124-131`](../../src/core/MonitorModel.cpp)).
`lastUpdate` được cập nhật mỗi lần đọc thành công nhưng **không QML nào render**.

**Chặng 5 — kiosk.** `valid` của card chỉ là `card.value !== "" && card.value !== "—"`
([`MonitorView.qml:108`](../../src/app/qml/views/MonitorView.qml)). Vì `value` là
**số cũ** (không ai xoá), điều kiện luôn đúng ⇒ card xanh, `Đang đo`, số cũ.

**Chặng 6 — Modbus TCP v2.** [`updateValue()`](../../src/network/modbus/ModbusTcpServerService.cpp)
không được gọi lại cho cảm biến chết, nên block giữ nguyên giá trị lần cuối:
`+1 = kQualityValid`, `+4 = 0` (TT10 `00`), giá trị cũ. Central đọc
`qualityValid=1, qualityStale=0` và chỉ bỏ qua khi `!isValid() || isStale()`
⇒ **nhận số cũ là số thật**. Tệ hơn: heartbeat Central ghi lại cùng giá trị mỗi 15 phút.

**Chặng 7 — báo cáo TT10.** `aggregateWindow`
([`SensorDataDao.cpp:133-171`](../../src/data/repositories/SensorDataDao.cpp)) đếm
`COUNT`/`AVG` và lấy `DISTINCT status`; `dominantStatusFromDistinct`
([`Tt10ReportWriter.cpp:48-63`](../../src/core/tt10/Tt10ReportWriter.cpp)) trả `"00"`
nếu có **bất kỳ** mẫu `"00"`. Cảm biến chết giữa kỳ nhưng có dữ liệu trước đó
⇒ cả kỳ xuất `00`. Số liệu sai đi thẳng vào báo cáo nộp cơ quan môi trường.

**Kết luận N4:** khẳng định của user đúng, và mức nghiêm trọng **cao hơn** vẻ ngoài,
vì chuỗi này khép kín — không tầng nào biết cảm biến nào đang chết.

---

## 3. Lỗi bổ sung tìm được ngoài danh sách N1–N7

| # | Lỗi | Bằng chứng | Ảnh hưởng |
|---|---|---|---|
| E1 | `m_heartbeatTimer` bị `stop()` trong `resetConnectionAfterHang()` và **không** start lại trong `connectToPort()` | [`ModbusWorker.cpp:479`](../../src/network/modbus/ModbusWorker.cpp), `:164-209` | Watchdog báo động giả ~25 s sau **mỗi** awaiter timeout. Người vận hành học cách bỏ qua cảnh báo |
| E2 | Một cảm biến lỗi làm đói các cảm biến sau trong cùng round | `done()` ở nhánh lỗi không đảm bảo `pumpNextOp` tiến; round kéo dài theo `replyWaitMs` | Poll chậm dần khi có cảm biến chết |
| E3 | DI lỗi non-timeout âm thầm thành OFF / `"00"` | [`ModbusWorker.cpp:469-471`](../../src/network/modbus/ModbusWorker.cpp), `:516-518` | Trạng thái thiết bị sai — nguy hiểm vì đây là kênh báo lỗi |
| E4 | NaN âm thầm thành `0.0` | [`ModbusWorker.cpp:299-302`](../../src/network/modbus/ModbusWorker.cpp) | `0.0` là giá trị đo hợp lệ; gán nó cho NaN là bịa số liệu |
| E5 | Advanced JSON nhận key lạ rồi bỏ qua | [`SensorListModel.cpp:524-529`](../../src/core/SensorListModel.cpp) | `{"a":1,"c":1.88}` được lưu, không có tác dụng. Cấu hình "trông như đã làm gì đó" |
| E6 | `refreshAnyAlarmBit()` trộn `kStatusErr` vào bit alarm | [`ModbusTcpServerService.cpp:167-181`](../../src/network/modbus/ModbusTcpServerService.cpp) | Lệch `modbus-map-v2.md:26` ("An alarm is not a device error") |
| E7 | `m_errorCount` không có binding QML; `lastUpdate` không được render | `MonitorController.h`, `MonitorView.qml` | Người vận hành không thấy lỗi đang tích luỹ |

---

## 4. Câu hỏi "có hỗ trợ cộng/nhân 2+ thanh ghi không?"

**Không.** `Formula::applyFormula` chỉ affine một đầu vào
([`Formula.cpp:19-27`](../../src/utils/modbus/Formula.cpp)). Không có khái niệm
nhiều thanh ghi nguồn, không có phép toán giữa cảm biến.

Bẫy thật đi kèm: Advanced JSON **nhận** key lạ rồi bỏ qua (E5). Người dùng viết
`{"a":1,"c":1.88}` tưởng đã cấu hình được phép nhân, nhưng runtime chỉ đọc `a` và `b`.

---

## 5. Câu hỏi "thiếu tính năng so với OSG?"

**Đúng về kỹ thuật, sai về đối tượng so sánh.**

OSG EV24 có model 6 `DEPENDENCY` + protocol 5 `CUSTOMIZE`
([`logger-osg-ev24.md:203-208`](../../../modbus_analog_bridge/docs/devices/logger-osg-ev24.md)),
tức cơ chế công thức tổng quát. data-logger chỉ có affine một đầu vào. Thiếu thật.

Nhưng data-logger **không thể đọc MIR 9000e**: nó chỉ có
`QModbusRtuSerialClient` ([`ModbusWorker.h:95`](../../src/network/modbus/ModbusWorker.h),
tạo ở `:79` và `:166`), **zero** `QModbusTcpClient` trong `src/`. MIR phơi dữ liệu
qua Modbus TCP. Vậy dù có thêm công thức, data-logger vẫn không có nguồn NO/NO₂ để cộng.

Bài NOx đã được giải ở đúng tầng — `modbus_analog_bridge`:
`sourceTerms` ([`BridgeConfig.h:24-33`](../../../modbus_analog_bridge/src/core/BridgeConfig.h)),
`combineTerms` ([`ScalingEngine.cpp:30-56`](../../../modbus_analog_bridge/src/core/ScalingEngine.cpp)),
đã xác minh thực địa trên DAT `.207`.

Ba luật an toàn của bridge **đáng copy** cho Phase 3:
1. Không cộng thiếu term ([`BridgeEngine.cpp:57-90`](../../../modbus_analog_bridge/src/core/BridgeEngine.cpp)).
2. Chỉ tuyến tính, không biểu thức tự do ([`user-guide.md:150-151`](../../../modbus_analog_bridge/docs/user-guide.md)).
3. Lỗi ⇒ `Unknown`/`—`, không giữ số cũ ([`safety-and-fail-safe.md:52-56`](../../../modbus_analog_bridge/docs/safety-and-fail-safe.md)).

---

## 6. Sai sót trong các khẳng định ban đầu (cần ghi lại)

Ba điểm cần đính chính để không lặp lại:

1. **"Không có cơ chế liên hệ giữa cảm biến"** — không chính xác. `analog_digital_link`
   là quan hệ thật giữa cảm biến, dùng cho DI → status (và DO). Nhưng nó **không bao
   giờ** ảnh hưởng value, nên kết luận về `sourceTerms` vẫn đúng.
2. **"Một cảm biến chết làm sập toàn trạm"** — chỉ đúng với nhánh awaiter timeout,
   không phải nhánh `reply->error()`. Nhánh sau mới là nhánh thường gặp.
3. **"Không có stale timeout trong contract"** — đúng về mặt chữ, nhưng contract v2
   **đã có** bit stale (`+1` bit2) và `0xFFFF` ở `+4`. Vấn đề không phải thiếu chỗ
   chứa, mà là phía ghi không bao giờ set chúng. Vì vậy Phase 1 **không** cần đổi map.

Ngoài ra: `AGENTS.md` ghi *"Modbus TCP register map v1"* trong khi code phát
`kMapVersion = 2` ([`ModbusTcpServerService.h:51`](../../src/network/modbus/ModbusTcpServerService.h))
và README đã mô tả v2. Đã sửa trong đợt này.

---

## 7. Những gì **không** kiểm được trong đợt này

- Không chạy `ctest` (read-only). Số test hiện có: **30** mục CTest, đọc từ
  [`tests/CMakeLists.txt`](../../tests/CMakeLists.txt).
- Không kiểm tra trên phần cứng thật. Mọi kết luận về timing (`replyWaitMs` vs RTU
  timeout) là suy ra từ hằng số trong code, **chưa đo thực tế**.
- Không xác minh được DB trạm đang chạy thật có schema khớp `kSchemaVersion = 1` hay
  không. Migration Phase 2 phải test trên **bản copy** DB thật trước.
