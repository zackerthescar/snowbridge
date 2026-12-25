#!/usr/bin/env bash
# ssh/scp into the private OpenCL test VM.   guest/opencl/ssh.sh [ssh args...]   |   guest/opencl/ssh.sh scp src... dest
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OSN=${OS:-sl}; PORT=${SSH_PORT:-$([ "$OSN" = sl ] && echo 2290 || echo 2291)}
OPTS=(-i "$ROOT/guest/work/ssh/id_rsa" -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa
      -o KexAlgorithms=+diffie-hellman-group14-sha1 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
      -o LogLevel=ERROR -o ConnectTimeout=10 -o IdentitiesOnly=yes)
if [ "${1:-}" = scp ]; then shift; exec scp "${OPTS[@]}" -P "$PORT" -O "$@"; fi
exec ssh "${OPTS[@]}" -p "$PORT" kiloscale@127.0.0.1 "$@"
