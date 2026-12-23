#!/usr/bin/env bash
# WSL/Linux host. The lab's ext4 image remains unchanged on disk.
set -euo pipefail
cd "$(dirname "$0")/.."
disk=${ROOTFS:-$HOME/rootfs.img}
image=build/linux-7.0/arch/x86/boot/bzImage
for file in "$disk" "$image" build/sbpipe.tar.gz; do
    [[ -s $file ]] || { echo "Missing $file"; exit 1; }
done
mkdir -p build/share logs
cp build/sbpipe.tar.gz build/share/
exec qemu-system-x86_64 -cpu max -accel tcg,thread=multi -smp 4 -m 2048 \
    -kernel "$image" -append "root=/dev/vda rw rootwait console=ttyS0 loglevel=4" \
    -drive "file=$disk,format=raw,if=virtio,snapshot=on" \
    -device virtio-rng-pci -device virtio-net-pci,netdev=n1 \
    -netdev "user,id=n1,hostfwd=tcp:127.0.0.1:${PORT:-2222}-:22" \
    -virtfs local,path=build/share,mount_tag=sbkit,security_model=none,readonly=on \
    -virtfs local,path=logs,mount_tag=sblogs,security_model=mapped-xattr \
    -nographic
