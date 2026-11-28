#!/usr/bin/env bash
# install.sh - automate the manual Topaz Video 1.7.2 install sequence in
# docs/SETUP.md sections 5 and 6 on Arch/CachyOS.
#
# Phases:
#   1. wineboot -u            (create/update the prefix, install builtins)
#   2. winetricks vcrun2022   (native MSVC runtime the MSI action needs)
#   3. msiexec TopazVideo.msi (install from the extracted payload)
#   4. QML repack             (patches 0005 + 0006 via tools/qrc_*.py)
#   5. stale .qmlc cleanup    (the three resource caches the repack invalidates)
#
# This script only ever writes inside --prefix, --payload is read-only, and the
# repack work directory. It never pkill's, never kills another prefix's
# wineserver, and keeps a verified vendor-md5 copy of the executable as
# "Topaz Video.exe.topazorig" before overwriting it.
#
# Exit status: 0 on success (including "everything already done"), non-zero on
# a failed prerequisite or command. Every external command is bounded.
set -euo pipefail

SCRIPT_DIR=$(dirname -- "${BASH_SOURCE[0]}")
SCRIPT_DIR=$(cd -- "$SCRIPT_DIR" && pwd -P)
REPO=$SCRIPT_DIR

DEFAULT_PREFIX=${HOME}/Faugus/default
DEFAULT_WINE=${HOME}/work/wine-build/wine-master

PREFIX=${TOPAZ_PREFIX:-$DEFAULT_PREFIX}
WINE_TREE=${TOPAZ_WINE:-${WINE:-$DEFAULT_WINE}}
PAYLOAD=${TOPAZ_PAYLOAD:-$REPO/payload}
LOG_DIR=${TOPAZ_LOG_DIR:-$REPO/work/install-logs}
REPACK_DIR=${TOPAZ_REPACK_DIR:-$REPO/work/qml-repack}
INSTALL_TIMEOUT=${TOPAZ_INSTALL_TIMEOUT:-7200}
VCRUN_TIMEOUT=${TOPAZ_VCRUN_TIMEOUT:-1800}
WINETRICKS_BIN=${WINETRICKS:-winetricks}

DRY_RUN=0
SKIP_VCRUN=0
SKIP_REPACK=0
FORCE_REPACK=0

VENDOR_MD5=f4e89d1e1bd537631e8cc3873b9a5aeb
APP_SUBDIR='Topaz Labs LLC/Topaz Video'
APP_NAME='Topaz Video.exe'
ORIG_SUFFIX='.topazorig'
QMLC_KEYS=(
    caff147790fb2e19a7d81b06c4c2b620f040e76d.qmlc
    8d4c6deb3f4dc60b19ef118262541c706e86a57f.qmlc
    64494d50044d532eab0e907d827f00874e9b78a1.qmlc
)
QML_EXPECTED_FILES=(
    startup/MainPage.qml
    videomanager/ExportsPage.qml
    workflows/TFFBenchmarkDlg.qml
)

WINE_BIN=
WINESERVER_BIN=
WINE_ROOT=
APP_DIR=
APP_EXE=
APP_ORIG=
REPACK_STATUS='not attempted'

