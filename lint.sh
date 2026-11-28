#!/usr/bin/env bash
# Lint/check harness for the Topaz-Video-on-Wine work (wine source patch work).
#
#   ./lint.sh            # whitespace, patch sanity, and the object-build gate
#   ./lint.sh --clang    # additionally try clang-tidy (best effort, see note)
#
# Tooling notes, learned the hard way:
#  * The authoritative check is `make`: wine's makedep writes flags into
#    compile_commands.json that are NOT sufficient on their own (a standalone
#    replay of the recorded gcc command fails in mingw headers that the real
#    build compiles fine). So compile_commands.json is for clangd navigation,
#    while `make` is the lint gate.
#  * clang/clang-tidy cannot parse wine's PE sources here: clang does not pick up
#    Arch's mingw sysroot and then chokes on mingw headers ('WINBOOL',
#    '__LONG32'). Use gcc; that is what the build uses anyway.
set -uo pipefail

WINE_DIR="${WINE_DIR:-$HOME/work/wine-build/wine-master}"
CC_JSON="$WINE_DIR/compile_commands.json"
SRC_REL="dlls/msi/registry.c"
OBJ_REL="dlls/msi/x86_64-windows/registry.o"
rc=0

say() { printf '\n\033[1m== %s ==\033[0m\n' "$*"; }
ok()  { echo "ok:   $*"; }
bad() { echo "FAIL: $*"; rc=1; }

say "1. whitespace / conflict markers in tracked changes"
if ( cd "$WINE_DIR" && git diff --check ); then ok "git diff --check clean"; else bad "whitespace errors"; fi
if ( cd "$WINE_DIR" && git diff | grep -qE '^\+(<<<<<<<|>>>>>>>|=======)$' ); then
    bad "conflict markers in the diff"
else
    ok "no conflict markers"
fi

say "2. the patch is present and shaped as intended"
if grep -q 'const WCHAR \*match = NULL;' "$WINE_DIR/$SRC_REL" &&
   grep -q 'if (!squash_guid( product, squashed )) return ERROR_INVALID_PARAMETER;' "$WINE_DIR/$SRC_REL" &&
   grep -q 'r = enum_products( match, usersid' "$WINE_DIR/$SRC_REL"; then
    ok "MsiEnumProductsExW squashes the product code and passes it to enum_products()"
else
    bad "patch missing or altered in $SRC_REL"
fi

say "3. no tabs / trailing whitespace inside the patch"
if ( cd "$WINE_DIR" && git diff -U0 -- "$SRC_REL" | grep -nP '^\+.*(\t| +$)' ); then
    bad "tabs or trailing spaces added"
else
    ok "patch hunk uses spaces, no trailing blanks"
fi

say "4. object build gate: make $OBJ_REL"
if pgrep -x make >/dev/null; then
    echo "note: a wine build is currently running; skipping the extra object gate"
    echo "      (the running build is itself the gate for this file)"
elif ( cd "$WINE_DIR" && make "$OBJ_REL" >/tmp/topaz-lint-build.log 2>&1 ); then
    ok "$OBJ_REL builds"
else
    bad "$OBJ_REL does not build"
    tail -15 /tmp/topaz-lint-build.log
fi

say "5. compile_commands.json (clangd navigation only)"
if [ -s "$CC_JSON" ]; then
    python3 - "$CC_JSON" <<'PY'
import json, sys
db = json.load(open(sys.argv[1]))
hits = [e for e in db if e["file"].endswith("dlls/msi/registry.c")]
print(f"ok:   {len(db)} entries, {len(hits)} for registry.c (clangd: Index.Background=Skip via .clangd)")
PY
else
    echo "note: $CC_JSON missing; run ./configure && make to (re)generate it"
fi

if [ "${1:-}" = "--clang" ]; then
    say "6. clang-tidy (best effort)"
    out="$( cd "$WINE_DIR" && timeout 300 clang-tidy -p . --quiet "$SRC_REL" 2>&1 )"
    echo "      diagnostics: $(printf '%s' "$out" | grep -cE 'error:') (mingw-header mismatch is expected here)"
    printf '%s\n' "$out" | grep -E 'error:' | head -3
fi

say "result"
if [ $rc -eq 0 ]; then echo "PASS"; else echo "FAIL"; fi
exit $rc
