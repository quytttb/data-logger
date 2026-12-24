#!/usr/bin/env bash
# Hàm dùng chung cho các script cài .deb lên Pi kiosk (dev build / release).
# Được source bởi install-pi.sh và install-pi-release.sh — không chạy trực tiếp.
#
# Yêu cầu trước khi source: PI_HOST, PI_USER, PI_PASSWORD, VERIFY_TIMEOUT,
# SSH_OPTS (mảng), hàm die/info đã định nghĩa.

# Kết quả preflight .deb nguồn gần nhất (pi_detect_source_deb).
PI_DEB_NAME=""
PI_DEB_PACKAGE=""
PI_DEB_VERSION=""
PI_DEB_ARCH=""

# Kết quả verify của lần gọi verify_pi gần nhất:
#   "polling"        = thấy "Polling started" trong lần chạy hiện tại
#   "uncommissioned" = service active nhưng chưa có bằng chứng polling
PI_VERIFY_STATE=""

pi_ssh() { sshpass -e ssh "${SSH_OPTS[@]}" "${PI_USER}@${PI_HOST}" "$@"; }

# Chép file local $1 tới đường dẫn remote $2 (caller chỉ truyền path đã kiểm tra).
pi_scp() {
    sshpass -e scp "${SSH_OPTS[@]}" "$1" "${PI_USER}@${PI_HOST}:$2"
}

# Dọn đúng file gói + thư mục staging do script tạo: best-effort, một lần,
# giới hạn thời gian, chỉ rm -f + rmdir (không rm -rf), bỏ qua nếu path
# không khớp regex cố định.
pi_cleanup_staging() {
    local staging_dir="$1"
    local deb_name="$2"
    [[ "$staging_dir" =~ ^/tmp/data-logger-install\.[A-Za-z0-9]{6}$ ]] || return 0
    [[ "$deb_name" =~ ^[A-Za-z0-9._+-]+\.deb$ ]] || return 0
    local staged_path="${staging_dir}/${deb_name}"
    local cleanup_cmd="rm -f -- '${staged_path}' && rmdir -- '${staging_dir}'"
    if command -v timeout >/dev/null 2>&1; then
        timeout 20s sshpass -e ssh "${SSH_OPTS[@]}" "${PI_USER}@${PI_HOST}" "$cleanup_cmd" \
            >/dev/null 2>&1 || true
    else
        pi_ssh "$cleanup_cmd" >/dev/null 2>&1 || true
    fi
}

# InvocationID hiện tại của service (rỗng nếu chưa có/không đọc được).
pi_current_invocation_id() {
    pi_ssh 'systemctl show -p InvocationID --value datalogger.service' \
        2>/dev/null | tr -d '[:space:]' || true
}

# Kiểm tra file .deb nguồn trước khi cài: phải là data-logger-app/arm64,
# và nếu có $2 (version mong đợi, vd. từ tag release) thì Version phải khớp.
# Đặt các biến PI_DEB_NAME/PACKAGE/VERSION/ARCH cho caller dùng tiếp.
pi_detect_source_deb() {
    local deb="$1"
    local expected_version="${2:-}"
    [[ -f "$deb" ]] || die "không thấy file gói: $deb"
    PI_DEB_NAME="$(basename "$deb")"
    [[ "$PI_DEB_NAME" =~ ^[A-Za-z0-9._+-]+\.deb$ ]] \
        || die "tên gói không hợp lệ: $PI_DEB_NAME"

    # Định danh gói nguồn lấy từ chính file .deb (không suy đoán qua md5 binary).
    PI_DEB_PACKAGE="$(dpkg-deb -f "$deb" Package 2>/dev/null)" \
        || die "không đọc được Package từ $PI_DEB_NAME (cần dpkg-deb)."
    PI_DEB_VERSION="$(dpkg-deb -f "$deb" Version 2>/dev/null)" \
        || die "không đọc được Version từ $PI_DEB_NAME."
    PI_DEB_ARCH="$(dpkg-deb -f "$deb" Architecture 2>/dev/null)" \
        || die "không đọc được Architecture từ $PI_DEB_NAME."
    [[ -n "$PI_DEB_PACKAGE" && -n "$PI_DEB_VERSION" && -n "$PI_DEB_ARCH" ]] \
        || die "gói $PI_DEB_NAME thiếu Package/Version/Architecture."
    [[ "$PI_DEB_PACKAGE" == "data-logger-app" ]] \
        || die "gói nguồn phải là data-logger-app (nhận: $PI_DEB_PACKAGE)."
    [[ "$PI_DEB_ARCH" == "arm64" ]] \
        || die "gói nguồn phải kiến trúc arm64 (nhận: $PI_DEB_ARCH)."
    if [[ -n "$expected_version" && "$PI_DEB_VERSION" != "$expected_version" ]]; then
        die "phiên bản gói nguồn $PI_DEB_VERSION không khớp phiên bản mong đợi $expected_version."
    fi
}

