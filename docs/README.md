# Tài liệu — Data Logger (Edge)

## Spec đang hiệu lực (đọc trước)

| Tài liệu | Nội dung |
|---|---|
| [`../README.md`](../README.md) | Stack, build, Modbus TCP map v2, REST API |
| [`tt10-data-format.md`](tt10-data-format.md) | Định dạng file TXT theo TT10 Phụ lục 15 — **spec chính thức** |
| [`provision-qr-v1.md`](provision-qr-v1.md) | Schema QR ghép nối với Central (`central-logger-provision/v1`) |
| [`ui/material3-component-guidelines.md`](ui/material3-component-guidelines.md) | Palette, token, component kit + quy ước UI |
| [`../AGENTS.md`](../AGENTS.md) | Quy tắc bắt buộc khi implement |

Contract chia sẻ với `central_logger` **không** nằm trong repo này — bản gốc ở
`central_logger/docs/contracts/`. Xem mục *Frozen contracts* trong `AGENTS.md`.

## Công việc đang triển khai

### Đồng bộ Central chỉ đọc (2026-11-24)

**Tiến độ:** hoàn tất Phase 1–6 — build + **29/29 CTest PASS** trên Pi 4 ARM64;
còn nghiệm thu phần cứng H1–H5.

| Tài liệu | Nội dung |
|---|---|
| [`plan/central-read-only-alignment.md`](plan/central-read-only-alignment.md) | **Luồng hiện tại** — Central chỉ GET `/config`; giữ POST/token/schema; bổ sung field DI (additive) |
| [`plan/central-read-only-alignment-todo.md`](plan/central-read-only-alignment-todo.md) | Checklist theo phase + nghiệm thu phần cứng H1–H5 |
| [`walkthrough/central-read-only-alignment.md`](walkthrough/central-read-only-alignment.md) | Baseline git, lỗi build WIP, bằng chứng `file:line`, kết quả test mốc |

### Chất lượng dữ liệu và nghiệm thu nhà máy

Bản sửa trước triển khai đã xử lý mất dữ liệu theo kênh RTU, xuất TT10,
retention và gửi bù FTP. Xem [bằng chứng và checklist nghiệm thu](walkthrough/factory-preflight.md).
Các phần mở rộng Modbus TCP client và cảm biến phái sinh vẫn theo kế hoạch;
không coi việc sửa chất lượng dữ liệu là hoàn tất các phần đó.

| Tài liệu | Nội dung |
|---|---|
| [`plan/data-quality-and-io-expansion.md`](plan/data-quality-and-io-expansion.md) | Chất lượng dữ liệu → Modbus TCP client → cảm biến phái sinh |
| [`plan/data-quality-todo.md`](plan/data-quality-todo.md) | Checklist theo phase — cập nhật tiến độ tại đây |
| [`walkthrough/data-quality.md`](walkthrough/data-quality.md) | Bằng chứng `file:line` của lỗi N1–N7 + lỗi bổ sung E1–E7 |

## Tra cứu lịch sử

| Tài liệu | Nội dung |
|---|---|
| [`plan/rbac-audit-calibration.md`](plan/rbac-audit-calibration.md) | Plan RBAC / audit / hiệu chuẩn đa điểm — **đã triển khai** (commit `c53b583`, `fd59ab4`) |
| [`catalogue/TT10-REVIEW.md`](catalogue/TT10-REVIEW.md) | Rà soát điều khoản TT10 trước nghiệm thu |
| [`catalogue/`](catalogue/), [`user-manual/`](user-manual/) | Tài liệu thương mại + hướng dẫn vận hành (sinh PDF) |
| [`raspberry-pi-waveshare-display.md`](raspberry-pi-waveshare-display.md) | Cấu hình màn hình Waveshare trên Pi |

**Mâu thuẫn** giữa bất kỳ tài liệu nào và `tt10-data-format.md` hoặc contract trong
`central_logger/docs/contracts/` → theo spec/contract (hoặc hỏi user nếu contract cần đổi).

## Thư mục

```
docs/
├── plan/           # plan + todo đang triển khai
├── walkthrough/    # nhật ký thực thi, bằng chứng
├── ui/             # guideline Material 3
├── catalogue/      # catalogue + datasheet (HTML → PDF)
└── user-manual/    # hướng dẫn sử dụng (script → HTML → PDF)
```
