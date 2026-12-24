# Nghiệm thu trước khi đưa Data Logger vào nhà máy

## Cặp phiên bản

- Edge: ghi commit của mã nguồn, version/kiến trúc và checksum của gói `.deb` thực tế dùng để nghiệm thu. Tag Edge `v2.8.2` đứng trước các thay đổi Modbus map v2 và không đại diện cho mã mới.
- Central: tại lần đối chiếu 2026-12-24, `../central_logger` trùng `origin/main` ở `f8a9497`, hỗ trợ map v2 và chỉ đọc từ Edge. Không ghép tag Central `v0.3.1` (v1) với Edge map v2.
- Pin gói khi cài; xác thực địa chỉ và SSH host key của **Pi thử nghiệm** trước khi chạy script. Kiểm tra `systemd` chạy chỉ xác nhận tiến trình, không thay cho kiểm tra mẫu đọc thực tế.

## Bằng chứng trên máy phát triển

- Edge build Release với Qt 6.11.1 trên x86-64: **31/31 CTest pass** (gồm test
  liên thông Central tùy chọn). Fixture monitor qua PTY: 12 kênh lỗi trước kênh
  tốt trong một lượt không làm dừng bus; giá trị kênh lỗi biến mất rồi hồi phục.
- Qt 6.11.1, Linux x86-64. `integration_modbus_test`: slave chạy được → slave khác im lặng → đọc lại slave tốt qua PTY Linux; **0 skipped**, không dùng `socat` hoặc simulator ngoài repo.
- Fixture PTY thứ hai đi qua `ModbusWorker` thật: một slave im lặng hoặc trả IEEE-754 NaN, slave còn lại vẫn trả mẫu. Bản chưa vá phát `dataReady` có giá trị đo cho khung NaN; fixture bắt được lỗi đó.
- Central `f8a9497`: build app Release x86-64 thành công; **9/9** CTest liên quan gồm REST/Modbus, reconnect, Add/Reload, ngưỡng chỉ đọc, hiển thị giá trị lỗi và lịch sử.
- `central_interop_test`: lấy `/config` và thanh ghi từ server Edge chạy thật trên loopback, rồi phân tích bằng mã Central `f8a9497`. Đã kiểm tra cả kênh `stale` rồi hồi phục trong khi kênh khác vẫn tốt.
- Fixture SQLite kiểm tra nâng v1 → v2, retention với nhiều offset và hàng đợi
  tệp đã thử hơn 5 lần. FTP được kiểm tra với server giả; script cài kiểm tra
  cục bộ/giả lập SSH, chưa gọi tới Pi hay đầu nhận thật.

Để kiểm tra tương thích hai repo bằng parser thật của checkout Central:

```bash
cmake -S . -B build-interop \
  -DDATALOGGER_CENTRAL_SOURCE_ROOT="$(realpath ../central_logger)" \
  -DCMAKE_PREFIX_PATH="${QT_DIR:?chỉ định kit Qt 6.11}"
cmake --build build-interop --target central_interop_test
QT_QPA_PLATFORM=offscreen ctest --test-dir build-interop -R '^central_interop_test$' --output-on-failure
```

## Điều kiện bật vận hành chính thức (còn nghiệm thu tại trạm)

1. Trên Pi/màn hình và bộ RS-485 thực tế, đọc tối thiểu hai kênh. Ngắt một đầu đo hoặc mô phỏng lỗi có kiểm soát; kênh đó chuyển thành không có dữ liệu trên kiosk/REST/Central, kênh khác tiếp tục. Cắm lại và kiểm tra nhận mẫu mới. Đối chiếu cả lịch sử, tín hiệu `00`/`01`/`02` từ thiết bị và cảnh báo ngưỡng độc lập. Không dùng relay DO của logger làm liên động an toàn độc lập; kiểm tra trạng thái vật lý của relay trước khi nối tải.
2. Dùng Central đúng bản để ghép QR/reload qua REST và đọc map v2 qua Modbus. Đối chiếu ID/đơn vị/ngưỡng/DI gắn kèm; chỉ cho Central truy cập qua mạng được kiểm soát. Không ghi token hoặc mật khẩu vào biên bản.
3. Đối chiếu TXT mẫu với đầu nhận thử: tên, đường dẫn, ký hiệu/đơn vị, múi giờ GMT+7, 5 trường TAB mỗi dòng, kỳ đủ/thiếu dữ liệu và trạng thái bảo trì. Dùng môi trường FTP thử để đo độ trễ, ngắt mạng qua nhiều lần thử lại và đối chiếu tệp nhận được khi có mạng lại. Không gửi dữ liệu thử lên đầu nhận chính thức.
4. Xác minh thời gian trên Pi khi khởi động lại mất mạng. Thử cắt điện có kiểm soát, kiểm tra DB và lượng mẫu có thể mất. Dự trù dung lượng đủ cho ≥60 ngày ở nhịp đo thật. Kiểm chứng phục hồi bằng bản sao SQLite nhất quán với WAL, thư mục cấu hình và gói đã pin trên thiết bị thử; không coi việc chỉ copy file `.db` đang mở là bản sao hợp lệ.

DB nâng schema lên v2. Nếu phải quay về gói cũ, **giữ lại DB v2** và dùng bản
sao DB/cấu hình trước nâng cấp trên máy thử. Không hạ `user_version` bằng tay.

Sau nâng cấp, nếu chưa có kỳ báo cáo mới đã hoàn thành thì Edge đợi đủ một
kỳ trước khi tạo TXT. Các tệp chờ định dạng cũ, bản ghi có tệp thiếu/rỗng và
tệp `.orphan` được giữ để đối soát, không tự gửi lại. Kiểm tra chúng trước khi
bật gửi chính thức; tăng retention không khôi phục dữ liệu đã bị xóa trước đó.

Map v2 có cờ chất lượng cho ANALOG. Các khối bit FC01/FC02 hiện không có
cờ stale riêng cho từng điểm DI/DO; không dùng chúng làm bằng chứng trạng thái
mới khi đường RTU của điểm tương ứng đang lỗi.
