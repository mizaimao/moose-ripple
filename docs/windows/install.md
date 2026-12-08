# Installing the Windows Vista and Windows 7 display driver

A display driver for QEMU's `virtio-vga-gl` device with host 3D acceleration
(virglrenderer), for 64-bit Windows Vista SP2 and Windows 7 guests. The
desktop, Aero and Direct3D are drawn by the host's graphics card. Releases
are tagged `vista7-vX.Y.Z`.

The driver is test-signed: **Windows has to run in test mode**
([below](#2-switch-test-mode-on)). Only 64-bit Windows is supported; there is
no 32-bit kernel driver. 32-bit programs on 64-bit Windows are served.

## What works, and what not yet

Works on both systems: the desktop at the host window's size, the hardware
pointer, Aero (glass, Flip 3D, thumbnails), Direct3D 9 for 64-bit and 32-bit
programs with shaders up to model 3, multisampling, DXT textures, DirectDraw
and Direct3D 7-era programs through Windows' own layers, video playback
(Windows Media Player, DreamScene on Vista), gamma ramps on Windows 7, and
recovery after a GPU timeout. 3DMark06 runs all six of its tests on both.

OpenGL, since 0.5.0: 64-bit and 32-bit programs get Mesa's
OpenGL on the host's graphics card (OpenGL 4.3 on a Linux host with a desktop
GPU, 2.1 on a host that offers OpenGL ES) in place of Windows' software
OpenGL 1.1. OpenArena runs.

Both systems also get Direct3D 10 where the host's renderer offers OpenGL 3.2
or later (a Linux host with a desktop GPU). On a host that offers OpenGL ES
(UTM on Apple silicon) there is no Direct3D 10, and Aero runs on the
Direct3D 9 part. Direct3D 10 is new and little tested: a triangle and
texture updates in a test program, and the windowed samples of the DirectX SDK. Of 31
run on Vista, 21 draw as Microsoft's reference rasterizer does, 8 draw a picture that looks
right but could not be compared with it, and 2 do not run (files missing from the SDK).
Multisampling is offered. Windows 7 was tried with five of the samples, multisampling
among them; they draw the same as on Vista. No game yet. On the test guest (Vista SP2
without the Platform Update) Windows refuses B8G8R8A8 and B8G8R8X8 textures in Direct3D 10
before the driver is asked.

Not yet:

- Direct3D 11 on either system.
- Sleep and hibernation: the picture does not come back. The Windows 7
  package switches both off for the machine; on Vista switch them off
  yourself.
- More than one screen.
- 32-bit Windows.

On UTM for Apple silicon the guest's processor is emulated, so everything is
much slower than on a host that runs the guest on its own processor, and
that host's renderer takes no DXT textures (the driver unpacks them itself).

## 1. Set up the VM

Give the guest QEMU's `virtio-vga-gl` device and a display with OpenGL, for
example:

```
qemu-system-x86_64 -accel kvm -machine q35 -cpu host -smp 4 -m 4G \
    -vga none -device virtio-vga-gl,ioeventfd=on -display sdl,gl=on \
    -drive file=win7.qcow2,if=ide
```

`ioeventfd=on` lets a notification from the guest return at once instead of waiting for QEMU;
the device's default is off. It is in every QEMU line we recommend because it is worth 15 to 21%
in 3DMark03's CPU tests on Windows XP (release 0.5.0) and about 2% on Windows 98 (KVM). On Vista and 7 its
gain is not measured with a benchmark: this driver already sends its notifications from a
thread of its own, and in one batch test on Windows 7 the setting made no difference worth
naming ([kmd-port-notes.md](kmd-port-notes.md), "chosen by their cost"). It does no harm.

`egl-headless` with a VNC display runs without a window. On Proxmox VE the
display type is `virtio-gl` (`vga: virtio-gl`). In UTM choose the display
card `virtio-vga-gl (GPU Supported)`.

A display with a window (`sdl,gl=on` or `gtk,gl=on`) is much faster than `egl-headless`. For
`egl-headless` QEMU copies every frame the guest shows back from the graphics card, and the
guest waits meanwhile. With 3DMark03 on Windows 7 that cost a third of the score on one host
(17,350 against 28,728 with an SDL window); on another the first game test ran at 352 frames a
second in place of 794, and Windows' clock lost up to a third of its ticks during the tests.
Proxmox VE's `virtio-gl` display is `egl-headless`.

Two settings make Windows' clock keep time while a game runs, which
otherwise shows as stutter and as benchmark scores that are too high:
`-machine hpet=off` and `-rtc driftfix=slew` (Proxmox VE sets both for its
Windows guests; in UTM add them as extra QEMU arguments).

Install Windows with its standard VGA driver first.

## 2. Switch test mode on

64-bit Windows loads a kernel driver only when it carries a signature that
chains to a certificate Microsoft issued for that purpose. This project has
no such certificate. The kernel driver is signed with the project's own test
certificate instead, and Windows accepts a test signature only in test mode.

Test mode lets every test-signed kernel driver load, not only this one. Use
it in a virtual machine kept for this purpose, not on a machine whose safety
matters to you.

In a Command Prompt started with **Run as administrator**:

```
bcdedit /set testsigning on
```

Restart Windows. "Test Mode" then shows in the corners of the desktop.

The signature is SHA-1, which Vista SP2 and every Windows 7 can check; no
Windows update is needed for it. Nothing has to be added to Windows'
certificate stores.

## 3. Install

1. Download `moose-ripple-vista7-VERSION.zip` from
   [Releases](https://github.com/mizaimao/moose-ripple/releases) and unpack
   it into a folder in the guest (`SHA256SUMS.txt` has its checksum).
2. Device Manager, Display adapters, right-click the adapter (Standard VGA
   Graphics Adapter), Update Driver Software, Browse my computer for driver
   software, Let me pick from a list of device drivers on my computer, Have
   Disk, and choose `viogpu3d.inf` in the `vista` or the `win7` folder.
3. The list shows "moose-ripple virtio-gpu 3D" with the remark that the
   driver is not digitally signed. Select it and choose Next.
4. Windows warns in red that it cannot verify the publisher of the driver
   software. Choose **Install this driver software anyway**.
5. Close the wizard and let Windows restart.

After the restart Device Manager lists the adapter as "moose-ripple
virtio-gpu 3D", version 0.5.0.0. In both test installs Aero came on by itself.
If it does not, choose an Aero theme in Personalization; on Windows 7,
re-running the Windows Experience Index assessment also turns it on.

What was tested for 0.5.0: an install by these steps, the pixel tests of
`tools/vista`, an OpenGL test for 64-bit and 32-bit programs, and the
uninstall, on a Windows Vista SP2 and a Windows 7 SP1 guest that had never
had the driver, a test certificate or test mode (QEMU 9.2 with KVM,
virglrenderer 0.10.4, Intel UHD Graphics 630). On Vista all twelve pixel
tests pass. On Windows 7 ten pass; the two that fail are the video processor
test at both widths, which asks for the formats Vista's video wallpaper
needs. The OpenGL test reports OpenGL 4.3 on both systems.

If test mode is off, the driver does not start: Device Manager shows the
adapter with error code 52 and Windows stays on its VGA driver.

## Removing it

1. Device Manager, Display adapters, right-click "moose-ripple virtio-gpu
   3D", Uninstall, tick **Delete the driver software for this device**, OK.
   Display adapters disappears from the list until the restart.
2. Restart Windows. It returns to the Standard VGA Graphics Adapter.
3. Switch test mode off if nothing else needs it, and restart:
   `bcdedit /set testsigning off`.
4. Windows 7 only: to allow sleep and hibernation again, as administrator:

   ```
   reg delete "HKLM\SOFTWARE\Policies\Microsoft\Power\PowerSettings\abfc2519-3608-4c2a-94ea-171b0ed546ab" /f
   powercfg -h on
   ```

Windows leaves the driver's files and its stopped service entry behind. They
do nothing without the device; to remove them too, as administrator:

```
sc delete viogpu3d
del %windir%\system32\drivers\viogpu3d.sys
del %windir%\system32\viogpu_d3d10.dll %windir%\SysWOW64\viogpu_d3d10.dll
del %windir%\system32\viogpu_wgl.dll %windir%\SysWOW64\viogpu_wgl.dll
del %windir%\system32\libglapi.dll %windir%\SysWOW64\libglapi.dll
```

If the screen stays black after an install, start Windows in Safe Mode (F8
before Windows starts). Safe Mode uses the VGA driver; remove the driver
there.

## Switches

DWORD values in the adapter's driver key,
`HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\000N`;
restart after a change.

| Value | Default | Meaning |
| --- | --- | --- |
| `HWCursor` | 1 | the pointer drawn by the host over the picture; 0 lets Windows draw it |
| `FlexResolution` | 1 | the desktop follows the size of the host's window |

The user-mode driver reads environment variables, for finding faults:

| Variable | Meaning |
| --- | --- |
| `RIPPLE_UMD_LOG` | a file the driver writes its messages to |
| `RIPPLE_UMD_TRACE` | 1 to 3: how much of each Direct3D 9 call goes to that file |
| `RIPPLE_UMD_TIMES` | 1: a report of where each frame's time went |
| `RIPPLE_NO_D3D10` | 1: no Direct3D 10 device (Windows 7) |
| `RIPPLE_NO_MSAA` | 1: no multisampling |

New release builds leave the guest's first serial port (COM1) available to
Windows, even if a previous installation set `SerialLog`. For a kernel log,
use a diagnostic kernel driver built with `DEBUG=1` in `windows/kmd/build.sh`.
It writes directly to COM1. In a test guest with COM1 reserved for this log,
run the command below as administrator and restart the guest.

```
reg add HKLM\SYSTEM\CurrentControlSet\Services\viogpu3d\Parameters /v SerialLog /t REG_DWORD /d 1 /f
```

`-serial file:ripple-com1.log` on QEMU's command line keeps the lines in a
file on the host. Up to version 0.5.0 the log was always on
([issue 231](https://github.com/mizaimao/moose-ripple/issues/231)).

## Licences

The driver is MIT licensed (`LICENSE.txt`). The kernel driver is derived from
virtio-win's `viogpu3d` (BSD-3-Clause). The user-mode drivers are Mesa 24.3.4
(MIT) with Direct3D 9 files from Yttrium's Mesa fork and vmlab-win3d (both
MIT) and statically linked runtime code from MinGW-w64 and LLVM. Their
notices are in `THIRD-PARTY-NOTICES.txt`. How the package is built, signed
and packed: `windows/package/make-release.sh`.
