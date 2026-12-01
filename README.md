# moose-ripple

**Hardware acceleration for Mac OS X 10.6 Snow Leopard and old Windows virtual machines, using
the host GPU.**

Old guest systems have no driver for a virtual GPU, so in a virtual machine they draw with a
software renderer. moose-ripple is a set of guest drivers for QEMU's standard **virtio-gpu** card
with **virgl**, the paravirtual 3D path that hands the drawing to the host: the guest sees a
graphics card and its OpenGL and Direct3D run on the host GPU. No period hardware, no GPU
passthrough. It started with Snow Leopard, to see the Dashboard ripple again in a VM; the
[Windows guests](#windows-guests) followed.

It is still early, and it won't replace GPU passthrough: translating every call to the host
leaves a gap to a real card. Shared as-is: I'm not able to answer issues or review pull requests.

| moose-ripple | Software rendering |
|---|---|
| ![Adding a widget to the Dashboard on moose-ripple: the water ripples](media/dashboard-widget-drop-ours.gif) | ![Adding a widget to the Dashboard with software rendering: no ripple](media/dashboard-widget-drop-software.gif) |

*The ripple effect!*

![Real Racing 2 in a race, in Snow Leopard in a UTM window on an Apple-silicon Mac](media/real-racing-2-utm.webp)

*Real Racing 2 in Snow Leopard, in UTM on an Apple M1 Max: the Intel CPU is emulated, the 3D runs
on the Mac's GPU.*

## Snow Leopard

### How it works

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

The kext drives the card (modes, scanout, cursor, 3D commands), the GL bundle is an OpenGL
renderer plugin with Mesa's virgl driver inside, and the GA plugin gives WindowServer the 2D
blitter it needs before it composites with OpenGL. Design: [HANDOFF.md](HANDOFF.md) and
[docs/kext-uapi.md](docs/kext-uapi.md).

### What works

- **Quartz Extreme:** the whole screen composited on the GPU, with the translucent menu bar,
  Exposé, Dashboard and its ripple.
- **OpenGL 2.1** for 32- and 64-bit apps: Quartz Composer, Front Row, Core Image and Photo Booth's
  effects, Blender 2.49, Google Chrome 49 with WebGL, Flash in Safari, and games of the time such
  as Halo, Real Racing 2, Angry Birds Rio and the BioShock and Quake 4 demos.
- **UTM on Apple-silicon Macs** too, where the Intel CPU is emulated.
- **Sound**, optional, through QEMU's virtio-sound device.

![The menu bar with software rendering (top) and with moose-ripple (bottom)](media/menubar-compare.webp)

*Top: software rendering. Bottom: moose-ripple, the translucent menu bar. Same VM.*

### Tested hosts

| Host | QEMU | Host GPU |
|---|---|---|
| Linux: Proxmox VE 8.4 | KVM | Intel UHD Graphics 630 (all checks and numbers) |
| Linux: Fedora 45 | KVM, QEMU 11.1.3, virglrenderer 1.3.0 | Intel Iris Xe |
| Windows 11 | KVM inside WSL2 | NVIDIA GeForce RTX 4090, through Direct3D 12 |
| macOS 26 on Apple silicon | UTM 5.0.8, x86 emulation | Apple M1 Max, through Metal |

### Measured

Proxmox host, Core i9-9900K with Intel UHD 630, guest at 1280x800 with 4 virtual CPUs. The
GeForce 9600 GT column is the same install with a real card passed through, at 1920x1080.

| | Software rendering | moose-ripple | GeForce 9600 GT |
|---|---|---|---|
| Quartz Composer (Arabesque) | doesn't start | 60 frames/s | 58 frames/s |
| Angry Birds Rio | doesn't start (needs OpenGL 2.0) | 59-60 frames/s | 60 frames/s |
| Flurry screen saver | 29 frames/s, 66% of a CPU | 30 frames/s, 3-4% of a CPU | 30 frames/s, 2% of a CPU |
| Dashboard animation, screens per second | 7.4-7.9 | 14.3-16.9 | 10.8-11.9 |
| Exposé animation, screens per second | 3.6-5.3 | 8.8-14.7 | 7.4-10.5 |

OpenArena 0.8.8's timedemo runs at about 300 frames/s and Cinebench R11.5's OpenGL test at
46 frames/s. In UTM on an M1 Max a Real Racing 2 race runs at about 30 frames/s, limited by the
emulated CPU. It can still stutter at times. Details:
[docs/re/perf-notes.md](docs/re/perf-notes.md).

### Not working yet

No multisampling ([#325](https://github.com/mizaimao/moose-ripple/issues/325)); PowerPC programs
under Rosetta draw nothing ([#311](https://github.com/mizaimao/moose-ripple/issues/311)); only
Mac OS X 10.6.8 with the 64-bit kernel. The rest, with workarounds:
[docs/known-issues.md](docs/known-issues.md).

### Getting started

Mac OS X must come from your own copy; the rest is one download.

1. Download `moose-ripple-VERSION.qcow2` from
   [Releases](https://github.com/mizaimao/moose-ripple/releases): the OpenCore boot disk, with
   moose-ripple's installer on a second partition ([build it yourself](docs/building.md)).
2. Set up the VM for [Proxmox VE](docs/install.md#proxmox-ve),
   [plain QEMU](docs/install.md#plain-qemu), [Windows 11 through WSL2](docs/install.md#windows-11-wsl2)
   or [UTM on an Apple-silicon Mac](docs/install.md#utm-on-an-apple-silicon-mac).
3. In Snow Leopard 10.6.8, run `sudo sh /Volumes/RIPPLE/install.sh` in Terminal and restart.
4. Check: the menu bar is translucent, and a new Dashboard widget makes the water ripple.

All steps, and how to see the Welcome animation drawn by moose-ripple:
[docs/install.md](docs/install.md). This repository contains no Apple software, firmware or
keys; running Mac OS X in a virtual machine is subject to Apple's license terms.

## Windows guests

The Windows drivers use the same virtual card, QEMU's `virtio-vga-gl` with virglrenderer on the
host, and are developed and measured mainly on a Linux (Proxmox VE) host with KVM. Their code,
guides and measurements against a GeForce 9600 GT are on the
[`windows` branch](https://github.com/mizaimao/moose-ripple/blob/windows/README.md), and each
has its own [releases](https://github.com/mizaimao/moose-ripple/releases).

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
