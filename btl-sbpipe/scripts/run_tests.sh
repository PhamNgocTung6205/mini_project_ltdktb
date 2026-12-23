#!/usr/bin/env bash
# Run as root inside the QEMU guest, from the unpacked package.
set -euo pipefail
export LC_ALL=C
cd "$(dirname "$0")"
[[ $EUID == 0 ]] || { echo "Use sudo ./run_tests.sh"; exit 2; }
[[ $(uname -r) == "$(<kernel.release)" && $(uname -m) == x86_64 ]] ||
    { echo "Wrong kernel. Boot the supplied bzImage."; exit 2; }
[[ $(nproc) -ge 2 ]] || { echo "Need at least two CPUs"; exit 2; }
[[ ! -e /sys/module/sbpipe ]] || { echo "Unload the old sbpipe first"; exit 2; }

umask 022
mkdir -p logs
dir=$(mktemp -d "logs/$(date +%Y%m%d-%H%M%S)-XXXXXX")
chmod 755 "$dir"
monitor=
loaded=0
passed=0
current=setup
marker=sbpipe-test-$$
issues='(^|[^[:alnum:]_])(oops|bug|warning)([^[:alnum:]_]|$)|possible (circular|recursive)|scheduling while atomic|sleeping function called|inconsistent lock state|held lock freed|kernel panic|general protection fault|KASAN:|KCSAN:|blocked for more than|soft lockup|hard LOCKUP|turning off the locking correctness validator'

watch_marker() {
    local phase=$1
    for ((i=0; i<60; i++)); do
        kill -0 "$monitor" || return 1
        if (( i % 10 == 0 )); then
            printf '<6>%s %s\n' "$marker" "$phase" > /dev/kmsg
        fi
        sleep 0.1
        if grep -Fq "$marker $phase" "$dir/dmesg-test.log"; then return 0; fi
    done
    echo "Cannot verify dmesg monitor ($phase)"
    return 1
}

finish() {
    local status=$?
    trap - EXIT
    set +e
    if ((loaded)); then timeout 10 rmmod sbpipe || status=1; fi
    if [[ -n $monitor ]]; then
        watch_marker END || status=1
        kill "$monitor"
        wait "$monitor"
    fi
    dmesg > "$dir/dmesg-full.log" || status=1
    if [[ ! -s $dir/dmesg-test.log || -s $dir/monitor.err ]]; then
        cat "$dir/monitor.err"
        echo "FAIL kernel monitor"
        status=1
    else
        grep -Ei "$issues" "$dir/dmesg-test.log" > "$dir/issues.log"
        if [[ $? != 1 ]]; then
            cat "$dir/issues.log"
            echo "FAIL kernel diagnostics"
            status=1
        else
            echo "Kernel warnings/oops/BUG during suite: 0"
        fi
    fi
    echo "Normal tests passed: $passed/21"
    echo "Logs: $dir"
    if ((status == 0 && passed == 21)); then
        echo "OVERALL RESULT: PASS"
        exit 0
    fi
    echo "OVERALL RESULT: FAIL (stage=$current status=$status)"
    exit 1
}

load_module() {
    local variant=$1
    shift
    echo "+ insmod $variant/sbpipe.ko $*"
    timeout 10 insmod "$variant/sbpipe.ko" "$@"
    loaded=1
    [[ -c /dev/sbpipe0 && -c /dev/sbpipe1 ]]
}

unload_module() {
    timeout 10 rmmod sbpipe
    loaded=0
    [[ ! -e /sys/module/sbpipe && ! -e /sys/class/sbpipe ]]
    [[ ! -e /dev/sbpipe0 && ! -e /dev/sbpipe1 ]]
    [[ -z $(awk '$2=="sbpipe" {print $1}' /proc/devices) ]]
}

pass() {
    printf '[TC%02d] PASS %s\n' "$1" "$2"
    passed=$((passed+1))
}