usage() {
    cat <<EOF
Automate the Topaz Video 1.7.2 install from docs/SETUP.md (sections 5 and 6).

Usage: ./install.sh [options]

Options:
  --prefix DIR       Wine prefix to install into (default: \$HOME/Faugus/default)
  --wine DIR         Wine tree, either a build tree (wine at tools/wine/wine or
                     ./wine, server at server/wineserver) or an installed tree
                     (bin/wine, bin/wineserver e.g. /opt/wine-topaz).
                     Default: \$HOME/work/wine-build/wine-master
  --payload DIR      Extracted installer directory containing TopazVideo.msi
                     and PFiles/ (default: REPO/payload). Never downloaded.
  --dry-run          Print the canonical command sequence and the per-phase
                     decision for the current state; execute nothing, write
                     nothing (not even the prefix or the log directory).
  --skip-vcrun       Do not run "winetricks -q -f vcrun2022".
  --skip-repack      Do not repack the QML (patches 0005/0006).
  --force-repack     Repack even when the installed exe already differs from
                     its .topazorig backup, or when the backup md5 does not
                     match the vendor executable. The backup is never
                     overwritten.
  -h, --help         Show this help.

Environment (flags win when both are set):
  TOPAZ_PREFIX, TOPAZ_WINE (or WINE), TOPAZ_PAYLOAD, TOPAZ_LOG_DIR,
  TOPAZ_REPACK_DIR, TOPAZ_INSTALL_TIMEOUT (seconds, default 7200),
  TOPAZ_VCRUN_TIMEOUT (seconds, default 1800), WINETRICKS (binary).

Phases, all idempotent:
  1. wineboot -u       skipped when the prefix is initialized and the three
                       bridge DLLs in system32 match the build tree.
  2. vcrun2022         skipped when winetricks.log records it and the runtime
                       DLLs are present.
  3. msiexec           skipped when the application executable exists.
  4. QML repack        skipped when the exe already differs from .topazorig;
                       refuses a backup whose md5 is not that of the vendor exe
                       unless --force-repack is given.
  5. .qmlc cleanup     always runs after a repack (or a previously repacked
                       exe) unless --skip-repack, deleting only the three
                       cache entries listed in SETUP 6.5.

The vendor executable md5 expected for Topaz Video 1.7.2 is:
  $VENDOR_MD5

The application must not be running in the target prefix. The script detects
that case and stops; it never kills processes. Use run-topaz.sh --stop with
the same TOPAZ_PREFIX yourself.

Logs: \$TOPAZ_LOG_DIR (default REPO/work/install-logs).
EOF
}

log()  { printf '%s\n' "$*"; }
warn() { printf 'install.sh: warning: %s\n' "$*" >&2; }
die()  { trap - ERR; printf 'install.sh: error: %s\n' "$*" >&2; exit 1; }

on_err() {
    local rc=$?
    trap - ERR
    printf 'install.sh: error: command failed (exit %d): %s\n' "$rc" "$BASH_COMMAND" >&2
    exit "$rc"
}
trap on_err ERR

quote_cmd() {
    local out
    printf -v out '%q ' "$@"
    printf '%s' "${out% }"
}

plan_cmd() {
    log "  [dry-run] $(quote_cmd "$@")"
}

# Run a command in dry-run-aware fashion. In a real run, output is teed to the
# phase log. The command must be self-contained (env assignments included).
run_logged() {
    local logfile=$1
    shift
    if ((DRY_RUN)); then
        plan_cmd "$@"
        return 0
    fi
    mkdir -p -- "$(dirname -- "$logfile")"
    {
        printf '\n# %s\n+ %s\n' "$(date -Is)" "$(quote_cmd "$@")"
    } >>"$logfile"
    local rc=0
    set +e
    "$@" 2>&1 | tee -a -- "$logfile"
    rc=${PIPESTATUS[0]}
    set -e
    if ((rc != 0)); then
        die "command failed (exit $rc): $(quote_cmd "$@") [log: $logfile]"
    fi
}

file_md5() {
    md5sum -- "$1" | cut -d' ' -f1
}

file_size() {
    stat -c %s -- "$1"
}

