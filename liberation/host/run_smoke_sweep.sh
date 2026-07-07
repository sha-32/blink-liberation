#!/usr/bin/env bash
# Phase 6 regression sweep: build + run the gate smoke tests. Green = all exit 0.
#
# Usage: liberation/host/run_smoke_sweep.sh [out_dir]   (default out/Default)
# Build with the system ninja (autoninja has a stale siso/ninja conflict).
# Each target is hermetic (boots the host / serves its own loopback) — no live
# network, so the sweep is deterministic.
set -uo pipefail

OUT="${1:-out/Default}"
NINJA="${NINJA:-/usr/bin/ninja}"
SRC="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$SRC" || exit 2

TARGETS=(
  liberation_host_smoke_test                  # engine boot
  liberation_host_view_render_smoke_test      # fetched-page render pipeline
  liberation_host_view_script_smoke_test      # external <script src> runs + settles
  liberation_host_view_crypto_smoke_test       # SubtleCrypto digest (no segfault)
  liberation_host_view_paint_pixels_smoke_test # software viz pipeline paints pixels
  liberation_host_view_blob_url_smoke_test     # [Sync] BlobURLStore no deadlock
  liberation_api_smoke_test                    # public C API end to end
)

echo "== building ${#TARGETS[@]} sweep targets (=$NINJA -C $OUT) =="
"$NINJA" -C "$OUT" "${TARGETS[@]}" || { echo "SWEEP BUILD FAILED"; exit 2; }

echo "== running =="
fail=0
for t in "${TARGETS[@]}"; do
  log="/tmp/sweep_${t}.log"
  if timeout 120 "$OUT/$t" >"$log" 2>&1; then
    echo "  PASS  $t"
  else
    rc=$?
    echo "  FAIL  $t (rc=$rc) — tail $log:"
    tail -3 "$log" | sed 's/^/        /'
    fail=1
  fi
done

if [ "$fail" = 0 ]; then
  echo "SWEEP GREEN (${#TARGETS[@]}/${#TARGETS[@]})"
else
  echo "SWEEP RED"
fi
exit $fail
