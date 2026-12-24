# Data Logger

Ứng dụng giám sát cảm biến công nghiệp chạy trên **Raspberry Pi** (GUI cảm ứng, Modbus RTU, SQLite).

Đọc dữ liệu qua **Modbus RTU (RS-485)**, lưu trữ liên tục với **SQLite (WAL)**, hiển thị biểu đồ realtime qua **Qt 6.11 / QML**, và tự động kết xuất báo cáo **TXT** hoặc đồng bộ lên máy chủ bằng **FTP**.

---

## Stack công nghệ

| Thành phần | Công nghệ |
|---|---|
| **Backend** | C++20 |
| **Giao diện (UI)** | Qt 6.11 + QML (Qt Quick Controls 2 Material) |
| **Cơ sở dữ liệu** | SQLite 3 (WAL) — `QSqlDatabase` |
| **Giao thức công nghiệp** | Modbus RTU client — `QModbusRtuSerialClient`; Modbus TCP Server — `QModbusTcpServer` (chưa có TCP client, xem [`docs/plan/`](docs/plan/)) |
| **REST API** | `QHttpServer` (Qt HTTP Server) |
| **Build** | CMake 3.16+ với `qt_standard_project_setup` / `qt_add_qml_module` |
| **CI/CD** | GitHub Actions — build C++ + Qt apt on `ubuntu-latest` |

---

## Cấu trúc project

```
src/
├── app/           # Entry point + QML shell (Main.qml, views/)
├── components/    # QML tái sử dụng (shell/, layout/, sensor/)
├── core/          # Controllers + QML models
├── data/          # SQLite, models, repositories
├── network/       # Modbus RTU client, TCP server, REST API, workers
└── utils/         # AppPaths, Crypto, Formula, ModbusCodec, …

shared/logger-ui-kit/   # Theme + component M3 dùng chung với Central (submodule)
resources/              # Icons, app icon
```

Build layers (CMake): `utils → data → network → core → components → app`

---