devices() {
    local major hex numbers
    major=$(awk '$2=="sbpipe" {print $1}' /proc/devices)
    [[ $major =~ ^[1-9][0-9]*$ ]]
    ls -l /dev/sbpipe[01]
    for i in 0 1; do
        numbers=$(cat "/sys/class/sbpipe/sbpipe$i/dev")
        hex=$(stat -c '%t:%T' "/dev/sbpipe$i")
        [[ "$((16#${hex%:*})):$((16#${hex#*:}))" == "$numbers" ]]
        [[ $numbers == "$major:$i" && -e /sys/dev/char/$numbers ]]
        echo "sbpipe$i: /dev = sysfs = /proc major + minor = $numbers"
    done
    [[ ! -e /dev/sbpipe2 ]]
}

suite() {
    trap finish EXIT
    echo "Ubuntu guest $(uname -m) kernel=$(uname -r) CPUs=$(nproc)"
    grep '^PRETTY_NAME=' /etc/os-release
    for symbol in SMP PROVE_LOCKING DEBUG_ATOMIC_SLEEP; do
        zgrep -x "CONFIG_$symbol=y" /proc/config.gz
    done
    stdbuf -oL dmesg --follow-new > "$dir/dmesg-test.log" 2> "$dir/monitor.err" &
    monitor=$!
    watch_marker BEGIN

    current=mutation
    echo '=== Negative control (broken module) ==='
    load_module broken capacity=128
    result=0
    timeout -k 3 15 ./functional 12 || result=$?
    if [[ $result != 12 ]]; then
        echo "Mutation not demonstrated (exit=$result, need a data mismatch)"
        return 1
    fi
    echo "MUTATION DETECTED by TC12 (exit=12)"
    unload_module

    echo '=== Normal module ==='
    current=TC01
    load_module normal
    devices
    pass 1 'automatic character devices'
    current=TC02
    [[ $(</sys/module/sbpipe/parameters/capacity) == 4096 ]]
    timeout -k 3 15 ./functional 2 4096
    unload_module
    if timeout 10 insmod normal/sbpipe.ko capacity=63; then
        loaded=1
        echo "capacity=63 unexpectedly accepted"
        return 1
    else
        [[ $? == 1 && ! -e /sys/module/sbpipe ]]
        echo "capacity=63 rejected as expected"
    fi
    load_module normal capacity=128
    [[ $(</sys/module/sbpipe/parameters/capacity) == 128 ]]
    timeout -k 3 15 ./functional 2 128
    unload_module
    pass 2 'default, custom and invalid capacity'

    local labels=([3]='binary and zero length' 'FIFO and short read' 'wrap-around'
        'independent devices' 'lseek ESPIPE' 'blocking read' 'last writer and EOF'
        'blocking write' 'partial write >64' 'atomic pair of processes'
        'atomic write waits for 64' 'read EAGAIN' 'write EAGAIN'
        'interrupt read' 'interrupt write' 'EFAULT rollback' 'poll and wakeups')
    for n in {3..19}; do
        current=$(printf 'TC%02d' "$n")
        load_module normal capacity=128
        timeout -k 3 15 ./functional "$n"
        unload_module
        pass "$n" "${labels[n]}"
    done
    current=TC20
    load_module normal
    timeout -k 5 120 ./stress
    pass 20 'concurrent integrity and EOF'
    current=TC21
    exec 9</dev/sbpipe1
    if error=$(timeout 10 rmmod sbpipe 2>&1); then
        echo "FAIL rmmod succeeded with open file"
        return 1
    fi
    echo "$error"
    [[ $error == *"in use"* || $error == *"busy"* ]]
    [[ -e /sys/module/sbpipe ]]
    exec 9<&-
    unload_module
    pass 21 'rmmod refused while open, clean after close'
    current=dmesg
}

# Wait for tee to close tests.log before copying, including failed runs.
set +e
( set -e; suite ) 2>&1 | tee "$dir/tests.log"
result=$?
set -e
if mountpoint -q /mnt/sblogs; then
    cp -R "$dir" /mnt/sblogs/
    sync
    echo "Saved to WSL: $dir"
else
    echo "Guest logs only. Copy $dir out before powering off."
fi
exit "$result"
