#!/usr/bin/env sh
# Build Candlelight 2.5 (gs_usb) for the WeActStudio target, whose pin map
# matches the Juxi USB2CANFD board. The upstream source is fetched from a
# pinned commit and verified by SHA-256 before building.
#
# Usage:
#   firmware/candlelight/build_candlelight.sh
#   firmware/candlelight/build_candlelight.sh --out DIR
#   firmware/candlelight/build_candlelight.sh --tarball /path/to/archive.tar.gz
#
# Environment:
#   CROSS_COMPILE=arm-none-eabi-   toolchain prefix
#   CANDLELIGHT_WORK=...           default firmware/candlelight/.work
#   CANDLELIGHT_OUT=...            default firmware/candlelight/out
#   CANDLELIGHT_TARBALL=...        local upstream tarball
#   MAKE=make
#
# Output: ${CANDLELIGHT_OUT}/STM32G431_Candlelight2.5_WeActStudio_0x260416.hex
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
UPSTREAM_REPO="WeActStudio/CANable-2.5-firmware-Slcan-and-Candlelight"
UPSTREAM_COMMIT="9a2121d2feca6d1fcec6f30312df9491b23b1204"
UPSTREAM_TARBALL_SHA256="9808ddc08e3de15355fbe8d1d39269749bda22b729e3e01d83c7780f547eee30"
UPSTREAM_URL="https://github.com/${UPSTREAM_REPO}/archive/${UPSTREAM_COMMIT}.tar.gz"

OUT_DIR=${CANDLELIGHT_OUT:-"$HERE/out"}
WORK_DIR=${CANDLELIGHT_WORK:-"$HERE/.work"}
TARBALL=${CANDLELIGHT_TARBALL:-}
MAKE=${MAKE:-make}
PREFIX=${CROSS_COMPILE:-arm-none-eabi-}

usage() {
    sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --out)
            [ $# -ge 2 ] || { echo "ERROR: --out needs a directory" >&2; exit 2; }
            OUT_DIR=$2
            shift 2
            ;;
        --work)
            [ $# -ge 2 ] || { echo "ERROR: --work needs a directory" >&2; exit 2; }
            WORK_DIR=$2
            shift 2
            ;;
        --tarball)
            [ $# -ge 2 ] || { echo "ERROR: --tarball needs a file" >&2; exit 2; }
            TARBALL=$2
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument '$1' (try --help)" >&2
            exit 2
            ;;
    esac
done

for tool in gcc ar ranlib size objcopy; do
    if ! command -v "${PREFIX}${tool}" >/dev/null 2>&1; then
        echo "ERROR: ${PREFIX}${tool} not found in PATH." >&2
        echo "Install gcc-arm-none-eabi + libnewlib-arm-none-eabi, or add the toolchain bin directory to PATH." >&2
        exit 1
    fi
done
if ! command -v "$MAKE" >/dev/null 2>&1; then
    echo "ERROR: '$MAKE' not found in PATH." >&2
    exit 1
fi

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | cut -d' ' -f1
    else
        python3 -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$1"
    fi
}

if [ -z "$TARBALL" ]; then
    TARBALL="$WORK_DIR/cache/candlelight-${UPSTREAM_COMMIT}.tar.gz"
    if [ ! -f "$TARBALL" ]; then
        mkdir -p "$(dirname "$TARBALL")"
        echo "==> downloading pinned upstream source ($UPSTREAM_COMMIT)"
        if command -v curl >/dev/null 2>&1; then
            curl -fsSL --retry 5 --retry-delay 3 -o "$TARBALL.tmp" "$UPSTREAM_URL"
        elif command -v wget >/dev/null 2>&1; then
            wget -q -O "$TARBALL.tmp" "$UPSTREAM_URL"
        else
            echo "ERROR: curl or wget is required to download the upstream tarball" >&2
            exit 1
        fi
        mv -f "$TARBALL.tmp" "$TARBALL"
    fi
fi

if [ ! -f "$TARBALL" ]; then
    echo "ERROR: tarball not found: $TARBALL" >&2
    exit 1
fi

actual_sha=$(sha256_file "$TARBALL")
if [ "$actual_sha" != "$UPSTREAM_TARBALL_SHA256" ]; then
    echo "ERROR: upstream tarball SHA-256 mismatch." >&2
    echo "  expected: $UPSTREAM_TARBALL_SHA256" >&2
    echo "  actual:   $actual_sha" >&2
    exit 1
fi

SRC_ROOT="$WORK_DIR/src"
rm -rf "$SRC_ROOT"
mkdir -p "$SRC_ROOT"
echo "==> extracting upstream source"
tar -xzf "$TARBALL" -C "$SRC_ROOT"
SRC_DIR=$(find "$SRC_ROOT" -mindepth 1 -maxdepth 1 -type d | head -n 1)
if [ -z "$SRC_DIR" ] || [ ! -f "$SRC_DIR/Make_G431_Candle_WeActStudio" ]; then
    echo "ERROR: unexpected upstream archive layout" >&2
    exit 1
fi
grep -q '^FIRMWARE_VERSION = 0x260416' "$SRC_DIR/GCC_Rules.mk" || {
    echo "ERROR: unexpected upstream FIRMWARE_VERSION" >&2
    exit 1
}

echo "==> building Candlelight 2.5 (WeActStudio target)"
(
    cd "$SRC_DIR"
    "$MAKE" -s -f Make_G431_Candle_WeActStudio \
        CC="${PREFIX}gcc" AR="${PREFIX}ar" RANLIB="${PREFIX}ranlib" \
        SIZE="${PREFIX}size" OBJCOPY="${PREFIX}objcopy"
)

BUILD_DIR_NAME="Build_STM32G431xx_Candlelight_WeActStudio"
ARTIFACT="STM32G431_Candlelight2.5_WeActStudio_0x260416"
HEX="$SRC_DIR/$BUILD_DIR_NAME/$ARTIFACT.hex"
if [ ! -f "$HEX" ]; then
    echo "ERROR: build finished without $HEX" >&2
    exit 1
fi

mkdir -p "$OUT_DIR"
cp -f "$HEX" "$OUT_DIR/$ARTIFACT.hex"
echo "==> output: $OUT_DIR/$ARTIFACT.hex"
echo "==> size:   $(wc -c < "$OUT_DIR/$ARTIFACT.hex") bytes"
echo "==> sha256: $(sha256_file "$OUT_DIR/$ARTIFACT.hex")"
