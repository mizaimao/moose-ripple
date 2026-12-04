#!/bin/sh
# nvm.sh new|start|kill NAME [ISO]: the Windows 7 guest of ../rig/refvm.sh (w7ref) on a desktop
# host that has gdb, for stack samples of QEMU (samp.sh, stackshare.pl) and thread loads
# (tick.sh). Overlay NAME.qcow2 over a self-contained copy of the guest disk, w7-m3-flat.qcow2
# (qemu-img convert -c of the rig's overlay chain). The display is egl-headless, or an SDL window
# with DISPLAYKIND=sdl. QMP screendump gives no picture of a GL scanout: photograph the window.
# Machine type pc-q35-9.2: QEMU 11 has no pc-q35-2.10. The run's marks are read from the data
# disk without root: mtype -i w7ref-data.raw@@65536 ::marks-LABEL.txt
# MIT licence (LICENSE at the repository root).
set -eu
umask 077
cd "$(dirname "$0")"
here=$PWD
step=$1; name=$2; iso=${3:-run.iso}
cpu='Penryn,enforce,hv_relaxed,hv_reset,hv_runtime,hv_spinlocks=0x1fff,hv_time,hv_vapic,hv_vendor_id=proxmox,hv_vpindex,kvm=off,+kvm_pv_eoi,+kvm_pv_unhalt,vendor=GenuineIntel'
case "$step" in
new)
    test ! -e "$name.qcow2"
    qemu-img create -q -f qcow2 -F qcow2 -b "$here/w7-m3-flat.qcow2" "$name.qcow2"
    ;;
start)
    if pgrep -x qemu-system-x86 >/dev/null; then echo 'a guest is running here'; exit 3; fi
    test -s "$name.qcow2" && test -s "$iso"
    # DISPLAYKIND=sdl: a window on the desktop in place of egl-headless (which reads every frame back)
    display="-display egl-headless,rendernode=/dev/dri/renderD128"
    if test "${DISPLAYKIND:-}" = sdl; then export XDG_RUNTIME_DIR=/run/user/1000 WAYLAND_DISPLAY=wayland-1; display="-display sdl,gl=on"; fi
    qemu-system-x86_64 -name "ripple-w7-$name" -no-user-config -nodefaults \
        -machine pc-q35-9.2,accel=kvm,hpet=off,smm=off -cpu "$cpu" -rtc driftfix=slew,base=localtime \
        -global kvm-pit.lost_tick_policy=discard \
        -smp 4,sockets=1,cores=4,maxcpus=4 -m 4096 \
        -nic none -vga none \
        -device virtio-vga-gl,id=vgpu,xres=1280,yres=1024,edid=on,ioeventfd=on \
        $display \
        -device ich9-usb-uhci1,id=uhci -device usb-tablet,bus=uhci.0 \
        -drive "file=$here/$name.qcow2,format=qcow2,if=none,id=guestdisk" -device ide-hd,drive=guestdisk,bus=ide.0,bootindex=0 \
        -drive "file=$here/$iso,media=cdrom,readonly=on,if=none,id=labcd" -device ide-cd,drive=labcd,bus=ide.1,bootindex=1 \
        -drive "file=$here/w7ref-data.raw,format=raw,if=none,id=datadisk" -device ide-hd,drive=datadisk,bus=ide.2 \
        -serial "file:$here/$name-com1.log" -qmp "unix:$here/$name-qmp.sock,server=on,wait=off" \
        -msg timestamp=on -pidfile "$here/$name.pid" -D "$here/$name-qemu.log" -daemonize
    echo "started $(cat "$name.pid") at $(date +%T)"
    ;;
kill)
    kill "$(cat "$name.pid")"
    ;;
*) exit 2 ;;
esac
