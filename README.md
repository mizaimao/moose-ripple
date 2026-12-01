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

| QEMU VM with moose-ripple | Same QEMU VM, software rendering |
|---|---|
| ![Adding a widget to the Dashboard in a QEMU VM with moose-ripple: the water ripples](media/dashboard-widget-drop-ours.gif) | ![Adding a widget to the Dashboard in the same QEMU VM with software rendering: no ripple](media/dashboard-widget-drop-software.gif) |

*Adding a Dashboard widget in Snow Leopard, in QEMU with KVM on a Proxmox VE host (Intel UHD 630):
with moose-ripple the water ripples; with software rendering it doesn't.*

![Adding the Calculator widget to the Dashboard in Snow Leopard, in a UTM window on a Mac: the water ripples](media/dashboard-ripple-utm.gif)

*Snow Leopard in a UTM window on an Apple-silicon Mac, recorded from the Mac's screen: the ripple
again, drawn by the Mac's GPU.*

## How it works

```
 Guest: Mac OS X 10.6.8
 ┌───────────────────────────────────────────────────────────────┐
 │ Apps, WindowServer, Core Image, Core Animation                │
 │      │ OpenGL / CGL                       │ 2D blits          │
 │ RippleGLDriver.bundle                RippleGA.plugin          │
 │  Mesa virgl driver + a CGL front end  (WindowServer's         │
 │      │ IOKit user client               graphics accelerator)  │
 ├──────┼────────────────────────────────────────────────────────┤
 │ RippleVirtioGPU.kext                                          │
 │  virtio transport, framebuffer and cursor, accelerator        │
 │  surfaces, virgl contexts, resources and fences               │
 └──────┬────────────────────────────────────────────────────────┘
        │ virtio-gpu (virgl)
 Host:  QEMU (virtio-vga-gl) ─► virglrenderer ─► host OpenGL ─► any GPU
```

The diagram shows Snow Leopard. The Windows drivers follow the same shape: a kernel driver for
the virtio-gpu card below, and above it a user-mode part that turns the system's Direct3D and
OpenGL calls into virgl commands for the host.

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
[cctools-port](https://github.com/tpoechtrager/cctools-port). Prior art, studied but no code
used: VMsvga2 and Virtual Intel Mac ([docs/re/prior-art.md](docs/re/prior-art.md)).

## License

MIT, see [LICENSE](LICENSE). Files in `third_party/` keep their own licenses.
