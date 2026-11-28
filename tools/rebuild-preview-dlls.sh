#!/usr/bin/env bash
# rebuild-preview-dlls.sh - rebuild the Topaz Video preview player's FFmpeg DLLs
# with a software AV1 decoder (libdav1d) and zlib, and optionally deploy them.
#
# Why: TUtils opens the embedded mpv with hwdec=auto-safe, and the vendor
# avcodec-61.dll has no libdav1d. FFmpeg 7.1's native AV1 decoder is
# hardware-only, and no D3D11/DXVA2/NVDEC path works under Wine, so every AV1
# frame fails to decode: the viewport stays black or holds one frame, and every
# scrub-strip thumbnail is the same image.
#
# The player (mpv.exe, mpv-2.dll) and the 61-series DLLs themselves are the only
# consumers of the replaced files; the export engine's ffmpeg.exe imports the
# untouched 62-series set.
#
# Pinned sources (downloaded with --download, or placed in WORK/src):
#   dav1d 1.5.0      dav1d.tar.gz
#   zlib 1.3.1       zlib-1.3.1.tar.gz
#   FFmpeg 7.1.5     ffmpeg71.tar.gz   (release/7.1 branch archive)
#
# Usage:
#   ./tools/rebuild-preview-dlls.sh --download            # build only
#   ./tools/rebuild-preview-dlls.sh --download --deploy   # build + install
#   ./tools/rebuild-preview-dlls.sh --prefix ~/Games/topaz --deploy
#
# With --deploy and a complete DLL set already under WORK/prefix/ffmpeg/bin,
# the build toolchain and source archives are not needed or touched.
# Deploy backs vendor DLLs up to WORK/backup-vendor-61 with cp -n and refuses
# while a Topaz Video process is running (override with --force).
set -euo pipefail

REPO=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
WORK=${TOPAZ_PREVIEW_DLLS_WORK:-$REPO/work/preview-dlls}
PREFIX=${TOPAZ_PREFIX:-$HOME/Faugus/default}
CROSS=x86_64-w64-mingw32
JOBS=${JOBS:-$(nproc)}

DAV1D_URL=https://code.videolan.org/videolan/dav1d/-/archive/1.5.0/dav1d-1.5.0.tar.gz
DAV1D_SHA=78b15d9954b513ea92d27f39362535ded2243e1b0924fde39f37a31ebed5f76b
ZLIB_URL=https://zlib.net/fossils/zlib-1.3.1.tar.gz
ZLIB_SHA=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
FFMPEG_URL=https://github.com/FFmpeg/FFmpeg/archive/refs/heads/release/7.1.tar.gz
FFMPEG_SHA=dfcadc5ae621a64f794a56364c4044ab4096ade7ce7e0a9bf5e896262a91f7bc

DEPLOY=0
DOWNLOAD=0
FORCE=0
REBUILD=0

die() { echo "error: $*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "missing tool: $1"; }

# True when a live Topaz Video.exe exists. Zombies are ignored: a headless Wine
# session leaves unreaped children behind, and they cannot hold the DLLs open.
app_running() {
    local p line state
    for p in $(pgrep -f 'Topaz Vid[e]o.exe' 2>/dev/null); do
        read -r line < "/proc/$p/stat" 2>/dev/null || continue
        state=${line##*) }
        state=${state%% *}
        [ "$state" = Z ] && continue
        return 0
    done
    return 1
}

usage() {
    cat <<'EOF'
usage: rebuild-preview-dlls.sh [options]

Builds the preview player's 61-series FFmpeg DLLs (dav1d 1.5.0, zlib 1.3.1,
FFmpeg 7.1.5) into WORK/prefix.

  --download        fetch the pinned source archives (sha256-checked)
  --deploy          install the six DLLs + libwinpthread-1.dll into the prefix
  --force           deploy even while Topaz Video is running
  --rebuild         reconfigure and rebuild FFmpeg even if avcodec-61.dll exists
  --prefix DIR      Wine prefix (default: $TOPAZ_PREFIX or ~/Faugus/default)
  --work DIR        build directory (default: $TOPAZ_PREVIEW_DLLS_WORK or
                    REPO/work/preview-dlls)
  --jobs N          make -j value (default: nproc)
  -h, --help        this text

Deploy-only runs skip the build when WORK/prefix/ffmpeg/bin already holds the
six DLLs. Vendor DLLs are backed up to WORK/backup-vendor-61 with cp -n.
EOF
    exit 0
}

while [ $# -gt 0 ]; do
    case $1 in
        --deploy) DEPLOY=1 ;;
        --download) DOWNLOAD=1 ;;
        --force) FORCE=1 ;;
        --rebuild) REBUILD=1 ;;
        --prefix) shift; PREFIX=${1:?--prefix needs a directory} ;;
        --work) shift; WORK=${1:?--work needs a directory} ;;
        --jobs) shift; JOBS=${1:?--jobs needs a number} ;;
        -h|--help) usage ;;
        *) die "unknown option: $1 (try --help)" ;;
    esac
    shift
