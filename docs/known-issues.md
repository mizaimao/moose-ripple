# Known issues

Things we found that others running Mac OS X 10.6 in QEMU may run into too. Each entry has a
number (KI-1, KI-2, ...) that the other documents refer to, and a GitHub issue with the same
number where it is followed up.

## KI-1: The pointer doesn't follow QEMU's USB tablet exactly (10.6 + `usb-tablet`)

GitHub issue: [#1](https://github.com/mizaimao/moose-ripple/issues/1)

**Symptom.** With QEMU's virtual USB tablet (`-device usb-tablet`, Proxmox `tablet: 1`), 10.6
places the pointer about 1.18x too far from the screen centre: the centre is exact, the error
grows towards the edges, and the pointer clamps at the screen edge early.

**Why it often goes unnoticed.** With the default display (Apple's boot framebuffer, no
hardware cursor) the guest draws its own pointer into the picture. Clicks always match that
pointer, so everything looks right; the pointer just doesn't sit under your real mouse and
runs ahead of it towards the edges. With a driver that has a hardware cursor (ours), a VNC
console such as Proxmox's draws the pointer under your real mouse, and the guest's error then
shows up as clicks landing somewhere else (2026-11-10: pointer at the centre, click on
the left half).

**Measurement** (2026-11-10, 10.6.8 10K549, QEMU 9.2, Proxmox 8.4). Absolute positions were
injected with QMP `input-send-event` (range 0..32767) and the guest's pointer position read
with `tools/ptrpos` (`CGEventGetLocation`):

| Injected (x and y) | Expected at 1280x800 | Guest pointer | With Apple's boot framebuffer at 1024x768 |
|---|---|---|---|
| 0 | 0, 0 | 0.1, 0.4 | |
| 4096 | 160, 100 | 75.3, (y alike) | |
| 8192 | 320, 200 | 263.6, 164.7 | 210.8, 158.1 (expected 256, 192) |
| 12288 | 480, 300 | 451.8, (y alike) | |
| 16384 | 640, 400 | 640.0, 400.0 | 512.0, 384.0 |
| 24576 | 960, 600 | 1016.5, 635.3 | 813.2, 609.9 (expected 768, 576) |
| 32767 | 1280, 800 | 1279.9, 799.6 | |

That is a linear map stretched by 1.176 (about 1/0.85) around the centre, then clamped. It is
repeatable and doesn't depend on the previous position, so it isn't pointer acceleration, and
it is the same with or without our framebuffer, so it comes from 10.6's HID stack, not the
display.

**Cause.** Apple's `IOHIDEventDriver` (IOHIDFamily 1.6.6, open source as IOHIDFamily-315.7.16)
trims 15% off the range of every absolute pointing device, half at each end
(`IOHIDEventDriver.cpp`: `absoluteAxisRemovalPercentage = 15`), then scales the remaining 85%
to the screen: 1/0.85 = 1.176. The driver reads an override from its own property
`AbsoluteAxisBoundsRemovalPercentage`.

**Fix.** [`kext/qemutablet`](../kext/qemutablet/Info.plist), a codeless kext (only an
Info.plist): a personality that has Apple's `IOHIDEventDriver` drive QEMU's tablet (vendor
0x0627, product 1, Generic Desktop / Mouse) with `AbsoluteAxisBoundsRemovalPercentage` = 0.
Its vendor/product keys outscore Apple's generic personality (7200 vs 1200). After installing
it in `/System/Library/Extensions` and rebuilding the kext cache:

| Injected | Guest pointer at 1280x800 |
|---|---|
| 0 | 0, 0 |
| 4096 | 160, 100 |
| 8192 | 320, 200 |
| 16384 | 640, 400 |
| 24576 | 960, 600 |
| 32767 | 1279, 799 |

It works with any display driver, not only ours, so it is useful on its own for 10.6 in QEMU
(and likely 10.5, which has the same HID code; untested).

## KI-2: A PCI BAR above 4 GB hangs 10.6.8 when the guest's address width exceeds the host CPU's

GitHub issue: [#2](https://github.com/mizaimao/moose-ripple/issues/2)

Found while setting up OpenCore (decision 0007). Under OVMF, QEMU's virtio-gpu 64-bit BAR 2 can
land above 4 GB, and 10.6 moves it to the top of the address space the CPU reports. QEMU's
default for that is 40 bits; on a host CPU with fewer (the Core i9-9900K has 39) 10.6 put the BAR
at 0xff10100000, beyond what KVM can back, and the first access from a driver never completed
(`vm_fault` again and again, kernel_task at 100%, no display).

Two ways out, both tested (2026-11-11):
- Give the guest the host's address width: `-cpu ...,host-phys-bits=on`. 10.6 then puts the BAR
  at 0x7f10000000 and the driver works with it (Quartz Extreme on). Under emulation (UTM), where
  there is no host limit, the default width works as is.
- Keep every BAR below 4 GB: `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0` for OVMF and the boot
  flag `npci=0x2000` for 10.6. SeaBIOS places them below 4 GB already. This doesn't work when a
  device needs more than the 32-bit window holds, such as UTM's 3D display with its 8 GB
  host-memory region (#18).

RippleVirtioGPU logs a BAR above 4 GB and goes on (until 2026-11-11 it refused one).

## KI-3: configd's PowerManagement plugin crashes at boot (fixed after 0.6.3, not released yet)

GitHub issue: [#3](https://github.com/mizaimao/moose-ripple/issues/3)

**Symptom.** `configd` crashes with `EXC_BAD_ACCESS` in `PowerSourcesHaveChanged` (the
PowerManagement plugin, `CFGetTypeID` on a bad object), one to several times per boot; launchd
restarts it. Every boot's kernel log has `Sleep failure code 0xffffffff 0xffffffff`, and
`ioreg -n IOPMrootDomain` shows `PMStatusCode` = 18446744073709551615 (all bits set). Seen on
every Snow Leopard guest in QEMU's q35 machine that we have looked at, from a disk's first boot
on, with or without moose-ripple.

**Cause.** QEMU's ACPI tables describe the real-time clock with eight I/O ports (0x70-0x77), but
QEMU implements only 0x70 and 0x71 (QEMU's `hw/rtc/mc146818rtc.c` says so where it builds the table: "Reserving 8 io ports here, following what physical hardware does, even though qemu only responds to the first two ports"). Mac OS X 10.6.8 takes the eight ports to mean a second bank
of CMOS memory behind ports 0x72-0x73 and keeps its sleep/wake trace there. Reads from those
ports return 0xFF, so at every boot the system finds a "sleep failure" with every bit set, and
the PowerManagement plugin crashes while it looks up the devices that failure names.

**Who sees it.** Usually nothing visible: configd restarts and `pmset` works, so `install.sh`
can still turn sleep off. On one host (2026-11-26) configd crashed every ten seconds, the login
waited about a minute at the blue screen and the network came up late. There the plugin was
moved aside as a stopgap (`/Library/Ripple-disabled/`); without it `pmset` fails with
"internal error" and sleep can't be turned off, so KI-6 applies.

**Fix (after 0.6.3, not in a release yet).** The OpenCore disk's existing ACPI
patch for the RTC (which already takes IRQ 8 away) also declares two ports instead of eight, so
the guest no longer reads the missing bank: no "Sleep failure" line, no `PMStatusCode`, and no
configd crash in the boots tested on 2026-12-08: three on the Proxmox host and four on a second Intel host whose plugin had been moved aside, where `pmset` works again once the plugin is back. In UTM (2026-12-09), whose guest had the same crash (20 reports kept), the patch matched UTM's table as well: the RTC then declares 2 ports instead of 8, and two boots had no configd crash. A guest whose plugin was moved aside can move it
back to `/System/Library/SystemConfiguration/` after booting with the fixed disk.

## KI-4: 9600 GT passthrough VM: occasional hang at boot, host logs `irq 16: nobody cared`

GitHub issue: [#4](https://github.com/mizaimao/moose-ripple/issues/4)

Found while setting up OpenCore (decision 0007). On the retro rig the 9600 GT's legacy
interrupt shares the host's IRQ 16 with the SMBus controller. With a VM that has the card, the
host logs `irq 16: nobody cared ... Disabling IRQ #16` at most VM shutdowns, and with the
OpenCore setup also at most VM starts; twice it came during macOS's boot, and once the VM then
hung (no WindowServer, no ssh). With Chameleon (3 boots) it came only at shutdown. Once macOS's
NVIDIA driver runs, the card uses MSI and the shared line no longer matters. Decision
(2026-11-10): accepted as a known issue, no host setting changes; a hung 9600 GT VM is simply
restarted.

## KI-5: Live snapshots can panic the guest ("TLB invalidation IPI timeout")

GitHub issue: [#5](https://github.com/mizaimao/moose-ripple/issues/5)

Seen on VM 210 on 2026-11-10, right after `qm snapshot` paused the running VM (a disk-only
snapshot pauses the vCPUs briefly). The panic: `TLB invalidation IPI timeout: CPU(s) failed to
respond to interrupts` (pmap.c:2741, CPU 1 in AppleUSBEHCI). A CPU waiting for another CPU's
acknowledgement when the pause starts sees the whole pause as waiting time after the resume,
and 10.6 gives up after its spin limit, `LockTimeOut`, 250 ms by default. The same panic once
followed a 2560x1600 mode switch in M2; a long host-side stall would cause it the same way.

**Workaround:** the guest boot flag `slto_us=4000000` raises the limit to 4 s (the value is
kept in 32 bits of nanoseconds, so about 4.29 s is the most it can hold). VM 210 has it in its
NVRAM flags since 2026-11-10 (`scripts/bootargs.sh`). Snapshots of a stopped VM are always safe.

## KI-6: The guest panics when it goes to sleep (10.6.8 in QEMU, more than one CPU)

GitHub issue: [#6](https://github.com/mizaimao/moose-ripple/issues/6)

**Symptom.** After 10 minutes without input (Energy Saver's default), the VM stops answering:
the screen keeps its last picture, ssh and ping are dead, QEMU spins on all CPUs. The kernel has
panicked: `"Error 4 trying to transition CPU 1 to OFF"` at `osfmk/i386/acpi.c:182`, with
AppleACPIPlatform in the backtrace (`scripts/panic.sh` reads it from guest memory; VM 210,
2026-11-11 12:20).

**Workaround:** turn sleep off in the guest: `sudo pmset -a sleep 0 displaysleep 0 disksleep 0`
(set on VM 210 on 2026-11-11). Not the GPU driver: the panic is in the CPU power-down for
sleep.

## KI-7: configd crashes twice at every boot (VM 210)

GitHub issue: [#7](https://github.com/mizaimao/moose-ripple/issues/7)

`configd` dies in its PowerManagement plugin (`PowerSourcesHaveChanged`, a NULL CFType) twice
within ten seconds of booting, and `loginwindow` sometimes follows (a NULL run loop source).
Both restart by themselves; ssh sessions opened in that window can be reset. Seen on every boot
of VM 210 since at least 2026-11-11 03:41. A power-source (battery/ACPI) matter of the VM, not
the GPU driver.

**Same crash as KI-3**, found later to come from the RTC's I/O range in QEMU's ACPI tables; see
KI-3 for the cause and the fix.

## KI-8: In UTM the pointer was invisible (fixed)

GitHub issue: [#18](https://github.com/mizaimao/moose-ripple/issues/18)

**Symptom.** In UTM 5.0.8 with the 3D display (`virtio-vga-gl`) and the hardware cursor
(`ripple_hwcursor=1`), the pointer was invisible. It moved, and clicks landed where they should.

**Cause: our driver.** Its pointer moves (`MOVE_CURSOR`) carried resource id 0. QEMU takes the
pointer's visibility from that field on a move too, so displays that honour it, such as UTM's
SPICE, hid the pointer on every move. Proxmox's VNC console ignores the field, which is why it
never showed there. A first report to UTM (UTM issue 8139) took it for a UTM bug; it was ours.

**Fixed** in 3d4a5c5 (2026-11-12, checked in UTM). In UTM, keep `ripple_hwcursor=1`: with
Quartz Extreme on, the default software pointer doesn't show there.

## KI-9: Under emulation (UTM on Apple silicon) 10.6.8 sometimes panics early at boot

GitHub issue: [#24](https://github.com/mizaimao/moose-ripple/issues/24)

**Symptom.** The verbose boot stops after `mig_table_max_displ = 73`, and nothing more appears.
The kernel has panicked with `commpage no match for last, next address ffff1780` (read from
guest memory: the panic text doesn't reach the screen this early). Not every boot: on one day
11 boots in a row came up, then 3 in a row stopped here.

**Cause: the emulated TSC runs at exactly 1 GHz.** Under QEMU's TCG on an ARM host the guest's
TSC comes from QEMU's nanosecond clock. OpenCore measures it at 1.00005 to 1.00023 GHz, and the
10.6.8 kernel treats a TSC at or below 1.0000678 GHz as slow; the 64-bit commpage has no routine
for a slow TSC, so the kernel panics. Our drivers aren't loaded yet at that point.

**Fixed** in the OpenCore boot disk: two kernel patches move the threshold to exactly 1 GHz
([boot/opencore/README.md](../boot/opencore/README.md#kernel-patches-1068)). Rebuild the boot
disk (`boot/opencore/build.sh`) to get them. Chameleon has no equivalent.

**Seen again on 2026-12-05 with an old boot disk.** A UTM VM made from a copy of a VM set up on
2026-11-10, before the fix, had an OpenCore disk without the two patches. 5 of 13 boots
panicked; the kernel's `tscFreq` (read from guest memory) was below 1,000,067,800 Hz on
exactly those boots (lowest 1,000,017,428). With a disk built from the current
`boot/opencore`, 8 of 8 boots came up, two of them with a TSC below the old threshold
(1,000,050,220 and 1,000,051,396 Hz), and the guest clock kept time.

- **Check:** the disk's `EFI/OC/config.plist` has two `Kernel > Patch` entries whose comments
  start with `10.6.8 rtclock` and `10.6.8 commpage`. The release's OpenCore disk has them.
- **Workaround on an old disk:** stop the VM and start it again; each boot measures the TSC anew,
  and in our tests about two boots in three came up.

## KI-10: A wrong SMC key looks like a network hang

No GitHub issue: a setup pitfall, not a bug.

**Symptom.** The verbose boot stops after `Ethernet [Intel8254x]: Link up on en0` and no desktop
appears; loginwindow, fontd, mds and configd crash every few seconds. Seen in UTM on 2026-11-13.

**Cause.** QEMU didn't get the real SMC key and silently uses its dummy key (`info qtree` in the
monitor shows "This is a dummy key"). In UTM this happens when the key is written in quotes: UTM
keeps the quotes as part of the value. Curly quotes from a copied web page do the same anywhere.

**Fix:** write the key exactly; in UTM without quotes
([docs/install.md](install.md#utm-on-an-apple-silicon-mac)).

## KI-11: Changing the resolution with Quartz Extreme on crashed WindowServer (fixed in 0.6.0)

GitHub issue: [#161](https://github.com/mizaimao/moose-ripple/issues/161). Fixed on 2026-11-26; release 0.2.2
and earlier have it.

**Symptom.** With `ripple_gl=1 ripple_qe=1`, changing the display size while the system runs
(`tools/setmode`, from 1280x800 to 1920x1080 and to 1024x768) crashed WindowServer: the user was
logged out and the screen came back at the old size. Found on 2026-11-25 on the Proxmox host;
the same with release 0.2.2, and with queued submits on or off. System Preferences is not
tried yet.

**What is known.** WindowServer's main thread overflows its stack inside QuartzCore
(`fe_gl_texture_load` calling itself through `fe_buffer_texture`). Traced with dtrace over the
change: right after WindowServer has reconfigured its displays, attaching a new pbuffer fails
with 10005, the texture from that pbuffer with 10008 and a new context with 10007. All three
fail inside CoreGraphics before the driver is asked; the driver only sees its drawable taken
away.

**Cause.** While it reconfigures a display, WindowServer gives up its reference to the
accelerator service and looks the service up again, but its OpenGL side goes on using the port
it had. Nothing else in the process held a reference, so that port name died, and every
surface WindowServer asked for afterwards failed (`IOAccelCreateSurface` returned
0x10000003, an invalid destination).

**Fix.** The GL bundle keeps a reference to the accelerator service for as long as the process
lives (`cgl_device.c`). Checked with Quartz Extreme on: 1280x800 to 1920x1080, to 1024x768 and
back, no crash, the picture right each time.

**Workaround for 0.2.2 (checked):** boot once without the two flags, choose the size (it works
there), then put the flags back and restart. The size is kept, and Quartz Extreme runs at it.

## KI-12: In UTM, Core Image filled the area outside a picture with its edge pixels (fixed in 0.6.0)

GitHub issue: [#206](https://github.com/mizaimao/moose-ripple/issues/206). Found and fixed on 2026-11-26; release 0.2.2
and earlier have it.

**Symptom.** In UTM on an Apple silicon Mac, a Core Image filter that reads pixels from outside
its input picture gets the picture's edge pixels there instead of transparent black: a pinch
or twirl shows smeared streaks where it should be empty, a blurred picture does not fade out
at its edge. `tools/ci-effects filters` with a 960x600 picture: 7 of 24 filters differ from
the software renderer on more than 1% of the pixels (CITwirlDistortion 10.9%,
CIPinchDistortion 9.4%, CIGaussianBlur and CIGloom 8.0%, CIMotionBlur 6.2%, CIEdgeWork 1.7%,
CIPointillize 1.5%). On a host with desktop OpenGL the same run gives none.

**Cause.** Core Image sets `GL_CLAMP_TO_BORDER` with a border colour on its rectangle
textures. UTM's host renderer is OpenGL ES (ANGLE on Metal) and has no sampler border colours;
it logs "Sampler border color setting requested but not supported" for each such sampler, and
lookups outside the picture fall back to its edge.

**Fix.** On such a host the driver now does the border in the fragment program itself (Mesa
patch `0014`; [re/m6-notes.md](re/m6-notes.md), "Border colours on a host without them").
With it the same run gives 1 of 24 (edge work, 1.5%), and UTM differs from the software
renderer only where the Intel hosts do. It covers ARB and fixed-function fragment programs
with 2D and rectangle textures, which is what Core Image and WindowServer use; a GLSL
program that clamps to a border still gets the edge there.

## KI-13: A swap rectangle was ignored for windows the kernel shows (fixed in 0.6.2)

GitHub issue: [#235](https://github.com/mizaimao/moose-ripple/issues/235). Found on 2026-11-26; release 0.6.0 and
earlier have it.

**Symptom.** A program can ask that a swap shows only part of its window (`kCGLCPSwapRectangle`
with `kCGLCESwapRectangle` on; Core Animation presents only the changed part of a view that
way). With Quartz Extreme on, a GL window is shown by the kernel straight from the GPU, and
there the rectangle is ignored: every swap shows the whole back buffer.
`tools/gl-feature-check/swaprect-check` should end with a red window whose bottom quarter is
green and whose top right corner is blue; on this driver the window is blue all over.

**Who sees it.** No real program is known to show a difference: Photo Booth, the Finder's
animations and Real Racing 2, which all draw through Core Animation, looked right in earlier
checks. A program that leaves the rest of its back buffer stale and counts on the rectangle
would show the stale part.

**Workaround.** `RIPPLE_GL_DIRECT=0` in the program's environment shows its window the older
way (each frame read back into a private window), which applies the rectangle (checked
2026-11-26: `swaprect-check` then shows what it should); it is slower.

**Fix.** `SURFACE_PRESENT` takes the rectangle (flag `RIPPLE_GPU_PRESENT_RECT`, docs/kext-uapi.md),
and the kernel copies only that part into the screen and into WindowServer's texture of the
window; the rest of the screen keeps the earlier picture. Checked on the Proxmox host on
2026-11-27: `swaprect-check` (started as an app) shows exactly what Apple's software renderer
shows, and OpenArena runs as before (297.1 frames/s against 298.2, captures all different).

## KI-14: A GL call could crash after a context was destroyed from another thread (fixed in 0.6.0)

GitHub issue: [#240](https://github.com/mizaimao/moose-ripple/issues/240). Found and fixed on 2026-11-26; release
0.2.2 and earlier have it.

**Symptom.** A program crashes inside the OpenGL driver at the first GL call on a new context,
or when it switches contexts. Seen once: ScreenSaverEngine, as the screen saver started
(`EXC_BAD_ACCESS` in `update_framebuffer`, called from `glClear`).

**Cause.** The driver makes a context current for Mesa lazily, and Mesa's pointer to it stays
in the thread after the program has stopped using the context. A program that destroys the
context from another thread leaves the first thread pointing at freed memory; garbage-collected
programs do that all the time (the collector's thread destroys what the main thread used:
ScreenSaverEngine, System Preferences). The next context can be given the same address and
then looked "already current" without ever having been bound, and at the next switch Mesa
flushed the context it believed current, which was gone.

**Fix.** A context notes the thread it is current on, and an entry takes "already current"
only if both the address and the thread match; before a switch, a pointer that is not a living
context of this thread is dropped unfollowed. `tools/gl-feature-check stale` draws with a
context on one thread and destroys it from another, a hundred times: Apple's software renderer
passes, the driver as it was before the fix crashes in the second round, the fixed driver
passes.

## KI-15: In UTM, a USB webcam shows no picture while its microphone is the sound input

GitHub issue: [#284](https://github.com/mizaimao/moose-ripple/issues/284). Found on 2026-11-26 with a Logitech C930e
passed through by USB (UTM's USB 2.0 bus; on the USB 3.0 bus 10.6.8 sees no camera at all, as it
has no driver for that controller).

**Symptom.** Photo Booth shows a black view, and QuickTime Player's "New Movie Recording" says
"The operation couldn't be completed. (OSStatus error -536870212.)". Both open the default sound
input next to the camera, which is the webcam's own microphone; opening it fails, and the
capture then delivers no video either. The camera alone works: `tools/cam-check` gets 25 frames
a second at 640x480, and `CAM_AUDIO=1 cam-check` reproduces the failure (0 frames).

**Cause.** Not known: the VM's passthrough of the microphone, or 10.6 with this microphone (not
tried on a real Mac). The OpenGL driver is not involved.

**Workaround.** `sudo kextunload -b com.apple.driver.AppleUSBAudio` before opening the program
(until the next restart; it also takes away the VM's USB sound output). The guest has no other
sound input to choose instead.

## KI-16: Photo Booth's live view was black (fixed in 0.6.2)

GitHub issue: [#11](https://github.com/mizaimao/moose-ripple/issues/11). Found and fixed on 2026-11-26; release
0.6.0 and earlier have it.

**Symptom.** With a working camera (see KI-15 in UTM), Photo Booth's view and its effects grid
stay black.

**Cause.** Two gaps in the driver. Photo Booth uploads every camera frame as a 4:2:2 YCbCr
texture (`GL_YCBCR_422_APPLE`), a format Mesa doesn't know, so the texture stayed empty. And
Core Animation draws the view into an IOSurface in one context and shows that IOSurface from
another; each context got its own copy of the surface's memory, so the drawing never reached
the window.

**Fix.** YCbCr uploads are converted to RGBA by the driver (`gl-feature-check ycbcr` agrees
with Apple's software renderer within one step), and all textures tied to one IOSurface in a
process share one GPU image (`gl-feature-check iosurface`, the two-context case). Checked in
UTM: the live view, the nine colour effects, the eight distortions and the backdrop pages all
draw live.

## KI-17: The screen could flash an older picture while WindowServer animated (fixed in 0.6.2)

Found on 2026-11-26 (reported in testing: adding a Dashboard widget flickered); release 0.6.0
has it.

**Symptom.** With Quartz Extreme on, an animation drawn by WindowServer itself (Dashboard's
ripple when a widget is added) flickered on the host's display: for about two seconds the
screen flipped back to the picture from before the widget was added, a frame at a time. In-guest
screenshots never show it.

**Cause.** The display flush limit (`ripple_flush_hz`, 66 a second) holds a frame that comes too
soon and flushes it from a timer when the gap is over. WindowServer draws every frame into the
same buffer, starting with the background, so a timer flush that came while it was drawing the
next frame showed that frame half drawn: the background and the old widgets, the new one not
yet.

**Fix.** The client that shows the buffer marks it at each submit and its present clears the
mark; the timer leaves a frame from that present alone while the mark is set, and the client's
next present shows it. Recorded through QEMU's VNC on the Proxmox host while a Calculator was
added: 7 frames flipped back with 0.6.0's kext and with main's, 0 with the fix (the same as
with the limit off, `ripple_flush_hz=0`). OpenArena's timedemo on the same host: 305.7 frames/s
before, 307.5 after.

## KI-18: Flash in Safari stayed blank, and Chrome 49 composited in software (fixed in 0.6.2)

GitHub issues: [#298](https://github.com/mizaimao/moose-ripple/issues/298) and
[#299](https://github.com/mizaimao/moose-ripple/issues/299). Found and fixed on 2026-11-27;
release 0.6.0 and earlier have them.

**Symptom.** A Flash movie in Safari 5.1 showed as a white box (with Apple's software renderer it
plays). Google Chrome 49, the last for 10.6, started its GPU process, which crashed at once, so
Chrome drew everything in software.

**Cause.** Both draw in one process and show the picture in another, through IOSurfaces: the
plug-in host (or Chrome's GPU process) draws into them on the GPU, and Safari (or Chrome's
browser process) ties the same surfaces to its own textures. Each process got its own copy of
the surface's memory, and drawing on the GPU never reaches that memory, so the showing process
saw only the empty surface. Chrome also never got that far: the driver listed extensions
whose functions 10.6's OpenGL framework doesn't export, and Chrome's GPU process called one
of them through a null pointer.

**Fix.** An IOSurface's GPU image is now shared between processes: the first process that ties
the surface to a texture shares its image with the kernel under the surface's ID, and the
others open that image instead of copying the memory (`BUFFER_SHARE` and `BUFFER_OPEN`,
[kext-uapi.md](kext-uapi.md)); `RIPPLE_GL_NO_IOSURFACE_SHARING=1` turns it off. And the
extension string leaves out extensions whose key function a program can't reach
(`RIPPLE_GL_ALL_EXTENSIONS=1` keeps them all). Checked in UTM: `gl-feature-check
iosurface-xproc` reads the other process's drawing (grey without sharing); Flash in Safari
plays (three screenshots a second apart all differ; blank with sharing off); Chrome's
`chrome://gpu` reports compositing and WebGL hardware accelerated, and a spinning CSS box
moves.

## KI-19: In UTM, depth values read back as 0

GitHub issue: [#318](https://github.com/mizaimao/moose-ripple/issues/318). Found on 2026-11-27, on an
Apple-silicon Mac in UTM; Intel hosts with KVM don't have it.

**Symptom.** A program that reads depth values back to the CPU (`glReadPixels` with
`GL_DEPTH_COMPONENT`, or `glGetTexImage` of a depth texture) gets 0 everywhere. Drawing is not
affected: the depth test works. `gl-feature-check depth` shows it.

**Cause: UTM's host can't read depth at all.** UTM draws through ANGLE (OpenGL ES 3.0). To
read depth back, the host's virglrenderer binds the depth buffer alone to a framebuffer and calls
`glReadPixels` with the depth format's own type. OpenGL ES allows that only with the extension
`GL_NV_read_depth`. Measured on 2026-12-05 against UTM's own ANGLE libraries (ANGLE 2.1.22612,
macOS 26.7.3, M1 Max), with a small host program that reads 16-bit, 24-bit and 32-bit float depth
the way virglrenderer does, and with a colour attachment added:
- ANGLE on Metal (UTM's renderer): no `GL_NV_read_depth`; every depth read fails with
  `GL_INVALID_OPERATION` (1282), the error UTM's log shows.
- ANGLE on OpenGL: the extension is there, but reads work only with a colour attachment present
  and the depth format's own type; a depth-only framebuffer, as virglrenderer binds it, fails the
  same way.

So the fault isn't in our drivers, and nothing in the guest's request can make the host read it.

**What a fix would take.** Only the guest can get around it: on a host that reports OpenGL ES
(`VIRGL_CAP_HOST_IS_GLES`), draw the depth buffer into a colour texture with a shader and read that.
That is a change in the virgl driver's read path, a day or two of work. It waits until a program
needs it.

**Workaround.** None. No program is known yet that needs it.

## KI-20: No multisampling, and auxiliary buffers shared the drawable's depth buffer (fixed in 0.6.3)

GitHub issue: [#325](https://github.com/mizaimao/moose-ripple/issues/325). Found on 2026-11-27,
fixed on 2026-12-04.

**Symptom.** A program that asked for a multisampled pixel format got none and drew without
smoothing, and one that asked for auxiliary buffers with their own depth and stencil buffers
(`kCGLPFAAuxDepthStencil`) got auxiliary buffers that shared the drawable's. Cinebench R11.5
asks for both (132 counted skips in a run, none now).

**Now.** Multisampled pixel formats (`kCGLPFASampleBuffers`, `kCGLPFASamples` up to 8) are
given: the driver takes the nearest sample count the host has. A host without multisampled
colour buffers (UTM on Apple silicon) gives none, and the driver counts that as a skip
("multisampling asked, the host has none"); a host with fewer samples than asked gives its most
("fewer samples than asked"). `kCGLPFASupersample` gets multisampling (also a skip). Each
auxiliary buffer has depth and stencil buffers of its own when the pixel format asks for
them. `gl-feature-check msaa` and `gl-feature-check auxdepth` check both.

**Left.** `glReadPixels` of depth or stencil values while the read buffer is an auxiliary
buffer with its own returns the drawable's values (counted as a skip; no program known).

On a host without multisampling (UTM on Apple silicon today), Cinebench R11.5's OpenGL test
does not give a score: after "prepare scene" it stops with its own dialog, either "There was an
error in the OpenGL Reference image test. Test has been canceled!" or "OpenGL Reference Matching
Test Failure!" (5 of 5 tries, 2026-12-10). The driver is not hanging there: the guest answers
throughout, Cinebench waits on its dialog, and the test can be closed with OK. Guess, not shown:
the reference check fails because the scene asks for multisampling the host can't give (the
driver counts 8 "multisampling asked, the host has none" skips per window), while hosts with
multisampling pass it (Proxmox and Linux hosts match 99.4%). There is no switch to take
multisampling away on such a host to check this.

## KI-21: In UTM, Real Racing 2 can stay on a black screen at start (mostly fixed in 0.6.3)

GitHub issue: [#342](https://github.com/mizaimao/moose-ripple/issues/342). Found on 2026-12-05.

**Symptom.** Under UTM on Apple silicon, Real Racing 2 (1.1.2) starts with a black window and
takes a very long time to reach its menu; in our test it hadn't after 15 minutes.

**Cause: the intro movie.** The game plays `Contents/Resources/intro.mp4` (46 s, 1280x720
H.264 at 17 Mbit/s) through QuickTime and draws nothing until QuickTime reports that the movie
has ended (a sample of the game shows its draw routine checking `fmMovieViewController
isPlaying`). The game is 64-bit, so QuickTime plays the movie in its 32-bit helper
`QTKitServer`. The GL bundle refused every pbuffer of that helper: a 32-bit program's
pbuffer data has its size one word earlier than a 64-bit one's, and the bundle read width 0.
So the movie was never drawn and never ended.

**Now (fixed in 0.6.3, PR #423).** The bundle reads 32-bit pbuffers right. The movie plays
in real time: the helper decodes slower than that under emulation and drops frames, and the
game reaches its menu about 2.5 minutes after start.

**Still seen now and then: a QuickTime timing race.** Some starts still stop a few seconds into
the movie. QuickTime 7 in `QTKitServer` stops its media pipeline: no video decoding, the
sound chain running on silence. The game keeps waiting for the movie to end.
- How often varies: 8 of 14 starts early in one boot, none of 23 later in the same boot.
- Anything that changes timing changes it: the second GL thread on or off, tracing.
- With our GL driver out of the game (Apple's software renderer), 3 of 3 starts reached the
  menu.
- No fault in our drivers was found; where QuickTime decides to stop is not known.
- Quitting the game and starting it again gets past it.

**Workaround** (for the race, or to skip the intro). Keep the original and put a 1-second clip of it in its place, made on the Mac
with ffmpeg (Homebrew):

```
cd "Real Racing 2.app/Contents/Resources"
mv intro.mp4 intro-original.mp4
ffmpeg -i intro-original.mp4 -t 1 -c:v libx264 -profile:v main -pix_fmt yuv420p -c:a aac -b:a 128k -movflags +faststart intro.mp4
```

Without any `intro.mp4` the game crashes at start. Escape or a click doesn't skip the movie.

**Sound.** Recorded with QEMU's `wav` audio backend and our virtio-sound driver (Sound in
[install.md](install.md)): 166 s of menu music had no gaps. The intro's sound comes in bursts
with seconds of silence between them while QuickTime waits for the decoder. The same happens
with Apple's software renderer. When the menu music starts while the game is still loading,
there are short silent holes: 6 holes of 66 to 469 ms in 2.5 s (another run: 8 of 17 to
350 ms).
The stutter reported in #342 was with UTM's USB audio device and Core Audio, which this check doesn't
cover.

## KI-22: A busy host can panic the guest ("TLB invalidation IPI timeout", "Unresponsive processor")

GitHub issue: [#440](https://github.com/mizaimao/moose-ripple/issues/440). Found on 2026-12-07, after earlier panics of the same kind on
2026-11-27 and 2026-12-04.

**Symptom.** On a host with a slower GPU (an Intel Iris Xe laptop, Fedora's QEMU), Cinebench
R11.5's OpenGL test panicked the guest within about a minute of starting: `TLB invalidation IPI
timeout: CPU(s) failed to respond to interrupts` or `Unresponsive processor`. The backtrace names
whatever the panicking processor happened to run (our kext once, Apple's USB driver once), so it
does not point at the cause. The guest looks hung: all its processors spin in
`mp_rendezvous_action` or `mp_kdp_wait`, and the panic report shows at the next boot.

**Cause.** QEMU runs virgl's commands on its main-loop thread, which holds QEMU's big lock and
waits on the host's GL driver while it works, for example while the host compiles a shader. A
virtual processor that needs QEMU in the meantime (most device access does) waits for that lock.
On the Iris Xe host, per-thread run times sampled every 20 ms showed virtual processors standing
still for 0.3 to 1.15 s while Cinebench set up its scene. 10.6.8 panics when another processor
takes longer than `LockTimeOut` to answer a TLB shootdown, 250 ms by default (xnu-1504.15.3,
`ml_init_lock_timeout`). It is the same limit as in KI-5, reached through the host instead of a
snapshot. The more virtual processors, the more often a stall lands in a shootdown: with 4 the
panic came 4 of 4 times, with 2 and with 1 none in 3 runs each.

**Fix.** The boot flag `slto_us=2000000` raises the limit to 2 s. With it the same host and
guest passed Cinebench 3 of 3 times with 4 processors (37 to 39 frames/s, reference match
99.38%), although the processors still stood still for up to 1.15 s. Since this release
`install.sh` sets it, keeping a larger value already there (KI-5 suggests 4000000 for live
snapshots; the value is held in 32 bits of nanoseconds, so about 4.29 s is the most).
`ripple-doctor.sh` warns when it is missing. `uninstall.sh` leaves it in place; it does no harm
without the driver. The only cost is that a real deadlock takes up to 2 s instead of 250 ms to
end in a panic.

**What remains.** The stalls themselves: frames take longer while the host compiles shaders,
and the guest's clock and sound can stall with them. The rig and gl39 hosts did not show the
panic, although rig VM 210 runs without `slto_us` (its flags on 2026-12-07: `-v npci=0x2000
ripple_gl=1 ripple_qe=1 ripple_hwcursor=1`; KI-5's 4000000 is no longer set there): their
host GPUs keep the stalls short enough. A Windows host through WSL2 (Mesa's Direct3D 12 driver,
GeForce RTX 4090) did: a guest without the flag panicked "Unresponsive processor" in Cinebench
on 2026-12-07, and with `slto_us=2000000` it did not panic again.

**`ioeventfd=on` makes it worse (2026-12-08).** With `ioeventfd=on` on the display device
(`-device virtio-vga-gl,ioeventfd=on`), Snow Leopard guests hung on two hosts: on the Proxmox
host (without `slto_us`) right after an OpenArena run ("TLB invalidation IPI timeout"), and on
the WSL2 host above during an OpenArena run even with `slto_us=2000000` ("Spinlock acquisition
timed out", the other processor in Apple's USB interrupt handler). The guest's clock showed steps of up to 0.7 s with
it on and under 0.1 s with it off. It did run Cinebench faster on the Proxmox host (41 to 47
frames/s against 38 to 39), but leave it off for Snow Leopard; the release's numbers were all
measured without it. The Windows guests use it without this problem.

## KI-23: The display could hang when a GL program quit (fixed after 0.6.3, not released yet)

GitHub issue: [#455](https://github.com/mizaimao/moose-ripple/issues/455). Found on 2026-12-08.

**Symptom.** Rarely, at the moment a GL program (OpenArena, Cinebench) opened or quit, the
picture stopped for good: WindowServer and the program stood in the kernel (state `U` in `ps`),
screenshots and `osascript` waited behind them, while ssh into the guest went on working. On the
gl39 host it came 3 times in 13 boots of OpenArena and Cinebench runs.

**Cause.** A lock-order deadlock in the kext. A program closing its GPU connection held the
accelerator's surface list lock and waited for one surface's lock, while WindowServer, locking a
new surface, held that surface's lock and waited for the surface list (to create the kernel's own
GPU context for its first screen copy). Kernel stacks read through QEMU's gdb stub showed both
threads.

**Fix.** One lock order for the whole kext, written where the locks are declared
(`RippleAccelerator.h`): the surface list is only a list, and nothing is called while it is held.
`tools/lock-stress` deadlocked 0.6.3 within about 11 s and runs clean on the fix; 50 boots of the
blocks that hung 0.6.3 were clean on the fix.

**Fixed after 0.6.3, not released: screenshots could turn black after two screen copies at once.** All screen
copies the kernel makes run in one host GPU context. Two copies at once can detach the screen's
buffer while the other copy's blit still names it; virglrenderer then reports `context error
reported ... "ripple-kernel" Illegal resource` and refuses that context from then on, so every
later screenshot of the boot is black. Seen with `tools/lock-stress` (four threads locking
surfaces), on 0.6.3 and before; not seen in normal use. The fix runs each copy with the kernel's
context held for the whole copy, and a buffer leaving the display waits for a copy under way before
it is destroyed. Tested on gl39 (2026-12-10): no QEMU error line in 44 OpenArena boots, the
regression set, or 5 minutes of `lock-stress`; screenshots stay whole. While the copy holds the
context, `lock-stress` closes fewer surfaces (152 in 5 minutes, not about 1,700). That load is
far beyond what programs do; a copy happens only at a new surface's first lock.

A test note: screenshots taken in a loop can stop for 30 s when Spotlight's `mds` crashes in the
guest (`screencapture` waits for it to tag the file). That is not the driver ([KI-25](#ki-25-screenshots-can-stop-for-30-s-when-spotlight-crashes-in-the-guest));
it was first taken for a side effect of this fix.

## KI-25: Screenshots can stop for 30 s when Spotlight crashes in the guest

Found on 2026-12-10, while testing KI-23. Not a driver fault.

**Symptom.** `screencapture` (or Cmd-Shift-3) sometimes takes about 30 s instead of a fraction of
a second. The picture it saves is whole. The rest of the guest, including a running game, carries
on normally. In a test loop taking one screenshot a second, a whole 11 s run then got 0 to 4
pictures instead of 9.

**Cause.** `screencapture` asks Spotlight's `mds` to tag the new file and waits for the answer.
When `mds` crashes at that moment (system.log: `FlatStore.c:712: failed assertion 'pageSize > 0'`,
then `Creating index for /`), the wait lasts about 30 s. Stacks taken during the wait show
`screencapture` in `MDItemSetAttributes` and no thread in the driver. On gl39 (2026-12-10) it
depended on the disk image, not the driver build: one image crashed `mds` in 2 of 11 boots, the
same image with the older driver in 1 of 12, a sibling image in 0 of 10, and every boot with a
crash was a boot with the slow screenshot.

Guess, not shown: on these images Spotlight's first index of the disk never finished (every boot
starts `Creating index for /` again), and an index cut off by a shutdown mid-build can leave
`mds` a store it crashes on.

**Workaround.** Turn Spotlight indexing off: `sudo mdutil -a -i off`. With it off, 44 boots had
no `mds` crash and no slow screenshot. Letting the first index finish once (leave the guest idle
until `mdutil -s /` no longer reports indexing) should also avoid it; that was not tested.
