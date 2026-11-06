#!/usr/bin/env sh
# Build the ARM firmware with a local arm-none-eabi-gcc if present, otherwise
# in Docker. Exits non-zero and prints manual installation commands if neither
# is available.
#
# Usage:
#   firmware/scripts/build_arm.sh
#   firmware/scripts/build_arm.sh size
#   USB_IDENTITY=product firmware/scripts/build_arm.sh   # Docker path only
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
IMAGE=${IMAGE:-juxi-usb2canfd-firmware:local}
USB_IDENTITY=${USB_IDENTITY:-compat}
IWDG=${IWDG:-1}

if command -v arm-none-eabi-gcc >/dev/null 2>&1; then
    echo "==> local arm-none-eabi-gcc"
    make -C "$ROOT" "$@" IWDG="$IWDG" USB_IDENTITY="$USB_IDENTITY"
    exit 0
fi

if command -v docker >/dev/null 2>&1; then
    echo "==> docker build ($IMAGE)"
    docker build \
        --build-arg "IWDG=$IWDG" \
        --build-arg "USB_IDENTITY=$USB_IDENTITY" \
        -f "$ROOT/Dockerfile" \
        -t "$IMAGE" \
        "$ROOT"

    echo "==> copy artifacts to $ROOT/build"
    mkdir -p "$ROOT/build"
    container=$(docker create "$IMAGE" /bin/true)
    trap 'docker rm -f "$container" >/dev/null 2>&1 || true' EXIT
    docker cp "$container:/work/build/firmware.elf" "$ROOT/build/"
    docker cp "$container:/work/build/firmware.hex" "$ROOT/build/"
    docker cp "$container:/work/build/firmware.map" "$ROOT/build/"
    docker run --rm "$IMAGE" arm-none-eabi-size /work/build/firmware.elf
    exit 0
fi

cat >&2 <<'EOF'
ERROR: neither arm-none-eabi-gcc nor docker is available.

Manual installation:
  Ubuntu/Debian:
    sudo apt-get update
    sudo apt-get install -y gcc-arm-none-eabi libnewlib-arm-none-eabi make
    make -C firmware

  macOS (Homebrew):
    brew install --cask gcc-arm-embedded
    make -C firmware

  Docker (any OS):
    docker build -f firmware/Dockerfile -t juxi-usb2canfd-firmware:local firmware
EOF
exit 1
