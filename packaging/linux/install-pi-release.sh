#!/usr/bin/env bash
# Cài bản Release (tag vX.Y.Z, arm64) từ GitHub Releases lên Pi kiosk qua SSH.
#
#   PI_PASSWORD=pi ./packaging/linux/install-pi-release.sh --host <ip> --tag <tag> [--yes]
#
# Quy trình: lấy .deb của release → scp lên Pi → dpkg -i → verify service + log.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "${ROOT}"

PI_HOST="${PI_HOST:-}"
PI_USER="${PI_USER:-pi}"
VERIFY_TIMEOUT=60

TAG=""        # bắt buộc ghim tag release cụ thể
ASSUME_YES=0

usage() {
    cat <<EOF
Usage: PI_PASSWORD=<pass> $0 --host <ip> --tag <tag> [--yes]

  --tag <tag>   Release cần cài (bắt buộc), dạng vX.Y.Z.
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
        --tag)
            [[ $# -ge 2 ]] || { echo "Lỗi: --tag thiếu giá trị." >&2; exit 2; }
            TAG="$2"; shift 2 ;;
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

[[ -n "${TAG//[[:space:]]/}" ]] \
    || die "thiếu --tag <tag> (bắt buộc ghim release cụ thể, dạng vX.Y.Z)."
[[ "$TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] \
    || die "tag không hợp lệ: $TAG (cần dạng vX.Y.Z)."
info "Release: $TAG"

[[ -n "${PI_PASSWORD:-}" ]] || die "thiếu PI_PASSWORD (vd. PI_PASSWORD=pi $0)."
command -v gh >/dev/null 2>&1 || die "thiếu lệnh gh (GitHub CLI)."
command -v sshpass >/dev/null 2>&1 || die "thiếu lệnh sshpass."
command -v dpkg-deb >/dev/null 2>&1 || die "thiếu lệnh dpkg-deb."
command -v sha256sum >/dev/null 2>&1 || die "thiếu lệnh sha256sum."
export SSHPASS="$PI_PASSWORD"

SSH_OPTS=(-o StrictHostKeyChecking=yes -o ConnectTimeout=10 -o ServerAliveInterval=5 -o ServerAliveCountMax=2 -o BatchMode=no)

# shellcheck disable=SC1091
source "${ROOT}/packaging/linux/pi-common.sh"

TMPDIR_ART="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_ART"' EXIT
info "Tải .deb của $TAG..."
gh release download "$TAG" --pattern 'data-logger-app_*_arm64.deb' --dir "$TMPDIR_ART" --clobber
DEB="$(find "$TMPDIR_ART" -name 'data-logger-app_*_arm64.deb' | head -1)"
[[ -n "$DEB" ]] || die "release $TAG không có file .deb arm64."
info "Gói: $(basename "$DEB") ($(du -h "$DEB" | cut -f1))."
# Preflight trước khi hỏi/SSH: đúng data-logger-app/arm64 và version khớp tag.
pi_detect_source_deb "$DEB" "${TAG#v}"

if (( ! ASSUME_YES )); then
    read -rp "Cài $(basename "$DEB") ($TAG) lên ${PI_USER}@${PI_HOST}? [y/N]: " ans
    [[ "${ans,,}" == "y" ]] || die "dừng theo yêu cầu user."
fi

deploy_deb_to_pi "$DEB" "${TAG#v}"
verify_pi

echo ""
case "${PI_VERIFY_STATE:-uncommissioned}" in
    polling)
        echo "Hoàn tất: ${TAG} đã lên ${PI_HOST}; service active và đã thấy 'Polling started' trong lần chạy hiện tại." ;;
    uncommissioned)
        echo "Hoàn tất: ${TAG} đã lên ${PI_HOST}; service active nhưng CHƯA xác nhận polling (uncommissioned — có thể chưa cấu hình cảm biến)." ;;
    *)
        echo "Hoàn tất: ${TAG} đã lên ${PI_HOST}; trạng thái verify: ${PI_VERIFY_STATE:-không rõ}." ;;
esac
