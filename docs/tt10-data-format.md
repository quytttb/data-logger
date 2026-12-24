# TT10 data format (Thông tư 10/2021 — Phụ lục 15)

## File naming

| App field | DB column | TT10 | Example |
|-----------|-----------|------|---------|
| `filePrefix` | `file_prefix` | `TenTinh_TenCoSo_TenTram_` | `HN_ABCD_NUO001_` |
| `fileSuffix` | `file_suffix` | `Thoigian` (Qt date pattern) | `yyyyMMddHHmmss` |
| `serverBaseFolder` | `server_base_folder` | Station folder (`TenTram`) | `NUO001` |
| `serverTimeFolder` | `server_time_folder` | Date subfolder | `yyyy/MM/dd` |

**File name:** `filePrefix + QDateTime::toString(fileSuffix) + ".txt"`

**Remote directory:** `ftpRemotePath` + `serverBaseFolder` + formatted `serverTimeFolder`

## File content (TAB-separated)

Mỗi cảm biến ANALOG đang hoạt động có `transmit_enabled` là **một dòng riêng**
gồm đúng 5 trường TAB (không gộp nhiều cảm biến trên một dòng):

`sensor_symbol` TAB `value` TAB `unit` TAB `timestamp` TAB `status` LF

- **sensor_symbol:** `sensor.sensorSymbol` (Bảng 34 TT10); fallback: `sensor.name`;
  rỗng hoặc chứa TAB/CR/LF ⇒ bỏ kênh (không tạo dòng sai cột).
- **value:** trung bình cộng các mẫu hợp lệ trong cửa sổ, làm tròn theo
  `sensor.decimals`; không bao giờ ghi NaN/Inf.
- **timestamp:** mốc cuối cửa sổ, `yyyyMMddHHmmss`.
- **status:** chỉ mã TT10 thật `00`/`01`/`02`, lấy theo ưu tiên
  `02 > 01 > 00` trên các mẫu hợp lệ. Không bịa mã.

### Cửa sổ báo cáo (fail-closed)

- Cửa sổ nửa mở `[from, to)` theo thời gian tuyệt đối (so mili-giây canonical,
  không so chuỗi ISO).
- Chỉ chấp nhận mẫu có giá trị hữu hạn và mã `00`/`01`/`02`. Mẫu `03` (bảo trì
  nội bộ), mã lạ, thiếu giá trị hoặc timestamp lỗi trong cửa sổ ⇒ **bỏ toàn bộ
  kênh** kèm chẩn đoán; không bỏ qua mẫu xấu để dùng mẫu xung quanh.
- Nhịp mẫu phải phủ cửa sổ: mẫu đầu cách `from` và mẫu cuối cách `to` không quá
  `pollInterval + 1s` (bounded jitter + chu kỳ flush DB 1s); khoảng hở giữa hai
  mẫu cũng không vượt ngưỡng đó. Thiếu mẫu đầu/giữa/cuối ⇒ bỏ kênh.
- Nếu không còn kênh nào hợp lệ: ghi `report_log.status = 'nodata'`, **không tạo
  file rỗng**, không upload. Bucket được đánh dấu đã xử lý để scheduler đi tiếp.
- Lỗi đọc DB/ghi file/ghi log ⇒ thử lại đúng cửa sổ (không tiến anchor); hết hạn
  retention 60 ngày thì bỏ bucket lỗi, không dựng lại dữ liệu lịch sử.

## Sensor UI

- ComboBox **Ký hiệu cảm biến** on add/edit (ANALOG only); suggestions from `SensorSymbols.symbols` (Bảng 34)
- Display label: `sensorSymbol_name` in Settings table and Monitor cards
- **Thông số truyền** tab: choose sensors, edit `sensorSymbol`, toggle `transmit_enabled`

## Status codes

| Code | TT10 | Notes |
|------|------|-------|
| `00` | Đang đo | |
| `01` | Hiệu chuẩn | |
| `02` | Báo lỗi | |
| `03` | — | Internal maintenance; **không ghi** ra báo cáo TT10 |

## Lưu trữ và FTP

- `sensor_data` và báo cáo đã hoàn tất (`success`/`nodata`) giữ **60 ngày**.
  Báo cáo còn trong hàng đợi (`pending`/`failed`) **không bao giờ bị xóa**.
- Hàng đợi FTP retry vô hạn theo batch tối đa 5 file/lượt, xoay vòng theo
  `updated_at` (file vừa lỗi về cuối hàng) để không làm đói file khác. Không
  upload file rỗng.
- `report_log.format_version`: `1` = dòng TT10 fail-closed hiện hành. Bản ghi
  cũ `format_version = 0` đang `pending`/`failed` được **giữ lại và hiển thị
  riêng** (`heldLegacyCount`), không tự động upload sau khi nâng cap FTP để
  tránh đẩy TXT lịch sử chưa xác minh lên Sở.
