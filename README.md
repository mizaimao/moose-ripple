# moose-ripple

**Hardware acceleration for Mac OS X 10.6 Snow Leopard and old Windows virtual machines, using
the host GPU.**

Old guest systems have no driver for a virtual GPU, so in a virtual machine they draw with a
software renderer. moose-ripple is a set of guest drivers for QEMU's standard **virtio-gpu** card
with **virgl**, the paravirtual 3D path that hands the drawing to the host: the guest sees a
graphics card, and its OpenGL and Direct3D run on the host GPU. No period hardware, no GPU
passthrough. It started with Snow Leopard, to see the Dashboard ripple again in a VM; the Windows
guests followed.

It is still early, and it won't replace GPU passthrough: translating every call to the host
leaves a gap to a real card. Shared as-is: I'm not able to answer issues or review pull requests.

![Adding the Calculator widget to the Dashboard in Snow Leopard, in a UTM window on a Mac: the water ripples](media/dashboard-ripple-utm.gif)

*Snow Leopard in a UTM window on an Apple-silicon Mac, recorded from the Mac's screen: adding a
Dashboard widget sets off the ripple, drawn by the Mac's GPU.*

| Windows 98 SE | Windows XP |
|:---:|:---:|
| ![The Quake III Arena demo in Windows 98 SE, in a QEMU window on a Linux desktop](media/win98-quake3-qemu-window.avif) | ![3DMark03's Troll's Lair in Windows XP, in a QEMU window on a Linux desktop](media/xp-3dmark03-qemu-window.avif) |
| The Quake III Arena demo | 3DMark03's Troll's Lair |

*Both in a QEMU window on a Linux host (Intel Iris Xe).*

## Against a real card

| Guest | Benchmark | GeForce 9600 GT | moose-ripple on Intel UHD 630 | Of the card |
|---|---|---:|---:|---:|
| Windows 98 SE | 3DMark03 | 33,348 | 32,170 | 96% |
| Windows XP SP3 | 3DMark03 | 33,348 | 31,993 | 96% |