- **Phần cứng**: Raspberry Pi (ARM64), màn hình cảm ứng 7", USB-RS485 Dongle.
- **OS**: Raspberry Pi OS 64-bit (Trixie trở lên)
- **Qt**: 6.11+ (CI dùng 6.11.1) từ [Qt Online Installer](https://www.qt.io/download) hoặc bộ kit tương đương đủ module; Qt 6.10 từ apt không đáp ứng yêu cầu CMake.
- **Compiler**: GCC 15+ (`g++-15`)

---

## Build

### Cài dependencies (Ubuntu / Raspberry Pi OS Trixie)

```bash
sudo apt-get install -y \
  cmake g++-15 \
  qt6-base-dev qt6-declarative-dev qt6-quickcontrols2-dev \
  qt6-serialbus-dev qt6-serialport-dev \
  qt6-httpserver-dev qt6-websockets-dev \
  qt6-graphs-dev qt6-quick3d-dev
```

### Sử dụng Qt Online Installer (khuyến nghị — Qt 6.11)

```bash
# Đặt đường dẫn Qt kit
export QT_DIR=$HOME/Qt/6.11.1/gcc_64

./build.sh Release
```

### Build thủ công với CMake

```bash
cmake -B build-release \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc-15 \
  -DCMAKE_CXX_COMPILER=g++-15 \
  -DCMAKE_PREFIX_PATH=$HOME/Qt/6.11.1/gcc_64   # bỏ nếu dùng apt

cmake --build build-release --parallel $(nproc)
```

Binary đầu ra: `build-release/bin/DataLogger`

---

## Chạy

```bash
# Qt từ Online Installer cần chỉ thư viện runtime
export LD_LIBRARY_PATH=$HOME/Qt/6.11.1/gcc_64/lib:$LD_LIBRARY_PATH

./build-release/bin/DataLogger
```

Nếu build với Qt từ apt thì không cần `LD_LIBRARY_PATH`.

---

## Tài liệu

Mục lục đầy đủ: [`docs/README.md`](docs/README.md).

| Tài liệu | Nội dung |
|---|---|
| [`docs/tt10-data-format.md`](docs/tt10-data-format.md) | Định dạng file TXT theo TT10 Phụ lục 15 |
| [`docs/provision-qr-v1.md`](docs/provision-qr-v1.md) | Schema QR ghép nối với Central |
| [`docs/plan/`](docs/plan/) | Plan + TODO đang triển khai |
| [`docs/walkthrough/`](docs/walkthrough/) | Nhật ký thực thi, bằng chứng lỗi |
| [`AGENTS.md`](AGENTS.md) | Quy tắc bắt buộc khi implement |

---

## Modbus TCP Server

Xuất dữ liệu realtime cho hệ tập trung (SCADA / Central App):

```
Cảm biến ──(Modbus RTU / RS-485)──▶ Data Logger (Master + TCP Slave) ──(Modbus TCP / LAN)──▶ Central App
```

Bật trong **Settings → Connection → Modbus TCP Server** (Enable, Bind, Port, Unit ID).

**Register map v2** — Holding Registers, Big-endian ABCD:

| Địa chỉ HR | Nội dung |
|------------|----------|
| `0` | Map version (= 2) |
| `1` | Logger status flags — bit0 polling, bit1 RTU connected, bit2 any alarm |
| `2..3` | Unix timestamp lần cập nhật cuối (uint32) |
| `4` | Sensor count đang map |
| `7` | Nhãn trạng thái tùy biến `03` (`0` = Maintenance) |
| `10 + i*8 + 0` | sensor_id (uint16) |
| `10 + i*8 + 1` | Per-sensor flags — bit0 valid, bit1 alarm, bit2 stale |
| `10 + i*8 + 2..3` | Giá trị (float32, ABCD) |
| `10 + i*8 + 4` | Mã TT10 0–3; `0xFFFF` nếu không biết |

Cờ chất lượng ở `+1` độc lập với mã TT10 ở `+4`; cảnh báo vượt ngưỡng
không tự đổi trạng thái thành `02`. Central mới đọc cả v1 và v2; Central cũ
chỉ đọc v1 sẽ từ chối map v2. Khi bàn giao, dùng bản Central từ `f10e2d0` trở
đi (ưu tiên `main` mới nhất), không ghép tag Central `v0.3.1` với Edge map v2. Chi tiết:
`central_logger/docs/contracts/modbus-map-v2.md`.

**Cổng mặc định**: `5020`. Để dùng cổng 502 chuẩn Modbus:

```bash
sudo setcap 'cap_net_bind_service=+ep' build-release/DataLogger
```

Test từ máy khác:

```bash
modpoll -m tcp -a 1 -p 5020 -r 0 -c 10 -t 4 <ip_logger>
```

---

## HTTP REST API

Bật trong **Settings → Connection → HTTP REST Server**.

| Method | Path | Auth | Mục đích |
|--------|------|------|----------|
| GET | `/api/v1/readings` | Bearer | Snapshot giá trị cảm biến hiện tại |
| GET | `/api/v1/config` | Bearer | Đọc cấu hình trạm + catalog cảm biến (gồm ngưỡng ANALOG) trong một snapshot |
| POST | `/api/v1/config` | Bearer | Cập nhật app-config và/hoặc patch ngưỡng `config.sensors[]` theo `expected_revision` |
| GET | `/api/v1/health` | **None** | Kiểm tra sức khỏe hệ thống (version, uptime, modbus, crypto) |

**Rate limit**: 10 yêu cầu/giây per IP → `429 Too Many Requests` (không khóa IP).

Test nhanh:

```bash
TOKEN="<bearer-token-từ-UI>"
curl http://<ip_logger>:8080/api/v1/readings -H "Authorization: Bearer $TOKEN"
```

### `GET /api/v1/config` & `POST /api/v1/config`

data-logger (edge) là **Source of Truth** cho cấu hình và ngưỡng cảnh báo cảm biến.
`GET /api/v1/config` đọc `revision` và danh sách `sensors[]` trong cùng một snapshot
transaction, bật `thresholds_writable: true`, và xuất `min_threshold` / `max_threshold`
(`null` khi chưa đặt) cho từng cảm biến `ANALOG`.
GET không tạo hoặc ghi bù cấu hình. Nếu không đọc được snapshot thì trả `500`,
không thay bằng catalog hay danh sách liên kết rỗng.

`POST /api/v1/config` hỗ trợ envelope v1 (`api_version: 1`, `request_id`,
`expected_revision`, `config`) để cập nhật app-config và/hoặc patch ngưỡng
`config.sensors[]` (`sensor_id`, `min_threshold`, `max_threshold`). Lệch
`expected_revision` trả `409 Conflict`; ID không hợp lệ, `min >= max` sau khi
ghép hoặc dư khóa trả `422 Unprocessable Entity` và rollback toàn bộ. Các trường
cảm biến khác (`decimals`, hệ số hiệu chuẩn, liên kết DI/DO) chỉ sửa tại edge.
Đường POST phẳng cũ chỉ dành cho app-config và không ghi ngưỡng.

**Central Logger chỉ đọc**: từ bản Central `e6b0fcc`, Central dùng
`GET /api/v1/config` khi Add/Reload và đọc live bằng Modbus FC03/FC02/FC01; Save
trong Central chỉ ghi cài đặt theo dõi của Central. Central **không** gửi POST và
bỏ qua `thresholds_writable` (edge vẫn trả `true` để tương thích client khác).
Endpoint POST, token, phân quyền và schema DB của edge **không đổi** — vẫn dành
cho client khác đang phụ thuộc đường ghi. Cấu hình và ngưỡng vẫn được sửa trực
tiếp tại kiosk; edge tiếp tục là Source of Truth.

Với cảm biến `DI` active, `sensors[]` bổ sung (additive) `analog_ids` (mảng ID
analog active đang gắn, theo thứ tự link), `parent_id` (analog đầu tiên) và
`di_type` (mã TT10 lấy từ link của `parent_id`; vắng khi chưa có link/mã). Central
cũ bỏ qua các khóa này. Contract v1 chỉ có một `di_type` cho mỗi DI: nếu các
liên kết của cùng một DI dùng mã khác nhau, nhãn attach-DI ở Central không phân
biệt được từng liên kết. Trạng thái TT10 của ANALOG vẫn đọc từ FC03 map v2 (`+4`).

```json
{
  "ok": true,
  "revision": 12,
  "thresholds_writable": true,
  "station_code": "DL-001",
  "station_name": "Data Logger",
  "poll_interval": 3,
  "serial_port": "/dev/ttyUSB0",
  "serial_baudrate": 9600,
  "sensors": [
    {
      "sensor_id": 1,
      "name": "Nhiệt độ",
      "unit": "°C",
      "sensor_type": "ANALOG",
      "decimals": 2,
      "report_index": 0,
      "active": true,
      "slave_id": 1,
      "register_address": 0,
      "min_threshold": 0.0,
      "max_threshold": 45.0
    },
    {
      "sensor_id": 7,
      "name": "Bơm lỗi",
      "unit": "",
      "sensor_type": "DI",
      "decimals": 4,
      "report_index": 7,
      "active": true,
      "slave_id": 1,
      "register_address": 3,
      "analog_ids": [1],
      "parent_id": 1,
      "di_type": "02"
    }
  ]
}
```

Khóa join với dữ liệu Modbus của edge:

- **ANALOG**: `sensors[].sensor_id` **==** `sensor_id` trên wire FC03 (cùng là primary key DB). Central
  gắn live value + `decimals` + ngưỡng + history theo khóa này.
- **DI/DO**: map theo **bit index** của FC02/FC01, bằng `sensors[].register_address`.
  (`decimals` không áp dụng cho DI/DO — hiển thị ON/OFF.)

> `config_revision` tăng mỗi khi cấu hình thay đổi — **bao gồm cả thêm/sửa/xóa cảm biến**
> (đổi `decimals`, threshold, scaling...) — để Central có thể phát hiện drift nếu cần.

---

## Tính năng

| Module | Mô tả |
|---|---|
| **Modbus Tester** | Kiểm tra cổng serial, quét dải địa chỉ của một slave, đọc/ghi thủ công |
| **Modbus TCP Server** | Xuất dữ liệu realtime cho SCADA / Central App qua LAN |
| **Monitor** | Polling tự động, hiển thị giá trị realtime, trending chart (Qt Graphs) |
| **Lịch sử** | Tra cứu dữ liệu quá khứ theo dải thời gian |
| **Báo cáo** | Sinh file báo cáo TXT và gửi định kỳ qua FTP |
| **Settings** | Cấu hình trạm, Modbus, cảm biến, FTP, REST API |
| **Bảo mật** | Mật khẩu mã hóa AES lưu trong SQLite; **crypto degraded flag** cảnh báo khi fallback |
| **Health & Rate-limit** | `GET /api/v1/health` (no auth), **rate-limit 10 req/s per IP** |

---

## Tài khoản kiosk, audit và hiệu chuẩn

### Đăng nhập và quyền

- Thanh tab chính của Settings chỉ hiện biểu tượng: bánh răng **General**, mắt
  xích **Connection**, mũi tên lên **Server**, chip **Sensors** và nhóm người
  **Users**. Tên tab vẫn có trong tooltip và thông tin trợ năng.
- Sau khởi động, **Monitoring, History, Trending và các bộ lọc** dùng được ngay,
  không cần đăng nhập. Polling nền tiếp tục chạy; màn xác thực chỉ mở khi người
  dùng chọn chức năng được bảo vệ và có thể hủy để trở lại màn đang xem.
- Nếu DB chưa có tài khoản, lần đầu mở chức năng được bảo vệ sẽ yêu cầu tạo
  **admin**; không có mật khẩu mặc định. Xác thực kiosk tách biệt màn khóa thiết
  bị theo license. Sau khởi động lại, thao tác được bảo vệ yêu cầu đăng nhập lại.
- Xem dữ liệu không cần tài khoản; **viewer** chỉ có quyền xem; **operator**
  dùng Modbus Tester và hiệu chuẩn;
  **admin** có thêm quyền cấu hình cảm biến/hệ thống, quản lý tài khoản và xem
  audit. Quyền áp dụng ở backend, không chỉ ẩn nút.
- Admin quản lý tài khoản tại **Settings → Users → Users**; chọn một dòng rồi
  dùng nút sửa/xóa, hoặc bỏ chọn để thêm tài khoản. Màn sửa cho phép đổi tên
  hiển thị, vai trò, tắt/bật và đặt lại mật khẩu; chọn tài khoản của mình để
  đổi mật khẩu cá nhân. Tài khoản mới hoặc vừa reset phải tự đổi mật khẩu khi
  đăng nhập. Không thể tự xóa/tắt/giáng quyền tài khoản đang dùng hoặc xóa,
  vô hiệu hóa hay giáng quyền admin cuối cùng. Xóa tài khoản giữ lịch sử audit
  và hiệu chuẩn, gồm snapshot tên người dùng.
- Mật khẩu 8–128 ký tự, có ít nhất một chữ và một chữ số, khác username; lưu
  bằng PBKDF2-HMAC-SHA256, 600.000 vòng và salt riêng, không lưu plaintext.
  Sau 5 lần sai liên tiếp tài khoản tạm khóa 60 giây; các đợt sai tiếp theo
  tăng dần, tối đa 15 phút. Sau 5 phút không thao tác, chỉ phiên có quyền bị
  khóa: Monitoring/History/Trending vẫn hiển thị và sử dụng bình thường; nếu
  đang ở Settings/Tester thì quay về Monitoring. Khi chọn lại chức năng được
  bảo vệ, nhập mật khẩu để mở khóa hoặc chuyển tài khoản.
- Không có cơ chế khôi phục admin qua mạng. Với thiết bị thử nghiệm, việc tạo
  lại DB là thao tác **mất toàn bộ dữ liệu và cấu hình**; chỉ làm khi đã được
  cho phép. Với thiết bị vận hành cần quy trình khôi phục riêng được phê duyệt.

### Audit

- **Settings → Users → Audit log** chỉ dành cho admin, có bộ lọc và phân trang; log gồm
  đăng nhập, quản lý tài khoản, cấu hình và áp dụng hiệu chuẩn. Ghi cấu hình từ
  REST dùng actor `remote_device` và địa chỉ nguồn, **không** giả làm người dùng
  kiosk. Bearer token vẫn là credential thiết bị như contract v1.
- Audit chỉ ghi các trường được chọn, không ghi mật khẩu, hash, REST token,
  mật khẩu FTP, JSON hệ số nâng cao hoặc ghi chú hiệu chuẩn tự do. Thay đổi
  cấu hình/hiệu chuẩn và audit liên quan được commit cùng transaction; lỗi ghi
  audit làm rollback thao tác. Các sự kiện độc lập như đăng nhập/đăng xuất được
  ghi best-effort và cảnh báo nếu DB không sẵn sàng.
- Retention audit là **365 ngày**, dọn định kỳ; chưa có chức năng export hay
  endpoint REST audit. Log không bất biến/chống sửa tuyệt đối: người có quyền
  hệ điều hành và truy cập DB vẫn có thể thay đổi nó.

### Hiệu chuẩn đa điểm

1. Đăng nhập operator/admin, mở **Monitor** và bấm **Calibrate** trên thẻ
   analog hoặc nút bút chì trong chế độ danh sách.
2. Nhập ít nhất hai cặp giá trị thô và giá trị chuẩn; thêm/xóa điểm tùy nhu
   cầu. Kiểm tra hệ số `a`, `b`, R² và sai số từng điểm, thêm ghi chú nếu cần,
   rồi xác nhận **Apply calibration**. R² chỉ thể hiện độ khớp, **không phải
   chứng nhận đạt chuẩn**.
3. Phiên và điểm được lưu để tra cứu. Lịch sử chỉ được nạp lại khi người dùng
   chọn; một phiên cũ có thể không còn tương ứng hệ số hiện hành nếu admin đã
   sửa thủ công. Hệ số đang áp dụng được lưu dạng `{"a":...,"b":...}`; khi
   monitoring đang chạy, polling được khởi động lại để nạp hệ số mới.

Admin vẫn có thể nhập `a`, `b` thủ công tại **Settings → Sensors → Scaling &
Alarms**, hoặc chỉnh JSON nâng cao. Hệ số cũ không tự sinh điểm hiệu chuẩn;
JSON chưa hiểu rõ, kể cả `coeffs` legacy, được giữ ở chế độ Advanced. Việc xóa
cảm biến cũng xóa lịch sử hiệu chuẩn của cảm biến đó theo khóa ngoại.

### Kiểm thử trên Raspberry Pi

Các test mới được đăng ký với CTest (`password_hasher_test`, `auth_data_test`,
`auth_service_test`, `audit_test`, `calibration_dao_test`, `calibration_test`,
`sensor_form_test`, `rest_config_test`). Trên Pi có bộ công cụ Qt 6.11 phù hợp:

```bash
cmake --build build-release --target password_hasher_test auth_data_test auth_service_test audit_test calibration_dao_test calibration_test sensor_form_test rest_config_test monitor_table_model_test tt10_test
cd build-release
QT_QPA_PLATFORM=offscreen ctest --output-on-failure -R '^(password_hasher_test|auth_data_test|auth_service_test|audit_test|calibration_dao_test|calibration_test|sensor_form_test|rest_config_test|monitor_table_model_test|tt10_test)$'
```

`integration_modbus_test` chạy trên Linux (x86-64 và ARM64); test mở serial
thật qua cặp PTY để xác nhận một slave im lặng không ngăn đọc tiếp slave khác.
Không cần `socat`, `pymodbus` hay repo mô phỏng lân cận. Đây không phải test
kiểm tra dongle và dây RS-485 tại trạm.

Trước khi đưa vào vận hành cần kiểm tra trên chính Pi/màn hình: tốc độ đăng
nhập, khóa/mở phiên, hiệu chuẩn khi đang polling, khởi động lại và mất điện giữa
lần ghi; sau đó kiểm tra lại TT10/FTP và kết nối Central qua REST/QR/Modbus.
Không coi kiểm tra cú pháp trên máy phát triển là thay thế các thử nghiệm này.
Xem [checklist nghiệm thu nhà máy](docs/walkthrough/factory-preflight.md).
Gói `.deb` khởi động lại kiosk khi cài; sao lưu trước và thử phục hồi trên thiết
bị dự phòng, không nâng cấp trực tiếp trong ca đo mà chưa có phương án quay lui.

---

## Log

```bash
# Application log
tail -f logs/app.log

# SystemD (khi chạy dưới service)
journalctl -u datalogger -f
```

---

## CI/CD

- `ci.yml`: push / PR `main` — build Debug + `ctest`.
- `dev-build.yml`: push `main` (source, flags, packaging, workflow) — build ARM64
  trên `ubuntu-24.04-arm`, upload artifact `data-logger-dev-deb-arm64-<sha>`
  kèm `SHA256SUMS-deb.txt` (giữ 7 ngày).
- `build-release.yml`: tag `v*.*.*` hoặc `workflow_dispatch` (`tag`, `rebuild`;
  `workflow_dispatch` tự tạo tag còn thiếu tại commit được chọn nếu tag lớn hơn
  tag mới nhất):
  1. Resolve tag → commit nguồn. Nếu `dev-build.yml` của đúng commit đó thành
     công, version khai báo trong `CMakeLists.txt` khớp tag và artifact còn hạn,
     workflow tải lại artifact, xác minh SHA-256 cùng định danh gói
     (`data-logger-app`, version, `arm64`) rồi phát hành mà không build lại.
  2. Không có artifact dùng được hoặc `rebuild=true` → build `.deb` từ đúng tag,
     ghi checksum và xác minh tương tự trước khi phát hành.
  3. GitHub Release đính kèm `data-logger-app_*_arm64.deb` và
     `SHA256SUMS-deb.txt`.

*(Dự án được bảo trì nội bộ.)*
