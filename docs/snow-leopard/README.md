# moose-ripple for Mac OS X 10.6 Snow Leopard

**Hardware acceleration for Mac OS X 10.6 Snow Leopard virtual machines, using the host GPU.**
Back to the [main page](../../README.md), which also covers the Windows guests.

Snow Leopard, like Mac OS X in general, has no driver for a virtual GPU, so in a virtual machine
it can only draw with the software renderer. For years I wanted a portable way to see that
Dashboard ripple again in a VM, and now it's finally doable.

This project is a guest driver for QEMU's standard **virtio-gpu** card with **virgl**, the
paravirtual 3D path that hands OpenGL to the host. Snow Leopard sees a graphics card, OpenGL
renders on the host GPU, and WindowServer composites the desktop on it. No period hardware, no
GPU passthrough.

Shared as-is: I'm not able to answer issues or review pull requests.

![Snow Leopard's Dashboard with widgets, composited on the host GPU by moose-ripple, in Proxmox's VNC console](../../media/dashboard-vnc.webp)

*Snow Leopard's Dashboard on moose-ripple, seen through Proxmox's VNC console.*

moose-ripple is still at an early stage, and it won't replace GPU passthrough. I'm working on
the performance, but translating every call to the host will always leave a gap to a real card
inside the VM.