The same PC, a Core i9-9900K: a real GeForce 9600 GT (2008) passed through to a Windows XP VM,
against Windows 98 SE and Windows XP VMs, each with one virtual CPU, on moose-ripple, drawn by
the host's integrated Intel UHD 630. 3DMark03 at its defaults (1024x768), measured on 3 December 2026 with the
drivers on the `windows` branch, which are newer than the latest release. Per-scene
numbers on the `windows` branch: [Windows 95, 98 and Me](https://github.com/mizaimao/moose-ripple/blob/windows/README.md#windows-95-98-and-me-guests) and
[Windows 2000 and XP](https://github.com/mizaimao/moose-ripple/blob/windows/README.md#windows-2000-and-xp-guests).
The other systems follow once their numbers are final.

## How it works

```
 Guest: Snow Leopard, Windows 95/98/Me, 2000/XP or Vista/7
 ┌───────────────────────────────────────────────────────────────┐
 │ Programs and the desktop                                      │
 │      │ OpenGL, Direct3D, DirectDraw, Quartz                   │
 │ moose-ripple's 3D driver                                      │
 │  Mesa's virgl driver, or our own Direct3D translation:        │
 │  every draw becomes virgl commands                            │
 ├──────┼────────────────────────────────────────────────────────┤
 │ moose-ripple's kernel driver                                  │
 │  the virtio-gpu card: display, cursor, memory, command        │
 │  queue and fences                                             │
 └──────┬────────────────────────────────────────────────────────┘
        │ virtio-gpu (virgl)
 Host:  QEMU (virtio-vga-gl) ─► virglrenderer ─► host OpenGL ─► any GPU
```

The parts on each guest:

| Guest | 3D driver | Kernel driver |
|---|---|---|
| Mac OS X 10.6 Snow Leopard | `RippleGLDriver.bundle` (OpenGL, Mesa) and `RippleGA.plugin` (WindowServer's 2D) | `RippleVirtioGPU.kext` |
| Windows 95, 98 and Me | `rippledd.dll` (DirectDraw, and Direct3D drawn through Mesa), `ripplegl.dll` (OpenGL, Mesa) and the 16-bit display driver `ripple9x.drv` | `ripplevd.vxd`, the mini-VDD |
| Windows 2000 and XP | `rb2kdisp.dll` (display driver: DirectDraw and Direct3D, translated by our own code) and `ripplegl.dll` (OpenGL, Mesa) | `rb2kmp.sys`, the miniport |
| Windows Vista and 7 | `viogpu_d3d10.dll` (Direct3D 9 and 10, Mesa) and `viogpu_wgl.dll` (OpenGL, Mesa) | `viogpu3d.sys`, a WDDM driver |

Where you write QEMU's arguments yourself, give the card `ioeventfd=on`
(`-device virtio-vga-gl,ioeventfd=on`) for the Windows guests: a notification from the guest then
returns at once instead of waiting for QEMU, which leaves it off by default. Measured with KVM
in 3DMark03: 5 to 7% in the CPU tests on Windows XP, about 2% on Windows 98; not measured on
Vista and 7, nor under emulation without KVM. Leave it off for Snow Leopard: there it stalled a
guest processor long enough to panic the guest
([docs/install.md](docs/install.md#plain-qemu)).

## Snow Leopard

Mac OS X 10.6.8 with Quartz Extreme: the whole screen composited on the GPU, the translucent menu
bar, Exposé, Dashboard and its ripple. OpenGL 2.1 for apps, with Core Image, Photo Booth's
effects, Chrome 49 with WebGL and games of the time such as Halo, Real Racing 2 and the BioShock
demo. It runs on Linux hosts with KVM, on Windows 11 through WSL2, and in UTM on Apple-silicon
Macs. Releases are tagged `vX.Y.Z`: an OpenCore boot disk with the installer.

Details, measurements and setup: [docs/snow-leopard/README.md](docs/snow-leopard/README.md).

## Windows guests

The Windows drivers are on the
[`windows` branch](https://github.com/mizaimao/moose-ripple/blob/windows/README.md), with their
guides and measurements against a GeForce 9600 GT; each has its own
[releases](https://github.com/mizaimao/moose-ripple/releases). They are developed and measured
mainly on a Linux (Proxmox VE) host with KVM.

### Windows 95, 98 and Me

Windows 95 OSR2.5, Windows 98 Second Edition and Windows Me, developed on Windows 98 SE: the
desktop, DirectDraw, Direct3D 7, 8 and 9 (pixel shaders up to 2.0) and OpenGL on the host GPU.
3DMark 2000, 2001 SE and 03 run to the end, as do demos of the time such as Quake III Arena,
Unreal Tournament and Half-Life: Uplink. Releases `win9x-vX.Y.Z`;
[install guide](https://github.com/mizaimao/moose-ripple/blob/windows/docs/win9x/display-driver.md).

### Windows 2000 and XP

32-bit Windows 2000 and Windows XP: the desktop, DirectDraw, Direct3D 7, 8 and 9 (pixel shaders
up to 2.0) and OpenGL on the host GPU. 3DMark 2001 SE, 03 and 05 run to the end on XP, every
3DMark03 test checked against Microsoft's reference rasterizer and a GeForce 9600 GT. Releases
`win2k-vX.Y.Z`; [install guide](https://github.com/mizaimao/moose-ripple/blob/windows/docs/win2k/install.md).

### Windows Vista and 7

64-bit Windows Vista SP2 and Windows 7: Aero (glass, Flip 3D), Direct3D 9 with shader model 3,
Direct3D 10 on Windows 7 where the host offers desktop OpenGL, and OpenGL for 64- and 32-bit
programs. 3DMark06 runs all its tests. The kernel driver is test-signed, so Windows runs in test
mode. Releases `vista7-vX.Y.Z`;
[install guide](https://github.com/mizaimao/moose-ripple/blob/windows/docs/windows/install.md).

## Ideas for later

None scheduled: [docs/future-ideas.md](docs/future-ideas.md). The main ones are a second
performance pass, native context instead of virgl, and Mac OS X 10.5, 10.7 and 10.8.

## Credits

moose-ripple builds on [Mesa](https://mesa3d.org) and its virgl driver (MIT),
[virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) (MIT, protocol headers in
[third_party/virgl](third_party/virgl)), [QEMU](https://www.qemu.org) and its virtio-gpu device
(virtio headers from Linux in [third_party/virtio](third_party/virtio)),
[OpenCore](https://github.com/acidanthera/OpenCorePkg) (BSD-3-Clause) and
[cctools-port](https://github.com/tpoechtrager/cctools-port). The Vista/7 kernel driver is
derived from virtio-win's `viogpu3d` (BSD-3-Clause), and its Direct3D 9 code includes files from
Yttrium's Mesa fork and vmlab-win3d (MIT); details in that driver's
[licences](https://github.com/mizaimao/moose-ripple/blob/windows/docs/windows/install.md#licences).
Prior art for Snow Leopard, studied but no code used: VMsvga2 and Virtual Intel Mac
([docs/re/prior-art.md](docs/re/prior-art.md)).

## License

MIT, see [LICENSE](LICENSE). Files in `third_party/` keep their own licenses.