done

[ -d "$PREFIX" ] || die "prefix not found: $PREFIX"
[ -d "$PREFIX/drive_c" ] || die "not a Wine prefix: $PREFIX"
PREFIX=$(cd "$PREFIX" && pwd -P)

mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd -P)
APP="$PREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video"
SRC=$WORK/src
PFX=$WORK/prefix
mkdir -p "$SRC" "$PFX"

DLLS=(avcodec-61.dll avutil-59.dll avformat-61.dll avfilter-10.dll swscale-8.dll swresample-5.dll)

BUILD=1
if [ "$REBUILD" = 0 ]; then
    BUILD=0
    for f in "${DLLS[@]}"; do
        [ -f "$PFX/ffmpeg/bin/$f" ] || BUILD=1
    done
fi

if [ "$BUILD" = 1 ]; then
    for t in make tar pkg-config "$CROSS-gcc" "$CROSS-ar" meson ninja nasm; do
        need "$t"
    done
    if [ "$DOWNLOAD" = 1 ]; then
        need curl
    fi

    check_sum() {
        local f=$1 want=$2 got
        got=$(sha256sum "$f" | cut -d' ' -f1)
        [ "$got" = "$want" ] || die "checksum mismatch for $f: got $got, want $want"
    }

    fetch() {
        local url=$1 sha=$2 dest=$3
        if [ -f "$dest" ]; then
            check_sum "$dest" "$sha"
            return
        fi
        [ "$DOWNLOAD" = 1 ] || die "missing $dest; rerun with --download or place the archive there ($url)"
        echo "== download $url"
        curl -fL --retry 2 --connect-timeout 30 -o "$dest.part" "$url"
        check_sum "$dest.part" "$sha"
        mv "$dest.part" "$dest"
    }

    fetch "$DAV1D_URL" "$DAV1D_SHA" "$SRC/dav1d.tar.gz"
    fetch "$ZLIB_URL" "$ZLIB_SHA" "$SRC/zlib-1.3.1.tar.gz"
    fetch "$FFMPEG_URL" "$FFMPEG_SHA" "$SRC/ffmpeg71.tar.gz"

    cat > "$WORK/mingw-cross.txt" <<'EOF'
[binaries]
c = 'x86_64-w64-mingw32-gcc'
cpp = 'x86_64-w64-mingw32-g++'
ar = 'x86_64-w64-mingw32-ar'
strip = 'x86_64-w64-mingw32-strip'
windres = 'x86_64-w64-mingw32-windres'
pkgconfig = 'pkg-config'
nasm = 'nasm'

