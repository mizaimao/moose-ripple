# The Windows 9x display driver (2D stage)

`win9x/display/` is a display minidriver for Windows 95/98/ME: a 16-bit driver (`ripple9x.drv`)
that sets a mode on QEMU's card and lets Microsoft's DIB engine (part of Windows) draw. It is
step 2 of [plan.md](plan.md). For the 2D desktop QEMU's `virtio-vga` (and its standard VGA,
`-vga std`) is a VGA card with the Bochs/QEMU mode-setting registers (I/O ports 01CEh/01CFh)
and a linear frame buffer in its first PCI memory range, and that is all this page needs. 3D
goes through the mini-VDD's virtio-gpu side ([vxd-interface.md](vxd-interface.md)), the OpenGL
driver ([mesa.md](mesa.md)) and `rippledd.dll` ([directdraw.md](directdraw.md)).

## What works (Windows 98 SE in QEMU 10.0, `-device virtio-vga`, 2026-11-15)

- The desktop at 8, 16, 24 and 32 bits a pixel, 640x480 up to what the card's 8 MB hold
  (1600x1200 at 32 bits), including sizes Windows 98 never had, such as 1280x720.
- On virtio-vga with the matching mini-VDD, desktops that exceed the VGA aperture use a
  separate 16 MiB allocation of fixed system memory, obtained on the first such mode
  change. The DIB engine draws there and the GPU displays it. Win95 OSR2 and Win98 SE
  displayed 1920×1200 and 2560×1440 at 32 bits on nano. Win98 SE also restarted at
  1920×1200. DirectDraw enumerates these modes when the configured monitor supports
  their resolution. The VGA aperture stays available to DOS.
  See [Direct3D 7 device creation in wide modes](#direct3d-7-device-creation-in-wide-modes).
- 256 colours with Windows' palette manager (the Welcome window's gradient is right).
- Changing resolution and colour depth from Display Properties without a restart.
- A full-screen DOS session and back (Alt+Enter): the VDD (Windows' virtual display device)
  tells the driver, which sets its mode again and has Windows repaint.
- The pointer is drawn by the host on its cursor plane (#263, 2026-12-02): SetCursor hands its
  shape to the mini-VDD (`RVD_CURSOR_SHAPE`, ES:DI = the CURSORSHAPE), which sends it as a 64x64
  image, and MoveCursor's position goes out at once as one small request on virtio-gpu's cursor
  queue (`RVD_CURSOR_MOVE`). Before, the pointer was the DIB engine's software pointer, drawn
  into the frame buffer, so it moved only as often as the desktop was copied to the host (about
  27 a second in UTM, fewer under load: #344). Monochrome pointers only; a colour pointer, or a
  mini-VDD that doesn't answer "RVD3", leaves the pointer to the DIB engine as before. Pixels that
  turn the screen's colour over (the I-beam) are drawn black. The mini-VDD takes the pointer off
  the screen for a full-screen DOS session (not yet checked, nor the colour-pointer fallback).
  Checked on nano (the host's pointer image over VNC,
  no pointer in the frame buffer, moves arriving) and in UTM 5.0.8 (moves arriving, no pointer in
  the frame buffer; UTM's own picture leaves its cursor out, so the feel is Frank's to judge).
  The debug port says "r9x: the pointer is the host's" and "rvd: the pointer is on the host's
  cursor plane".

  The display driver also transfers the latest pointer position when ownership changes.
  On Win98 SE a 32×32 colour pointer with hotspot (3,7) at (659,358) originally
  appeared clipped at the screen origin. After the fix the host capture showed the whole
  pointer at (656,351), and hiding it removed its pixels. The monochrome cursor plane
  reported its requested (5,11) hotspot again after the transition (nano, 2026-12-06).
- A DOS session in a window, and installing a monitor, leave the screen alone: the mini-VDD
  (`win9x/minivdd/`, below) keeps the video BIOS off the card's mode-setting ports.

Not there yet: hardware drawing (everything is the DIB engine in software, which QEMU makes fast
enough for a desktop). DirectDraw and Direct3D: [directdraw.md](directdraw.md).

## Direct3D 7 device creation in wide modes

On Win98 SE on nano, fullscreen DirectDraw flips worked at both wide resolutions.
The Direct3D 7 HAL pixel tests passed at 1920×1200×32. At 2560×1440, getting the
attached back buffer and attaching a depth buffer both succeeded. Creating a HAL device
with no depth buffer returned `DDERR_INVALIDOBJECT` (`0x88760082`) on the front and
back buffers independently, at both 16 and 32 bits. The 16-bit desktop fits in the
8 MiB VGA aperture. A diagnostic build advertising a 4096×4096 texture limit
returned the same error (issue #264, December 6, 2026).

To locate the failure, keep the same Win98 guest, driver and wide-monitor profile for
both runs. Run `d3dtest 1920 1200 32 2` first and `d3dtest 2560 1440 32 2` second.
For each `IDirect3D7::CreateDevice` call, record its HRESULT and trace entry to the
driver's `ContextCreate` callback, its render-target arguments and `d->ddrval` on
every return. If only the passing call reaches the callback, follow the runtime's
validation of the render target before dispatch. If both reach it, compare the first
difference in the callback or, if both callbacks succeed, follow the runtime's return
path. See [the guest test](../../tools/win9x/d3dtest.c) and [the driver callback](../../win9x/ddraw/rippled3d.c).

## Restart and Shut Down ended in a blue screen (found and fixed 2026-11-16)

Restarting or shutting down Windows with this driver stopped at a text screen that looked like
noise: a blue-screen message ("A fatal exception 06 has occurred at C000:00008008"), unreadable
because the text font in video memory was gone, waiting for a key. Seen in QEMU 10.0 on the
build host and in Proxmox's QEMU on the GPU host. Windows' own VGA driver on QEMU's Cirrus card
restarts cleanly in the same VM.

**The fix (mini-VDD):** when the display driver is disabling, and before every later video BIOS
mode set in Windows' VM, the mini-VDD maps the card's VGA window (A0000h-BFFFFh) into that VM
(`_PhysIntoV86`). The BIOS's writes then go to the card without page faults, so the VDD's
oversized fill (step 2 below) never runs. Restart and Shut Down from the Start menu work (build
host, 2026-11-16).

What happened, found with QEMU's monitor and gdb stub:

1. At shutdown the driver's Disable calls the VDD (VDD_DRIVER_UNREGISTER). The VDD switches the
   system VM to text mode 3 with the video BIOS (INT 10h). Any later mode switch through the BIOS
   (the driver's own, or Windows' after Disable) does the same as below.
2. The BIOS clears the 32 KB text buffer at B800:0000. The first write page-faults into the VDD,
   whose page initialiser for text mode blank-fills (0720h) 16 pages, 64 KB, from B8000h through
   its ring-0 alias of physical memory from A0000h. The last 32 KB of that are C0000h-C7FFFh:
   the video BIOS's own code.
3. That write sticks because under KVM QEMU does not enforce the chipset's write protection of
   the BIOS shadow (its memory map shows the range read-only, but the KVM memory slot is
   writable). On real hardware it would be dropped.
4. The BIOS returns into the blanks (`20 07` is `and [bx],al`), runs through them to C8000h and
   meets font data at C8008h: invalid opcode, exception 6, in the system VM: blue screen.

Ruled out on the way: the order of the calls in Disable (now the DDK sample's), leaving out the
unregister call or the driver's own BIOS call, registering with EDX=-1 (no VGA in a window),
and putting the VGA memory-map registers back to text values first. Why the VDD grows plane 0
to 64 KB for our driver and not for the Cirrus one is still not known; the fix makes it moot.
The mini-VDD logs the VDD's calls and Windows' exit on QEMU's debug port. Note: `rundll32
shell32.dll,SHExitWindowsEx 2` does not restart (rundll32 passes a window handle as the flags);
it shuts down.

## Gamma ramps (2026-11-27)

A game's brightness slider, DirectDraw's gamma control and Quake III's overbright lighting all
set the display's gamma ramp with `SetDeviceGammaRamp`. On Windows 95/98/Me GDI passes that to the
16-bit display driver: an entry `DDIGammaRamp(device, set, ramp)` at ordinal 32, called when the
driver's capabilities have `C1_GAMMA_RAMP` (0x0020 in `dpCaps1`). The ramp is 256 words each of
red, green and blue. The driver had neither, so every request failed.

The card has no lookup table for a true-colour picture (QEMU applies the VGA palette to 8-bit
modes only), so the guest applies the ramp itself, in the two places a picture leaves it:

- `ripple9x.drv` keeps the ramp and sends it to the mini-VDD, an entry at a time through the
  display driver's message to the VDD, 8 bits a value.
- `ripplevd.vxd` applies it where it copies the desktop's picture to the host (`mirror_row`), and
  keeps it, with a counter of its changes, for the OpenGL driver (request `RVD_GAMMA`).
- `ripplegl.dll` copies every picture it presents into the shown image on the host. While a ramp
  other than the identity is in force that copy is a draw: a fragment shader looks each colour
  channel up in a 256 x 1 texture of the ramp. It runs in a context of its own, so none of the
  program's OpenGL state has to be saved. OpenGL programs and Direct3D's full-screen flips both
  present through this copy.

The capability is announced only when the mini-VDD answers that it takes ramps, so a display
driver beside an older VxD goes on refusing them. Not covered: 256-colour modes (the palette is
the program's there), and the desktop while the card still shows it from its VGA memory: the
ramp reaches it once the display has gone over to the GPU's image.

`win2k/tools/gammatest.c` sets and reads ramps and draws bars of known colours with OpenGL. The
shown picture cannot be read back inside the guest (the ramp comes after everything a program
can read), so the check is a capture on the host while the bars are up.

Checked that way on Windows 98 SE (Intel host, 2026-11-27):

- `SetDeviceGammaRamp` succeeds and `GetDeviceGammaRamp` returns the ramp that was set.
- A full-screen OpenGL window under a ramp that doubles every value: each of the 64 bars (16
  values of grey, red, green and blue) is shown at exactly twice its value, 255 at most.
- The desktop, once the display is on the GPU's image: its teal (00, 80, 80) is shown as
  (00, ff, ff) under that ramp and as itself again under the identity.
- DirectDraw puts the identity in force while a Direct3D program is full screen and the ramp
  from before back when it leaves, through the same entry.

One condition comes from how the OpenGL driver presents: it shows a full-screen window from
the GPU only while the mouse pointer is hidden, as games hide it (with the pointer showing, the
frames go through GDI into the card's memory, where the software pointer lives). The first
run of the test left the pointer on and saw no ramp; the test hides it now.

On Windows 95 OSR2.5 with DirectX 8.0a, a full-screen Direct3D 8 program cleared to RGB
`20 40 60` and set its own ramp. The host displayed `20 40 60` with the identity,
`40 80 c0` with the doubled ramp, and `20 40 60` after restoring the identity.
Quake III Arena's demo001 set the same three sampled ramp entries to twice their
identity values (clamped to 255) with one overbright bit. It left them at the
identity with zero overbright bits and restored the desktop ramp on exit.

The 0.6.2 driver omitted the full-screen gamma capability from Direct3D, so a game
checking capabilities could hide its brightness control even though the ramp worked.
The driver now reports primary-surface gamma to DirectDraw and full-screen gamma to
Direct3D in the same modes where the display driver accepts it.

## Files

| File | What |
|---|---|
| `display/enable.c` | Enable, ReEnable, Disable, modes, palette, ValidateMode, screen switches |
| `display/asm.asm` | library entry, the forwarders to the DIB engine, and what 16-bit C can't do: 32-bit port I/O, the VDD's register calls, DPMI, interrupt hooks |
| `display/r9x.h` | the driver interface's structures and constants, written out from the documentation |
| `display/ripple9x.def`, `.rc` | exports by ordinal; the resources Windows reads from a display driver (screen metrics, system colours, stock fonts) |
| `minivdd/ripplevd.asm`, `.def` | the mini-VDD: a VxD (32-bit kernel module) the VDD loads, which owns ports 01CEh and 01CFh |
| `minivdd/vgpu.c` | the virtio-gpu side, in C inside the same VxD (Visual C++ 6, no run-time library): finds the card, brings up the virtio transport and exchanges commands with the host |
| `inf/ripple9x.inf` | setup information: matches `PCI\VEN_1AF4&DEV_1050` and `PCI\VEN_1234&DEV_1111` |
| `build.sh` | builds on the Linux build host: `win9x/build.sh`, output in `build/win9x/` |

`TRACE=1 win9x/build.sh` builds a driver that writes one letter per driver call to QEMU's debug
port (0E9h): with `-debugcon file:debug.log` the log shows the last calls before a crash. The
driver always writes a few lines there (`r9x: ...`); nothing listens on a real PC.

## Install

One folder holds the driver: `ripple9x.inf`, `ripple9x.drv`, `ripplevd.vxd`, `rippledd.dll` (the
DirectDraw and Direct3D driver; these four `build.sh` makes, in `build/win9x/`) and `ripplegl.dll`
(the OpenGL driver, from `win9x/mesa/build.sh`).

- **A new install:** start the VM with QEMU's `virtio-vga` (or `virtio-vga-gl` for 3D).
  Windows finds the new PCI display adapter at start-up; give the wizard that folder. It
  copies `ripple9x.drv`, `ripplevd.vxd`, `rippledd.dll` and `ripplegl.dll`, registers the mini-VDD
  and the OpenGL driver, and asks for a restart.
  Checked 2026-11-15 on a Windows 98 SE install that had run on a Cirrus card, before
  `rippledd.dll` was in the INF: after the restart the desktop runs on our driver and OpenGL
  programs find `ripplegl.dll` (on a host without 3D, Mesa's software renderer).
  Where you write QEMU's arguments yourself, put `ioeventfd=on` on that device
  (`-device virtio-vga-gl,ioeventfd=on`): a notification then returns at once instead of waiting
  for QEMU, which leaves it off by default. Measured on Windows 98 with KVM: about 2% in
  3DMark03's CPU tests (262.2 to 267.5 and 41.6 to 42.3 fps, see "Trips to the host that only
  cost time"); on XP with the same device 15 to 21% (release 0.5.0). Not measured under emulation without KVM (UTM).
  With it the mini-VDD also stops waiting for each display update: 3DMark03 30,236 to 31,706 on
  the reference host (see "The display update is not waited for").
- **The guest's processor: Pentium II or newer** (QEMU's `-cpu pentium2`, `pentium3` or later).
  `ripplegl.dll` is built for the Pentium II; with QEMU's `-cpu pentium` (a P5) a Windows Me
  guest crashed at the first draw with a vertex program (2026-12-03).
- **Replacing another display driver:** Display Properties > Settings > Advanced > Adapter >
  Change > Have Disk, and the same folder.
- **UTM (macOS, x86 emulated):** display `virtio-vga-gl`, machine `pc` (i440fx), one CPU, and
  the CPU without its local APIC (`-cpu pentium3,apic=off` as a QEMU argument, or remove the
  `apic` flag in the CPU settings). With the APIC, UTM's emulated APIC keeps the PIC's timer
  interrupt from the CPU after Windows 98 restarts or shuts down (the APIC's LINT0 stays
  masked), and the BIOS waits for timer ticks forever; Windows 98 has no use for the APIC. Checked
  2026-11-16 in UTM 5.0.8: start-up in about 15 seconds, Restart, OpenGL, Direct3D and
  DirectDraw tests. Don't give the VM a QEMU `fat:` folder as a disk: UTM's sandbox refuses its
  writes, and Windows hangs at start-up.
- **QEMU in WSL2 on a Windows host:** checked 2026-11-16 with QEMU 8.2 and KVM, virgl on an
  NVIDIA RTX 4090 through Mesa's d3d12 driver: Restart, OpenGL, Direct3D and DirectDraw tests.
- **Updating ours:** the same way, with the new folder. Windows keeps a copy of the INF from the
  first install (in `C:\WINDOWS\INF\OTHER`) and uses that copy, not the new one, when the card
  turns up in another PCI slot (another VM setup). A copy from before 0.1.0.0 has no mini-VDD
  in it: the desktop then works without 3D, and DOS sessions and Restart misbehave.
- If Device Manager still lists the old card (with a warning sign), remove that entry: it
  can hold on to the VGA ports, and our adapter then reports "cannot find any free
  Input/Output Range" (Code 12).
- **Switch DMA on for the guest's hard disk.** Windows 95, 98 and Me leave it off for an IDE
  disk, and the guest then writes to its disk at about 0.7 MB a second (the host sees one
  sector at a time). That is felt as soon as a program needs more memory than the guest has
  and Windows starts paging, which a Direct3D 9 program on a guest of 256 MB does. In Device
  Manager open Disk drives, the disk's Properties, the Settings tab, tick DMA and restart
  Windows. Measured with 3DMark03 on a Windows 98 SE guest of 256 MB (2026-11-27,
  `directdraw.md`): the wait before its fourth game test goes from about 140 seconds to under
  20, and the timed result from 16781 to 25277.

Then pick a monitor type that allows the sizes you want (Advanced > Monitor): with
"(Unknown Monitor)" Display Properties offers 640x480 only (programs can still set any mode
the driver has).

### One package for Windows 95 OSR2.5, Windows 98 SE and Windows Me

Use the [Windows 9x 0.6.2 release](https://github.com/mizaimao/moose-ripple/releases/tag/win9x-v0.6.2)
for Windows 95 OSR2.5, Windows 98 Second Edition and Windows Me. The ISO and
ZIP contain one INF and the same four driver files for all three systems.
Select the **moose-ripple virtio-vga** model. The installer reports version
`0.6.2.0`. Since 0.6.0, Direct3D 8 and 9 are on by default
([directdraw.md](directdraw.md#direct3d-8-through-its-own-interface-stage-1-2026-11-26-on-by-default-since-060)
lists the registry values that turn them off). DirectDraw and Direct3D need DirectX 7 or later
in the guest (below); 9.0c (December 2006) is the last that installs on 98 SE and Me.

On 2026-12-04, the 0.6.2 release files were installed on a fresh Windows 98 SE disk on the
Core i7-1160G7 host (patched with patcher9x first, then the steps below). The four installed
files matched the disc; the GPU clear, gltest, ddtest, ddtest restore and d3dtest passed; with
DirectX 9.0c, all 125 Direct3D 9 hardware vertex processing cases, all 123 software vertex
processing cases and all 52 Direct3D 8 cases passed, and both Direct3D 7 devices passed the
pixel, fog, lighting and texture-stage checks. A build of the same sources also passed the
driver's checks on Windows Me (VM 104), where the Quake III demo and 3DMark 2001 SE ran to
the end and drew right, and on Windows 95 OSR2.5, where the Quake III demo ran to the end with
`+set net_noudp 1` (the VM had no network card; Quake III cannot start its own local game
without one).

On Windows 95 OSR2.5 with the published 0.6.2 driver, a DirectDraw game requesting
16-bit colour can fail just after Windows starts. Change the desktop resolution in
Display Properties, keeping the current colour depth, then switch back if desired.
On the Iris Xe test host with the published
0.6.2 files and DirectX 8.0a, changing from 640×480 to 800×600 and back at 32 bits
made 640×480 at 16 bits available to DirectDraw. `ddtest restore` then entered that mode,
lost and restored its surfaces, and flipped successfully. If you have built the test
utilities with `tools/win9x/build-tools.sh`, run `modeset reset` before starting the game.
It reapplies the current resolution and colour depth for this Windows session. On an
800×600×32 desktop, DirectDraw then enumerated 640×480 at 8, 16 and 32 bits and the
16-bit restore test passed. The same command at 640×480×32 let the first DirectDraw
program after startup enter 16-bit mode and restore its surfaces. Repeat the reset
after restarting Windows if needed.

The 16-bit display module in 0.6.2 declares Windows 3.10 in the NE executable
header's expected Windows version field. On the same Win95 guest, changing that
word alone to 4.00 let `ddtest restore` enter 16-bit mode on two fresh starts.
Putting the 0.6.2 file back brought back the failure. The build now sets this
field to 4.00 after binding resources. Windows 95 can then change colour depth
for the first DirectDraw program in the session.

On 2026-11-28, the 0.6.1 release files matched the disc on both a fresh Windows 98 SE
installation and an upgraded guest. With DirectX 9.0c, both passed all 125 Direct3D 9
hardware vertex processing cases, all 123 software vertex processing cases and all 51
Direct3D 8 cases. Both Direct3D 7 devices passed the pixel, fog, lighting and texture-stage
checks. On the upgraded guest, captures showed all eleven 3DMark03 scenes drawing.

Earlier checks for 0.6.0 on Windows 98 SE with DirectX 9.0c (2026-11-26):
- **Clean install** from the release ISO on a fresh 98 SE disk, following the steps below:
  the files matched the disc, and the GPU clear, `gltest`, `ddtest` (flips and restore),
  `d3dtest`, `d8pixels` (23/23) and `d9pixels` (48/49, the known vertex declaration) passed.
- **Upgrade** on the test VM: the same checks passed, and 3DMark 2001 SE ran every test with
  correct pictures.

Windows 95 OSR2.5 and Windows Me were not re-tested for 0.6.0; their OpenGL, DirectDraw and
Direct3D 7 paths are those of 0.2.0.

On a clean install, check Device Manager for the PCI bus before choosing **Have Disk**.
If the only display adapter is the generic VGA device and the PCI bus is missing, use
**Add New Hardware → System devices → PCI bus** and let Windows detect its devices.
Restart when prompted. Select the PCI display adapter with vendor ID `1AF4` and
device ID `1050`, install the driver from the CD root, then restart and select
16-bit or 32-bit colour in Display Properties.

Learnt in the 0.6.0 clean install (2026-11-26):
- **Fresh Windows 98 SE disk on the Intel host.** Windows took a few restarts to add the PCI
  bus's devices, and asked for its own CD for some of them; `C:\WIN98` had the files.
- **Windows protection error.** One boot stopped with a Windows protection error, the fault of
  Windows 98 on fast processors. Patching the disk with patcher9x fixed it; the rig's VM 230 has
  the patcher9x boot floppy for this.
- **Adapter conflict.** If Windows reports that the display adapter conflicts with another
  device, Device Manager still lists the adapter from before the VM's display changed (Cirrus
  Logic on that disk). Remove it and restart.
- **DirectX 7 or later.** With the DirectX 6.1 that Windows 98 SE ships, DirectDraw gets no video
  memory or flips from the HAL (ddtest in software, also with `D3D8` = `"0"`), while OpenGL works.
  Install DirectX 9.0c (December 2006) on 98 SE and Me. On Windows 95, use DirectX 7
  or DirectX 8.0a, the last runtime for that system.

On Windows 95, the bundled IE4 installation supplies `MSVCRT.DLL` for OpenGL.
Microsoft's DirectX 7 runtime also supplies that library and the Direct3D 7 and
DirectInput interfaces used by the game tests. Install it for those games and restart.

On OSR2.5, Quake III completed all 1,346 frames of `demo001` with the default
driver settings. The full Direct3D 7 test passed, including texture mipmap
selection and restoring pixels written by the CPU. Re-Volt loaded its Toys in
the Hood 1 track, continued rendering and exited cleanly when closed. These
tests used virgl with llvmpipe, the host software renderer. With
`RIPPLE_D3D_SCANOUT=1`, all 1,300 measured Direct3D frame flips stayed on
the host with zero frame readbacks to the guest. The displayed colours also
passed the pixel checks.

Windows 98 SE and Windows Me passed OpenGL and Direct3D 7 with the same driver
files on Intel UHD 630. Windows 98 SE passed DirectDraw surface restoration,
page flipping and Direct3D with host presentation both enabled and disabled.
Windows Me also passed surface restoration and completed two full Quake III
timedemos.

### No 3dfx Glide

The driver doesn't implement 3dfx Glide, and won't (decided 2026-11-26). Games whose only 3D
renderer is Glide, mostly from 1996 to 1998, run in software mode or not at all. Most games
that support Glide also have a Direct3D or OpenGL renderer, which the driver accelerates; pick
that one in the game's video options.

For a game that needs Glide on Windows, install a separate wrapper that translates Glide to
OpenGL, such as [OpenGlide](https://sourceforge.net/projects/openglide/), and it draws through
this driver's OpenGL. It is not bundled and none of its code is used here: OpenGlide is LGPL,
and this project stays MIT. DOS Glide games are out of reach of a Windows wrapper.

## The guest's clock under load (2026-12-01)

Windows 98 loses clock time while its processor stands blocked inside QEMU for longer than a
timer tick: a benchmark then reads too high (3DMark03's fill rate tests by 30 to 90% on a
headless Proxmox host, its game tests 2 to 4 by 2 to 4%) and a game runs slow by the same
share. A processor is blocked like that when it touches a device register that QEMU answers
in its main thread while that thread is busy drawing. Found with KVM's trace events on the
host (time between `kvm_exit` and `kvm_entry`, by port and address). Two such registers
mattered:

1. **The driver's own notification to the host.** A request sent while QEMU still worked on
   the one before did not come back from its notification write until QEMU was done: up to
   92 ms per display update in the single-texturing test, 83% of the guest's time. The
   mini-VDD now tells the host once per batch (a fence and the display update behind it go
   with one notification) and waits for answers inside the guest, where the ticks keep
   coming. In the same test the time blocked in the notification went from 83% to 0.0%.
2. **The USB controller.** Windows 98's driver for the UHCI controller reads its frame
   number register a few times a second, with or without a USB device, and each read stands
   still for as long as QEMU is drawing (up to 72 ms measured). No display driver can prevent
   that. **If the guest uses no USB device, switch the controller off:** Device Manager,
   Universal Serial Bus controllers, the host controller's Properties, "Disable in this
   hardware profile", restart. Or give the VM no USB controller where the host lets you.

3DMark03 3.1.3 on a headless Proxmox host (Core i9-9900K, UHD 630), guest clock against the
host's over each whole scene:

| | Game tests 1 / 2 / 3 / 4 | Single / multi texturing | All eleven scenes | 3DMarks shown | 3DMarks at the true clock |
|---|---|---|---:|---:|---:|
| Before | 0.997 / 0.956 / 0.965 / 0.978 | 0.702 / 1.000 | 0.974 | 29,703 | 28,807 |
| One notification per batch | 1.000 / 0.976 / 0.981 / 0.989 | 0.760 / 0.991 | 0.984 | 29,162 | 28,699 |
| The same, VM without a USB controller | 1.000 / 1.000 / 1.000 / 0.999 | 1.000 / 1.000 | 1.000 | 28,676 | 28,668 |
| The same, controller disabled in Device Manager | 1.000 / 0.999 / 1.000 / 0.999 | 1.000 / 1.000 | 1.000 | 28,697 | 28,682 |

Time a benchmark only with the controller off, and check the clock anyway: the guest's
elapsed time for a scene against the host's (the once-a-second `RFRAMES ms=` lines of
`rframes.exe` in the debug log, stamped with the host's clock).

## Trips to the host that only cost time (2026-12-01)

Every touch of one of the card's registers takes the guest's processor out to QEMU and back,
and stands there for as long as QEMU's main thread is busy. Stack samples of 3DMark03's second
CPU test on the Proxmox host (the guest stopped 600 times through QEMU's monitor, its
registers and stack read) found 42% of the samples in two such places in the mini-VDD: the
notification write, and the read of the card's interrupt state after each answer. What was
done about it:

- **A buffer's requests go to the host together.** The host learns of a new buffer by three
  requests and forgets a released one by two; each was sent and waited for alone. Now every
  creation and release is only noted (the program has its memory and handle at once), and the
  requests of a stretch go out as one train before the next call that needs the host to know:
  each in a free descriptor pair with memory of its own, one notification, one wait. A request
  the host refuses is reported in the log only.
- **The interrupt state is read a few times a second**, not after each answer. The card's
  interrupt line is switched off in its PCI command register, so nothing depends on that read.
- **A released buffer's memory is kept for the next buffer.** After the two changes above
  the same samples showed a tenth of the frame inside Windows' `_PageAllocate` and
  `_PageFree`: Mesa asks for about five new buffers of a megabyte a frame in that test and
  releases as many, and Windows 98 is slow to hand out fixed, zeroed pages. The mini-VDD now
  keeps up to 16 MB of released buffer memory (pieces of up to 8 MB) and gives a new buffer
  the best-fitting piece of up to twice its size, zeroed again; the rest goes back to
  Windows when the last 3D context ends.
- **`ioeventfd=on` on the display device** (advice for the host, not a driver change):
  `-device virtio-vga-gl,...,ioeventfd=on` lets a notification return at once instead of
  waiting for QEMU's main thread. QEMU leaves it off for this device by default.

Each step moved less than the samples promised, because the time the guest no longer stands
in one place it partly stands in the next wait for the host. Same host, USB controller off,
one run each, guest clock 0.9997 to 0.9998:

| | CPU test 1, fps | CPU test 2, fps | CPU score | Wings of Fury, fps | 3DMarks |
|---|---:|---:|---:|---:|---:|
| Before | 262.2 | 41.6 | 2,351 | 489.6 | 29,680 |
| Before, with `ioeventfd=on` | 267.5 | 42.3 | 2,393 | 486.9 | 29,685 |
| Requests together, interrupt state read rarely | 271.1 | 43.1 | 2,432 | 492.9 | 29,807 |
| The same, with `ioeventfd=on` | 270.5 | 43.0 | 2,427 | 498.4 | 29,917 |
| Requests together, interrupt state read rarely, buffer memory kept | 270.1 | 45.4 | 2,490 | 493.8 | 29,774 |

In the samples the mini-VDD's share went from 42% to 16%, all of the rest in the notification
write; with `ioeventfd=on` that write returns at once, and the CPU tests still do not move:
what is left of their frame is the program, Microsoft's runtime and the wait for the host's
answer itself. The other three game tests keep that host's GPU 91 to 93% busy and do not move
either.

## The display update is not waited for (2026-12-03)

A full-screen program's image goes to the screen with a RESOURCE_FLUSH request (about 58 a
second on a host whose answers take more than 0.7 ms, see `gpu_period` in `vgpu.c`). The
mini-VDD used to wait for each answer, and in Wings of Fury that wait was 7.5 to 15% of the
guest's time (frame marks on the reference host, 1 December). Now the request goes into the
queue behind its renderer fence and the guest goes on; one update is out at a time, a flip that
comes meanwhile leaves its image pending until the answer is in, and the answer time still
chooses the period. A new scanout (SET_SCANOUT), and every update when no queue slot is free,
are still waited for.

The update needs `ioeventfd=on` on the display device. Without it a notification sent while
QEMU's main thread works stands inside QEMU until it is done, and Windows 98 loses the ticks of
that time: the first form of this change (1 December) and the queued update alone (3 December,
run `fvnw`) ran the guest clock at 0.41 to 0.46 of the host's in game tests 2 to 4 and 0.11 in
the single-texture fill rate test, so 3DMark's figures were false. The guest cannot ask for
ioeventfd, so the mini-VDD times its notifications with the processor's time-stamp counter
while an update is out (calibrated against Windows' clock at the desktop): after three that
take a millisecond or more within five seconds of each other it waits for updates again until
the next start, and says so in the debug log ("notifications stand while the host works").
On the reference host without ioeventfd that happened 20 seconds after start-up and the run
equals the waited driver; with ioeventfd it never happened.

Reference host (rig alone, USB controller off, one run each, skips 0, the 3DMark03 Details
figures):

| | Wings | Proxycon | Troll's Lair | Mother Nature | 3DMarks | CPU test 1 | CPU test 2 | CPU score |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| GeForce 9600 GT (XP) | 974.0 | 290.6 | 194.9 | 163.1 | 33,348 | 462.7 | 101.4 | 4,917 |
| Waited (windows head 8d26483), no ioeventfd | 526.8 | 231.4 | 194.3 | 221.6 | 30,134 | 278.0 | 45.5 | 2,529 |
| This change, no ioeventfd (waits again) | 527.4 | 231.3 | 193.9 | 220.7 | 30,083 | 278.3 | 45.8 | 2,539 |
| Waited (windows head 8d26483), `ioeventfd=on` | 529.1 | 232.5 | 194.9 | 222.0 | 30,236 | 279.6 | 45.3 | 2,530 |
| This change, `ioeventfd=on` | 565.8 | 242.3 | 205.0 | 231.4 | 31,706 | 297.9 | 47.6 | 2,680 |

By the host's clock (flips a host second in the middle of each test, `ioeventfd=on`) Wings
gained 8.0%, game tests 2 to 4 3.6 to 4.8%, CPU test 1 7.0%, CPU test 2 nothing. In game
tests 2 to 4 the guest clock ran 0.990 to 0.994 of the host's with the change (0.997 to 1.000
before), so their Details figures are about 1% high there. An earlier build without the
notification timing gave the same with `ioeventfd=on` (31,717).

## Clock calls without the timer chip (2026-12-03)

Every `timeGetTime` in a Windows 98 program ends in VTD's `VTD_Update_System_Clock` (service 1,
through VTDAPI), which reads the timer chip (`out 43h`, two `in 40h`, three trips to QEMU) and
moves Windows' millisecond clock on from its own base. 3DMark03 calls it about 105,000 times a
second in Wings of Fury (some 200 a frame), 13.6% of the guest processor on the reference host
(KVM exit trace, 3 December). The mini-VDD hooks the service (`RippleVD_ClockHook` in
`ripplevd.asm`, locked code) and returns at once when it is called within an eighth of a
millisecond (`clock_skip_cycles`, time-stamp counter cycles, set at the calibration of the
section above) of the last call that went through. VTD counts from its base, so no time is
lost; the clock can lag by at most that eighth. Until calibration nothing is skipped. The
debug log says how many calls were answered, every 30 seconds at most ("clock calls answered
without the timer chip"): 39.3 million in one 3DMark03 run.

Reference host, `ioeventfd=on`, one run each, skips 0, 3DMark03 Details figures; the line
above it is the display update change alone:

| | Wings | Proxycon | Troll's Lair | Mother Nature | 3DMarks | CPU test 1 | CPU test 2 | CPU score |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| GeForce 9600 GT (XP) | 974.0 | 290.6 | 194.9 | 163.1 | 33,348 | 462.7 | 101.4 | 4,917 |
| Display update not waited for | 565.8 | 242.3 | 205.0 | 231.4 | 31,706 | 297.9 | 47.6 | 2,680 |
| And clock calls without the timer chip | 627.7 | 242.2 | 205.2 | 231.7 | 32,170 | 340.1 | 47.8 | 2,878 |

By the host's clock (flips a host second in the middle of each test) Wings gained 17.4%
(514.8 to 604.1), CPU test 1 9.4%, single-texture fill rate 3.9%, the other tests -0.9 to +1.2%; the guest clock ran 0.992 to
1.000 of the host's in every test, so the Details figures are not raised by a slow clock.

## Things learnt the hard way

- **A selector for the frame buffer:** `AllocSelector(0)` gives an empty descriptor that can't
  be used for anything. The driver copies its own data segment's descriptor (`AllocSelector(DS)`)
  and then sets base and limit; the base comes from DPMI function 0800h (map physical memory).
- **The DIB engine answers in EAX.** `CreateDIBPDevice` returns the screen's size in bytes in
  EAX, not in DX:AX: a 1024x768x32 screen is 300000h bytes, a zero low word, which 16-bit C
  takes for failure. The call goes through a small assembly wrapper.
- **`ValidateMode` must answer in all of EAX.** Display Properties calls it for every mode in the
  registry, and reads more than AX: with a C function (which leaves the upper half of EAX as it
  was) only 640x480 was offered. The export is an assembly wrapper that zero-extends the answer.
- **`RefreshRate` in the INF.** Without `HKR,DEFAULT,RefreshRate,,-1` the VDD reports the
  monitor information as "disabled by the user".
- **Screen switches:** the driver hooks int 2Fh for functions 4001h (the screen goes to someone
  else: stop drawing) and 4002h (it is back: set the mode, repaint through USER's entry 275).
  The VDD also calls the function registered with `VDD_DRIVER_REGISTER` to have the mode set.
- **The video BIOS turns our mode off behind our back.** QEMU's VGA BIOS writes the Bochs
  mode-setting ports on every mode set. Windows' VDD traps the standard VGA ports of DOS
  sessions but knows nothing of ports 01CEh/01CFh, so a DOS session *in a window* (its BIOS sets
  text mode when it starts) switches the real card to text mode, and so does a BIOS call Windows
  makes when a monitor is installed. The mini-VDD takes the two ports over: the VM that has the
  screen reaches the card (the display driver in protected mode, or a full-screen DOS session),
  everything else writes to a private copy of the registers. While the VDD itself switches the
  screen to or from a DOS session (it asks the BIOS for the mode) nothing is held back. The
  display driver tells the mini-VDD when its mode is set (`VDD_REGISTER_DISPLAY_DRIVER_INFO`).
- **The card only decodes 16-bit accesses** to those ports, so the trap handles word I/O itself
  instead of letting VMM split it into bytes.

## Test VM notes

The test disk is a copy of a Windows 98 SE install made for another card. Two things in it had
nothing to do with our driver and cost time:

- Its "Plug and Play BIOS" device had failed, so Windows saw no PCI devices at all and the
  display adapter was a leftover entry. Changing that device's driver to "PCI bus" (Device
  Manager > Update Driver > show all hardware > Standard system devices) made Windows find the
  PCI devices, the virtio-vga among them, which then matched our INF by its PCI ID. (Without
  that, installing the adapter by hand from the Add New Hardware list leaves it "not
  configured properly".) The test disk keeps a snapshot from before any of this, so a new
  install can be tried again.
- Shutting down often hangs at the last screen (with any display driver). The test script resets
  the VM instead; `AutoScan=0` in `C:\MSDOS.SYS` keeps ScanDisk from running at every start.
- 3DMark03 keeps its registration in one registry value, `KeyCode` under
  `HKEY_LOCAL_MACHINE\Software\Futuremark\3DMark03`. Exported once from a registered guest into a
  `.reg` file (kept with the private keys, never in this repository), `regedit /s` on that file
  registers a fresh guest in seconds: without it the free edition has no Details window (the
  frame rate of each test), no choice of tests and no Image Quality tool. Checked 2026-11-27 on
  Windows 98 SE: free edition with the value removed, Professional Edition after the import.
- **Newer host processors (11th-generation Intel, AMD Zen 2 and later) under KVM:** an unpatched
  Windows 98 loses memory mappings there. It shows as Explorer ending with an illegal operation
  at start-up, or "The SHELL32.DLL file is linked to missing export", at random. The patcher9x
  boot floppy cures it (`patch9x -auto c:\windows\system`, which patches `VMM32.VXD` and
  `NDIS.VXD`). Seen 2026-11-27 on a Core i7-1160G7: the same disk that ran on a Core i9-9900K
  did not get to its desktop until it was patched.

`tools/win9x/vm.sh` runs the VM headless under plain QEMU on the build host: start, stop,
screenshots, keys, typed text, a folder shared as drive D:, COM1 and the debug port in files.
A line in the guest's `AUTOEXEC.BAT` copies `D:\RIPPLE9X.DRV` over the installed driver at every
start, so a new build is tested by restarting the VM.
The pointer actions (`vm.sh mouse`, `click`) need a PS/2 mouse driver in the guest, which this
test disk doesn't have yet; so far everything is driven with keys.
