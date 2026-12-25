#!/usr/bin/env bash
# Prove guest GL traffic reaches the executor boundary: boots SL on the SnowBridge device with the logging stub
# executor (no rendering) and checks that streams with the VIM wire magic "DLG1" arrive.
# usage (repo root): nix develop -c bash tests/device/stub-stream-test.sh   [WAIT=120]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); cd "$ROOT"
mkdir -p .build; cc -shared -fPIC -o .build/stub-executor.so tests/device/stub-executor.c
LOG=$ROOT/.build/stub.log; : > "$LOG"
export SNOWBRIDGE_STUB_LOG=$LOG GL_LIB=$ROOT/.build/stub-executor.so EPHEMERAL=1 OSNAME=sl SSH_PORT=${SSH_PORT:-2299} QMP=$ROOT/guest/work/stub.qmp
bash guest/mac/run.sh >/dev/null 2>&1 &
PID=$!; trap 'python3 -c "import sys; sys.path.insert(0,'guest/common'); import qmp; qmp.QMP('$QMP',timeout=5).quit()" 2>/dev/null || kill $PID 2>/dev/null; sleep 3' EXIT
sleep "${WAIT:-120}"
grep -q "ABI 2" "$LOG" || { echo "FAIL: stub library not loaded"; exit 1; }
grep -q "write .* bytes.*444c4731" "$LOG" || { echo "FAIL: no DLG1 stream seen"; tail "$LOG"; exit 1; }
echo "PASS: $(grep -c ' write ' "$LOG") writes reached the executor; first:"; grep -m1 ' write ' "$LOG"