# Convert an absolute Unix path to the Wine Z: drive path used in SETUP 5.3.
win_path() {
    local p=$1 w
    [[ $p == /* ]] || die "cannot map a relative path to a Wine drive: $p"
    w=${p//\//\\}
    printf 'Z:%s' "$w"
}

resolve_wine() {
    [[ -d $WINE_TREE ]] || die "wine tree not found: $WINE_TREE (use --wine DIR)"
    if [[ -x $WINE_TREE/tools/wine/wine && -x $WINE_TREE/server/wineserver ]]; then
        WINE_ROOT=$WINE_TREE
        if [[ -x $WINE_TREE/wine ]]; then
            WINE_BIN=$WINE_TREE/wine
        else
            WINE_BIN=$WINE_TREE/tools/wine/wine
        fi
        WINESERVER_BIN=$WINE_TREE/server/wineserver
    elif [[ -x $WINE_TREE/bin/wine && -x $WINE_TREE/bin/wineserver ]]; then
        WINE_ROOT=$WINE_TREE
        WINE_BIN=$WINE_TREE/bin/wine
        WINESERVER_BIN=$WINE_TREE/bin/wineserver
    else
        die "no wine found under $WINE_TREE (expected tools/wine/wine + server/wineserver, or bin/wine + bin/wineserver)"
    fi
}

bridge_paths() {
    printf '%s\n' \
        "dlls/nvcuda/x86_64-windows/nvcuda.dll" \
        "dlls/cudart64_12/x86_64-windows/cudart64_12.dll" \
        "dlls/nvrtc64_130_0/x86_64-windows/nvrtc64_130_0.dll"
}

# True when a Topaz Video process (any name matching the exe) belongs to PREFIX.
prefix_process_running() {
    local pid pfx
    local -a pids=()
    mapfile -t pids < <(pgrep -f 'Topaz Video.*\.exe' 2>/dev/null || true)
    for pid in "${pids[@]}"; do
        [[ -r /proc/$pid/environ ]] || continue
        pfx=$( { tr '\0' '\n' <"/proc/$pid/environ"; } 2>/dev/null \
              | sed -n 's/^WINEPREFIX=//p' | head -n 1 || true)
        [[ -n $pfx ]] || pfx=$HOME/.wine
        if [[ $(readlink -m -- "$pfx") == "$PREFIX" ]]; then
            return 0
        fi
    done
    return 1
}

acquire_lock() {
    if ((DRY_RUN)); then
        log "  [dry-run] (would lock $LOG_DIR for $PREFIX)"
        return 0
    fi
    command -v flock >/dev/null || die "flock not found (util-linux)"
    mkdir -p -- "$LOG_DIR"
    local key
    key=$(printf '%s' "$PREFIX" | md5sum | cut -d' ' -f1)
    exec 9>"$LOG_DIR/.lock-${key:0:12}"
    flock -n 9 || die "another install.sh is already running for $PREFIX"
}

check_prereqs() {
    local need_payload=0
    [[ -n $PREFIX && $PREFIX != / ]] || die "refusing empty or root prefix"
    case "$REPACK_DIR" in
        "$REPO"/*) ;;
        *) die "refusing to use a repack directory outside the repository: $REPACK_DIR" ;;
    esac
    [[ $REPACK_DIR != "$REPO" ]] || die "repack directory must not be the repository root"
    [[ $REPACK_DIR != / && $REPACK_DIR != "$HOME" ]] || die "refusing repack directory: $REPACK_DIR"

    resolve_wine
    command -v python3 >/dev/null || die "python3 not found"
    command -v md5sum >/dev/null || die "md5sum not found"
    command -v patch >/dev/null || die "patch not found"
    command -v timeout >/dev/null || die "timeout not found (coreutils)"
    command -v pgrep >/dev/null || die "pgrep not found (procps-ng)"

    [[ -f $REPO/tools/qrc_extract.py ]] || die "missing $REPO/tools/qrc_extract.py"
    [[ -f $REPO/tools/qrc_patch.py ]] || die "missing $REPO/tools/qrc_patch.py"
    [[ -f $REPO/tools/rcc_scan.py ]] || die "missing $REPO/tools/rcc_scan.py"
    [[ -f $REPO/patches/0005-qml-container-repaint.patch ]] \
        || die "missing patches/0005-qml-container-repaint.patch"
    [[ -f $REPO/patches/0006-qml-benchmark-instances.patch ]] \
        || die "missing patches/0006-qml-benchmark-instances.patch"

    if ((SKIP_VCRUN == 0)); then
        command -v "$WINETRICKS_BIN" >/dev/null \
            || die "winetricks not found (install it or pass --skip-vcrun)"
    fi

    APP_DIR="$PREFIX/drive_c/Program Files/$APP_SUBDIR"
    APP_EXE="$APP_DIR/$APP_NAME"
    APP_ORIG="$APP_EXE$ORIG_SUFFIX"
    if [[ ! -f $APP_EXE ]]; then
        need_payload=1
    fi
    if ((need_payload)); then
        [[ -d $PAYLOAD ]] || die "payload directory not found: $PAYLOAD (see SETUP section 2)"
        [[ -f $PAYLOAD/TopazVideo.msi ]] || die "missing $PAYLOAD/TopazVideo.msi"
        [[ -d $PAYLOAD/PFiles ]] \
            || die "missing $PAYLOAD/PFiles (the MSI references external sources; SETUP section 2)"
    fi

    if [[ -f $PREFIX/system.reg ]] && prefix_process_running; then
        if ((DRY_RUN)); then
            warn "Topaz Video is running in $PREFIX; a real run would refuse to modify it"
        else
            die "Topaz Video is running in $PREFIX; stop it first with: TOPAZ_PREFIX=$(quote_cmd "$PREFIX") TOPAZ_WINE=$(quote_cmd "$WINE_ROOT") $(quote_cmd "$REPO/run-topaz.sh") --stop"
        fi
    fi
}

print_plan() {
    ((DRY_RUN)) || return 0
    local msi_win
    msi_win=$(win_path "$PAYLOAD/TopazVideo.msi")
    log "Canonical command sequence (phases below skip what is already done):"
    plan_cmd env "WINEPREFIX=$PREFIX" WINEDEBUG=-all "$WINE_BIN" wineboot -u
    plan_cmd env "WINEPREFIX=$PREFIX" "WINE=$WINE_BIN" "WINESERVER=$WINESERVER_BIN" \
        WINEDEBUG=-all timeout "$VCRUN_TIMEOUT" "$WINETRICKS_BIN" -q -f vcrun2022
    plan_cmd env "WINEPREFIX=$PREFIX" WINEDEBUG=-all timeout "$INSTALL_TIMEOUT" \
        "$WINE_BIN" msiexec /i "$msi_win" /qn '/L*v' 'C:\topaz-install.log'
    plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" \
        extract /startup/ "$REPACK_DIR"
    plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" \
        extract /videomanager/ "$REPACK_DIR"
    plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" \
        extract /workflows/ "$REPACK_DIR"
    plan_cmd patch -d "$REPACK_DIR" -p1 --batch --no-backup-if-mismatch \
        -i "$REPO/patches/0005-qml-container-repaint.patch"
    plan_cmd patch -d "$REPACK_DIR" -p1 --batch --no-backup-if-mismatch \
        -i "$REPO/patches/0006-qml-benchmark-instances.patch"
    plan_cmd python3 -I "$REPO/tools/qrc_patch.py" "$APP_ORIG" \
        "$REPACK_DIR" "$APP_EXE"
    local key
    for key in "${QMLC_KEYS[@]}"; do
        plan_cmd rm -f -- "$PREFIX/drive_c/users/<user>/AppData/Local/Topaz Labs LLC/Topaz Video/cache/qmlcache/$key"
    done
    log ""
}

print_banner() {
    local wine_version
    wine_version=$(timeout 30 "$WINE_BIN" --version 2>/dev/null || true)
    log "==> Topaz Video 1.7.2 installer"
    log "    repo:    $REPO"
    log "    prefix:  $PREFIX"
    log "    wine:    $WINE_ROOT ($wine_version)"
    log "    payload: $PAYLOAD"
    log "    logs:    $LOG_DIR"
    if [[ $wine_version != wine-11.22 ]]; then
        warn "expected wine-11.22 (the patched revision); found '${wine_version:-unknown}'"
    fi
}

phase_wineboot() {
    local reason='' need=0 f src dll
    log "==> Phase 1/5: wineboot -u"
    if [[ ! -f $PREFIX/system.reg || ! -d $PREFIX/drive_c/windows/system32 ]]; then
        need=1
        reason='prefix not initialized'
    else
        for f in $(bridge_paths); do
            dll=$PREFIX/drive_c/windows/system32/$(basename "$f")
            if [[ ! -f $dll ]]; then
                need=1
                reason="missing $dll"
                break
            fi
            src=$WINE_ROOT/$f
            if [[ -f $src ]] && [[ $(file_size "$src") != "$(file_size "$dll")" ]]; then
                need=1
                reason="bridge DLL size differs from the build tree: $(basename "$dll")"
                break
            fi
        done
    fi
    if ((need == 0)); then
        log "    skipped: prefix is initialized and the bridge DLLs match"
        return 0
    fi
    log "    running: $reason"
    if ((DRY_RUN == 0)); then
        mkdir -p -- "$(dirname -- "$PREFIX")"
    fi
    run_logged "$LOG_DIR/wineboot.log" \
        env "WINEPREFIX=$PREFIX" WINEDEBUG=-all timeout 600 "$WINE_BIN" wineboot -u
    run_logged "$LOG_DIR/wineboot.log" \
        env "WINEPREFIX=$PREFIX" timeout 120 "$WINESERVER_BIN" -w
    if [[ ! -e $PREFIX/dosdevices/z: ]]; then
        log "    adding the Z: drive (/) the MSI path in SETUP 5.3 uses"
        run_logged "$LOG_DIR/wineboot.log" ln -sfn / "$PREFIX/dosdevices/z:"
    fi
    log "    done"
}

ensure_nv_codec_placeholders() {
    local name ph dest installed=0
    for name in nvencodeapi64 nvcuvid; do
        ph=$REPO/$name/out/x86_64-windows/$name.dll
        dest=$PREFIX/drive_c/windows/system32/$name.dll
        [[ -f $ph ]] || continue
        [[ -f $PREFIX/system.reg ]] || return 0
        [[ -f $dest ]] && continue
        if ((installed == 0)); then
            log "==> NV codecs: installing the NVIDIA DLL placeholders"
            installed=1
        fi
        log "    $name.dll"
        if ((DRY_RUN == 0)); then
            cp -- "$ph" "$dest"
        fi
    done
}

phase_vcrun() {
    local vcrun_log=$PREFIX/winetricks.log
    log "==> Phase 2/5: vcrun2022"
    if ((SKIP_VCRUN)); then
        log "    skipped: --skip-vcrun"
        return 0
    fi
    if [[ -f $vcrun_log ]] && grep -qx 'vcrun2022' "$vcrun_log" \
        && [[ -f $PREFIX/drive_c/windows/system32/vcruntime140_1.dll ]] \
        && [[ -f $PREFIX/drive_c/windows/system32/vcruntime140.dll ]]; then
        log "    skipped: winetricks.log records vcrun2022 and the runtime DLLs exist"
        return 0
    fi
    log "    running: winetricks -q -f vcrun2022 (may download the runtime)"
    run_logged "$LOG_DIR/vcrun.log" \
        env "WINEPREFIX=$PREFIX" "WINE=$WINE_BIN" "WINESERVER=$WINESERVER_BIN" \
        WINEDEBUG=-all timeout "$VCRUN_TIMEOUT" "$WINETRICKS_BIN" -q -f vcrun2022
    log "    done"
}

msi_log_tail() {
    local lf=$PREFIX/drive_c/topaz-install.log
    if [[ -f $lf ]]; then
        warn "last 20 lines of $lf:"
        tail -n 20 -- "$lf" >&2 || true
    else
        warn "no msiexec log at $lf"
    fi
}

phase_install() {
    local msi_win rc=0
    log "==> Phase 3/5: install TopazVideo.msi"
    if [[ -f $APP_EXE ]]; then
        log "    skipped: already installed ($APP_EXE)"
        return 0
    fi
    [[ -d $PAYLOAD ]] || die "payload directory not found: $PAYLOAD"
    [[ -f $PAYLOAD/TopazVideo.msi ]] || die "missing $PAYLOAD/TopazVideo.msi"
    if ((DRY_RUN == 0)) && [[ ! -e $PREFIX/dosdevices/z: ]]; then
        if [[ -d $PREFIX/dosdevices ]]; then
            log "    adding the Z: drive (/) required by the Windows MSI path"
            run_logged "$LOG_DIR/msiexec.log" ln -sfn / "$PREFIX/dosdevices/z:"
        else
            die "prefix has no dosdevices directory; run wineboot first"
        fi
    fi
    msi_win=$(win_path "$PAYLOAD/TopazVideo.msi")
    log "    running: msiexec /i $msi_win /qn /L*v C:\\topaz-install.log"
    log "    (the MSI downloads ~3 GB of neuroserver dependencies; STEP timeout ${INSTALL_TIMEOUT}s)"
    if ((DRY_RUN)); then
        plan_cmd env "WINEPREFIX=$PREFIX" WINEDEBUG=-all timeout "$INSTALL_TIMEOUT" \
            "$WINE_BIN" msiexec /i "$msi_win" /qn '/L*v' 'C:\topaz-install.log'
        return 0
    fi
    set +e
    env "WINEPREFIX=$PREFIX" WINEDEBUG=-all timeout "$INSTALL_TIMEOUT" \
        "$WINE_BIN" msiexec /i "$msi_win" /qn '/L*v' 'C:\topaz-install.log' \
        2>&1 | tee -a -- "$LOG_DIR/msiexec.log"
    rc=${PIPESTATUS[0]}
    set -e
    {
        printf '\n# %s\n+ msiexec exit %d\n' "$(date -Is)" "$rc"
    } >>"$LOG_DIR/msiexec.log"
    if ((rc != 0)); then
        msi_log_tail
        if ((rc == 124)); then
            die "msiexec timed out after ${INSTALL_TIMEOUT}s (the whole Wine process tree was killed); re-run to resume, or raise TOPAZ_INSTALL_TIMEOUT"
        fi
        die "msiexec failed (exit $rc); see $LOG_DIR/msiexec.log"
    fi
    [[ -f $APP_EXE ]] || {
        msi_log_tail
        die "msiexec returned 0 but $APP_EXE is missing; see $LOG_DIR/msiexec.log"
    }
    local ilog=$PREFIX/drive_c/topaz-install.log
    if [[ -f $ilog ]] && grep -qE 'returned 1603|Execution halted|Rolling back' "$ilog"; then
        msi_log_tail
        die "the MSI log contains a rollback/failure marker; see $ilog"
    fi
    if [[ -f $ilog ]]; then
        log "    msiexec log summary:"
        grep -E 'InstallFinalize|INSTALL\. Return value' "$ilog" | tail -n 3 || true
    fi
    log "    done"
}

extract_qml() {
    local d
    for d in startup videomanager workflows; do
        run_logged "$LOG_DIR/repack.log" \
            python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" extract "/$d/" "$REPACK_DIR"
    done
    local f
    for f in "${QML_EXPECTED_FILES[@]}"; do
        [[ -f $REPACK_DIR/$f ]] || die "QML extraction did not produce $REPACK_DIR/$f"
    done
}

apply_qml_patches() {
    local p
    for p in \
        "$REPO/patches/0005-qml-container-repaint.patch" \
        "$REPO/patches/0006-qml-benchmark-instances.patch"; do
        log "    applying $(basename "$p")"
        run_logged "$LOG_DIR/repack.log" \
            patch -d "$REPACK_DIR" -p1 --batch --no-backup-if-mismatch -i "$p"
    done
    grep -q '\[exports\] container visible' "$REPACK_DIR/startup/MainPage.qml" \
        || die "patch 0005 marker missing from the extracted MainPage.qml"
    grep -q ':instances=0' "$REPACK_DIR/workflows/TFFBenchmarkDlg.qml" \
        || die "patch 0006 marker missing from the extracted TFFBenchmarkDlg.qml"
}

delete_qmlc() {
    local cache key removed=0
    for cache in "$PREFIX"/drive_c/users/*/AppData/Local/"Topaz Labs LLC"/"Topaz Video"/cache/qmlcache; do
        [[ -d $cache ]] || continue
        for key in "${QMLC_KEYS[@]}"; do
            if [[ -f $cache/$key ]]; then
                if ((DRY_RUN)); then
                    plan_cmd rm -f -- "$cache/$key"
                else
                    run_logged "$LOG_DIR/repack.log" rm -f -- "$cache/$key"
                fi
                removed=$((removed + 1))
            fi
        done
    done
    if ((removed == 0)); then
        log "    no stale .qmlc entries to delete (the app has not run in this prefix)"
    elif ((DRY_RUN)); then
        log "    would delete $removed stale .qmlc entries"
    else
        log "    deleted $removed stale .qmlc entries"
    fi
}

phase_repack() {
    local exe_md5 orig_md5 tmp verify_dir
    log "==> Phase 4/5: QML repack (patches 0005 + 0006)"
    if ((SKIP_REPACK)); then
        log "    skipped: --skip-repack"
        return 0
    fi
    if [[ ! -f $APP_EXE ]]; then
        if ((DRY_RUN)); then
            log "    would run after the MSI install (app not installed yet)"
            return 0
        fi
        die "application not installed: $APP_EXE"
    fi
    if prefix_process_running; then
        if ((DRY_RUN)); then
            warn "Topaz Video is running in $PREFIX; a real run would refuse to repack"
        else
            die "Topaz Video is running in $PREFIX; stop it before repacking (never repack a mapped exe)"
        fi
    fi

    if [[ -f $APP_ORIG ]]; then
        orig_md5=$(file_md5 "$APP_ORIG")
        if [[ $orig_md5 != "$VENDOR_MD5" ]] && ((FORCE_REPACK == 0)); then
            die "backup md5 $orig_md5 != vendor $VENDOR_MD5: $APP_ORIG is not the pristine 1.7.2 executable; reinstall the MSI or pass --force-repack"
        fi
        if [[ $orig_md5 != "$VENDOR_MD5" ]]; then
            warn "using a backup that does not match the vendor md5 because --force-repack was given"
        fi
    else
        exe_md5=$(file_md5 "$APP_EXE")
        if [[ $exe_md5 != "$VENDOR_MD5" ]] && ((FORCE_REPACK == 0)); then
            die "installed exe md5 $exe_md5 != vendor $VENDOR_MD5 and no $APP_ORIG backup exists; reinstall the MSI or pass --force-repack"
        fi
        log "    creating pristine backup: $APP_ORIG"
        run_logged "$LOG_DIR/repack.log" cp -p -- "$APP_EXE" "$APP_ORIG"
    fi

    exe_md5=$(file_md5 "$APP_EXE")
    orig_md5=$(file_md5 "$APP_ORIG")
    if [[ $exe_md5 != "$orig_md5" ]] && ((FORCE_REPACK == 0)); then
        log "    skipped: executable already repacked (md5 differs from .topazorig)"
        REPACK_STATUS='already patched'
        return 0
    fi

    tmp="$APP_DIR/$APP_NAME.repack.tmp"
    if ((DRY_RUN)); then
        REPACK_STATUS='would patch'
        plan_cmd rm -rf -- "$REPACK_DIR"
        plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" extract /startup/ "$REPACK_DIR"
        plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" extract /videomanager/ "$REPACK_DIR"
        plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_ORIG" extract /workflows/ "$REPACK_DIR"
        plan_cmd patch -d "$REPACK_DIR" -p1 --batch --no-backup-if-mismatch \
            -i "$REPO/patches/0005-qml-container-repaint.patch"
        plan_cmd patch -d "$REPACK_DIR" -p1 --batch --no-backup-if-mismatch \
            -i "$REPO/patches/0006-qml-benchmark-instances.patch"
        plan_cmd python3 -I "$REPO/tools/qrc_patch.py" "$APP_ORIG" "$REPACK_DIR" "$tmp"
        plan_cmd mv -f -- "$tmp" "$APP_EXE"
        plan_cmd python3 -I "$REPO/tools/qrc_extract.py" "$APP_EXE" list
        return 0
    fi

    REPACK_STATUS='patched'
    if [[ -e $REPACK_DIR ]]; then
        log "    clearing $REPACK_DIR"
        rm -rf -- "$REPACK_DIR"
    fi
    log "    extracting QML from $APP_ORIG"
    extract_qml
    apply_qml_patches

    log "    repacking into $APP_EXE"
    run_logged "$LOG_DIR/repack.log" \
        python3 -I "$REPO/tools/qrc_patch.py" "$APP_ORIG" "$REPACK_DIR" "$tmp"
    run_logged "$LOG_DIR/repack.log" mv -f -- "$tmp" "$APP_EXE"

    if ((DRY_RUN == 0)); then
        exe_md5=$(file_md5 "$APP_EXE")
        orig_md5=$(file_md5 "$APP_ORIG")
        [[ $exe_md5 != "$orig_md5" ]] \
            || die "repack produced an executable identical to the vendor one: $APP_EXE"
        [[ $(file_size "$APP_EXE") == "$(file_size "$APP_ORIG")" ]] \
            || die "repack changed the executable size (expected unchanged)"
        run_logged "$LOG_DIR/repack.log" \
            python3 -I "$REPO/tools/qrc_extract.py" "$APP_EXE" list
        verify_dir="$REPACK_DIR-verify"
        rm -rf -- "$verify_dir"
        run_logged "$LOG_DIR/repack.log" \
            python3 -I "$REPO/tools/qrc_extract.py" "$APP_EXE" extract "/startup/MainPage.qml" "$verify_dir"
        grep -q '\[exports\] container visible' "$verify_dir/startup/MainPage.qml" \
            || die "repacked exe does not contain the patched MainPage.qml"
        rm -rf -- "$verify_dir"
        log "    verified: exe differs from .topazorig, parses, patched QML present"
    fi
    log "    done"
}

phase_report() {
    local launch
    log "==> Phase 5/5: stale QML cache"
    if ((SKIP_REPACK)); then
        log "    skipped: --skip-repack"
    elif [[ ! -f $APP_EXE ]]; then
        log "    skipped: the application is not installed"
    elif [[ -f $APP_ORIG ]] && [[ $(file_md5 "$APP_EXE") != "$(file_md5 "$APP_ORIG")" ]]; then
        delete_qmlc
    elif ((DRY_RUN)); then
        log "    would delete the three cache entries after repacking"
    else
        log "    skipped: the executable is not repacked"
    fi

    log ""
    log "==> Summary"
    log "    prefix: $PREFIX"
    log "    wine:   $WINE_ROOT"
    log "    app:    $APP_EXE"
    log "    repack: $REPACK_STATUS"
    if ((DRY_RUN)); then
        log "    dry-run: nothing was executed or written"
        return 0
    fi
    if [[ $PREFIX == "$DEFAULT_PREFIX" && $WINE_TREE == "$DEFAULT_WINE" ]]; then
        launch=$REPO/run-topaz.sh
        log "    launch: $launch"
    else
        launch="TOPAZ_PREFIX=$(quote_cmd "$PREFIX") TOPAZ_WINE=$(quote_cmd "$WINE_ROOT") $(quote_cmd "$REPO/run-topaz.sh")"
        log "    launch: $launch"
    fi
    log "    stop:   TOPAZ_PREFIX=$(quote_cmd "$PREFIX") TOPAZ_WINE=$(quote_cmd "$WINE_ROOT") $(quote_cmd "$REPO/run-topaz.sh") --stop"
    log "    The first launch downloads model weights on demand (SETUP 5.5)."
}

main() {
    while (($#)); do
        case $1 in
            --prefix)    [[ $# -ge 2 ]] || die "--prefix needs a directory"; PREFIX=$2; shift 2 ;;
            --prefix=*)  PREFIX=${1#*=}; shift ;;
            --wine)      [[ $# -ge 2 ]] || die "--wine needs a directory"; WINE_TREE=$2; shift 2 ;;
            --wine=*)    WINE_TREE=${1#*=}; shift ;;
            --payload)   [[ $# -ge 2 ]] || die "--payload needs a directory"; PAYLOAD=$2; shift 2 ;;
            --payload=*) PAYLOAD=${1#*=}; shift ;;
            --dry-run)   DRY_RUN=1; shift ;;
            --skip-vcrun) SKIP_VCRUN=1; shift ;;
            --skip-repack) SKIP_REPACK=1; shift ;;
            --force-repack) FORCE_REPACK=1; shift ;;
            -h|--help)   usage; exit 0 ;;
            --)          shift; break ;;
            *)           die "unknown argument: $1 (try --help)" ;;
        esac
    done
    (($# == 0)) || die "unexpected positional arguments: $*"

    PREFIX=$(readlink -m -- "$PREFIX")
    WINE_TREE=$(readlink -m -- "$WINE_TREE")
    PAYLOAD=$(readlink -m -- "$PAYLOAD")
    REPACK_DIR=$(readlink -m -- "$REPACK_DIR")
    LOG_DIR=$(readlink -m -- "$LOG_DIR")

    check_prereqs
    acquire_lock
    print_banner
    print_plan
    phase_wineboot
    ensure_nv_codec_placeholders
    phase_vcrun
    phase_install
    phase_repack
    phase_report
}

main "$@"