# Chép $1 (file .deb local) lên Pi, dpkg -i, xác nhận đúng định danh gói nguồn.
# $2 (tuỳ chọn): version mong đợi (release installer truyền version từ tag).
deploy_deb_to_pi() {
    local deb="$1"
    pi_detect_source_deb "$deb" "${2:-}"
    local deb_name="$PI_DEB_NAME" pkg="$PI_DEB_PACKAGE"
    local version="$PI_DEB_VERSION" arch="$PI_DEB_ARCH"

    command -v sha256sum >/dev/null 2>&1 || die "thiếu lệnh sha256sum."
    local sha_line="" source_sha256=""
    sha_line="$(sha256sum "$deb")" || die "không tính được SHA-256 của $deb_name."
    source_sha256="${sha_line%% *}"
    [[ "$source_sha256" =~ ^[0-9a-f]{64}$ ]] \
        || die "SHA-256 nguồn không hợp lệ cho $deb_name."

    local prev_invocation=""
    prev_invocation="$(pi_current_invocation_id)"

    info "Tạo thư mục staging riêng trên Pi..."
    local staging_dir=""
    if ! staging_dir="$(pi_ssh 'mktemp -d /tmp/data-logger-install.XXXXXX' 2>/dev/null)"; then
        die "không tạo được thư mục staging trên Pi."
    fi
    if [[ ! "$staging_dir" =~ ^/tmp/data-logger-install\.[A-Za-z0-9]{6}$ ]]; then
        die "đường dẫn staging trả về không hợp lệ — hủy cài."
    fi
    local staged_path="${staging_dir}/${deb_name}"

    info "Chép lên Pi..."
    if ! pi_scp "$deb" "$staged_path"; then
        pi_cleanup_staging "$staging_dir" "$deb_name"
        die "scp thất bại — kiểm tra Pi có online và PI_PASSWORD đúng không."
    fi

    # Xác minh đúng byte gói nguồn trước khi gọi sudo/dpkg -i.
    local staged_sha_line="" staged_sha256=""
    if ! staged_sha_line="$(pi_ssh "sha256sum '${staged_path}'" 2>/dev/null)"; then
        pi_cleanup_staging "$staging_dir" "$deb_name"
        die "không tính được SHA-256 gói staged trên Pi — hủy cài."
    fi
    staged_sha256="${staged_sha_line%% *}"
    if [[ ! "$staged_sha256" =~ ^[0-9a-f]{64}$ || "$staged_sha256" != "$source_sha256" ]]; then
        pi_cleanup_staging "$staging_dir" "$deb_name"
        die "SHA-256 gói staged không khớp gói nguồn — hủy cài."
    fi

    info "Cài đặt (dpkg -i)..."
    local install_rc=0
    # Mật khẩu chỉ đi qua stdin của `sudo -S`, không chèn vào argv lệnh remote.
    printf '%s\n' "$PI_PASSWORD" \
        | pi_ssh "sudo -S -p '' dpkg -i '${staged_path}'" 2>&1 \
        | tail -3 || install_rc=$?
    pi_cleanup_staging "$staging_dir" "$deb_name"
    (( install_rc == 0 )) || die "dpkg -i thất bại trên Pi (mã ${install_rc})."

    local new_invocation=""
    new_invocation="$(pi_current_invocation_id)"
    if [[ -n "$prev_invocation" && "$new_invocation" == "$prev_invocation" ]]; then
        die "datalogger.service chưa restart sau khi cài (InvocationID không đổi) — kiểm tra postinst/systemd."
    fi

    info "Xác nhận gói đã cài khớp gói nguồn ${pkg} ${version} (${arch})..."
    local installed="" status="" inst_pkg="" inst_ver="" inst_arch=""
    if ! installed="$(pi_ssh "dpkg-query -W -f='\${Status}|\${Package}|\${Version}|\${Architecture}\n' '${pkg}' 2>/dev/null")"; then
        die "không xác nhận được gói ${pkg} trên Pi (dpkg-query lỗi)."
    fi
    [[ "$installed" != *$'\n'* ]] || die "dpkg-query trả nhiều dòng cho gói ${pkg}."
    IFS='|' read -r status inst_pkg inst_ver inst_arch <<< "$installed" || true
    if [[ "$status" != "install ok installed" || "$inst_pkg" != "$pkg" \
          || "$inst_ver" != "$version" || "$inst_arch" != "$arch" ]]; then
        die "gói cài trên Pi không khớp gói nguồn: mong đợi ${pkg} ${version} (${arch}), nhận '${installed:-<rỗng>}'."
    fi
    info "Đã xác nhận ${pkg} ${version} (${arch}) ở trạng thái install ok installed."
}

