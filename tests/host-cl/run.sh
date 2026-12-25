#!/bin/sh
# Build and run the standalone host OpenCL executor test (needs the dev shell: libOpenCL + headers).
# ASAN does not work with the NVIDIA OpenCL driver (SAN=-fsanitize=address only with Mesa/pocl devices).
# GL-sharing probe path: LDLIBS=-lEGL tests/host-cl/run.sh -DSNOWBRIDGE_TEST_GL
# Usage: tests/host-cl/run.sh [extra gcc flags]     env SNOWBRIDGE_CL_* select the host device.
set -eu
cd "$(dirname "$0")/../.."
OUT=.build/host-cl; mkdir -p "$OUT"
CFLAGS="-std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function ${SAN:--fsanitize=undefined -fno-sanitize-recover=undefined} -Isrc/host/compat"
${CC:-gcc} $CFLAGS "$@" -c tests/host-cl/exec_tu.c -o "$OUT/exec_tu.o"
${CC:-gcc} $CFLAGS "$@" -c tests/host-cl/host_cl_test.c -o "$OUT/host_cl_test.o"
${CC:-gcc} $CFLAGS "$OUT/exec_tu.o" "$OUT/host_cl_test.o" -o "$OUT/host_cl_test" -lOpenCL -lpthread ${LDLIBS:-}
exec "$OUT/host_cl_test"
