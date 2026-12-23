#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
cd build
archive=linux-7.0.tar.xz
if [[ ! -f $archive ]]; then
    curl -fSL --retry 3 "https://cdn.kernel.org/pub/linux/kernel/v7.x/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "bb7f6d80b387c757b7d14bb93028fcb90f793c5c0d367736ee815a100b3891f0  $archive" | sha256sum -c -
if [[ ! -f linux-7.0/Makefile ]]; then
    tar xf "$archive"
fi
cd linux-7.0
unset LOCALVERSION ARCH CROSS_COMPILE
make x86_64_defconfig
# Same virtio/ext4/serial setup as Lab 1, with kernel locking diagnostics.
scripts/config --set-str LOCALVERSION "-sbpipe" -d LOCALVERSION_AUTO \
    -e SMP -e MODULES -e MODULE_UNLOAD -e KALLSYMS -e PRINTK_TIME \
    -e SERIAL_8250 -e SERIAL_8250_CONSOLE -e DEVTMPFS -e DEVTMPFS_MOUNT \
    -e EXT4_FS -e PCI -e VIRTIO_PCI -e VIRTIO_BLK -e VIRTIO_NET -e HW_RANDOM_VIRTIO \
    -e NET_9P -e NET_9P_VIRTIO -e 9P_FS -e IKCONFIG -e IKCONFIG_PROC \
    -e DEBUG_KERNEL -e PROVE_LOCKING -e DEBUG_ATOMIC_SLEEP \
    -d DRM -d SOUND -d WIRELESS -d WLAN -d USB_SUPPORT -d AGP \
    -d NFS_FS -d MD -d ATA -d SCSI -d ETHERNET -d PCCARD -d NETFILTER
make olddefconfig
for option in SMP MODULES MODULE_UNLOAD SERIAL_8250_CONSOLE DEVTMPFS_MOUNT EXT4_FS \
    VIRTIO_PCI VIRTIO_BLK VIRTIO_NET PROVE_LOCKING DEBUG_ATOMIC_SLEEP NET_9P_VIRTIO 9P_FS; do
    grep -qx "CONFIG_${option}=y" .config || { echo "Missing CONFIG_$option"; exit 1; }
done
make -j"${JOBS:-8}" bzImage modules
make -s kernelrelease
