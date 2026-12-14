#!/bin/sh
set -eu

cd "$(dirname "$0")"
umask 077
local_lib="$(pwd)/build/deps/usr/lib/$(gcc -dumpmachine)"
if [ -d "$local_lib" ]; then
    LD_LIBRARY_PATH="$local_lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export LD_LIBRARY_PATH
fi
db_port=${HOMESIM_DB_PORT:-55432}
HOMESIM_DATABASE_URL=${HOMESIM_DATABASE_URL:-postgresql://homesim:homesim@127.0.0.1:$db_port/homesim}
export HOMESIM_DATABASE_URL
data_dir=${HOMESIM_DATA_DIR:-./data}
mkdir -p "$data_dir"
exec 9>"$data_dir/run.lock"
if ! flock -n 9; then
    printf 'HOME SIM dang chay voi thu muc du lieu %s.\n' "$data_dir" >&2
    exit 1
fi

pids=
terminal=$(stty -g 2>/dev/null || :)
cleanup() {
    trap - EXIT INT TERM HUP
    if [ -n "$pids" ]; then
        kill $pids 2>/dev/null || :
        for pid in $pids; do
            wait "$pid" 2>/dev/null || :
        done
    fi
    if [ -n "$terminal" ]; then
        stty "$terminal" 2>/dev/null || :
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

for id in lamp-01 lamp-02 lamp-03 fan-01 fan-02 fan-03 ac-01; do
    ./build/device "$id" "$data_dir" >"$data_dir/$id.process.log" 2>&1 &
    pids="$pids $!"
done

set -- $pids
for id in lamp-01 lamp-02 lamp-03 fan-01 fan-02 fan-03 ac-01; do
    attempt=0
    until grep -q ' listening on ' "$data_dir/$id.process.log"; do
        if ! kill -0 "$1" 2>/dev/null || [ "$attempt" -ge 100 ]; then
            printf 'Khong the khoi dong %s.\n' "$id" >&2
            cat "$data_dir/$id.process.log" >&2
            exit 1
        fi
        attempt=$((attempt + 1))
        sleep 0.05
    done
    shift
done

./build/client 127.0.0.0 45001 "$data_dir/client.state"