![gl-gears on the host GPU under Snow Leopard's translucent menu bar](../../media/gears-menu-bar.webp)

*gl-gears drawing on the host GPU, under the translucent menu bar.*

| QEMU VM with moose-ripple | Same QEMU VM, software rendering |
|---|---|
| ![Adding a widget to the Dashboard on moose-ripple: the water ripples](../../media/dashboard-widget-drop-ours.gif) | ![Adding a widget to the Dashboard with software rendering: no ripple](../../media/dashboard-widget-drop-software.gif) |

*The ripple effect!*

![Real Racing 2 in a race, in Snow Leopard in a UTM window on an Apple-silicon Mac](../../media/real-racing-2-utm.webp)

*Real Racing 2 in Snow Leopard, in UTM on an Apple M1 Max. The Intel CPU is emulated; the 3D
runs on the Mac's GPU.*

![Adding the Calculator widget to the Dashboard in Snow Leopard, in a UTM window on a Mac: the water ripples](../../media/dashboard-ripple-utm.gif)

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
[docs/kext-uapi.md](../kext-uapi.md). The design and the plan are in
[HANDOFF.md](../../HANDOFF.md), the decisions in [docs/decisions/](../decisions/).

## What works

- Quartz Extreme: WindowServer composites the whole screen on the GPU. The menu bar and menus
  are translucent over a blurred backdrop, Exposé and Dashboard animate on the GPU, and adding a
  widget sets off the ripple.
- OpenGL 2.1 for apps, 32- and 64-bit, through Mesa's virgl driver. Apps see the renderer as
  `virgl (Mesa Intel(R) UHD Graphics 630 (CFL GT2))` on the test host. Quartz Composer, Front Row,
  the Flurry screen saver, Chess and games such as Angry Birds Rio and Real Racing 2 run on it.
  Full-screen games of the time run too: Halo, the BioShock and Quake 4 demos, Nexuiz,
  Neverball, Hedgewars. So do Blender 2.49, Stellarium, VLC, Google Chrome 49 (with its GPU
  compositing and WebGL) and Flash in Safari, whose picture another process draws on the GPU.
- Apps' OpenGL windows stay on the GPU: the kernel driver puts each frame on the screen itself,
  as Apple's own drivers do, and WindowServer draws such a window only while something is drawn
  over it (the Dock, another window, Exposé).
- On an Apple-silicon Mac too, in UTM, where the Intel CPU is emulated: Quartz Extreme is on,
  and Real Racing 2 is playable there, at a lower frame rate in a race (numbers below).
- Core Image on the GPU: its filters and Photo Booth's effects.
- Sound, optional: a driver for QEMU's virtio-sound device
  ([docs/install.md](../install.md#sound-optional)). In UTM it can drop for a moment when the
  whole VM pauses, as it sometimes does for a fraction of a second while a program starts.

![The menu bar with software rendering (top) and with moose-ripple (bottom)](../../media/menubar-compare.webp)

*Top: software rendering, an opaque white menu bar. Bottom: moose-ripple, the
translucent menu bar with the desktop showing through. Both from the same VM.*

### Tested hosts

| Host | How QEMU runs | Host GPU | What was checked |
|---|---|---|---|
| Linux: Proxmox VE 8.4 | with KVM | Intel UHD Graphics 630 | everything in this README, and the numbers below |
| Windows 11 | with KVM, inside WSL2 | NVIDIA GeForce RTX 4090, through Direct3D 12 | Quartz Extreme, the translucent menu bar, the Dashboard ripple, gl-gears at about 55 frames/s, OpenArena 0.8.8's timedemo at about 167 frames/s; Cinebench R11.5's picture check fails there ([#446](https://github.com/mizaimao/moose-ripple/issues/446)) |
| macOS 26 on Apple silicon | in UTM 5.0.8, x86 emulation | Apple M1 Max, through Metal | Quartz Extreme, the translucent menu bar, gl-gears at about 56 frames/s, Chess, Real Racing 2 (playable: its menu at 59 frames/s, a race at about 30) |
| Linux: Fedora 45 | with KVM, QEMU 11.1.3, virglrenderer 1.3.0 | Intel Iris Xe | the development checks (all 20 picture checks compared with software rendering agree, and the 3 checked against expected colours pass), and games and programs of the time; Cinebench R11.5's OpenGL test passes there (57 frames/s) since the boot flag `slto_us=2000000` of release 0.6.3 |

How to set up each: [docs/install.md](../install.md#2-set-up-the-vm).

### Measured

**It can still stutter at times because of the translation layers, despite what the numbers say.**

The test machine is a Proxmox VE 8.4 host with an Intel Core i9-9900K and its built-in Intel UHD
Graphics 630. The guest runs at 1280x800 with 4 virtual CPUs. The software rendering column is
the same VM with moose-ripple's kernel driver loaded but its OpenGL driver and Quartz Extreme
switched off (booted without `ripple_gl=1 ripple_qe=1`), so Apple's software renderer draws,
also at 1280x800. The moose-ripple column is release 0.6.3, measured on 8 December 2026 on
QEMU's D-Bus display (which does not read frames back), 3 fresh boots per figure. The software
column's Arabesque and Angry Birds Rio rows are release 0.6.3 too (8 December 2026, the same
setup), and so are its Dashboard and Exposé rows; its Flurry row and the GeForce 9600 GT column
are from November 2026. The GeForce 9600 GT column is the same
Snow Leopard install with a real GeForce 9600 GT passed through to it, running Apple's own NVIDIA
driver at 1920x1080 (its monitor has no 1280x800 mode), so each of its screens has about twice as
many pixels.

| | Software rendering | moose-ripple | GeForce 9600 GT |
|---|---|---|---|
| Quartz Composer (Arabesque) | starts, draws nothing | 60 frames/s | 58 frames/s |
| Angry Birds Rio | starts, draws nothing (needs OpenGL 2.0) | 60 frames/s | 60 frames/s |
| Flurry screen saver | 29 frames/s, 66% of a CPU | 30 frames/s, 3-4% of a CPU | 30 frames/s, 2% of a CPU |
| Dashboard animation, screens per second | 6.9-10.3 | 12.8-19.2 (13.1-15.4 at 1920x1080) | 10.8-11.9 (1920x1080) |
| Exposé animation, screens per second | 2.7-4.5 | 10.6-16.9 (11.9-13.1 at 1920x1080) | 7.4-10.5 (1920x1080) |

- Screens per second is the mean of WindowServer's own frame meter (the one in Quartz Debug),
  counted in full screens' worth of pixels.
- Dashboard and Exposé: each run presses the animation's key four times within 6 s, 1.7 to 2 s
  apart, as in the card's runs; the last press can fall at or after the end of the window, so a
  run counts three or four animations, which widens the spread. With presses 0.5 s apart, at
  1280x800, moose-ripple drew Dashboard at 20.3 to 23.4 screens a second and Exposé at 17.1 to
  19.5, and the software renderer 10.2 to 11.4 and 4.7 to 5.2; the card was measured only the
  first way.
- Showing a frame of an app's OpenGL window takes 4-5 ms at any size up to the full screen
  (gl-gears: 59 frames/s at 800x600 and at 1280x720). While something is drawn over the
  window (the Dock, for one), WindowServer draws it. A program that does not wait for the
  display's refresh does not wait for that either: WindowServer is handed its newest frame,
  at most 66 times a second.
- Test programs on the Proxmox host (Intel UHD 630, 1280x800): Cinebench R11.5's OpenGL test
  passes its reference check (99.4% match) with 58 frames/s (57.9-58.0 in three boots; 57.4-58.1
  at 1920x1080); OpenArena 0.8.8's timedemo (`demo088-test1`, 1024x768 window) runs at about
  330 frames/s (328-336 in three boots), and at about 265 with the Dock drawn over its window
  (measured earlier). On Proxmox's own display (egl-headless with its VNC console), which reads
  every frame back, Cinebench gets 36-41 frames/s and OpenArena about 300 (8 December 2026).
  With software rendering (the setup above), Cinebench starts but gives no score, and
  OpenArena's timedemo runs at 7.8-7.9 frames/s (three runs, 8 December 2026). No screen
  captures were written during those OpenArena runs, so their picture was not checked.
- Video: Snow Leopard's Welcome movie (H.264, 1008x630, 24 frames/s) plays at its full
  24 frames/s in QuickTime Player with moose-ripple, on the Proxmox host and in UTM (release
  0.6.3 on the Proxmox host: 24.0 frames/s in every 5 s of three plays, 8 December 2026). With
  software rendering the same UTM guest gets about a tenth of the pixels to the screen (2.4
  against 22.9 screens per second on WindowServer's frame meter) at more CPU.
- Core Image: 23 of the 24 filters tested give the same picture as software rendering, and 55
  of Photo Booth's 61 effects do ("the same" means within 1-2 colour levels, or under 1% of the
  pixels different). The filter that differs is CIEdges (3.9% of the pixels, where an edge is
  just above or below the threshold), and Blue Print and Comic Book, which draw edges too,
  differ on 3-4%. The other four effects (Concert, Neon, Pinch, Pointillize) differ on the
  9600 GT too, so those differences come from how a GPU computes them. Once a filter has
  been shown twice, a render of it is faster than in software rendering (31 ms against 37
  for the 24 filters together); its first two renders, where its programs are compiled, take
  about twice as long as in software (314 ms against 148). Release 0.6.3 measured the same on
  8 December 2026: 31 ms against 37-40 for later renders, 320 ms against 150-164 for the first
  two (488 against 169 in the first run after a boot). Photo Booth's effects are faster than in
  software.
- A two-hour run on the Proxmox host (release 0.6.3, 8 December 2026, `tools/soak/soak.sh`,
  9 rounds of OpenArena at two sizes, Cinebench and gl-gears, on Proxmox's own display):
  every round stayed in the same range (OpenArena 293-310 and 333-351 frames/s, Cinebench
  37-40 with its picture check passing, gl-gears 59.5), with no kernel driver errors, no frame
  over 100 ms and WindowServer between 78 and 83 MB. Real Racing 2, also in each round, raced
  at 60 frames/s in rounds 1-4; in rounds 5-9 the script's clicks did not start a race and the
  game stayed on a still screen, so those rounds have no race figure.
- Sound: on the Proxmox host a sound reaches QEMU's audio output about 0.15 s after a
  program plays it (10 trials, 8 December 2026).
- In UTM on an Apple M1 Max the guest's Intel CPU is emulated, and that CPU is the
  limit there: gl-gears runs at about 56 frames/s and Real Racing 2's menu at 59, but
  a race makes about 30 frames/s, with the game's drawing thread using a whole emulated
  CPU. UTM's Force Multicore setting, which gives each emulated CPU its own thread of the
  Mac, made no difference we could measure ([install guide](../install.md#utm-on-an-apple-silicon-mac)). The M1's GPU path has no S3TC texture compression, which Mac games
  take for granted, so such textures are decoded on the CPU when they are loaded. Core Image
  there matches software rendering in 22 of the 24 filters and 56 of the 61 effects; the
  driver does the textures' border colours itself, which that GPU path lacks too.
- The host GPU's minimum clock was raised to 1200 MHz for these numbers
  (`/sys/class/drm/card0/gt_min_freq_mhz` on Intel). At the default 350 MHz each screen update
  takes about 5 ms longer.

Details: [docs/re/perf-notes.md](../re/perf-notes.md) and [docs/re/m6-notes.md](../re/m6-notes.md).

### Not working yet

- iMovie hasn't been tried yet. In UTM a USB webcam works for Photo Booth's live effects, but
  its microphone can't be opened ([#284](https://github.com/mizaimao/moose-ripple/issues/284),
  KI-15).
- PowerPC programs under Rosetta draw nothing (the Doom 3 and UT2004 Mac demos;
  [#311](https://github.com/mizaimao/moose-ripple/issues/311)). The Call of Duty 2 demo gives up
  because it doesn't know the GPU ([#314](https://github.com/mizaimao/moose-ripple/issues/314)).
- In UTM there is no multisampling (the host has none: programs that ask for it draw without
  smoothing, KI-20), and depth values read back as 0 (KI-19).
- Through QEMU's VNC display, a key press takes about 0.1 s to show on screen, and every extra
  VNC viewer (another Proxmox console tab, for example) makes the picture less smooth for all
  of them ([#10](https://github.com/mizaimao/moose-ripple/issues/10)).
- `open -a "Front Row"` starts Front Row without showing it. Start it with Cmd+Esc.
- Only Mac OS X 10.6.8 with the 64-bit kernel. AMD host GPUs haven't been tried yet.

Some problems of 10.6 in QEMU show up without moose-ripple too: a panic when the guest goes to
sleep (KI-6), live snapshots that panic it (KI-5) and the pointer drifting with QEMU's USB tablet
(KI-1). They are in [docs/known-issues.md](../known-issues.md), with workarounds.

## Getting started

Mac OS X must come from your own copy; the rest is one download.

1. Download `moose-ripple-VERSION.qcow2` from
   [Releases](https://github.com/mizaimao/moose-ripple/releases): the OpenCore boot disk, with
   moose-ripple's installer on a second partition. To build it yourself instead:
   [docs/building.md](../building.md).
2. Set up the VM for your host: [Proxmox VE](../install.md#proxmox-ve),
   [plain QEMU](../install.md#plain-qemu), [Windows 11 through WSL2](../install.md#windows-11-wsl2)
   or [UTM on an Apple-silicon Mac](../install.md#utm-on-an-apple-silicon-mac).
3. In Snow Leopard 10.6.8, run `sudo sh /Volumes/RIPPLE/install.sh` in Terminal and restart.
4. Check: the menu bar is translucent, and a widget dragged out of the Dashboard's widget bar
   makes the water ripple.

All the steps, the boot flags and how to remove it again: [docs/install.md](../install.md).

This repository contains no Apple software, firmware or keys. Mac OS X 10.6 (and, to build from
source, Xcode 3.2.6 and its SDK) must come from your own legal copies, and running Mac OS X in a
virtual machine is subject to Apple's license terms.

### Seeing the Welcome animation

Snow Leopard plays its Welcome animation, the intro movie with its music, only at the first start
of a new install, before the Setup Assistant. Installed as above, moose-ripple comes in after
that start, so Apple's software renderer draws the animation. To have moose-ripple draw it,
install before the first start:

- Make a ready disk with [tools/sl-disk](../../tools/sl-disk/README.md). It installs Snow Leopard
  from your own DVD image without anyone at the keyboard, and with `--ripple` it puts
  moose-ripple on the new system too.
- Or attach the new, never-started disk to a Snow Leopard VM that is already set up, and install
  onto it from there: `sudo sh /Volumes/RIPPLE/install.sh --target "/Volumes/Macintosh HD 1"`
  (use the new disk's volume name).

Details: [docs/install.md](../install.md#before-the-first-boot-the-welcome-animation).

