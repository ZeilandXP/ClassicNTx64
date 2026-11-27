#!/bin/bash
# Boot an amd64 bootcd.iso in QEMU, start the Live CD desktop and run one
# command through the Run dialog. Redirect the command's output to COM2
# (">COM2 2>&1") to capture it in $WORK/serial1.log; the kernel debug log
# goes to $WORK/serial0.log.
#
# Usage: run-livecd-test.sh ISO "COMMAND" [SECONDS_TO_WAIT]
# Example:
#   run-livecd-test.sh build-amd64/bootcd.iso \
#     'cmd /c X:\reactos\bin\ntdll_apitest.exe NtSetLdtEntries >COM2 2>&1'
#
# The ISO must be built with -DENABLE_ROSTESTS=1 for the test binaries.
# Without KVM, QEMU runs in software emulation; the waits below assume that.
# Set BOOT_WAIT (seconds, default 80) if the Live CD dialog appears later.

set -euo pipefail

ISO=$(realpath "$1")
CMD=$2
WAIT=${3:-60}
WORK=${WORK:-$PWD/qemu-work}
HERE=$(dirname "$(realpath "$0")")

mkdir -p "$WORK"
cd "$WORK"
rm -f serial0.log serial1.log mon.sock
[ -f disk.qcow2 ] || qemu-img create -f qcow2 disk.qcow2 4G >/dev/null

timeout 1800 qemu-system-x86_64 -m 1024 -machine pc \
    -cpu qemu64,+ssse3,+sse4.1,+sse4.2 \
    -cdrom "$ISO" -hda disk.qcow2 -snapshot -boot d \
    -display none -vga std \
    -serial file:serial0.log -serial file:serial1.log \
    -monitor unix:mon.sock,server,nowait -no-reboot >qemu.out 2>&1 &
QEMU_PID=$!

# Language page -> "Run ReactOS Live CD" -> Win+R -> command
sleep "${BOOT_WAIT:-80}"
python3 "$HERE/qemu_monitor.py" --sock mon.sock --outdir . \
    "sendkey alt-n" "sleep 4" "sendkey alt-l" "sleep 30" \
    "sendkey meta_l-r" "sleep 3" "type $CMD" "sendkey ret" \
    "sleep $WAIT" "shot final"

kill "$QEMU_PID" 2>/dev/null || true

echo "--- command output (COM2)"
grep -a -v 'freeldr' serial1.log || true
echo "--- kernel debugger entries: $(grep -a -c 'Entered debugger' serial0.log || true)"
