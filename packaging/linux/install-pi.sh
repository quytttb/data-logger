#!/usr/bin/env bash
# Cài bản Dev Build (arm64) lên Pi kiosk qua SSH.
#
#   PI_PASSWORD=pi ./packaging/linux/install-pi.sh --host <ip> [--sha <sha>] [--yes]
#
# Quy trình: tìm Dev Build của commit → tải .deb → scp lên Pi → dpkg -i →
# verify service + log. Cần `gh` đã login, `dpkg-deb` và SSHPASS=PI_PASSWORD.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "${ROOT}"

PI_HOST="${PI_HOST:-}"
PI_USER="${PI_USER:-pi}"
POLL_INTERVAL=30
WAIT_LIMIT=900   # 15 phút: build cache ~3-4 phút; build mới không cache >1 giờ
VERIFY_TIMEOUT=60

SHA=""
SHA_SET=0
ASSUME_YES=0

usage() {
    cat <<EOF
Usage: PI_PASSWORD=<pass> $0 --host <ip> [--sha <sha>] [--yes]

  --sha <sha>   Commit cần cài (mặc định: HEAD local, phải đã push; 7-40 ký tự hex).
  --host <ip>   Địa chỉ Pi (bắt buộc; hoặc đặt env PI_HOST).
  --yes         Bỏ prompt xác nhận trước khi dpkg -i.
  -h, --help    In help này.

Env:
  PI_PASSWORD   Mật khẩu SSH/sudo của pi@${PI_USER} (bắt buộc).
  PI_HOST       Địa chỉ Pi (bắt buộc nếu không truyền --host).
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --sha)
            [[ $# -ge 2 ]] || { echo "Lỗi: --sha thiếu giá trị." >&2; exit 2; }
            SHA="$2"; SHA_SET=1; shift 2 ;;
        --host)
            [[ $# -ge 2 ]] || { echo "Lỗi: --host thiếu giá trị." >&2; exit 2; }
            PI_HOST="$2"; shift 2 ;;
        --yes)  ASSUME_YES=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Không rõ option: $1 (xem --help)." >&2; exit 2 ;;
    esac
done

die() { echo "Lỗi: $*" >&2; exit 1; }
info() { echo "==> $*"; }

[[ -n "${PI_HOST//[[:space:]]/}" ]] \
    || die "thiếu --host <ip> hoặc PI_HOST (bắt buộc chỉ định rõ Pi đích)."
if [[ "$PI_HOST" =~ [[:space:]] || "$PI_HOST" == -* ]]; then
    die "PI_HOST không hợp lệ: '$PI_HOST' (không chứa khoảng trắng, không bắt đầu bằng '-')."
fi

# Validate định dạng SHA trước mọi dependency/gh/SSH query.
if (( SHA_SET )) && [[ ! "$SHA" =~ ^[0-9a-fA-F]{7,40}$ ]]; then
    die "--sha không hợp lệ (cần 7-40 ký tự hex)."
fi

[[ -n "${PI_PASSWORD:-}" ]] || die "thiếu PI_PASSWORD (vd. PI_PASSWORD=pi $0)."
command -v gh >/dev/null 2>&1 || die "thiếu lệnh gh (GitHub CLI)."
command -v sshpass >/dev/null 2>&1 || die "thiếu lệnh sshpass."
command -v dpkg-deb >/dev/null 2>&1 || die "thiếu lệnh dpkg-deb."
command -v sha256sum >/dev/null 2>&1 || die "thiếu lệnh sha256sum."
export SSHPASS="$PI_PASSWORD"

# Resolve/chuẩn hóa về full commit local trước khi hỏi gh (short SHA vẫn dùng được).
if (( SHA_SET )); then
    SHA="$(git rev-parse --verify "${SHA}^{commit}" 2>/dev/null)" \
        || die "không tìm thấy commit local khớp --sha đã cho (cần 7-40 ký tự hex)."
else
    SHA="$(git rev-parse --verify 'HEAD^{commit}' 2>/dev/null)" \
        || die "không lấy được commit HEAD local."
fi
[[ "$SHA" =~ ^[0-9a-f]{40}$ ]] || die "SHA local không hợp lệ sau khi chuẩn hóa."
SHORT_SHA="${SHA:0:7}"
info "Commit: $SHA"

# Commit phải có trên origin/main để CI từng build nó.
if ! git merge-base --is-ancestor "$SHA" origin/main 2>/dev/null; then
    die "commit $SHORT_SHA chưa có trên origin/main — push trước rồi cài."
fi

SSH_OPTS=(-o StrictHostKeyChecking=yes -o ConnectTimeout=10 -o ServerAliveInterval=5 -o ServerAliveCountMax=2 -o BatchMode=no)

# shellcheck disable=SC1091
source "${ROOT}/packaging/linux/pi-common.sh"

# Trả về "status/conclusion runId" của Dev Build cho SHA (dòng đầu),
# hoặc chuỗi rỗng. LƯU Ý: không gọi die trong hàm này vì nó chạy trong $(...).
# So khớp đúng headSha == SHA (SHA đã chuẩn hóa full 40 hex), không nội suy
# giá trị người dùng vào biểu thức jq.
find_run() {
    gh run list --limit=30 \
        --json name,headBranch,headSha,status,conclusion,databaseId \
        --jq '.[] | [.name, .headBranch, .headSha, (.status // ""), (.conclusion // ""), (.databaseId | tostring)] | @tsv' 2>/dev/null \
        | awk -F '\t' -v sha="$SHA" '
            $1 == "Dev Build" && $2 == "main" && $3 == sha && !found {
                printf "%s/%s %s\n", $4, $5, $6
                found = 1
            }'
}

# 1 lần check nhanh, kết quả vào CHECK_STATUS / CHECK_RUNID:
# "NOTFOUND" (chưa có run), "GHERROR" (lỗi gh), hoặc "status/conclusion" + runId.
quick_check() {
    local line
    if ! line="$(find_run)"; then
        CHECK_STATUS="GHERROR"; CHECK_RUNID=""
    elif [[ -z "$line" ]]; then
        CHECK_STATUS="NOTFOUND"; CHECK_RUNID=""
    else
        CHECK_STATUS="${line%% *}"; CHECK_RUNID="${line##* }"
    fi
}

# Đợi build tối đa WAIT_LIMIT. Gọi trực tiếp (KHÔNG trong $(...)).
# Trả về: 0=success (RUN_ID đã set), 1=hết giờ, 2=lỗi gh, 3=build fail.
wait_for_build() {
    local deadline=$((SECONDS + WAIT_LIMIT))
    while (( SECONDS < deadline )); do
        quick_check
        case "$CHECK_STATUS" in
            NOTFOUND) WAIT_MSG="$CHECK_STATUS" ;; # run chưa xuất hiện: tiếp tục poll
            GHERROR) WAIT_MSG="$CHECK_STATUS"; return 2 ;;
            completed/success) RUN_ID="$CHECK_RUNID"; return 0 ;;
            completed/*) WAIT_MSG="$CHECK_STATUS"; return 3 ;;
            *) WAIT_MSG="$CHECK_STATUS" ;;
        esac
        sleep "$POLL_INTERVAL"
    done
    return 1
}

# Đợi tối đa 15 phút; hết giờ thì hỏi user check thủ công từng lần.
RUN_ID=""
quick_check
if [[ "$CHECK_STATUS" == "completed/success" ]]; then
    RUN_ID="$CHECK_RUNID"
elif [[ "$CHECK_STATUS" == "GHERROR" ]]; then
    die "không lấy được trạng thái CI (lỗi gh) — thử lại sau."
else
    if [[ "$CHECK_STATUS" == "NOTFOUND" ]]; then
        info "Chưa thấy Dev Build cho $SHORT_SHA — chờ tối đa 15 phút (poll ${POLL_INTERVAL}s)..."
    else
        info "Dev Build chưa xong ($CHECK_STATUS) — chờ tối đa 15 phút (poll ${POLL_INTERVAL}s)..."
    fi
    wait_rc=0
    wait_for_build || wait_rc=$?
    case "$wait_rc" in
        0) : ;; # xong trong 15 phút
        2) die "không lấy được Dev Build cho $SHORT_SHA ($WAIT_MSG)." ;;
        3) die "Dev Build $SHORT_SHA thất bại ($WAIT_MSG) — không cài." ;;
        *)
            # Hết 15 phút: check thủ công lặp lại theo ý user.
            [[ -t 0 ]] || die "hết 15 phút mà build chưa xong — chạy lại script sau (build xong sẽ cài ngay)."
            while true; do
                echo ""
                echo "Hết 15 phút mà Dev Build $SHORT_SHA chưa xong (build mới không cache có thể >1 giờ)."
                read -rp "Nhấn Enter để check nhanh 1 lần, q để thoát: " ans
                [[ "${ans,,}" == "q" ]] && die "dừng theo yêu cầu user."
                quick_check
                case "$CHECK_STATUS" in
                    completed/success) RUN_ID="$CHECK_RUNID"; break ;;
                    completed/*) die "Dev Build $SHORT_SHA thất bại ($CHECK_STATUS) — không cài." ;;
                    NOTFOUND) die "không tìm thấy Dev Build cho $SHORT_SHA." ;;
                    GHERROR) echo "Lỗi gh thoáng qua — Enter để check lại." ;;
                    *) echo "Trạng thái hiện tại: $CHECK_STATUS — chưa xong." ;;
                esac
            done
            ;;
    esac
fi
info "Dev Build success, run $RUN_ID."

# Cảnh báo nếu CI đỏ (dù Dev Build xanh vẫn cài được nhưng nên biết).
CI_STATUS="$(gh run list --limit=30 \
    --json name,headBranch,headSha,status,conclusion \
    --jq '.[] | [.name, .headBranch, .headSha, (.status // ""), (.conclusion // "")] | @tsv' 2>/dev/null \
    | awk -F '\t' -v sha="$SHA" '
        $1 == "CI" && $2 == "main" && $3 == sha && !found {
            printf "%s/%s\n", $4, $5
            found = 1
        }')"
if [[ -n "$CI_STATUS" && "$CI_STATUS" != "completed/success" ]]; then
    echo "Cảnh báo: CI của $SHORT_SHA đang ở trạng thái $CI_STATUS."
    if (( ! ASSUME_YES )); then
        read -rp "Vẫn cài tiếp? [y/N]: " ans
        [[ "${ans,,}" == "y" ]] || die "dừng theo yêu cầu user."
    fi
fi

TMPDIR_ART="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_ART"' EXIT
info "Tải artifact run $RUN_ID..."
gh run download "$RUN_ID" --dir "$TMPDIR_ART" >/dev/null
DEB="$(find "$TMPDIR_ART" -name 'data-logger-app_*_arm64.deb' | head -1)"
[[ -n "$DEB" ]] || die "không thấy file .deb trong artifact."
info "Gói: $(basename "$DEB") ($(du -h "$DEB" | cut -f1))."
# Preflight trước khi hỏi/SSH: đúng data-logger-app/arm64.
pi_detect_source_deb "$DEB"

if (( ! ASSUME_YES )); then
    read -rp "Cài $(basename "$DEB") lên ${PI_USER}@${PI_HOST}? [y/N]: " ans
    [[ "${ans,,}" == "y" ]] || die "dừng theo yêu cầu user."
fi

deploy_deb_to_pi "$DEB"
verify_pi

echo ""
case "${PI_VERIFY_STATE:-uncommissioned}" in
    polling)
        echo "Hoàn tất: ${SHORT_SHA} đã lên ${PI_HOST}; service active và đã thấy 'Polling started' trong lần chạy hiện tại." ;;
    uncommissioned)
        echo "Hoàn tất: ${SHORT_SHA} đã lên ${PI_HOST}; service active nhưng CHƯA xác nhận polling (uncommissioned — có thể chưa cấu hình cảm biến)." ;;
    *)
        echo "Hoàn tất: ${SHORT_SHA} đã lên ${PI_HOST}; trạng thái verify: ${PI_VERIFY_STATE:-không rõ}." ;;
esac
