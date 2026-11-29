#!/usr/bin/env bash
# Launch Topaz Video 1.7.2 in the Faugus prefix under the patched wine build.
#
#   ./run-topaz.sh          start (foreground; Ctrl-C to quit)
#   ./run-topaz.sh --stop   stop the app and its wineserver
#
# No proxychains: a wineserver started under it inherits libproxychains4.so
# in LD_PRELOAD, and every NEW wine process in the prefix then blocks forever
# in unix_wait_for_peer because the proxied connect() never returns for
# wineserver's sock_ioctl. Stop the app + server first so a stale wineserver
# never serves the new instance.
#
# Why the OpenGL RHI scene graph: on a real KWin/XWayland session the D3D11
# RHI and the software backend both paint the first frame but do not repaint
# on expose, focus or input - the window keeps stale pixels and shows whatever
# was underneath until it is resized, and combo boxes/menus stay invisible
# until then. The OpenGL RHI (WGL over wine's opengl32) repaints on every
# interaction and renders all controls. Under headless Xvfb the OpenGL RHI can
# get no usable context, which is where the old QT_QUICK_BACKEND=software
# workaround came from; that fallback is still honoured as an override, but it
# is not usable interactively on the desktop.
#
# Why the Vulkan wined3d renderer: the GL backend guesses the card from the GL
# renderer string (wined3d_guess_card) and has no Blackwell entry, so it reports
# CARD_NVIDIA_GEFORCE_GTX470 (device 0x06cd) whatever the hardware is, which is
# the name the app then logs. The Vulkan backend uses the real
# VkPhysicalDeviceProperties.deviceID, so DXGI reports 10de:2f04 and the app
# matches the adapter to the CUDA device instead of giving up (cudaId -1).
#
# Both paths are overridable: TOPAZ_PREFIX for the wine prefix, TOPAZ_WINE for the
# wine tree. TOPAZ_WINE may be a build tree (tools/wine/wine + server/wineserver)
# or an installed tree (bin/wine + bin/wineserver, e.g. /opt/wine-topaz from the
# release packages).
set -u
REPO=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
PREFIX=${TOPAZ_PREFIX:-/home/sanjxz/Faugus/default}
WINE=${TOPAZ_WINE:-/home/sanjxz/work/wine-build/wine-master}
APP='C:\Program Files\Topaz Labs LLC\Topaz Video\Topaz Video.exe'

if [ -x "$WINE/tools/wine/wine" ]; then
    WINE_BIN=$WINE/wine
    WINESERVER_BIN=$WINE/server/wineserver
elif [ -x "$WINE/bin/wine" ]; then
    WINE_BIN=$WINE/bin/wine
    WINESERVER_BIN=$WINE/bin/wineserver
else
    echo "no wine found under $WINE (expected tools/wine/wine or bin/wine)" >&2
    exit 1
fi

stop_all() {
    pkill -f 'Topaz Vid[eo].exe' 2>/dev/null
    sleep 2
    pkill -f 'crashpad_handle[r]' 2>/dev/null
    WINEPREFIX="$PREFIX" timeout 30 "$WINESERVER_BIN" -k 2>/dev/null
    sleep 2
}

if [ "${1:-}" = "--stop" ]; then stop_all; echo "stopped"; exit 0; fi
[ -f "$PREFIX/drive_c/Program Files/Topaz Labs LLC/Topaz Video/Topaz Video.exe" ] || {
    echo "Topaz Video is not installed in $PREFIX" >&2; exit 1; }

stop_all
cd "$WINE" || exit 1
# WINEDEBUG is quiet by default but must stay overridable: diagnosing what the
# app loads, or which driver call it makes, needs "WINEDEBUG=+loaddll" and a
# hard-coded -all silently swallowed that.
env_args=(WINEPREFIX="$PREFIX" WINEDEBUG="${WINEDEBUG:--all}"
          WINE_D3D_CONFIG="${WINE_D3D_CONFIG:-renderer=vulkan}")
# PyTorch's caching allocator fragments a 12 GB card once the desktop already
# holds a few GiB: Starlight's VAE encoder then asks for a 450 MiB block with
# only ~460 MiB reported free while 4.3 GiB is allocated by PyTorch. Expandable
# segments let it grow virtual mappings instead of demanding one contiguous
# block, which is what makes Starlight 2/HQ and Hyperion 2 fit on 12 GB. The
# neuroserver child inherits this. Override it (an empty value disables it)
# with PYTORCH_CUDA_ALLOC_CONF=... ./run-topaz.sh.
env_args+=("PYTORCH_CUDA_ALLOC_CONF=${PYTORCH_CUDA_ALLOC_CONF-expandable_segments:True}")
# The NVENC/NVDEC fakedll pairs live beside this script when they were built
# with "make -C nvencodeapi64 WINE=..." or "make -C nvcuvid WINE=...". An
# installed wine finds its own copy in lib/wine and does not need this; a build
# tree has no lib/wine. Both directories must go into one WINEDLLPATH entry:
# a second env_args WINEDLLPATH would replace the first, not extend it.
dll_paths=
if [ -f "$REPO/nvencodeapi64/out/x86_64-unix/nvencodeapi64.dll.so" ]; then
    dll_paths=$REPO/nvencodeapi64/out
fi
if [ -f "$REPO/nvcuvid/out/x86_64-unix/nvcuvid.dll.so" ]; then
    dll_paths=${dll_paths:+$dll_paths:}$REPO/nvcuvid/out
fi
if [ -n "$dll_paths" ]; then
    env_args+=("WINEDLLPATH=${WINEDLLPATH:+$WINEDLLPATH:}$dll_paths")
fi
# QT_QUICK_BACKEND=software is an explicit override for headless runs;
# otherwise use the OpenGL RHI backend, the one that repaints correctly.
if [ -n "${QT_QUICK_BACKEND:-}" ]; then
    env_args+=("QT_QUICK_BACKEND=$QT_QUICK_BACKEND")
else
    env_args+=("QSG_RHI_BACKEND=${QSG_RHI_BACKEND:-opengl}")
fi
# The KDE session exports QT_QPA_PLATFORM=wayland;xcb for Linux Qt apps; a
# Windows Qt has only the qwindows plugin and must not see that plugin list.
unset QT_QPA_PLATFORM
exec env "${env_args[@]}" "$WINE_BIN" "$APP" "$@"