[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
EOF

    cd "$SRC"
    [ -d dav1d-1.5.0 ] || tar xzf dav1d.tar.gz
    [ -d zlib-1.3.1 ] || tar xzf zlib-1.3.1.tar.gz
    [ -d FFmpeg-release-7.1 ] || tar xzf ffmpeg71.tar.gz

    if [ ! -f "$PFX/lib/libdav1d.a" ]; then
        echo "== dav1d 1.5.0"
        cd "$WORK"
        [ -d build-dav1d ] || meson setup build-dav1d "$SRC/dav1d-1.5.0" \
            --cross-file "$WORK/mingw-cross.txt" --buildtype release --default-library static \
            -Dbitdepths=8,16 -Denable_tools=false -Denable_examples=false \
            -Denable_tests=false -Denable_docs=false --prefix="$PFX"
        ninja -C build-dav1d install
    else
        echo "== dav1d: $PFX/lib/libdav1d.a present, skipping"
    fi

    if [ ! -f "$PFX/lib/libz.a" ]; then
        echo "== zlib 1.3.1"
        cd "$SRC/zlib-1.3.1"
        CC=$CROSS-gcc AR=$CROSS-ar RANLIB=$CROSS-ranlib ./configure --prefix="$PFX" --static
        make -j"$JOBS"
        make install
    else
        echo "== zlib: $PFX/lib/libz.a present, skipping"
    fi

    if [ "$REBUILD" = 1 ] || [ ! -f "$PFX/ffmpeg/bin/avcodec-61.dll" ]; then
        echo "== FFmpeg 7.1.5 (shared DLLs, libdav1d + zlib, static deps)"
        cd "$SRC/FFmpeg-release-7.1"
        make distclean >/dev/null 2>&1 || true
        export PKG_CONFIG_LIBDIR="$PFX/lib/pkgconfig" PKG_CONFIG_PATH="$PFX/lib/pkgconfig"
        ./configure --prefix="$PFX/ffmpeg" --target-os=mingw32 --arch=x86_64 \
            --cross-prefix="$CROSS-" --pkg-config=/usr/bin/pkg-config \
            --enable-shared --disable-static --enable-libdav1d --enable-zlib \
            --disable-autodetect --disable-doc --disable-debug --enable-w32threads \
            --disable-vulkan --extra-cflags="-I$PFX/include" --extra-ldflags="-L$PFX/lib" \
            --pkg-config-flags="--static"
        make -j"$JOBS"
        make install
    else
        echo "== FFmpeg: $PFX/ffmpeg/bin/avcodec-61.dll present, skipping (--rebuild to force)"
    fi
else
    echo "== build skipped: using existing DLLs under $PFX/ffmpeg/bin"
fi

for f in "${DLLS[@]}"; do
    [ -f "$PFX/ffmpeg/bin/$f" ] || die "build incomplete: $PFX/ffmpeg/bin/$f is missing"
done

echo "== build output"
( cd "$PFX/ffmpeg/bin" && md5sum "${DLLS[@]}" )

if [ "$DEPLOY" = 1 ]; then
    [ -d "$APP" ] || die "app directory not found: $APP"
    [ -f "/usr/$CROSS/bin/libwinpthread-1.dll" ] \
        || die "missing /usr/$CROSS/bin/libwinpthread-1.dll (install the mingw-w64 runtime)"
    if [ "$FORCE" = 0 ] && app_running; then
        die "Topaz Video is running; close it or rerun with --force"
    fi
    echo "== deploy to $APP"
    mkdir -p "$WORK/backup-vendor-61"
    for f in "${DLLS[@]}" avdevice-61.dll libwinpthread-1.dll; do
        if [ -f "$APP/$f" ]; then
            cp -n "$APP/$f" "$WORK/backup-vendor-61/$f"
        fi
    done
    cp "$PFX/ffmpeg/bin/"{avcodec-61.dll,avutil-59.dll,avformat-61.dll,avfilter-10.dll,swscale-8.dll,swresample-5.dll} "$APP"/
    cp "/usr/$CROSS/bin/libwinpthread-1.dll" "$APP"/
    echo "== deployed md5s"
    ( cd "$APP" && md5sum "${DLLS[@]}" libwinpthread-1.dll avdevice-61.dll )
    echo "== vendor originals: $WORK/backup-vendor-61"
fi

echo "== done"
