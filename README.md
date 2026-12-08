# moose-ripple

**Hardware acceleration for Mac OS X 10.6 Snow Leopard virtual machines, using the host GPU.**

Snow Leopard, like Mac OS X in general, has no driver for a virtual GPU, so in a virtual machine
it can only draw with the software renderer. For years I wanted a portable way to see that
Dashboard ripple again in a VM, and now it's finally doable.

This project is a guest driver for QEMU's standard **virtio-gpu** card with **virgl**, the
paravirtual 3D path that hands OpenGL to the host. Snow Leopard sees a graphics card, OpenGL
renders on the host GPU, and WindowServer composites the desktop on it. No period hardware, no
GPU passthrough.

Shared as-is: I'm not able to answer issues or review pull requests.

![Snow Leopard's Dashboard with widgets, composited on the host GPU by moose-ripple, in Proxmox's VNC console](media/dashboard-vnc.webp)

*Snow Leopard's Dashboard on moose-ripple, seen through Proxmox's VNC console.*

moose-ripple is still at an early stage, and it won't replace GPU passthrough. I'm working on
the performance, but translating every call to the host will always leave a gap to a real card
inside the VM.

![gl-gears on the host GPU under Snow Leopard's translucent menu bar](media/gears-menu-bar.webp)

*gl-gears drawing on the host GPU, under the translucent menu bar.*

| moose-ripple | Software rendering |
|---|---|
| ![Adding a widget to the Dashboard on moose-ripple: the water ripples](media/dashboard-widget-drop-ours.gif) | ![Adding a widget to the Dashboard with software rendering: no ripple](media/dashboard-widget-drop-software.gif) |

*The ripple effect!*

![Real Racing 2 in a race, in Snow Leopard in a UTM window on an Apple-silicon Mac](media/real-racing-2-utm.webp)

*Real Racing 2 in Snow Leopard, in UTM on an Apple M1 Max. The Intel CPU is emulated; the 3D
runs on the Mac's GPU.*

![Adding the Calculator widget to the Dashboard in Snow Leopard, in a UTM window on a Mac: the water ripples](media/dashboard-ripple-utm.gif)

*The Dashboard ripple in Snow Leopard in UTM on the same Mac, recorded from the Mac's screen.*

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

- `RippleVirtioGPU.kext` drives the virtio-gpu card: display modes, scanout, the hardware
  cursor, and the 3D commands the GL driver sends. To Snow Leopard it looks like a graphics
  card with an accelerator.
- `RippleGLDriver.bundle` is an OpenGL renderer plugin, loaded by Apple's OpenGL framework like
  any vendor driver. Inside is Mesa's virgl Gallium driver, built for 10.6.
- `RippleGA.plugin` gives WindowServer the 2D blitter it asks for before it will composite the
  screen with OpenGL.
- `RippleQEMUTablet.kext` (optional) makes QEMU's USB tablet work as an exact absolute pointer.

The boundary between the GL bundle and the kernel is small, versioned and GPU-neutral:
[docs/kext-uapi.md](docs/kext-uapi.md). The design and the plan are in
[HANDOFF.md](HANDOFF.md), the decisions in [docs/decisions/](docs/decisions/).

## What works

- Quartz Extreme: WindowServer composites the whole screen on the GPU. The menu bar and menus
  are translucent over a blurred backdrop, Exposé and Dashboard animate on the GPU, and adding a
  widget sets off the ripple.
- OpenGL 2.1 for apps, 32- and 64-bit, through Mesa's virgl driver. Apps see the renderer as
  `virgl (Mesa Intel(R) UHD Graphics 630 (CFL GT2))` on the test host. Quartz Composer, Front Row,
  the Flurry screen saver, Chess and games such as Angry Birds Rio and Real Racing 2 run on it.
- Apps' OpenGL windows stay on the GPU: the kernel driver puts each frame on the screen itself,
  as Apple's own drivers do, and WindowServer draws such a window only while something is drawn
  over it (the Dock, another window, Exposé).
- On an Apple-silicon Mac too, in UTM, where the Intel CPU is emulated: Quartz Extreme is on,
  and Real Racing 2 is playable there, at a lower frame rate in a race (numbers below).
- Core Image on the GPU: its filters and Photo Booth's effects.
- Sound, optional: a driver for QEMU's virtio-sound device
  ([docs/install.md](docs/install.md#sound-optional)). In UTM it can drop for a moment when the
  whole VM pauses, as it sometimes does for a fraction of a second while a program starts.

![The menu bar with software rendering (top) and with moose-ripple (bottom)](media/menubar-compare.webp)

*Top: software rendering, an opaque white menu bar. Bottom: moose-ripple, the
translucent menu bar with the desktop showing through. Both from the same VM.*

### Tested hosts

| Host | How QEMU runs | Host GPU | What was checked |
|---|---|---|---|
| Linux: Proxmox VE 8.4 | with KVM | Intel UHD Graphics 630 | everything in this README, and the numbers below |
| Windows 11 | with KVM, inside WSL2 | NVIDIA GeForce RTX 4090, through Direct3D 12 | Quartz Extreme, the translucent menu bar, the Dashboard ripple, gl-gears at about 55 frames/s |
| macOS 26 on Apple silicon | in UTM 5.0.8, x86 emulation | Apple M1 Max, through Metal | Quartz Extreme, the translucent menu bar, gl-gears at about 56 frames/s, Chess, Real Racing 2 (playable: its menu at 59 frames/s, a race at about 30) |

How to set up each: [docs/install.md](docs/install.md#2-set-up-the-vm).

### Measured

**It can still stutter at times because of the translation layers, despite what the numbers say.**

The test machine is a Proxmox VE 8.4 host with an Intel Core i9-9900K and its built-in Intel UHD
Graphics 630. The guest runs at 1280x800 with 4 virtual CPUs. The software rendering column is
the same VM booted without moose-ripple. The GeForce 9600 GT column is the same Snow Leopard
install with a real GeForce 9600 GT passed through to it, running Apple's own NVIDIA driver at
1920x1080 (its monitor has no 1280x800 mode), so each of its screens has about twice as many
pixels.

| | Software rendering | moose-ripple | GeForce 9600 GT |
|---|---|---|---|
| Quartz Composer (Arabesque) | doesn't start | 60 frames/s | 58 frames/s |
| Angry Birds Rio | doesn't start (needs OpenGL 2.0) | 59-60 frames/s | 60 frames/s |
| Flurry screen saver | 29 frames/s, 66% of a CPU | 30 frames/s, 3-4% of a CPU | 30 frames/s, 2% of a CPU |
| Dashboard animation, screens per second | 7.4-7.9 | 14.3-16.9 | 10.8-11.9 (1920x1080) |
| Exposé animation, screens per second | 3.6-5.3 | 8.8-14.7 | 7.4-10.5 (1920x1080) |

- Screens per second is the mean of WindowServer's own frame meter (the one in Quartz Debug),
  counted in full screens' worth of pixels.
- Showing a frame of an app's OpenGL window takes 4-5 ms at any size up to the full screen
  (gl-gears: 59 frames/s at 800x600 and at 1280x720). While something is drawn over the
  window, WindowServer draws it and a frame costs about 7 ms more.
- Video: Snow Leopard's Welcome movie (H.264, 1008x630, 24 frames/s) plays at its full
  24 frames/s in QuickTime Player with moose-ripple, on the Proxmox host and in UTM. With
  software rendering the same UTM guest gets about a tenth of the pixels to the screen (2.4
  against 22.9 screens per second on WindowServer's frame meter) at more CPU.
- Core Image: all 24 filters tested give the same picture as software rendering, and 57 of
  Photo Booth's 61 effects do ("the same" means within 1-2 colour levels, or under 1% of the
  pixels different). A single Core Image filter is slower than software rendering for now,
  because each render makes a round trip through QEMU. The four effects that differ (Concert,
  Neon, Pinch, Pointillize) differ on the 9600 GT too, so those differences come from how a
  GPU computes them.
- In UTM on an Apple M1 Max the guest's Intel CPU is emulated, and that CPU is the
  limit there: gl-gears runs at about 56 frames/s and Real Racing 2's menu at 59, but
  a race makes about 30 frames/s, with the game's drawing thread using a whole emulated
  CPU. UTM's Force Multicore setting, which gives each emulated CPU its own thread of the
  Mac, made no difference we could measure ([install guide](docs/install.md#utm-on-an-apple-silicon-mac)). The M1's GPU path has no S3TC texture compression, which Mac games
  take for granted, so such textures are decoded on the CPU when they are loaded.
- The host GPU's minimum clock was raised to 1200 MHz for these numbers
  (`/sys/class/drm/card0/gt_min_freq_mhz` on Intel). At the default 350 MHz each screen update
  takes about 5 ms longer.

Details: [docs/re/perf-notes.md](docs/re/perf-notes.md) and [docs/re/m6-notes.md](docs/re/m6-notes.md).

### Not working yet

- iMovie hasn't been tried yet. Photo Booth's live effects need a camera, which the test VM
  doesn't have, so the effects were tested on a still photo ([#11](https://github.com/mizaimao/moose-ripple/issues/11)).
- Through QEMU's VNC display, a key press takes about 0.1 s to show on screen, and every extra
  VNC viewer (another Proxmox console tab, for example) makes the picture less smooth for all
  of them ([#10](https://github.com/mizaimao/moose-ripple/issues/10)).
- `open -a "Front Row"` starts Front Row without showing it. Start it with Cmd+Esc.
- Only Mac OS X 10.6.8 with the 64-bit kernel. AMD host GPUs haven't been tried yet.

Some problems of 10.6 in QEMU show up without moose-ripple too: a panic when the guest goes to
sleep (KI-6), live snapshots that panic it (KI-5) and the pointer drifting with QEMU's USB tablet
(KI-1). They are in [docs/known-issues.md](docs/known-issues.md), with workarounds.

## Windows 2000 and XP guests

This branch also holds a display driver for x86 Windows 2000 and Windows XP guests on the same
kind of virtual GPU (QEMU's `virtio-vga-gl`): the desktop, DirectDraw, Direct3D 7, 8 and 9 and
OpenGL, drawn by the host GPU. Its releases are tagged `win2k-vX.Y.Z`.

Where you write QEMU's arguments yourself, give the device `ioeventfd=on`
(`-device virtio-vga-gl,ioeventfd=on`), for every guest: a notification from the guest then
returns at once instead of waiting for QEMU, which leaves it off by default. Measured with KVM
in 3DMark03: 15 to 21% in the CPU tests on Windows XP (release 0.5.0), about 2% on Windows 98;
not measured on Vista, 7 and Snow Leopard, nor under emulation without KVM.

- **Works:** Direct3D 7 with hardware transform and lighting; Direct3D 8 and 9 with pixel
  shaders up to 2.0 and vertex shaders on the host GPU. 3DMark 2001 SE, 3DMark03 and 3DMark05
  run to the end on XP, and every 3DMark03 test draws the right picture (checked against
  Microsoft's reference rasterizer and against a GeForce 9600 GT).
- **Measured** (3DMark03 3.1.3 at its defaults, 1024x768; Windows XP SP3 guest with one
  processor and 512 MB under KVM), frames a second for each scene, next to a GeForce 9600 GT
  passed through to a Windows XP guest:

  | 3DMark03 scene | GeForce 9600 GT | Core i9-9900K, Intel UHD 630, release 0.5.0 |
  |---|---:|---:|
  | Game test 1 | 974.0 | 720.1 |
  | Game test 2 | 290.6 | 270.7 |
  | Game test 3 | 194.9 | 225.9 |
  | Game test 4 | 163.1 | 251.3 |
  | CPU test 1 (640x480) | 462.7 | 384.7 |
  | CPU test 2 (640x480) | 101.4 | 49.1 |
  | 3DMarks | 33348 | 35634 |

  Conditions: the published release 0.5.0, mean of five runs, each on a fresh boot (3DMarks
  35597 to 35726), 8 December 2026; the guest alone on the host, `ioeventfd=on` on the device,
  QEMU's D-Bus display, the host GPU's lowest clock raised to 1200 MHz and the processor
  governor at performance. How it was checked: the guest's clock against the host's over each
  run (within 1 percent, else the run fails); the driver's frame counts against 3DMark's; every
  3DMark03 test's picture against Microsoft's reference rasterizer, and the two CPU tests,
  frame by frame, against pictures saved from the card. The card's guest had a different
  virtual processor model and 2 GB. 3DMark 2001 SE on the same host: 44497 (mean of three,
  44185 to 44666), where the card scores 53913.

  On a second host (Core i9-10900K, GeForce RTX 3090, QEMU 10.0.13, virglrenderer 1.1.0, the
  guest with QEMU's `host` processor model) 3DMark03 scores 55786 (mean of three, 55531 to
  56119), and one boot ran 3DMark03, 3DMark05, 3DMark 2001 SE and the Quake III demo six times
  in a row (2 h 38 min) with no slowdown, driver error or crash: 3DMark03 between 54987 and
  55848 in every round.
- **Not yet:** speed where the guest's one processor is the limit (game test 1 and the CPU
  tests reach 48 to 83 percent of the card), Call of Duty 2 (its demo stops at start-up:
  "Video card or driver doesn't support alpha blending", #453), shader model 3.0, wireframe
  drawing, and desktops that need more than 8 MB of video memory (1920x1080 at 32 bits).

Everything in detail, and how to install it: [docs/win2k/install.md](docs/win2k/install.md).

## Windows 95, 98 and Me guests

This branch also holds a display driver for x86 Windows 95 OSR2.5, Windows 98 Second Edition
and Windows Me guests on the same kind of virtual GPU: the desktop, DirectDraw, Direct3D 7, 8
and 9 and OpenGL, drawn by the host GPU. Its releases are tagged `win9x-vX.Y.Z`. Windows 98 SE
is the guest it is developed and measured on.

- **Works:** OpenGL (Mesa in the guest); Direct3D 7 with transform and lighting on the GPU;
  Direct3D 8 and 9 with pixel shaders up to 2.0 and vertex shaders on the host GPU. 3DMark
  2000, 3DMark 2001 SE and 3DMark03 run to the end on Windows 98 SE with every test drawing,
  and the driver's own pixel tests match Microsoft's reference rasterizer.
- **Set up:** switch DMA on for the guest's hard disk, one tick box in Device Manager
  ([install guide](docs/win9x/display-driver.md#install)). Windows 9x leaves it off, and
  Direct3D 9 programs on a small guest then take minutes to load. If the guest uses no USB
  device, switch its USB controller off too: Windows 98's USB driver makes the guest's clock
  lose time while the host draws, so programs run slow and benchmarks read high
  ([why and how](docs/win9x/display-driver.md#the-guests-clock-under-load-2026-12-01)).
- **Measured** (3DMark03 3.1.3 at its defaults, 1024x768; Windows 98 SE guest with one
  processor and 256 MB), frames a second for each scene on two hosts, next to a GeForce 9600
  GT passed through to a Windows XP guest:

  | 3DMark03 scene | GeForce 9600 GT | Core i9-9900K, Intel UHD 630 (2026-12-03) | Core i7-1160G7, Intel Iris Xe (2026-11-27) |
  |---|---:|---:|---:|
  | Game test 1 | 974.0 | 627.7 | 279.6 |
  | Game test 2 | 290.6 | 242.2 | 238.9 |
  | Game test 3 | 194.9 | 205.2 | 163.0 |
  | Game test 4 | 163.1 | 231.7 | 181.1 |
  | CPU test 1 (640x480) | 462.7 | 340.1 | 142.2 |
  | CPU test 2 (640x480) | 101.4 | 47.8 | 27.1 |
  | 3DMarks | 33348 | 32170 | 25569 |

  The UHD 630 column is one run of 3 December on the `windows` branch with the display update
  that is not waited for (#397) and clock calls without the timer chip (#398), the host
  otherwise idle, the guest's USB controller off and `ioeventfd=on` on its display device
  ([why](docs/win9x/display-driver.md#the-display-update-is-not-waited-for-2026-12-03)), no
  draw the driver skipped. How these were checked, from the host: the guest's clock against
  the host's over each scene (within 1 percent: 0.992 to 1.000 on 3 December) and the driver's
  page flips counted by the host; on 3 December also pictures of the game tests taken over VNC
  during a second pass. The 27 November runs were also checked by the GPU time the kernel
  counts for each frame and a screenshot a second with no repeats inside a test
  ([the whole check](docs/win9x/directdraw.md#the-result-checked-from-the-host-2026-11-27)).
  On those runs the display got the newest frame about 57 times a second; the frames in
  between are rendered and not shown, as with vsync off.
- **Not yet:** speed where the guest's one processor is the limit, which is every scene above
  (game test 1 and the CPU tests reach 47 to 73 percent of the card); shader model 3.0; a
  Windows desktop over 8 MB of video memory (1600x1200 at 32 bits is the largest). On Windows
  Me the driver's checks, the pixel tests, 3DMark 2001 SE and the Quake III demo pass; on
  Windows 95 the Quake III demo runs (on a VM without a network card only with
  `+set net_noudp 1`), and 3DMark 2001 SE and 3DMark03 need a DirectX newer than 8.0a, the
  last for Windows 95. Few games have been
  run: seven demos of the time through OpenGL and Direct3D 7 (Quake III Arena, Unreal
  Tournament, Half-Life: Uplink, Serious Sam, Expendable, Re-Volt, Tomb Raider: The Last
  Revelation). Direct3D 8 and 9 have been run with the benchmarks above and the pixel tests
  only, with no game yet. Most games of the time are untested.

Everything in detail: [docs/win9x/display-driver.md](docs/win9x/display-driver.md) (install)
and [docs/win9x/directdraw.md](docs/win9x/directdraw.md) (what was tested and measured).

## Getting started

Mac OS X must come from your own copy; the rest is one download.

1. Download `moose-ripple-VERSION.qcow2` from
   [Releases](https://github.com/mizaimao/moose-ripple/releases): the OpenCore boot disk, with
   moose-ripple's installer on a second partition. To build it yourself instead:
   [docs/building.md](docs/building.md).
2. Set up the VM for your host: [Proxmox VE](docs/install.md#proxmox-ve),
   [plain QEMU](docs/install.md#plain-qemu), [Windows 11 through WSL2](docs/install.md#windows-11-wsl2)
   or [UTM on an Apple-silicon Mac](docs/install.md#utm-on-an-apple-silicon-mac).
3. In Snow Leopard 10.6.8, run `sudo sh /Volumes/RIPPLE/install.sh` in Terminal and restart.
4. Check: the menu bar is translucent, and a widget dragged out of the Dashboard's widget bar
   makes the water ripple.

All the steps, the boot flags and how to remove it again: [docs/install.md](docs/install.md).

This repository contains no Apple software, firmware or keys. Mac OS X 10.6 (and, to build from
source, Xcode 3.2.6 and its SDK) must come from your own legal copies, and running Mac OS X in a
virtual machine is subject to Apple's license terms.

### Seeing the Welcome animation

Snow Leopard plays its Welcome animation, the intro movie with its music, only at the first start
of a new install, before the Setup Assistant. Installed as above, moose-ripple comes in after
that start, so Apple's software renderer draws the animation. To have moose-ripple draw it,
install before the first start:

- Make a ready disk with [tools/sl-disk](tools/sl-disk/README.md). It installs Snow Leopard
  from your own DVD image without anyone at the keyboard, and with `--ripple` it puts
  moose-ripple on the new system too.
- Or attach the new, never-started disk to a Snow Leopard VM that is already set up, and install
  onto it from there: `sudo sh /Volumes/RIPPLE/install.sh --target "/Volumes/Macintosh HD 1"`
  (use the new disk's volume name).

Details: [docs/install.md](docs/install.md#before-the-first-boot-the-welcome-animation).

## Ideas for later

None of them is scheduled: [docs/future-ideas.md](docs/future-ideas.md). The main ones are a
second performance pass, native context instead of virgl, and Mac OS X 10.5, 10.7 and 10.8.

## Credits

moose-ripple builds on:

- [Mesa](https://mesa3d.org) and its virgl Gallium driver (MIT), the GL implementation inside
  RippleGLDriver.bundle.
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) (MIT), which runs the
  guest's GL on the host. Its protocol headers are in [third_party/virgl](third_party/virgl).
- [QEMU](https://www.qemu.org) and its virtio-gpu device. The virtio headers from Linux are in
  [third_party/virtio](third_party/virtio), with their own licenses.
- [OpenCore](https://github.com/acidanthera/OpenCorePkg) (BSD-3-Clause), the boot loader.
- [cctools-port](https://github.com/tpoechtrager/cctools-port), the Mach-O linker that lets a
  Linux box build 10.6 kexts.

Prior art, studied but no code used: VMsvga2 (VMware SVGA driver for OS X guests, by Zenith432)
and Virtual Intel Mac (OpenGL forwarding for Intel macOS guests on Apple-silicon hosts). Notes:
[docs/re/prior-art.md](docs/re/prior-art.md).

## License

MIT, see [LICENSE](LICENSE). Files in `third_party/` keep their own licenses.