# Verify full sau cài: service active + journal chỉ thuộc lần chạy hiện tại.
verify_pi() {
    info "Verify service..."
    PI_VERIFY_STATE=""
    local active="" deadline launch_log="" journal_cmd="" invocation_id="" active_since=""
    local main_pid="" badlog=""

    active="$(pi_ssh 'systemctl is-active datalogger.service' 2>/dev/null || true)"
    [[ "$active" == "active" ]] || die "service không active (đang: ${active:-không rõ})."

    # Lọc journal theo đúng lần chạy hiện tại: ưu tiên InvocationID, fallback
    # ActiveEnterTimestamp. Không dùng mốc "5 min ago" vì có thể lẫn log lần trước.
    invocation_id="$(pi_current_invocation_id)"
    if [[ "$invocation_id" =~ ^[0-9a-f]{32}$ ]]; then
        journal_cmd="journalctl -u datalogger.service _SYSTEMD_INVOCATION_ID=${invocation_id} --no-pager"
    else
        active_since="$(pi_ssh 'systemctl show -p ActiveEnterTimestamp --value datalogger.service' 2>/dev/null || true)"
        active_since="${active_since%$'\n'}"
        if [[ -z "${active_since//[[:space:]]/}" || "$active_since" == *"'"* || "$active_since" == *$'\n'* ]]; then
            die "không xác định được mốc bắt đầu lần chạy hiện tại của datalogger.service để lọc journal."
        fi
        journal_cmd="journalctl -u datalogger.service --since '${active_since}' --no-pager"
    fi

    deadline=$((SECONDS + VERIFY_TIMEOUT))
    while (( SECONDS < deadline )); do
        launch_log="$(pi_ssh "$journal_cmd" 2>/dev/null || true)"
        if grep -q "Polling started" <<< "$launch_log"; then
            PI_VERIFY_STATE="polling"
            break
        fi
        sleep 5
    done

    if [[ -z "$PI_VERIFY_STATE" ]]; then
        # Chỉ kiểm tra service còn sống để phân biệt chết service với chưa cấu
        # hình cảm biến; KHÔNG suy ra đã polling chỉ vì process còn sống.
        active="$(pi_ssh 'systemctl is-active datalogger.service' 2>/dev/null || true)"
        [[ "$active" == "active" ]] \
            || die "quá ${VERIFY_TIMEOUT}s chưa thấy 'Polling started' và service không active (đang: ${active:-không rõ})."
        main_pid="$(pi_ssh 'systemctl show -p MainPID --value datalogger.service' 2>/dev/null | tr -d '[:space:]' || true)"
        [[ "$main_pid" =~ ^[1-9][0-9]*$ ]] \
            || die "quá ${VERIFY_TIMEOUT}s chưa thấy 'Polling started' và service không có process đang chạy (MainPID=${main_pid:-?})."
        PI_VERIFY_STATE="uncommissioned"
        echo "Chú ý: chưa thấy 'Polling started' trong lần chạy hiện tại — service vẫn active nhưng"
        echo "chưa xác nhận polling (uncommissioned; có thể Pi chưa cấu hình cảm biến)."
    fi

    # Chỉ quét lỗi trong log của đúng lần chạy hiện tại.
    launch_log="$(pi_ssh "$journal_cmd" 2>/dev/null || true)"
    badlog="$(grep -E "SEGV|TypeError|NOT NULL|SensorDao::save error" <<< "$launch_log" | head -5 || true)"
    if [[ -n "$badlog" ]]; then
        echo "Phát hiện lỗi sau cài đặt trong lần chạy hiện tại:"
        echo "$badlog"
        die "verify thất bại — xem log đầy đủ trên Pi."
    fi
}
