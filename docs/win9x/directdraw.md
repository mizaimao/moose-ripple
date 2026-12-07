# DirectDraw on Windows 98

DirectDraw is the base Direct3D builds on (step 5 of [plan.md](plan.md)): games get their
surfaces, page flipping and the screen mode from it. A display driver offers DirectDraw a HAL
(hardware abstraction layer) in two halves: the 16-bit display driver answers DirectDraw's
escapes, and a 32-bit DLL holds the functions DirectDraw calls. Without a HAL DirectDraw uses
its own software emulation (the HEL) on the screen, which is how the driver ran until now.

## Files

| File | What |
|---|---|
| `win9x/display/ddraw16.c` | the escapes; the screen mode, modes list and video memory heap for DirectDraw; the 16-bit DestroyDriver |
| `win9x/display/rdd.h` | the block of memory both halves share, with DirectDraw's DDHALINFO and callback tables in it |
| `win9x/ddraw/rippledd.c`, `.def` | `rippledd.dll`: DriverInit, capabilities, Flip (moves the display start, QEMU's VBE Y offset), an emulated 60 Hz vertical blank, GetDriverInfo |
| `tools/win9x/ddtest.c` | a test program: what the HAL offers, a full-screen flipping chain, pixel and timing checks |

`rippledd.dll` is built with Visual C++ 6 against the Windows Me DDK's DirectDraw headers (not
in this repository); the build checks that `rdd.h`'s layout matches theirs. The display
driver's whole video memory is one tall virtual screen, so back buffers below the visible
part can be shown by moving the display start, down to line 12000, the most QEMU's VBE start
line takes; memory past that (640x480 at 8 bits, say) is a heap for surfaces never shown.

## How DirectDraw finds the HAL (seen in a Windows 98 SE guest)

`DDTRACE=1 win9x/build.sh` builds a driver that logs every escape on QEMU's debug port. When a
program starts DirectDraw, the escapes come in this order:

1. `QUERYESCSUPPORT` for `DCICOMMAND` (3075): the answer must be the HAL version, 0x100.
2. `DCICOMMAND`, sub-command 13 (`DDVERSIONINFO`), twice: the runtime's version. Not answered,
   as Windows 98's own sample driver doesn't.
3. Sub-command 11 (`DDGET32BITDRIVERNAME`): the DLL's name, its entry point (`DriverInit`) and
   a context, the 16:16 address of the shared block. DirectDraw loads the DLL and calls
   `DriverInit` with that context.
4. Sub-command 12 (`DDNEWCALLBACKFNS`): DDRAW16's `SetInfo`.
5. Sub-command 10 (`DDCREATEDRIVEROBJECT`): the driver fills in the mode and calls `SetInfo`.
6. DCI 1.0 commands (version 0x100, command 1): DirectDraw's primary surface. These belong to
   the DIB engine.

After every mode change the driver calls `SetInfo` again with "reset".

## State (2026-11-16)

DirectDraw uses the HAL. In Windows 98 SE on QEMU's virtio-vga, `ddtest` passes at 640x480
(8 and 32 bits), 800x600 (16 bits) and 1024x768 (32 bits): DirectDraw reports 4.5 MB of video
memory (what the screen leaves of the 8 MB) and page flipping, puts the back buffer in video
memory, a flip moves the display start to it and back, the screen shows the frame drawn last,
and 60 waits for the vertical blank take one second. Filling the whole back buffer and flipping
runs at 3,300 (1024x768x32) to 7,600 (640x480x32) frames a second.

One check failed once, on the first run after a restart: the screen showed white instead of
the last frame (the desktop repainting after the mode change, probably). Not seen again.

Not there yet: blits and colour fills in the driver (DirectDraw's own software does them, on
video memory).

## Direct3D 7 (2026-11-16)

`win9x/ddraw/rippled3d.c` adds a Direct3D 7 HAL to the same DLL. Direct3D hands the driver
command buffers (DrawPrimitives2): render states, texture stage states, clears and primitives
of transformed, lit vertices. The DLL plays them on OpenGL through Windows' `opengl32.dll`, so
on our OpenGL driver and the host GPU: each Direct3D context is an OpenGL context drawing into a
framebuffer object the size of the render target, and the picture is read back into the render
target's video memory at the end of a scene, or before the surface is locked or flipped.
Textures are uploaded when first used and again when they were written (through our Lock,
which DirectDraw's own blits use too, a texture blit, a changed contents stamp, or a read-back
of a render target that is also a texture); textures
in system memory without a stamp are taken again once a scene. A context keeps at most 512
OpenGL textures and deletes the one used longest ago. Fog is a texture unit of its own after
Direct3D's stages (a two-texel ramp looked up with the fog factor of each vertex), because the
host's virgl renderer can't translate OpenGL's fog varying.

Offered: the HAL device with hardware rasterization, 16- and 32-bit render targets, 16- and
32-bit z-buffers, textures in six RGB formats (32-bit with and without alpha, 565, 1555, X555 and
4444) up to 2048x2048 in video or system memory, two texture stages with the usual operations,
alpha blending and alpha test, fog (also with specular lighting), flat and Gouraud shading,
every primitive type, viewports smaller than the target (clipped with OpenGL's scissor: the HAL
reports a guard band, so Direct3D leaves that to the driver), render-target changes: each
target surface keeps its own picture on the GPU and each z-buffer its own depth (up to four of
each per context, by surface memory), so the flips of a chain, after which Direct3D names the
next back buffer as the target every frame, cost no copy; a target's memory is loaded only when
the program wrote it or the GPU has no picture of it yet.

Since 2026-11-17 also:
- **Mipmaps.** Every level of a mipmapped texture is uploaded (the levels hang off the top one
  in DirectDraw's attach list), with point or linear filtering between levels, the program's
  level-of-detail bias (`D3DTSS_MIPMAPLODBIAS`) and largest level (`D3DTSS_MAXMIPLEVEL`). A
  write to any level uploads the texture again; a texture blit copies every level the two
  textures have in common, with the rectangle scaled to each. Before, only the top level was
  used, so distant surfaces shimmered.
- **Colour keys.** With `D3DRENDERSTATE_COLORKEYENABLE` on, a texture that has a source colour
  key is uploaded as a 32-bit copy in which texels of the key's colour have alpha 0, and an
  alpha test leaves them out (unless the program tests alpha itself; then its own test does,
  as long as the texture's alpha reaches it).
- **Stencil.** A 32-bit z-buffer format with 8 stencil bits, and the stencil render states
  (every z-buffer already had a stencil part on the GPU).

3DMark 2000 now gets mipmapped textures and runs to the end. Six runs with the new driver on
2026-11-17 made 11161 to 11559 3D marks (11722 to 12189 with the old driver on 2026-11-16, a
different day on the host). The comparison reported first (old 11316 and 11183 against new
11265 and 11326) was the new driver all four times, because the test VM's startup file can't
read the CD that was meant to swap the drivers (see "Changing a driver in the test VM" below).

**Old against new on the same day** (2026-11-18, the swap checked by comparing the installed
files with the CD's before each run; the host's GPU at its default minimum clock after a host
restart and a sound card in the VM, so every number is lower than the ones above): the driver
before 2026-11-17 made 7812 and 7747 3D marks, the one from 2026-11-18 morning 5822 and 5788,
25% less. Since the Re-Volt fix (below) the HAL lets go of its context at the end of every call,
and Mesa flushed the context's commands to the host each time (synchronous, through the VxD),
many times a frame. Mesa patch 0011 lets go without a flush (release behaviour NONE, as
`GL_KHR_context_flush_control` has it): 7784, then 7478, 7461, 7413 and 7412 under `dbgrun`
(which costs a few percent). One run of six quit at the start of the benchmark without a
message and isn't explained; the five after it, under the debugger, ended normally (exit code 0).
gltest and d3dtest run at the same speed with and without the change (1840 and 574 frames/s on
that day's host).

**16-bit targets read back four times faster** (2026-11-18). With `RIPPLE_D3D_PROFILE` set, the
HAL times its read-backs: in 3DMark 2000's game scenes 7.0 ms of each 8.5 ms frame went into
reading the finished picture back from the GPU, and a 16-bit frame at 1024x768 took longer
(5.0 ms) than a 32-bit one twice its size (4.0 ms). Every target's colour buffer on the GPU was
RGBA8, so each read-back of a 565 target converted every pixel. A 565 target gets a 565 colour
buffer now: its read-back is a copy, 1.2 ms at 1024x768, and it reads destination alpha as 1,
as Direct3D does for a target without alpha. 3DMark 2000's game scenes take 4.2 ms a frame,
and its score went from 7784 to **14404 3D marks** the same day on the same host; gltest,
d3dtest (its pixel checks at 16 and 32 bits), pftest and threadtest pass.

Not yet: transform and lighting in the driver (Direct3D does it on the CPU), palettized
textures, state blocks recorded by the driver, colour-key ranges and alpha-blended colour keys.

`tools/win9x/d3dtest.c` checks it the way a game uses it: on Windows 98 SE with DirectX 7 in
Proxmox (virgl on the host's Intel UHD 630) every pixel check passes (clear, Gouraud triangle,
depth test, texture texels, blending), the screen shows the frame, and the scene runs at about
1,040 frames a second at 640x480x32 (each frame read back from the GPU and flipped).

It also checks indexed drawing and texture updates (32-bit, 565, 1555 and 4444 textures:
locked again, blitted from system memory, a texture in system memory rewritten), and since
2026-11-17 mipmaps (a 64x64 texture whose seven levels have seven colours, in video memory and
managed by DirectX: the level a quad's size picks, the bias, one level rewritten), colour keys
(32-bit and 565, key on and off) and stencil (replace, increment, equal). All pass at 640x480
in 32 and 16 bits.

Windows 98 gives a new process the id of one that has just ended; the DLL's data is shared by
all processes, so it tells processes apart by a number of its own kept in each process's
environment (the second run of a program failed before that).

### Full-screen GPU presentation

Since 2026-11-26 full-screen Direct3D games use the GPU display path by default on a host with
virgl. Set `RIPPLE_D3D_SCANOUT=0` before starting a game to use the VGA path instead (every
frame read back into the card's memory). Without virgl (Mesa's software renderer) the display
stays on VGA. Until then the GPU path was opt-in with `RIPPLE_D3D_SCANOUT=1`, which the
measurements below use. With a 16- or 32-bit flip chain, the HAL keeps the
finished colour buffer on the GPU. It reads a page back when DirectDraw needs its pixels, for
example when the game locks a surface to draw into it. Mesa converts the finished frame on
the GPU into a reusable display image. Full-screen OpenGL windows use the same path since
2026-11-26 ([mesa.md](mesa.md#full-screen-opengl-from-the-gpu-2026-11-26)), and OpenGL in a
smaller window is copied on the host into the desktop image
([mesa.md](mesa.md#opengl-in-a-window-from-the-gpu-2026-11-26)).

On Windows 98 SE with DirectX 7 and an Intel UHD 630, the same installed driver gave the
following results with the option off and on. All tests ran at 1024×768. Each timed
`d3dtest` loop ran for five seconds.

| Test | VGA | GPU scanout |
|---|---:|---:|
| 3DMark 2000 default benchmark, 16-bit | 14,381 | 21,319 |
| `d3dtest`, 16-bit | 787.4 frames/s | 2,980.2 frames/s |
| `d3dtest`, 32-bit | 243.4 frames/s | 3,913.0 frames/s |
| Guest read-backs per 100 flips in either timed loop | 100 | 0 |

The default 3DMark score improved by 48.2% with the GPU minimum clock at 350 MHz in both
runs. The previous release scored 14,404 under the same settings.

The first GPU trial notified QEMU after every flip and rendered only 240 frames/s at 16 bits.
Updating its VNC console can require a full-frame copy into host memory. The mini-VDD now
publishes the latest image at up to about 60 Hz. The two runs rendered 14,901 and 19,565
frames and each sent 294 display updates. A timer delivered the held frame after drawing
stopped.

Since 2026-12-01 how often a program's image goes to the screen depends on what an update
costs the host ([issue 353](https://github.com/mizaimao/moose-ripple/issues/353)). The
mini-VDD keeps a running mean of the time the host takes to answer one. Where the answer
comes at once (a host that shows the picture in a window: about 0.2 ms) the image goes on the
program's flip, at most every 8 ms (`GPU_FAST_MS`): twice in a 60 Hz refresh, so each refresh
finds a new picture while the program draws that fast. Where it does not (a host that reads
each picture back for a VNC console: 1 to 6 ms in 3DMark03's game tests) the period stays
17 ms, because every update takes that time from the program. A flip whose image had to wait
is shown with the first commands after its time has come, or by the timer.

Measured before the change (3DMark03, central seconds of each scene, host clock on every flip
and update): on a host with an SDL window on a 59.74 Hz screen the 17 ms timer gave 57.5 to
58.5 updates a second, and 33 to 90 refreshes per scene window showed the picture before.
After it: 0 to 10, at 108 to 123 updates a second, and frame rates 1 to 4% lower. Queueing
the update instead of waiting for it was tried and dropped: on the headless host the guest
then stood blocked inside QEMU at its next request, and its clock lost a quarter in the game
tests.

Since 2026-12-01 `RVD_SUBMIT` no longer keeps its caller until the host has done the
commands ([vxd-interface.md](vxd-interface.md)). Until then the guest's one processor stood
in the mini-VDD while the host decoded and drew each batch, and the host stood idle while the
guest built the next: the two never worked at the same time. Now the program builds its next
commands while the host draws the last ones. The idea is the XP driver's "send a frame's
draws ahead to an idle host"; what makes it safe here is that a buffer stays busy until the
fence behind the commands that named it has come back, so Mesa never rewrites memory that
commands still in the queue will read.

Since 2026-12-01 a list of transformed vertices that names less than half of its vertex
range is drawn from the vertices it names only (`gather`): each named vertex is copied once,
its position converted, and the draw gets new indices. Before, OpenGL's client arrays had Mesa
copy the whole range for every such draw; in 3DMark03's CPU tests the ranges of a frame's
draws hold about three times the vertices the draws use. Where a frame goes in CPU test 2 was
measured with a ladder (a trial HAL that answers draw calls at once, or does everything but
the GL draw calls): the runtime and benchmark alone 10.6 ms, the HAL 6.4 ms, the GL draw calls
and everything behind them 15.9 ms of a 32.9 ms frame, against the GeForce 9600 GT's 9.9 ms.

Since 2026-12-01 the mini-VDD does not make the guest wait when a buffer is made or released
while a submission is out ([vxd-interface.md](vxd-interface.md)). Mesa releases the buffers of
a batch and asks for new ones right after sending it; both calls stood until the host had
finished the batch (measured with the cycle counter in 3DMark03's second CPU test: 6.9 and
2.1 ms of a 41 ms frame on a host with a slow processor), so guest and host still took turns
in that scene. Delaying only the releases moved the wait to the creations and gained nothing;
both have to go.

#### Measuring frame pacing

`tools/pacing/` holds the method of issue 353 for this driver. Give the guest a second debug
console and timestamp its bytes on the host:

    mkfifo marks.fifo
    perl tools/pacing/stamp.pl < marks.fifo > run.marks &
    qemu ... -chardev pipe,id=marks,path=marks.fifo -device isa-debugcon,iobase=0xea,chardev=marks

The mini-VDD finds the port (it reads back as E9h) and writes `F` for every flip or present
that arrives, `U` for every display update it sends and `D` when the host has answered one.
Without the port it writes nothing. On a Linux host with QEMU's SDL window,
`LD_PRELOAD=swaplog.so RB_SWAPLOG=run.swaps` logs every picture QEMU hands to the screen.
`pacing.py run.marks --hz 59.74 --swaps run.swaps --3dmark03 run.stamped` prints one row per
3DMark03 scene (`run.stamped` is the guest's debug log with host times, for the scene
windows; `LABEL:START:END` gives any other window): median, 95th and 99th percentile frame
time, frames over twice the median and over 50 and 100 ms, the median change from one frame
time to the next, updates a second, flips never shown and refreshes that repeated a picture.
No screen captures during such a run.

Run `d3dtest 1024 768 16 5 present` (or use `32`) to capture the held frame and check CPU
access. Both paths passed the front-buffer read and partial CPU-write checks. The two 32-bit
captures matched at all 786,432 pixels. At 16 bits all 786,432 pixels matched when reduced
to RGB565. The two display paths expand those values to 8-bit channels slightly differently
(maximum difference of 7 red, 3 green and 7 blue on a 0–255 scale).
[Side-by-side host captures](img/direct3d-scanout.webp)

The process-exit test (`d3dtest 1280 720 32 2 present-exit`) left a nonzero CPU page
selected, displayed a GPU frame, and terminated while it still owned that frame. The GDI
desktop and Start menu were visible afterwards. Windowed OpenGL, `rvdtest stall` and
640×480×8 DirectDraw passed after the GPU game exited. Restarting DDHELP and running
DirectDraw again also passed the page-flip and pixel checks.

After the first GPU presentation, the mini-VDD also draws the standard full-screen DOS
colour text console from its VGA character cells and font. An 80×25 prompt accepted input
in full screen and after returning to a window with Alt+Enter. The 720×400 captures
matched the VGA reference in glyph and cursor position at every pixel. Text was grey
170 on the mirror and 168 on VGA.

Standard BIOS mode 13h (320×200, 256 colours) also works after GPU presentation.
On the Intel host, `DOS13.COM /K` displayed a frame, changed four palette entries
without touching video memory, then moved a white block without changing the palette.
All three 640×400 host captures matched fresh VGA at every pixel. At the native
resolution, the palette change affected 53,572 pixels and the block move affected
640. DOS read its palette entry back correctly and returned to the text prompt.
[Fresh VGA and GPU captures](img/dos-mode13.webp)

DOS writes its 8-bit indices in guest video memory. With virgl, the mini-VDD keeps
a 320×200 index texture and a 256-entry colour table on the host. A GPU shader
looks up each colour and doubles each pixel into a 640×400 display image. The first
upload sends 64,000 index bytes and a 1,024-byte table. Later samples send changed
indices or table entries. Holding a frame requires no upload or draw.

| Change in the DOS probe | Indexed GPU uploads on Intel | 2D fallback uploads |
|---|---:|---:|
| Change four palette entries, keep the image indices | 16 bytes | 1,024,000 bytes |
| Move a 20×16 white block | 6,264 bytes | 100,224 bytes |

The byte counts cover image and palette data sent by the guest. On the block move,
the old and new positions fit inside a 108×58 rectangle of 8-bit indices. The
fallback updates the corresponding 216×116 rectangle of 32-bit pixels. It also
handles hosts that cannot set up the indexed renderer. Both paths reproduced the
three test frames exactly. The five-second 1024×768×32 Direct3D scene reached
3,940.6 guest flips/s before the DOS change and 3,939.0 with the initial 50 ms
indexed driver. Every measured group of 100 flips in that run recorded zero GPU readbacks.
After DOS returned to Windows, DirectDraw surface restoration, ordinary DirectDraw
and Direct3D passed with GPU presentation both off and on.

To repeat the check, build the probe with `sh tools/win9x/build-tools.sh dos13`,
run a GPU-presented Direct3D scene, and start the probe from a full-screen DOS prompt.
Press Space to advance each frame. To test a palette write across Alt+Enter, run
`DOS13.COM /S`. Switch to a window at the first frame and press Space there. Switch
back to full screen and press Space to finish the colour. Repeat with `/S0` and
`/S2` to switch before red or after green. Windows can reset the hardware write
index during this transition. The driver restores the interrupted position before
the program writes its next component. For planar DOS graphics, custom strides or
display starts, use the default VGA path on a fresh boot.

On Apple silicon with UTM 5.0.8, the 50 ms and 14 ms drivers both passed
`DOS13.COM /K` and all three split palette writes after GPU presentation.
In each run the guest verified the unchanged indices after the palette update,
the block move and palette entry 3 (63, 32, 0). It returned to 80×25 text and
then to Windows.

A diagnostic driver read back the 640×400 GPU image selected for display after
the scanout and flush commands succeeded. All 17 readbacks across the four runs
matched the expected RGB values at every one of the 256,000 pixels, including
frames during full-screen reentry. The RGB hashes for the initial frame, the
palette change and the block move were `c3feaf35`, `51d0e925` and `f541a925`.
The palette change uploaded 16 palette bytes and the block move uploaded 6,264
index bytes. The UTM viewer itself was outside this pixel comparison.

#### Scrolling in Tyrian 2000 on the Intel host

Tyrian 2000's first recorded demo runs in standard chained mode 13h. With the
50 ms refresh delay, a projectile could occupy the same spot in three consecutive
host captures as the game continued to scroll. The driver now requests its next
refresh after 14 ms while the current DOS session has a valid indexed image
selected for display. The index texture and palette stay on the GPU.

| Display path | Image changes/s, two 8 s samples | Median gap | 95th-percentile gap |
|---|---:|---:|---:|
| Native VGA | 33.34 / 33.33 | 30 ms | 30 ms |
| Indexed GPU, 50 ms delay | 13.98 / 13.85 | 60 ms | 90 ms |
| Indexed GPU, 14 ms delay | 33.33 / 33.32 | 30 ms | 30 ms |

The guest ran `FILE0001 NOSOUND NOJOY` and entered its first attract demo
without input. Each run sampled the same 192×144 region of the 640×400 host
display. A local VNC client requested 120 samples/s and received about 33.3/s.
Every reply during gameplay contained a changed image on native VGA and with
the 14 ms delay. This measures the frames delivered to that client. To align the
three sequences below, the first crop in each row was matched byte for byte
before compression. Each subsequent column is the next reply, about 30 ms later.
[Six consecutive captures from each display path](img/tyrian-pacing.webp)

The five-second 1024×768×32 Direct3D takeover scene passed on the same two
driver builds at 3,921.6 and 3,942.0 guest flips/s, respectively. Every measured
group of 100 flips on each build recorded zero GPU readbacks. After Tyrian
exited, the 14 ms build matched native VGA at every pixel in the three DOS
probe frames, including the Alt+Enter switch during a palette write. The
DirectDraw restoration, DirectDraw and Direct3D tests then passed with GPU
presentation both off and on.

#### Re-Volt and Tomb Raider on the Intel host

Both demos ran at 640×480 in 16-bit colour on the same Windows 98 SE / DirectX 7 driver.
Each run recorded 30 seconds of driver flip counters. The figures below use only complete
100-flip groups inside that interval. They measure how quickly the game submits frames.
The host console updates at up to about 60 Hz.

| Scene | Guest frames/s, VGA → GPU | GPU-to-guest reads per 100 flips, VGA → GPU | Time reading per flip, VGA → GPU |
|---|---:|---:|---:|
| Re-Volt Demo, single race | 564.6 → 1,038.4 | 100 → 0 | 1.331 ms → 0 |
| Tomb Raider: The Last Revelation, title flyby | 30.0 → 30.0 | 100 → 0 | 1.384 ms → 0 |

Re-Volt restarted the same single race in each run. Four seconds after the restart,
the accelerator was held for eight seconds, then released. GPU presentation handled all
31,000 measured flips. VGA read back all 16,800. Render throughput rose 84% in this pair
of runs. Both captures show the track, cars and dashboard at the start line. The game placed
the player fourth in one grid and third in the other, so these images are a visual comparison.
[Re-Volt starting grids](img/revolt-scanout.webp)

Tomb Raider's flyby kept its 30 frames/s pace on both paths. Five corresponding camera
positions, including the title and menu, matched at every one of the 307,200 pixels in
RGB565. Each path recorded 800 measured flips.
[Tomb Raider title flyby](img/tr4-scanout.webp)

Alt+Tab exposed a fullscreen restoration failure in the driver from #80 on both paths. Re-Volt reported
`DDERR_OUTOFMEMORY` when returning to the race. Tomb Raider returned to a black game
window and stopped submitting frames. Alt+F4 exited Tomb Raider with code 0 and restored
the desktop. A separate DirectDraw 4 test reproduced Re-Volt's failure on the default path
after Windows had already restored the game mode and granted exclusive access again.
[DirectDraw restoration report](https://github.com/mizaimao/moose-ripple/issues/82)

#### Restoring a game after Alt+Tab

DirectDraw 7 calls the HAL's `CreateSurface` entry when restoring a lost flip chain on a
driver that offers `CreateSurfaceEx`. Ripple previously supplied only `CanCreateSurface`
for ordinary surface creation. A 32-bit `CreateSurface` entry now returns
`DDHAL_DRIVER_NOTHANDLED` so DirectDraw can use its existing allocator for the primary
surface and its attached back buffer.

Run `ddtest restore` from a desktop mode other than 640×480×16. It enters that game mode,
flips once, lets a second process take focus, and checks that both surfaces become lost.
After regaining exclusive access, it restores the primary and flips again. The same test
returned `0x8007000e` on the previous driver. With the fix, both restore and the next flip
returned `DD_OK`. The ordinary `ddtest` and `d3dtest` checks also passed with GPU scanout
off and on.

Tomb Raider resumed its flyby at 30 frames/s with either setting. Re-Volt resumed its
race, accepted the restart and accelerator controls, and returned to the 1280×720 desktop
on exit. After the focus switch, a 30-second race sample gave 428.1 frames/s on a fresh
VGA boot and 737.7 with GPU scanout. All 22,000 measured GPU flips avoided a read-back.
The default 3DMark 2000 benchmark scored 21,442 with the fix and GPU scanout enabled,
compared with 21,319 and 21,362 in the earlier GPU runs.
[Both games after returning from the desktop](img/alt-tab-restore.webp)

#### VGA flips after GPU presentation

After the first GPU presentation in a Windows session, the host display stays on virtio.
A game using VGA can still change the display-start register, but the VxD also has to
show that page on the host. Previously it scanned the page on every flip and uploaded
every changed frame. Re-Volt reached only 69.7 frames/s in that case.

The HAL now identifies an ordinary DirectDraw flip separately from a request to return
the screen to GDI. Every flip selects its VGA page immediately. The VxD samples the
latest page at most once per 17 ms during a run of flips from the same process.
Its timer continues sampling when the game stops flipping, so a direct write to the
visible page can still reach the host. A new owner and a return to GDI take effect
immediately. Direct GPU presentation continues to keep eligible frames on the host.

On the Intel UHD 630, each run first used GPU presentation at 640×480, then turned it
off and ran the same five-second `d3dtest` scene at two resolutions. The rates measure
completed guest flips. The paced mirror sampled the latest VGA page and uploaded it
when the pixels changed.

| 16-bit mode | Synchronous mirror, guest flips/s | Paced mirror, guest flips/s | Paced stream flips | Mirror samples | Host uploads |
|---|---:|---:|---:|---:|---:|
| 640×480 | 80.2 | 497.6 | 2,489 | 297 | 296 |
| 1024×768 | 58.8 | 102.6 | 514 | 293 | 287 |

Each stream count includes one setup flip before the timed loop. At 1024×768, the
held reference frame matched the synchronous mirror at all 786,432 pixels, both in
the host's captured RGB values and in the guest's RGB565 format.

To exercise the last-frame case, run a GPU-presented Direct3D scene, then run
`ddtest mirror` with GPU scanout off in the same boot. The test issues three quick
flips between a red and a green page, then holds for seven seconds. On both drivers
all 307,200 captured pixels were green. The test then wrote directly to the front
buffer and held again without a flip. On both drivers precisely the upper-left
320×240 pixels turned blue, and the other 230,400 stayed green.
[Captured VGA pages after the final flip and front-buffer write](img/mixed-vga-mirror.webp)

With GPU presentation off after takeover, Re-Volt survived a switch to the desktop and
back on both drivers. In the same restarted, 30-second race its throughput rose from
73.0 to 139.6 guest flips/s. Every measured flip still read the application image back
to VGA. The improvement came from sampling fewer VGA pages for the host. In the earlier
fresh-boot VGA run the game reached 428.1 flips/s. Direct GPU presentation reached
737.7 flips/s after the focus switch and avoided the per-frame read-back.

The game exited to the 1280×720 desktop. The 80×25 DOS prompt displayed text typed in
full screen and accepted a new command after Alt+Enter returned it to a window.
On both fresh VGA and the mirror, the window omitted the output typed in full screen.
DirectDraw surface restoration, ordinary DirectDraw and the Direct3D rendering tests
all passed with GPU scanout both off and on. The final ordinary driver scored 21,705
in the default 3DMark 2000 benchmark with GPU presentation, compared with 21,442
before this change on the same Intel rig. At 1024×768×32 the GPU-presented scene
reached 3,942.6 guest frames/s. Its held image and the VGA mirror's held image each
matched the earlier VGA reference at all 786,432 RGB pixels.
Windowed OpenGL, recovery from a timed-out GPU request and 8-bit DirectDraw also
passed after the 32-bit scene.

A separate timing build measured the remaining cost of mirroring a 1024×768×16 page.
Over 5,057 ms it spent 438 ms converting pixels, 3,019 ms in the transfer call
including its fence wait, and 916 ms updating the display. The 288 uploads averaged
10.48 ms in the transfer call. At 640×480 that call averaged 9.88 ms. The longest
1024×768 refresh was 16 ms at the guest clock's observed 1 ms resolution.
[Follow-up on allowing flips during a fenced upload](https://github.com/mizaimao/moose-ripple/issues/85)

#### Letting a VGA game render during an upload

When the CPU mirror is already on screen, the mini-VDD can now submit one fenced
upload and return to the game. DirectDraw selects its next VGA page while the host
reads the previous sample. The mini-VDD holds that sample's backing until it receives
the matching completion. It then flushes the image if the same process and mode
still own the display. A timer handles the last upload when the flips stop.

The first frame from a new owner still goes to the display synchronously. A mode
change can allocate another image if one is still visible and the host still owns
the backing for a different, earlier upload. This lets Windows construct the new
image before switching to it and release the old backing when it is safe.

On Windows 98 SE with an Intel UHD 630 at its 350 MHz minimum clock, each pass ran
a GPU-presented scene, then two five-second VGA scenes. The older and newer drivers
used the same HAL and Mesa DLLs. Rates are completed guest flips per second.

| VGA mode after GPU takeover | Waited upload, two runs | One upload in flight, two runs |
|---|---:|---:|
| 640×480×16 | 482.0, 504.8 | 1,423.2, 1,450.8 |
| 1024×768×16 | 89.4, 97.8 | 534.0, 538.4 |

Both 1024×768 candidate streams submitted 293 asynchronous uploads. They flushed
292 and 293 of them respectively before ownership changed. A guest flip still
reads the application image back to VGA in this mode.

In the same Re-Volt race, the guest went from **124.4 to 383.2 flips/s**. Both
drivers read back once per flip. The average time spent in read-back fell from
6.93 to 1.98 ms per flip. The guest counters cover 3,600 and 11,400 flips
respectively, with the viewer recorder idle.

Two separately restarted drives measured what a VNC viewer actually received.
In an eight-second capture of the same moving 288×224 area, the older driver
delivered 258 changed frames (32.1/s) and the newer one delivered 260 (32.5/s).
The 95th-percentile gap between changed frames was 36.8 and 36.9 ms respectively.

The held 1024×768×16 scene matched in all 786,432 captured pixels. After the last
flip in `ddtest mirror`, the host showed a solid green page, then showed the blue
320×240 front-buffer write without another flip. All other pixels stayed green.
[Paired 1024×768 host captures](img/vga-upload-comparison.webp)

The `rvdtest async` regression holds a real upload in the driver, switches from
1024×768 to 640×480, then expires a second held upload and switches back. The first
build failed the return to 1024×768. The revised driver completed the return, ran
independent 3D commands during the timeout, received a fresh upload's matching reply
and restored the original desktop. The test forces the deadline in software.

At 1024×768×32 the direct GPU scene reached 3,957.2 guest frames/s with zero
timed-loop read-backs. The VGA fallback reached 174.2 frames/s with one read-back
per flip and displayed all 292 asynchronous uploads. Both held images matched the
earlier VGA reference in all 786,432 RGB pixels.

Re-Volt resumed its race after switching to the desktop and back. The full-screen
DOS prompt echoed typed input and accepted a new command on return to a window.
DirectDraw surface restoration, ordinary DirectDraw and Direct3D passed with GPU
presentation both off and on. Windowed OpenGL, 8-bit DirectDraw and 3D request
timeout recovery also passed.

The default 3DMark 2000 benchmark with GPU presentation scored 20,843 immediately
after the fault and mode-switch tests. A fresh-boot comparison scored 21,122 on
the previous driver and 21,437 on the new driver. Both sent about 81.1% of timed
flips directly to the GPU, recorded 233 read-backs in complete timing blocks and
sent zero CPU mirror uploads. This benchmark exercised direct GPU presentation.

#### Apple silicon UTM (2026-11-19)

Windows 98 SE ran the same four driver binaries as the Intel test in a disposable
UTM 5.0.8 guest with `virtio-vga-gl`. The guest compared each installed binary
with the test disc after restarting. The default VGA path, opt-in GPU presentation
and VGA fallback after GPU takeover ran on the same installed build.

After a fresh boot with the Mac running only the Windows 98 VM, six five-second
1024×768 scenes produced the following guest render rates. In both depths the
direct path presented all 100 flips in each complete timing block on the GPU
with zero read-backs. The two VGA paths performed one read-back per timed flip.

| Scene depth | Fresh VGA (flips/s) | Direct GPU (flips/s) | VGA after GPU takeover (flips/s) |
|---|---:|---:|---:|
| 16-bit | 180.8 | 1,983.0 | 103.8 |
| 32-bit | 216.8 | 1,932.0 | 100.0 |

In Re-Volt, the older installed driver reported `DDERR_OUTOFMEMORY` when restoring
the primary display after Alt+Tab. With the new driver the game returned to
640×480×16 and resumed rendering when its window regained focus. On the GPU run
a second Alt+Tab left the desktop active. The foreground helper returned focus to
Re-Volt, and the driver resumed GPU presentation. After returning to the game on
the VGA fallback, both guest VGA pages contained the live race and advancing HUD
clocks. On separate restarted drives the guest completed **65.8 flips/s** with GPU
presentation (1,800 flips, zero read-backs), and **41.5 flips/s** with the VGA
fallback (800 flips, 800 read-backs). These rates use complete 100-flip blocks.
[Re-Volt before and after the display restore fix](img/utm-revolt-restore.webp)

The DirectDraw test held a green front buffer, wrote a blue top-left quarter and
read the new pixels without a further flip. All 307,200 pixels in the sampled
guest VGA page were green before the write. Afterwards the top-left 76,800 were
blue and the remaining 230,400 stayed green. The asynchronous upload test recovered
from a forced deadline, received the next upload's reply, and restored the desktop.
The DOS text buffer contained the command typed in full screen and its echoed output.
After returning to windowed DOS, another typed command wrote its marker to serial.
In both color depths the two mipmap LOD-bias checks failed in all three display
paths. The guest's other pixel checks passed.

QEMU's virtual framebuffer capture showed the VGA reference before takeover.
After takeover it returned solid black for the GPU scene, the VGA fallback, the
desktop and DOS, even while the guest continued rendering. The eight-second Re-Volt
captures in both modes also contained only black frames. Those captures cannot
measure the rate of distinct frames in UTM's viewer. A separate eight-second
GPU race with QEMU's SPICE update trace enabled produced no new VM log records.
Full-screen GPU presentation remains opt-in pending a check of the UTM window.
[QEMU captures before and after GPU takeover](img/utm-qmp-scanout.webp)

#### Frames reaching the UTM window (2026-11-26)

UTM's own log (`Data/debug.log` in the VM's bundle, with debug logging on) has one
`gl draw` line for every picture QEMU hands its window, with a millisecond time stamp.
Counting them over the timed part of a test gives the rate of pictures the viewer received,
apart from the guest's own flip rate. Same UTM 5.0.8 guest and boot, the driver with GPU
presentation as the default; the VGA runs set `RIPPLE_D3D_SCANOUT=0`, and came first, before
anything had used the GPU path:

| Test | Path | Guest flips/s | Read-backs per flip | Pictures to the window/s | Gap median / 95th percentile |
|---|---|---:|---:|---:|---:|
| `d3dtest` 1024×768×16, 5 s | VGA | 190.0 | 1 | 30.6 | 33 / 34 ms |
| | GPU (default) | 1,993.0 | 0 | 58.8 | 17 / 18 ms |
| Re-Volt race, 8 s of throttle | VGA | about 33 | 1 | 28.3 | 33 / 42 ms |
| | GPU (default) | about 50 | 0 | 47.4 | 20 / 30 ms |

On the VGA path QEMU samples the card's memory on its own display timer, about every 30 ms.
On the GPU path the mini-VDD sends each new frame, at most one every 16.7 ms, so in Re-Volt
nearly every frame the game made reached the window. During the 10-second hold after the
scene, with an unchanged picture, no picture was sent. A live look at the UTM window on
2026-11-19 had found the same coloured test pattern on both paths, the desktop between
tests, and the front-buffer update without a flip.

After the first GPU frame of a session the desktop stays on the mini-VDD's copy of the card's
memory (see below). That copy has a cost when nothing moves: on an idle desktop QEMU used 10%
of a host core before the GPU scene and 31% after it, the mini-VDD comparing the whole
1280×720 screen every 32 ms. The cheaper copy described under "The desktop after GPU
presentation" brought that to 20%.

#### The desktop after GPU presentation

QEMU can't go back to showing the VGA memory once a virtio image was on screen, so after the
first GPU frame the mini-VDD shows the Windows desktop itself: every 32 ms it compares the
card's memory with its own 32-bit copy, and sends what changed to the host
(`desktop_refresh` in `win9x/minivdd/vgpu.c`). Until 2026-11-26 it compared every pixel each
time, uploaded the whole screen when anything had changed, and counted the next 32 ms from the
end of that work. In UTM a window being moved reached the viewer 17.8 times a second (median
gap 50 ms): not Windows 98's slow timer (the guest counted 30,017 ms over 30.06 real seconds
during the test), but 32 ms plus the comparison and the full-screen upload.

Now the comparison has a loop for each colour depth, an unchanged desktop is compared one
row in four (a different set each time, so every row is looked at within four samples, and a
difference anywhere makes it a full comparison), only the changed rows go to the host, and
the next sample is due 32 ms after the start of this one. Changes shorter than four rows can
show up to about 100 ms late; the pointer, a text caret and a line of text are taller.

Same UTM guest and procedure before and after (1280×720×32 desktop, a GPU-presented
`d3dtest` scene first, then `w98move`: a 320×240 window moved back and forth 40 pixels as fast
as it goes for 30 seconds):

| | Before | After |
|---|---:|---:|
| Pictures to the UTM window while the window moves, per second | 17.8 | 26.6 |
| Gap between them, median / 95th percentile | 50 / 94 ms | 35 / 69 ms |
| Window moves the program made in 30 s | 51,285 | 60,571 |
| QEMU's host CPU with the desktop idle (10% before any GPU frame) | 31% | 20% |

The picture, on the Intel host (VM 230, the same driver files, captures from QEMU's VNC server
because its screendump has no picture once a virtio image is shown): the 1280×720×32 desktop
shown through the copy after a GPU-presented program matched the desktop captured before any
GPU frame at all 921,600 pixels (the tray clock left out), and again after `w98move` had moved
its window 635,018 times and closed it. The default Direct3D scene took the GPU path with no
variable set and passed every pixel check, and its held frame looked as before.
[Desktop before and after the GPU frame, and the scene](img/desktop-copy-rig.webp)

### Flip chains larger than the card's memory (2026-11-26)

The card's VGA memory is 8 MB, and through 0.6.0 a flip chain had to fit in it: the screen's
page and every back buffer. In 32-bit colour that ends at 1152x864 with one back buffer
(1280x1024 takes 5 MB a page) and leaves no room for a second back buffer at 1024x768. Past it
DirectDraw quietly made the chain in its own system memory and emulated the flips, and Direct3D
refused to draw into such a chain: CreateDevice failed with `D3DERR_SURFACENOTINVIDMEM`
(887602eb). No Direct3D program started at 1280x960, 1280x1024 or 1600x1200 in 32 bits.

The system memory heap (see "More memory for surfaces" below) now takes a chain's back buffers
too, in DirectDraw's second pass over the heaps, after the card's memory has refused them
(`ddsCapsAlt` in `ddraw16.c`). A chain that fits the card stays there, as before. The card can't
show a page that lies in that heap, so Flip shows it another way:

- from the GPU, when Direct3D drew it. Full-screen GPU presentation (above) goes by surface,
  wherever its memory lies, and this is the usual case;
- otherwise through the mini-VDD: `RVD_DESKTOP` with `RVD_DESKTOP_HEAP` names a page counted
  from the heap's start. The mini-VDD mirrors it into its display image, the same way it shows
  the desktop after a GPU frame, follows later writes to it (a Lock of the shown page), and
  takes the display from VGA for it if it had not yet.

The DLL asks the mini-VDD which request flags it knows and only then lets the 16-bit driver
open the heap to back buffers, so an older mini-VDD keeps the old behaviour.

Checked on the Intel host (VM 230, Windows 98 SE, DirectX 9.0c, 256 MB, untimed) at
1280x1024 in 32 bits, 0.6.0 against this change:

| | 0.6.0 | Now |
|---|---|---|
| `ddtest 1280 1024 32`: the back buffer | system memory, flips emulated (925 a second) | video memory, the HAL's flips (1066 a second) |
| `d3dtest 1280 1024 32` | CreateDevice fails (887602eb) | every pixel check passes, 2570 frames a second, shown from the GPU |
| `ddtest mirror 1280 1024 32` (pages shown by the mini-VDD) | | the flipped page, then a write to the shown page, are on the screen (VNC captures) |
| `d3dtest 1280 1024 32` with `RIPPLE_D3D_SCANOUT=0` | CreateDevice fails | passes; each frame is read back into the heap page and shown by the mini-VDD (VNC capture) |
| 3DMark 2001 SE, Car Chase | does not start | runs with the right picture (VNC captures) |

At 1600x1200 in 32 bits (7.7 MB a page) `ddtest` and `d3dtest` pass the same way: 646 flips a
second through the mini-VDD, 1924 frames a second from the GPU. At 1024x768 in 32 bits, where a
chain with one back buffer fits the card, nothing changed: the display start moves between
lines 0 and 768 as before, `ddtest` and `d3dtest` pass, `d8pixels` 23 of 23, `d9pixels` 48 of 49
(the known vertex declaration).

**Two back buffers.** 3DMark 2001 SE's "Triple" frame buffer at 1024x768 in 32 bits needs 9 MB:
the second back buffer now comes from the heap, and the benchmark runs with the right picture
(loading screens and Car Chase, VNC captures). It first ran at half speed. With three pages
the runtime makes the page that was neither front nor back at the last flip the render target
every frame, the HAL took that for a target outside the chain and read every page back:
100 read-backs per 100 flips, 3.7 of a frame's 6.5 ms (`RIPPLE_D3D_PROFILE=1`, Car Chase low
detail, another guest busy on the host). A page of the screen's chain no longer ends the chain:
0 read-backs per 100 flips and about 3.5 ms a frame on the same scene. The same code
serves 16-bit chains with two back buffers, which always fitted the card.

Limits: the heap is 32 MB on a guest with 192 to 383 MB of memory and 16 MB below that, and
textures and z-buffers share it. At 1600x1200 in 32 bits a back buffer and a z-buffer take
15 MB of it. A frame shown by the mini-VDD is copied once more on its way (5 MB at
1280x1024), which only matters to programs that draw with DirectDraw alone at such sizes.

### 3DMark 2000 (2026-11-16)

3DMark 2000 1.1 runs its default benchmark to the end on Windows 98 SE in VM 230 (DirectX 7,
256 MB, virgl on the host's Intel UHD 630, guest CPU shown as a 3.6 GHz Pentium III), with the
game scenes, cockpit displays, fog and lighting as they should look: about **12000 3D marks**
at 1024x768, 16-bit colour and textures, 16-bit z, Direct3D's own transform and lighting
(11722 and 12189 with the driver as it is now, see the end of this section). The first
complete run, before the system memory heap below, made 1240. The table is from the build
before the review fixes (11816 3D marks); since then the high polygon count tests are about
20% faster.

| Test | Result (before the review fixes) | Before the heap |
|---|---|---|
| Game 1, helicopter: low, medium, high detail | 188.6, 159.9, 110.9 fps | 42.1, 18.7, 14.5 |
| Game 2, adventure: low, medium, high detail | 207.4, 174.4, 143.4 fps | 10.5, 9.0, 8.5 |
| Fill rate, single and multi-texturing | 881.0, 949.6 Mtexels/s | 858.2, 956.3 |
| High polygon count, 1, 4, 8 lights | 18305, 17674, 16924 Ktriangles/s | 18309, 17711, 17043 |
| Texture rendering speed, 8, 16, 32, 64 MB | 292.4, 273.8, 240.9, 198.4 fps | 59.8, 5.1, 2.1, 1.1 |
| Bump mapping, emboss 3, 2, 1 pass | 261.1, 281.0, 302.5 fps | 24.2, 24.2, 296.1 |
| Bump mapping, environment | not supported (not offered) | |
| CPU speed | 938 CPU 3D marks | 30 |

**More memory for surfaces.** The card's VGA memory is 8 MB (virtio-vga has no setting for
more); at 1024x768 with three buffers and a z-buffer about 3 MB were left for textures, and
DirectX 7's texture manager swapped textures through the same few surfaces many times a frame.
Now the mini-VDD gives the DirectDraw DLL one block of system memory (`RVD_HEAP`: 64 MB with
384 MB of RAM or more, 32 MB from 192 MB, else 16 MB), which the 16-bit driver offers as a second
heap for every surface that is never shown (textures, z-buffers, off-screen surfaces). Textures
and z-buffers go there first and use the card's memory only when it is full; the screen's
flipping chain stays in the card's memory, unless it is too large for it (see "Flip chains
larger than the card's memory" above). Direct3D draws on the GPU and reads back, so
nothing in that heap needs the card.

**A deadlock.** Two runs out of six stopped the whole system at 3DMark's start (all threads
waiting, CPU idle). Mesa's DLL hooked windows (SetWindowsHookEx, which needs Windows' 16-bit
lock) in DllMain for every new thread, under the loader's lock, while a thread inside a
DirectDraw call holds the 16-bit lock and may need the loader's: patch 0005 takes that out of
DllMain, and patch 0007 hooks a thread when one of its windows gets an OpenGL framebuffer
(without the hook, a destroyed window's framebuffer stayed and a new window with the same
handle was refused a pixel format). And the HAL no longer reads its process number from the
environment in DirectDraw calls (kernel32's lock): DllMain assigns it at process start.

The text on 3DMark's "Now testing" screens between tests (3DMark 99 and 2000 alike) was
missing until 2026-11-17: after a flip the HAL took Direct3D's back-buffer handle for the
surface on the screen, so the text went into one buffer and another was shown. The handle
lookup follows the flip now, and the screens show the test, settings, status and time left.

**After a review of the whole driver (2026-11-16).** Measured old and new build in turn on the
same host with nothing else running on its GPU: before the fixes 11831 and 11798 3D marks,
after them 11722 and 12189. The high polygon count tests are about 20% faster (22043, 21383,
19763 Ktriangles/s): indexed draws with more than 6144 indices were dropped before, each with a
line on the debug port. Another VM busy on the host's GPU costs a lot: one run beside a
benchmark in another VM made 8196.

### 3DMark 99 Max (2026-11-16)

Its default benchmark runs to the end in the same VM: **21969 3DMarks** and 193848 CPU 3DMarks
at 800x600, 16-bit colour, triple buffering (game 1, the race, about 235 fps).

### What the program draws itself

Games draw into the back buffer with the CPU between scenes (text with GDI, a locked
surface). The read-back at the end of the next scene copied the GPU's whole picture over that.
Now a write lock on the render target marks it, and before the next 3D draw the surface's
memory goes back into the GPU's picture (`glDrawPixels`); a clear of the whole target skips
the copy. d3dtest checks it (a square written between scenes survives the next scene).

Getting there took four fixes, each found with the driver's trace (`RIPPLE_D3D_TRACE`) or the
winsys log: Mesa's thread-data lock (an NT-only static initializer, patch 0004) crashed the
program when a thread ended; textures were re-created whenever DirectDraw kept no contents
stamp, until guest memory ran out and draws lost their index buffers; the texture manager's
thousands of short-lived surfaces each kept an OpenGL texture (the budget above); and OpenGL's
fog varying made the host's shaders fail.

## Games (2026-11-17)

Period demos on Windows 98 SE in the Proxmox VE test VM (DirectX 7, 256 MB, virgl on the host's
Intel UHD 630). Since 2026-11-18 the VM has a Sound Blaster 16 (QEMU `-audiodev none,id=snd0
-device sb16,audiodev=snd0`, sound going nowhere), which Windows 98's Add New Hardware finds
and installs from its own CD. To hear it, or to check that a program makes sound, give QEMU another
back end: `-audiodev wav,id=snd0,path=/tmp/sound.wav` records it (Windows 98 SE's welcome
screen music and its "tada" came out as 30 seconds of 44.1 kHz stereo, 2026-11-18). The demos and the CD image the test machines install
them from are kept with the build tools, not in this repository.

| Game | API | Result |
|---|---|---|
| Quake III Arena demo | OpenGL | works; timedemo about 485 frames/s at 640x480 |
| Unreal Tournament GOTY | OpenGL, Direct3D | works; 26 minutes of play without memory loss ([mesa.md](mesa.md)) |
| Half-Life: Uplink | OpenGL | works once OpenGL is chosen in its Video modes menu (it starts in software); `timerefresh` 1594 frames/s at 320x240 |
| Serious Sam: The First Encounter demo | OpenGL | works (intro, menu) |
| Expendable demo | Direct3D | works (attract mode: particles, explosions, rain) |
| Re-Volt demo | Direct3D | works since a fix the same day (below); menu and race |
| Tomb Raider: The Last Revelation demo | Direct3D | works since 2026-11-18 (title flyby, the demo level with its torch light); needs a sound card: without one it crashes in its own sound code |

On the two other test machines (2026-11-18), with the games copied over from the first VM's
disk: in UTM on an Apple-silicon Mac (x86 emulated, host renderer OpenGL ES through ANGLE)
Re-Volt and Serious Sam draw correctly, and d3dtest passes except for the mipmap level-of-detail
bias, which OpenGL ES doesn't have (ignored there; 455 frames/s). On the Windows host Hog over
ssh (KVM, host renderer llvmpipe, as ssh has no desktop session) d3dtest passes every check
(925 frames/s) and Re-Volt draws correctly.

**Re-Volt drew nothing from its race thread.** It makes its Direct3D device and sends its first
commands in one thread and draws in another. The HAL left its OpenGL context current in the
thread of the last call, and an OpenGL context is current in one thread at a time, so every
call from the drawing thread failed (`wglMakeCurrent`: ERROR_BUSY) and drew nothing; the game
also stopped reading the keyboard. Every call into the HAL now makes the context current and
lets go of it at its end (made current through Mesa itself since 2026-11-18, below). d3dtest:
1043 frames/s against 1044 before.

**Tomb Raider: The Last Revelation lost its OpenGL context to a closed handle.** It releases
its first DirectDraw object and makes another; the DirectDraw DLL closes its handle to the
VxD then, and the VxD ended every GPU context of the process at any close, also the one the
HAL's OpenGL context was using. The new device's buffers were never made (GL answered 0 x 0)
and its framebuffer stayed incomplete. The VxD counts the handles of each process now and
ends its contexts when the last one is closed. The game then got its device and crashed in
its sound code: the VM had no sound card, and the game uses its sound buffers without checking
that they were made.

**Tomb Raider: The Last Revelation then hung after a few hundred frames.** With a sound card it
drew its title screen and stopped, with the whole guest idle. `dbgrun` with `DBGRUN_DUMP` (below)
showed where: its drawing thread inside `wglMakeCurrent`, called by the HAL at the start of a
Direct3D call. Windows' `OPENGL32` checks the window's pixel format there, through GDI and
KERNEL32, which take locks of the whole system; the thread held Windows' 16-bit lock (DirectDraw
holds it during these calls), and a thread of another program waited for that lock. The HAL now
makes its context current through Mesa itself (`RippleMakeCurrent`, Mesa patch 0011): no
drawable (the HAL draws into framebuffer objects), no window, no device context, no OPENGL32.
The context is made with Mesa's `DrvCreateContext` and every OpenGL function comes from Mesa's
`DrvGetProcAddress`; OPENGL32 stays loaded only because GDI's pixel format calls look for it
when the context is made. The game then plays its title flyby and its demo level, and exits
cleanly. d3dtest: 1085 frames/s (1040 before); Re-Volt's race still draws.

## Direct3D 8 through its own interface (stage 1, 2026-11-26; on by default since 0.6.0)

The Direct3D 8 runtime drives a driver that only has the Direct3D 7 interface by translating
(it runs the vertex processing and sends Direct3D 7 commands), which is how Direct3D 8 programs
have run on this driver so far. Shaders need the Direct3D 8 interface itself: the same
GetDriverInfo2 requests and DrawPrimitives2 commands as on Windows 2000 (`win2k/d3d8ddi.h` is
shared). Stage 1 answers GetDriverInfo2 (D3DCAPS8 without shaders or hardware vertex
processing, the format list, the runtime's version) and draws from streams: SETVERTEXSHADER
with a vertex format, SETSTREAMSOURCE and its user-memory form, SETINDICES, DRAWPRIMITIVE,
DRAWPRIMITIVE2, DRAWINDEXEDPRIMITIVE and its second form, CLIPPEDTRIANGLEFAN and BUFFERBLT;
shader and patch commands are stepped over. At first it was offered only when the registry
value `HKLM\Software\moose-ripple`, `D3D8` was `"1"` (a `.reg` file on the test CD set it).

**On by default since 0.6.0** (2026-11-26): without a `D3D8` value the driver behaves as with
`"2"`. The values under that key are read when DirectDraw loads the HAL, so a change needs a
restart:

| Value | Meaning |
|---|---|
| `D3D8` = `"0"` | no Direct3D 8 interface: the runtime drives the HAL through Direct3D 7 and processes vertices itself (the behaviour before 0.6.0) |
| `D3D8` = `"1"` | the Direct3D 8 interface; the runtime processes vertices on the CPU |
| `D3D8` = `"2"` or no value | and vertex processing on the GPU (fixed function, vertex shaders), with vertex and index buffers in the driver's memory |
| `D3D8Buffers` = `"0"` | with `"2"`: buffers stay in the runtime's system memory (the path before 2026-11-26 13:00) |
| `D3D9` = `"0"` | with `"2"`: a DirectX 9 runtime stays on the Direct3D 8 interface (the behaviour before 2026-11-27; see "The Direct3D 9 driver interface") |
| `D3D7TnL` = `"0"` | with `"2"`: Direct3D 7 is not offered its T&L HAL device, and the runtime processes Direct3D 7's vertices on the guest's processor (the behaviour before 2026-11-27; see "Direct3D 7 with vertex processing on the GPU", also for a guest of 256 MB) |

Learnt on Windows 98 SE with DirectX 8.1 (UTM):

- **The runtime asks once per boot.** The first program that uses Direct3D 8 decides, for every
  program until the next restart, whether the driver has the Direct3D 8 interface; that is why
  the switch is in the registry and not in a program's environment.
- **Its surface records for buffers live only during CreateSurfaceEx.** The runtime's
  `DDRAWI_DDRAWSURFACE_LCL` for a vertex or index buffer is freed when the call returns and its
  memory is soon reused: the HAL read a "global" pointer of `00810800` from it at the first draw,
  faulted while DirectDraw held Windows' 16-bit lock, and Windows stopped answering (no crash
  dialog can show then). The HAL now copies each buffer's address and size into its own table
  when the runtime names it (`buffer_set`), and never looks at that record again.
- **A draw can start at any byte.** The runtime packs vertices of different formats into one
  buffer and gives DRAWPRIMITIVE2 a byte offset that need not be a whole vertex.
- **Texture records are just as short-lived.** For textures named in a session with a
  Direct3D 8 context, the HAL keeps its own copy of each level's records (`shadow_make`: the
  LCL, its MORE, the GBL with the GBL_MORE pointer just before it, and attach lists linking the
  levels) and the handle table points at the copy; the memory stays the runtime's. Writes
  still reach the texture by its memory address (Lock and texture blits mark it). Cube maps
  aren't offered yet and get no copy.

`d8pixels sw` (software vertex processing), Windows 98 SE with DirectX 8.1 in UTM: all 8 cases
pass through the new interface (clear, user memory, vertex buffer, strip, indexed, base vertex,
managed texture, untransformed vertices), in the first program of the boot and in a second one.
Through the Direct3D 7 translation (switch off) all 8 pass too, as before. `d3dtest`
(Direct3D 7) in the same boot with the switch on fails the same two checks as with the released
driver in UTM (mipmap level with LOD bias +1: level 3's colour where level 4's is expected), so
that one is the UTM host's and not this work's.

Seen twice and not explained, with the switch off (the released driver too): in two boots, a
second run of `d8pixels` loaded no driver code, made no OpenGL context and still passed its
pixel checks, so something else drew it. In a later boot it did not happen: three runs of a
small frame-rate test (`d8fps`, 169 to 185 frames a second in UTM) and then two runs of
`d8pixels` each reached the HAL. Not understood yet; watch for it.

### Pixel shaders 1.1 to 1.3 (stage 2, 2026-11-26)

With the Direct3D 8 interface on, the device reports pixel shader version 1.3. The HAL does not
write its own translator: the Windows 2000 driver's (`win2k/d3d8_ps.c`, built unchanged with
Visual C++ 6) turns a shader into Gallium TGSI text, and `win9x/ddraw/tgsi_arb.c` turns that
text, line by line, into an OpenGL ARB fragment program, which Mesa compiles for the host.
TGSI names become ARB ones (TEMP[n] is Tn, CONST[n] program.env[n], the translator's
immediates program.local, SAMP[n] texture unit n, the colours and coordinate sets
fragment.color and fragment.texcoord); what ARB lacks is spelled out (`|x|` through ABS, SSG
through two SLT, KILL_IF is KIL, scalar instructions take one component). Shaders are compiled
when the runtime creates them; constants c0..c7 go to program.env before a draw; with a shader
set, each stage's texture is bound on its unit and the stages' operations don't apply. The HAL
keeps eight texture stages: Direct3D 8 is offered four (the runtime sends stage states only
for the blend stages a device reports; Direct3D 9 gets eight, below), Direct3D 7 still two,
and fixed-function fog moved to the fifth OpenGL texture unit.

Fog after the shader: the HAL already gives each vertex Direct3D's fog factor f (from the
specular alpha for vertex fog, from the depth for table fog) as the coordinate 0.25 + 0.5 f of
the unit that does fixed-function fog. A shader gets a second program when a draw with fog
first needs it: the translator's linear fog from a vertex depth, reading that coordinate, with
start 0.75 and end 0.25, which gives back f.

`d8pixels sw`, Windows 98 SE with DirectX 8.1 in UTM: 23 of 23 pass (the 8 fixed-function
cases and 15 pixel shader cases: mov, texture, constants, modifiers, co-issue, cnd, cmp, dp3,
texcoord, texkill, two textures, fog from the specular alpha, table fog, lit, lit with fog).
A shader adding four textures (t0..t3, `d8tex4`) reads back the expected sum. `d3dtest`
(Direct3D 7) in the same boot fails only the two mipmap LOD-bias checks it fails in UTM with
the released driver. Not yet: the bump and matrix texture instructions of version 1 beyond
what d8pixels covers, vertex shaders.

### Direct3D 9 and pixel shader 2.0 (2026-11-26)

The Direct3D 9 runtime drives this HAL through the same Direct3D 8 interface, as on Windows
2000: it asks for the Direct3D 9 capabilities, gets no answer, and uses the Direct3D 8 ones. It
announces itself twice, as version 0x902 and then, before asking for those capabilities, as
0x802, so the HAL keeps the highest version it has been told. For a runtime of version 9 the
capabilities say pixel shader 2.0 and eight blend stages, and constants c0..c31 go to
program.env. A shader of model 2 has sixteen samplers: the driver keeps sixteen stage records
(a DirectX 9 runtime sends the textures and sampler states of all sixteen whatever the blend
stages' count) and binds the units from eight up once a program has put a texture there, as
many as OpenGL has texture image units. The fixed-function units and the texture coordinate
sets stay eight. Shader model 2 reads up
to eight texture coordinate sets, which would collide with the fixed-function fog unit, so under
a shader the fog values go in as OpenGL's fog coordinate (`fragment.fogcoord`) instead.
Fixed-function stages stay at four for Direct3D 8 and 9 (before the fog unit) and two for
Direct3D 7.

DirectX 9.0c from December 2006 is the last that installs on Windows 98 (download store:
`runtimes/dx9c-dec2006`; extract with `/Q /T:dir /C`, then `DXSETUP.EXE /silent`, then
restart). `d9pixels sw` on Windows 98 SE in UTM: 40 of 40 pass, the 24 fixed-function, version 1
and render-to-texture cases and all 10 shader model 2 cases (texture, arithmetic, texkill, pow,
rcp, rsq, nrm, dp2add, eight coordinate sets, blend). Untimed.

DXT textures (with the Direct3D 8 interface on): DirectDraw is given the FourCC codes DXT1 to DXT5
(the 16-bit driver points HALINFO at them, the DLL says how many), CreateSurface asks DirectDraw
for a block of the bytes a DXT surface's 4x4 blocks take (`DDHAL_PLEASEALLOC_BLOCKSIZE`; there
is no pitch to size it by), Lock offsets count in blocks, texture blits copy rows of blocks, and
the blocks go to the host as they are (`glCompressedTexImage2D`, DXT2 and DXT4 as DXT3 and DXT5).
On a host without S3TC (UTM) Mesa decodes them (see mesa.md). `d9pixels sw`: 43 of 43, the
three DXT cases (DXT1, DXT3 and DXT5 alpha) included.

Cube maps (with the Direct3D 8 interface on), sampled by pixel shaders as on Windows 2000: the
HAL's copy of a cube map's records holds all six faces with their levels, texture blits copy
every face, and a version 1 shader gets a program per set of stages holding cube maps (shader
model 2 declares its samplers). Two things the Windows 98 runtimes need besides D3DCAPS8: the
Direct3D 7-level texture caps must list cube maps, and DirectDraw must be told through
`GUID_DDMoreSurfaceCaps` that video memory takes them (`DDSCAPS2_CUBEMAP`); without either the
runtime keeps a managed cube map in system memory only and draws nothing from it. `d9pixels
sw`: 45 of 45, both cube cases (shader model 2 and version 1) included.

Volume textures likewise: each level a surface with its slices one after another, uploaded to
OpenGL's 3D target, copied by VOLUMEBLT box by box, and version 1 shader variants per set of
volume stages. CreateSurface asks DirectDraw for a block of the bytes a level's slices take
(rows tight), and once DirectDraw has allocated it, CreateSurfaceEx puts the slice pitch into the
field that held the block height: the Direct3D 9 runtime fills a managed volume through Lock and
reads its slice pitch there (`lSlicePitch` in DirectX 8 headers, `dwBlockSizeY` in the Me DDK).
With 1 left there, its slices landed a byte apart; changing it inside Lock froze Windows. Also
needed: the volume bit in the Direct3D 7-level texture caps and `DDSCAPS2_VOLUME` in
`GUID_DDMoreSurfaceCaps`. `d9pixels sw`: 47 of 47, both volume cases included; `d3dtest`
(Direct3D 7) unchanged.

DXT volumes: sized in rows of 4x4 blocks, slice after slice, and decoded by the HAL to 32-bit
texels at upload (OpenGL has no compressed 3D textures of this kind). `d9pixels` case
`ps1_volume_dxt1` passes on the rig.

Bump maps: V8U8 and Q8W8V8U8 textures, which the runtime describes as `DDPF_BUMPDUDV` with 16 and
32 bits, go to OpenGL as `RG8_SNORM` (blue swizzled to 1: Direct3D reads V8U8 as du, dv, 1, 1)
and `RGBA8_SNORM`. A version 1 shader with `texbem` or `texbeml` reads each stage's bump matrix
and luminance scale and offset from c8..c15 (the Windows 2000 translator's layout), loaded from
the stage states before each draw. 3DMark 2001 SE needs Q8W8V8U8 for Nature ("device does not
support bump normal maps" with V8U8 alone). `d9pixels`: 49 of 49 on the rig, `ps_texbem`
included.

### Direct3D 7 with vertex processing on the GPU (2026-11-27; `D3D7TnL` = `"0"` turns it off)

The vertex programs that process Direct3D 8 and 9 vertices on the GPU (next section) were
written from Direct3D 7's lighting equations, and the commands that carry transforms, lights,
the material and clip planes are Direct3D 7's own, so the driver already handled them for
every context. What was missing was only the offer. Unless `D3D7TnL` is `"0"` under
`HKLM\Software\moose-ripple` (and with `D3D8` = `"2"`, the default) the HAL reports
`D3DDEVCAPS_HWTRANSFORMANDLIGHT` with eight lights, texture coordinate generation, material
sources, vertex fog, directional and positional lights, the local viewer and six user clip
planes; the Direct3D 7 runtime then lists a "Direct3D T&L HAL" device next to the HAL device,
and a program that chooses it sends untransformed vertices. The HAL device is unchanged: the
runtime processes its vertices as before. The device was an option at first (`D3D7TnL` =
`"1"`), because it measured slower until its vertex buffers became buffer objects; the
measurements below are in the order they were made, and "On by default" at the end of this
section is where it stands now.

Checked on Windows 98 SE (Intel host) with the Windows 2000/XP side's Direct3D 7 tests, built
with Visual C++ 6 and the DirectX 7 SDK:

| Test | T&L HAL device | HAL device |
|---|---|---|
| `tlight` (lighting against Direct3D's equations) | 15 of 15 | uses Microsoft's RGB device instead |
| `tfog` | 7 of 7 | 7 of 7 |
| `tstage` | 9 of 9 | 9 of 9 |

3DMark 2000 chooses "D3D Hardware T&L" by itself once the device exists. Timed on the same
build, the host to itself (Intel UHD 630, 2026-11-27), its default benchmark at 1024x768 in 16
bits, once each way:

| 3DMark 2000 | vertices on the guest CPU (the default then) | T&L HAL device (an option then) |
|---|---:|---:|
| Score, 3D marks | 26890 | 24336 |
| Game 1, low / medium / high detail, fps | 451.8 / 325.2 / 178.6 | 444.9 / 316.9 / 170.4 |
| Game 2, low / medium / high detail, fps | 636.7 / 392.2 / 256.3 | 552.9 / 324.9 / 217.9 |
| High polygon count, 1 / 4 / 8 lights, thousand triangles a second | 39701 / 35783 / 33061 | 42273 / 42020 / 41349 |
| Texture rendering speed, 8 / 16 / 32 / 64 MB, fps | 2304.8 / 1764.0 / 1177.3 / 647.9 | 1844.3 / 1155.5 / 628.6 / 0.0 |
| Bump mapping (emboss), 3 / 2 / 1 pass, fps | 1362.6 / 1717.5 / 2566.7 | 1074.6 / 2112.1 / 2595.5 |
| Fill rate, single / multi texturing, million texels a second | 3805.4 / 7002.9 | 3794.2 / 6971.1 |

How the two runs were checked: the screen was captured every five seconds through each, the
pages the driver flipped to were counted once a second, and its skip counts read (they stayed at
zero). In the first run every capture during the tests differs from the one before and none
shows an earlier picture again. In the second the same holds up to the 64 MB texture test: its
loading screen stands unchanged for 25 seconds, then one picture of the test for 15, and the
driver flipped no page in that time, which is the program's 0.0 fps. The flip rate follows the
program's own frame rates test by test (Game 2 at low detail: 636.7 and 552.9 fps reported,
450 to 720 and 440 to 610 pages a second flipped in those seconds).

So on this host the GPU wins where the lights cost most (the high polygon tests, up to 25
percent with eight lights) and loses everywhere draws are many and small: the game scenes by 2
to 17 percent, the texture tests by 20 to 47 percent. The guest's processor is a fast one and
the program's own vertex code is cheap on it, while every draw through the vertex programs costs
this driver more than a draw of finished vertices does. And the 64 MB texture test ends with
0.0 fps on the T&L HAL device after standing on its loading screen for 25 seconds: not looked
into yet. So the device stayed an option at that point.

**Vertex buffers as buffer objects (the same day).** A guest profile of the second game test
(the guest's instruction pointer sampled through the monitor, 280 samples each way) and a
command trace showed where the T&L HAL device lost: the program keeps every model in a vertex
buffer of its own and draws each one every frame, and the driver handed each draw's vertices
to OpenGL as client arrays again, after copying and rebasing its indices (`index_list`, 5.7
percent of the samples; the driver's share was 14.6 percent against 8.2 on the other path, and
the copying and OpenGL shares were half as large again). Those buffers are the driver's own
allocations, with a stamp that changes when the program locks them for writing, so their
contents now stay in OpenGL buffer objects, uploaded again only after a write, and the indices
go to OpenGL as they are (`vb7_object`). A buffer that is locked while it is drawn from is left
to the old path: the runtime appends to its own buffers under one lock.

Two refinements came from the first game and from a trace, the same day. A buffer is copied
whole, so only one that keeps still is copied: it must be drawn again with the contents it had
at its last draw, and one whose copy went stale must keep still twice as long the next time (up
to 256 draws). Sacrifice rewrites one 48 KB buffer for every few vertices it draws; copied at
each change, that was 1,296 whole-buffer uploads in 1,936 frames of its menu. Such a buffer now
stays in memory, where a draw sends only the vertices it uses. And the table of buffer objects,
found by the buffer's address, tries four slots and replaces the one unused longest: with one
slot each, 46 of the 192 buffers of a 3DMark 2000 texture test shared theirs with another and
were uploaded again at every turn. A trace of that test had 619 uploads over 4,588 draws; it has
192 over 4,233 now (184 buffers once, and two that the program rewrites).

| 3DMark 2000, T&L HAL device | before | with buffer objects | vertices on the guest CPU |
|---|---:|---:|---:|
| Score, 3D marks | 24336 | 30500 | 26890 |
| Game 1, low / medium / high detail, fps | 444.9 / 316.9 / 170.4 | 492.9 / 370.6 / 240.2 | 451.8 / 325.2 / 178.6 |
| Game 2, low / medium / high detail, fps | 552.9 / 324.9 / 217.9 | 726.2 / 424.6 / 287.2 | 636.7 / 392.2 / 256.3 |
| High polygon count, 1 / 4 / 8 lights, thousand triangles a second | 42273 / 42020 / 41349 | 198662 / 192227 / 176822 | 39701 / 35783 / 33061 |
| Texture rendering speed, 8 / 16 / 32 / 64 MB, fps | 1844.3 / 1155.5 / 628.6 / 0.0 | 1929.5 / 1206.6 / 636.8 / 0.0 | 2304.8 / 1764.0 / 1177.3 / 647.9 |
| Bump mapping (emboss), 3 / 2 / 1 pass, fps | 1074.6 / 2112.1 / 2595.5 | 1640.6 / 2090.5 / 2599.7 | 1362.6 / 1717.5 / 2566.7 |

Timed and checked as the two runs above (the host to itself, captures every five seconds, pages
flipped and skip counts read once a second: 214,975 pages, no skips, and again no page during
the 64 MB texture test). The game scenes are now 8 to 34 percent faster on the GPU than on the
guest's processor and the high polygon tests five times as fast.

**Why the texture tests differ.** Measured the same day, one test at a time (untimed, the host
shared):

- *More draws for the same picture.* A command trace of the 32 MB test each way: with its own
  vertex code the program draws only the pieces of the tunnel in view, 43 a frame on average
  (26 to 58, over 129 traced frames); on the T&L HAL device it draws 124 a frame (88 to 192,
  over 37 frames), each from a vertex buffer and with a texture of its own. Both ways load the same 192 textures. Nearly three times the draws
  for the same picture go with a frame rate a little over half (636.8 against 1177.3). The 8
  and 16 MB tests were not traced.
- *The 64 MB test and the guest's memory.* Its first frame on the T&L HAL device draws all 384
  pieces, each with a 256x256 texture and its mipmaps (67 MB in all). On this guest of 256 MB
  (32 MB of surface memory) 203 of them fit, and the other 181 pass through one surface in
  turn. Without the trace that one frame takes 29 seconds, and the guest spends them writing to
  its disk: of 320 samples of its instruction pointer in that time, 261 sit on one `rep outsw`
  in ring 0, the write loop of the disk driver (guess: Windows paging memory out; which memory
  was not measured). A texture test lasts about six seconds on either path, by the pages
  flipped each second in the full runs, so the program ends this one after its single frame
  and reports 0.0. With the guest at 512 MB (64 MB of surface memory) the same test runs
  without the pause: 296.6 fps by the program, about 1,580 pages flipped in under six seconds
  by the driver's count, and the tunnel in a capture.

So the 0.0 is a guest of 256 MB short of memory in a frame that needs every texture at once,
not a drawing fault. Which of a texture's copies in the guest (Direct3D's managed copy, the
surface the driver uploads from, what OpenGL keeps) could be saved has not been looked into.
The first games looked at through the device are in the next section.

**On by default (2026-11-27).** With the buffer objects the device is faster than the guest's
own vertex processing in 3DMark 2000's game scenes and high polygon tests, and Sacrifice, the
one demo of the three in the next section that picks it, runs at about 275 frames a second on
it against 190. So the driver now offers it unless `D3D7TnL` is `"0"`. A program decides for
itself which device it uses: one that asks for the HAL device, or draws transformed vertices,
is not touched by this.

Timed on the build that made it the default, the host to itself (Intel UHD 630, 2026-11-27),
3DMark 2000's default benchmark at 1024x768 in 16 bits, once each way:

| 3DMark 2000 | `D3D7TnL` = `"0"` (vertices on the guest CPU) | default (T&L HAL device) |
|---|---:|---:|
| Score, 3D marks | 26639 | 30703 |
| Game 1, low / medium / high detail, fps | 443.1 / 319.5 / 177.0 | 493.8 / 372.1 / 214.1 |
| Game 2, low / medium / high detail, fps | 639.6 / 388.5 / 252.3 | 757.7 / 429.2 / 291.7 |
| High polygon count, 1 / 4 / 8 lights, thousand triangles a second | 38956 / 35499 / 32855 | 197571 / 192161 / 176998 |
| Texture rendering speed, 8 / 16 / 32 / 64 MB, fps | 2293.6 / 1749.0 / 1164.3 / 646.4 | 1864.2 / 1169.8 / 638.9 / 0.0 |
| Bump mapping (emboss), 3 / 2 / 1 pass, fps | 1355.4 / 1719.3 / 2578.0 | 1085.7 / 2089.5 / 2593.4 |
| Fill rate, single / multi texturing, million texels a second (the single one is about 27 percent too high both ways, see the clock check) | 3778.2 / 7010.9 | 3794.3 / 6972.0 |
| CPU speed, CPU 3D marks | 1431 | 1570 |

How the two runs were checked: the screen was captured about every five seconds through each
(every capture during the tests differs from all earlier ones: 69 in the first run; 61 in the
second up to the 64 MB texture test, which stands still there, and 8 more after it), the pages
the driver flipped to were counted once a second (their number follows the program's frame
rates test by test: Game 1 at low detail, 443.1 and 493.8 fps reported, 13,291 and 14,798 pages
in its 31 seconds), and the skip counts were read after each run (0 both times).

The guest's clock was checked against the host's under this benchmark as well, because a guest
that loses time reports frame rates that are too high. Each line of the driver's page counter,
which the guest writes once a second by its own clock, was stamped with the host's time through
one more run on the T&L HAL device. Over the six game tests, which are what the score is made
of, the two clocks agree within 0.1 percent. Over the whole benchmark the guest counts 274.7
seconds against the host's 277.6, and all of the difference falls in one test: in the
single-texturing fill rate test a guest second lasts 1.23 to 1.36 host seconds. That test's
number is therefore about 27 percent too high, in both columns of the table, and is not one to
quote. Why the guest loses time there is not known. (The guest runs with QEMU's `-rtc
driftfix=slew`.)

A later check of issue 322 used the published Win9x 0.6.2 driver on the same type of
host (Core i9-9900K, UHD 630) and selected only the 3DMark 2000 single-texturing test.
With `ioeventfd=on` and no USB controller, Windows counted 11.498 seconds against
11.491 host seconds during rendering. With the emulated UHCI controller present and its
Windows driver started, two runs counted 11.676 / 11.669 and 11.394 / 11.389 seconds
(guest / host). The historical slowdown did not recur in these runs. All three measurements
excluded one second at either end of the fullscreen interval and used the first and last
complete clock samples within it. See [the guest clock investigation](display-driver.md#the-guests-clock-under-load-2026-12-01)
for the driver and VM changes and the separate 3DMark03 measurements.

To retry #322, recover the original QEMU version and VM configuration, including the
GPU notification and USB settings, the guest DirectX and driver versions, and the
saved 3DMark 2000 project or test settings. Replay its test order and compare elapsed
guest `GetTickCount` with the host monotonic clock inside the single-texturing scene.
The standalone release check above used 1024×768×16 and hardware T&L.

Two numbers of the second run need a word:

- The three-pass bump test reports 1085.7 where the timed run before the last buffer changes
  had 1640.6. Its page counts show why: it comes straight after the 64 MB texture test, which
  makes this guest page, and flips nothing for the first two of its six seconds; in the rest
  it flips 1666 to 1679 pages a second, the rate of the earlier run.
- Game 1 at high detail is at 214.1, against 240.2 in that earlier run (and 177.0 without the
  device). A guess: its buffers are rewritten often and are no longer copied since buffers
  must keep still; a command trace of that test would settle it. It belongs to the per-draw
  work of #260.


What to know with a small guest: on a guest of 256 MB 3DMark 2000's 64 MB texture test reports
0.0 fps on the device, for the reason measured above (its first frame needs all 384 textures at
once and the guest pages for 29 seconds). Give the guest 512 MB, or set `D3D7TnL` = `"0"` for
that test. (That was measured with 32 MB of surface memory on that guest; it has 64 MB since
the change described under "3DMark03 on Windows 98", and the test was not run again.) Its other texture tests are slower on the device than with the guest's vertex code
(more draws for the same picture, above); the benchmark's score is higher all the same.

### Three Direct3D 7 era demos, and table fog by w (2026-11-27)

Three demos were looked at for the T&L HAL device's default, each on the HAL device first and
then with the T&L HAL device offered (it was an option then) (Windows 98 SE, untimed, captures of the same scene each way):

- **Giants: Citizen Kabuto** (Reaper demo). It draws transformed vertices on either device (no
  vertex program in its trace), so the switch does not touch it: the same pictures of its menu
  and first mission, about 145 frames a second both ways, no skips.
- **Operation Flashpoint** (demo 0.36). A Direct3D 8 program (its device list has Glide and
  Direct3D only). It starts and draws its menu scene, no skips.
- **Sacrifice** (demo). It picks the T&L HAL device when there is one. On both devices its level
  came out wrong: every model, tree and hill a flat light blue, the fog colour.

**What Sacrifice asked for.** Linear table fog from 0.04 to 0.5, on vertices whose z is 0.98 to
1: all fog, if fog goes by z. A probe drew transformed quads with those states on Microsoft's
own devices. The RGB device (which offers fog by z only) and the reference rasterizer (which
offers fog by z and by w) fog every one of them completely too while no perspective projection
is set, and the reference rasterizer goes by w, 1 / rhw, once the projection matrix is a
perspective one. So the driver drew what Direct3D says for those states. But it offered neither
`D3DPRASTERCAPS_ZFOG` nor `D3DPRASTERCAPS_WFOG`, only `D3DPRASTERCAPS_FOGTABLE`, and Sacrifice
then sets values that suit neither depth. With the two flags offered it sets 100 and 1250,
distances in w, with a perspective projection (w from 0.1 to 2504).

**What the driver does now.**

- It offers both flags to Direct3D 7.
- Table fog goes by w while the program's projection is a perspective one. The runtime tells
  the driver the w of that projection's near and far planes (`D3DDP2OP_WINFO`; both are 1 for any
  other projection, and fog then goes by z). For transformed vertices w is 1 / rhw
  (`fog_factor`), on the T&L HAL device the clip-space w (`TNL_DEPTH_W` in `tnl_arb.c`). The
  factor is worked out per vertex, as for table fog by z.
- Direct3D 8 and 9 are not offered the flags and fog by z as before: their vertex shader path
  has no fog by w yet.
- The Windows 2000/XP driver offers the fog flags it offered before; it was not touched.

Sacrifice's first tutorial level now draws with its sky, grass and trees, the far hills fading
into the fog, the same on both devices: about 190 frames a second on the HAL device and 275 on
the T&L HAL device (800x600, untimed). The level is in a thunderstorm and its sky flashes white
now and then: take several captures before calling a white sky a fault.

`tfog` has three new cases: a transformed quad under table fog by w, the object-space one that
needs the w flag (it did not run before), and fog by z again once the projection is no
perspective one. HAL device and T&L HAL device 10 of 10 each (3 cases new since 7 of 7),
Microsoft's RGB device 9 of 9 (2 new since 7 of 7).

With `RIPPLE_D3D_TRACE=1` the trace now also has each draw's fog states ("draw fog"), one
transformed vertex of it as bits ("draw vertex": position, rhw, colours, its fog factor) and
the w range the runtime sends ("w range"). Those lines found this.

### The Direct3D 9 driver interface (2026-11-27, on by default)

Until now a Direct3D 9 runtime drove this HAL through the Direct3D 8 interface (above). That
gives pixel and vertex shaders 2.0, but some things exist only in the caps and commands of a
driver with the Direct3D 9 interface: the scissor test, `D3DDECLTYPE_UBYTE4` vertex data,
stream offsets, the integer and boolean shader constants (and with them vertex shader flow
control), and the shader model 2 details of the caps. The driver now has that interface.
`D3D9` = `"0"` under `HKLM\Software\moose-ripple` keeps a DirectX 9 runtime on the Direct3D 8
interface as before; it needs `D3D8` = `"2"` (the default).

**How the runtime is told.** A DirectX 9 runtime asks, through GetDriverInfo2, for the
Direct3D 9 caps (`D3DGDI2_TYPE_GETD3DCAPS9`), the interface version
(`D3DGDI2_TYPE_GETDDIVERSION`, answered with 4 for a runtime of version 9 or later) and the
number of query types (0). Left unanswered, as before, it falls back to the Direct3D 8
interface. Answered, it checks the caps and refuses the device (`GetDeviceCaps` fails with
`D3DERR_NOTAVAILABLE`) unless they are those of a Direct3D 9 driver. Two of its demands were
found by being refused:

- for vertex shader version 2.0 a static flow control depth of at least 1 in `VS20Caps`;
- a separate fog value in the vertex format (`D3DPMISCCAPS_FOGINFVF`).

Set as the Windows 2000/XP driver has them and not tried one by one: the scissor test
(`D3DPRASTERCAPS_SCISSORTEST`), stream offsets (`D3DDEVCAPS2_STREAMOFFSET`),
`D3DPTEXTURECAPS_NONPOW2CONDITIONAL` next to `D3DPTEXTURECAPS_POW2`, and the version 2.0
minimums in `PS20Caps`.

**The separate fog value is not only a caps bit.** With it the runtime's own vertex processing
(a device made with software vertex processing, which programs may ask for on any card) hands
over transformed vertices whose format code has `D3DFVF_FOG` (0x2000, a driver-only bit): the
fog factor is then a float after the diffuse and specular colours, and no longer the specular
colour's alpha. A driver that sets the bit and reads the vertex the old way draws those
vertices without fog; with a texture coordinate set after the colours it would also read that
from the wrong place. `d9pixels sw` showed it (`ps_lit_fog` and `vs2_fog` failed with format
codes 0x2044 and 0x20c4 in the trace).

**Declarations and shader functions.** On this interface the runtime creates vertex
declarations (`D3DVERTEXELEMENT9`) and vertex shader functions separately and makes one of each
current. For a draw the pair becomes a Direct3D 8 vertex shader, which the driver already
draws: declaration tokens that give each element the input register the function's `dcl`
statement names for its usage, and the code. That is done in `win2k/d3d9_decl.c`, which the
Windows 2000/XP driver uses for the same purpose. A declaration without a function is the
fixed-function pipeline: a vertex format code where the declaration is one, else a Direct3D 8
declaration without code, read from any stream. Pairs are made on first use and kept (256 a
context); a context keeps 320 vertex shaders in all.

**Static flow control.** `if`, `rep`, `loop`, `call` and `callnz` of vs_2_0 depend only on the
boolean and integer constants, and an ARB vertex program has no branches. The translator
(`vs_arb.c`) writes the program out straight for the values the constants have: a false branch
is left out, a loop's body is written once a round with its counter `aL` folded into the
constants' indices, a subroutine is written where it is called. It reports which constants a
program read, and the driver keeps a program for each set of their values (eight variants a
shader, together with the fog variants).

**The rest.** Stream offsets are added where the streams are read. The scissor rectangle
narrows OpenGL's scissor test, which already keeps draws inside a small viewport, and clears
stay inside it too. The render target and the depth buffer are set by separate commands. BLT,
SURFACEBLT and COLORFILL (StretchRect, UpdateSurface, ColorFill) operate on the current
contents in guest memory. The target's GPU copies are refreshed after the write. For
same-format RGB surfaces, StretchRect supports point and linear filtering when a
rectangle changes size. Linear sampling maps destination pixel centres into the source
rectangle, clamps at its edges, and interpolates the individual colour and alpha channels.
Equal-sized rectangles use a row copy. Queries, mipmap generation and instancing are not offered;
their commands are stepped over.

**Two faults this path showed.** Managed DXT volume textures are filled with VOLUMEBLT on this
interface, and that command returned at once for a compressed format, so they stayed empty. And
a declaration without code did not read the point size register.

**A surface may be gone before the command that replaces it.** The Direct3D 8 interface names the
render target and the depth buffer in one command, which the runtime sends at once. On this
interface they are two commands, and they wait in the command buffer with the rest: a program
that sets another depth buffer and releases the old one has the surface destroyed before the
driver hears of the new one. The driver rebuilt its framebuffer at the start of every command
buffer from the surface records it kept, read the dead depth record, and faulted inside the
call, which stands Windows 98 still (the screen stops, the processor idles in the kernel; no
message, because the faulting thread holds the system's lock). It showed only in a full
`d9pixels` run, after `rt_small_depth` released its depth surface and the next case made new
surfaces in the freed memory. The context now keeps the depth buffer's memory address from the
moment it is set and does not read its record again; and each of the two commands looks the
other surface up by its handle, where a handle that now names a surface that is no depth buffer
counts as none.

**Result on Windows 98 SE** (Intel host, DirectX 9.0c), with the tests as they stood on
2026-11-27 after the Windows 2000/XP side added cases: `d9pixels` 98 of 99 with the interface
on (19 new since 79 of 80; the one failure, `ps2_sixteen_samplers`, reads samplers 9 and 15,
and this driver binds eight), 97 of 98 with software vertex processing (`d9pixels sw`), and
90 of 93 with `D3D9` = `"0"` (the Direct3D 8 interface as before: the same case, and the two
UBYTE4 declarations it cannot offer). `d8pixels` 44 of 44 (13 new since 31 of 31). 3DMark
2001 SE (Direct3D 8) draws as before with the interface on.

With sixteen samplers and transformed points' own sizes (both 2026-11-27, later the same day):
`d9pixels` 105 of 105 (6 cases new since 98 of 99, from the Windows 2000/XP side) and 103 of
103 with software vertex processing; `d8pixels` 44 of 44.

### 3DMark03 on Windows 98 (2026-11-27)

The first wide Direct3D 9 program on this driver. Getting it onto the guest took a detour:

- 3DMark03 3.6.2 (the 2008 build) installs on Windows 98 SE but does not start: Windows refuses
  its system information library ("SI3.DLL file expects a newer version of Windows").
- 3DMark03 3.1.3 (the 2003 build) runs on Windows 98, but its installer does not: it stops at
  its first file with InstallShield's "Component transfer error" (`<FOLDER_APPLICATIONS>\`, "The
  specified path is invalid"), from a CD, from the hard disk and after a restart.
- So 3.1.3 was installed in a Windows XP guest, where its installer works, and the installed
  folder copied onto the Windows 98 disk through a CD image. It starts from any folder and needs
  no registry entries; the free version runs its whole default benchmark.

Five runs, all untimed, with captures through each and the skip counters read after each (they
were at zero before each run):

| run | driver | skips | what the captures show |
|---|---|---:|---|
| 1 | as before | 12,505 (12,250 draws, 255 shaders) | game tests 1 to 3 right; game test 4 with white water; then the program stops with "Unable to create volume texture" |
| 2 | declarations kept, L16 | 128 (125 draws, 3 shaders) | all four game tests right, the feature tests run, a score at the end; game test 4 at one frame in five seconds |
| 3 | and shared declarations | 114 (113 draws, 1 shader) | as run 2; game test 4 fast for its first six seconds, then about a frame a second (see the correction below) |
| 4 | and `sincos` | 35 (35 draws) | as run 3 |
| 5 | and the count from the buffer's bytes | 0 | as run 3; the two fill rate tests nearly black |

What the first run's counts led to:

- **Vertex declarations not kept.** The table of Direct3D 9 vertex declarations held 256 and
  the fourth game test makes more than 500; the driver's log said "a vertex declaration is not
  kept" 252 times, and every draw with one of those was left out (the water). The tables of
  declarations and of shader functions now grow when they are full (`d9_grow`).
- **A shader for every declaration.** With every declaration kept, the same test crawled: a
  Direct3D 8 style shader was made for each pair of declaration and function, most of the 500
  declarations say the same few things, and the table of 256 pairs overflowed, so shaders were
  made again at every draw. Declarations that say the same now share one copy of their elements
  and the shaders made from it (`d9_create_decl`), and a full table gives up one pair at a
  time, each in its turn.
- **L16.** The pixel shader 2.0 feature test keeps its procedural volumes in a 128x128x128 L16
  volume texture, and the driver did not offer L16 at all. It does now, for textures, cube maps
  and volumes (OpenGL's 16-bit luminance), and V8U8 and Q8W8V8U8 are offered for volumes too, as
  the Windows 2000/XP driver has them. `d9pixels` case `l16` (already in the shared test) now
  runs here and passes.

What the third run's counts led to:

- **`sincos`.** One vertex shader was not translated because it uses `sincos` (reason 2,
  instruction 0x25), and its draws were left out. An ARB vertex program has no sine or cosine,
  so the instruction is written out the way Direct3D defines it: the sine and cosine of half
  the angle as polynomials, then the double-angle formulas (`vs_arb.c`; within 0.00003 of the
  true values from -pi to pi). `d9pixels` case `vs2_sincos` draws four angles as colours: it
  passes with Microsoft's software vertex processing, drew nothing on the driver before and
  passes now. In the fourth run no shader was left untranslated.

What the fourth run's count led to:

- **A vertex short at the end of the runtime's buffer.** The 35 draws left out were all refused
  with "vertices out of range", and all in the two CPU tests: the count stood at zero through
  the four game tests and their loading. The message says its numbers since that run, and every
  draw was one vertex short ("32 from 0 of 31", "440 from 0 of 439"), with the draws ending at
  the same few addresses. In the CPU tests the runtime runs the vertex shaders itself and packs
  the transformed vertices of every format into one buffer, each draw behind the last at
  whatever byte comes next. The driver counts what is left after a draw's first byte in whole
  vertices from the buffer's start (`stream_from`), so a draw that began at an odd byte and
  ran into the buffer's last bytes lost its last vertex to the rounding. The stream now keeps
  its size in bytes and the count comes from that. `d9pixels` case `up_buffer_end` runs into
  it: 28,800 pairs of untransformed points from user memory in four vertex formats, which the
  runtime's software vertex processing packs into its buffer. On the driver before the fix the
  `sw` run fails the case with 4 draws refused ("2 from 0 of 1"), the same on a second run; with
  the fix it passes with no skips (Windows 98 SE, DirectX 9.0c, the second Intel test host). A
  first version of the case, with transformed vertices, did not reach the path: those come to
  the driver as user memory of exactly their size.
- The note on the third run said its 113 left-out draws were all refused this way and came
  while tests loaded. Only the counts were read then, once a second, not the messages. A guess
  from the two runs, not traced: the ones during loading were draws of the untranslated shader,
  and the rest were these.

**Where it stands after the fifth run (2026-11-27).** The skip count is 0 from start to score,
in the fifth run and in a timed one after it. That is not the same as right or fast, and three
things are open:

- **The fill rate tests are nearly black** (gone with the same fix, below). Captures of a real card of the time (GeForce 9600
  GT, Windows XP) show both as bright streaks of white, light blue and yellow over the whole
  screen; on this driver they are almost black with faint bands, and the benchmark's bar at
  the bottom is missing in them. Nothing is skipped while they run. Not looked into yet.
- **Game test 4 crawls** (found and fixed the same day, below). The pages flipped each second (the driver's own count) show about
  2,000 pages in its first six seconds and about 80 in the seventy seconds after that, in the
  timed run and in the third run alike. The third run was first noted here with "about 116
  frames a second" for this test; that number came from its first seconds and was wrong for
  the test as a whole.
- **Game tests 2 and 3 are uneven** (the same cause). In the timed run game test 2 flips 50 pages or more in
  only 14 of its seconds and stays under 50 for the rest; game test 3 is under 50 for 36 of
  its 75 seconds, most of them at its start.

A first guess for the slow stretches was shaders made again and again, because more pairs of
declaration and function are in use than the table of 256 keeps. A count settled it the same
day, and the guess was wrong (next paragraph).

The timed run (the host to itself, no captures during the game tests) ended at 8409 3DMarks.
With game test 4 at a frame a second that number says little, and it is written down only as
the starting point. The guest's clock was checked against the host's for it: in the fifth
run's captures, taken exactly twenty seconds apart by the host, the benchmark's own time
display advances 20.01 seconds in game test 1 and 39.83 of 40 in game test 3.

**The slow game tests were the size of the surface memory (2026-11-27).** A development build
now counts what costs time without showing as a skip: programs compiled, shader pairs given
up, pictures read back, textures and buffers uploaded, one line a second on the debug port
while any of it happens. A run with it showed no pair given up and 24 read-backs in the whole
benchmark, but 46,508 texture uploads and 77,932 buffer uploads carrying 4.1 GB. In game test
4's slow stretch every ten seconds brought 2 to 4 pages, about 100 texture uploads and 350 to
740 buffer uploads.

A Direct3D 8 or 9 runtime keeps the working copies of its managed textures and vertex buffers
in the driver's surface memory, and its size is the texture memory the runtime believes in.
On this driver that is a block of pageable system memory (`sys_heap` in `rippledd.c`), and it
was 32 MB on a guest of 256 MB. When a scene needs more, the runtime throws copies out and
loads them again, frame after frame. Two more runs with the counting build, one with a guest
of 512 MB (64 MB of surface memory) and one with the block doubled on the guest of 256 MB:

| 3DMark03, counting build, untimed | 256 MB guest, 32 MB (before) | 256 MB guest, 64 MB (now) | 512 MB guest, 64 MB |
|---|---:|---:|---:|
| Texture uploads, whole benchmark | 46,508 | 2,051 | 1,970 |
| Buffer uploads, whole benchmark | 77,932 (4,158 MB) | 2,198 (110 MB) | 3,237 (142 MB) |
| Game test 4, pages in each ten seconds | 1032, 2, 3, 3, 1, 4 | 438, 571, 161, 748, 826, 673 | 372, 640, 1153, 1542, 2181, 1101 |
| Game test 2, fewest pages in ten seconds | 20 | 780 | 1468 |
| The benchmark's own result | 10063 | 16881 | 21987 |

The block is now about a quarter of the guest's memory: 128 MB from 384 MB up, 64 MB from 192
MB, 32 MB from 96 MB, else 16 MB. It is pageable and costs only what the surfaces in it use.
Timed, the host to itself and no captures during the game tests, on a guest of 256 MB: 8409
3DMarks before, 16781 after. How it was checked: the pages flipped each second (game test 4:
56, 642, 175, 380, 858 and 719 in its ten-second steps), the skip counts (0), and an untimed
pass on the same build with captures every ten seconds, in which every test draws and the
benchmark's own time display keeps pace with the host (59.81 of 60 seconds in game test 4,
49.71 of 50 in game test 3).

What is left on a guest of 256 MB: the fourth game test takes about two minutes to load, and
the third has a slow half minute. A guess, not measured: paging, because every managed texture
is in the guest's memory twice, once as the program's copy and once as the working copy here.
A driver that manages textures itself would hold only the first. 512 MB avoids it.

The fill rate tests came right with it too: in that pass with captures both are the bright
streaks of the card's captures, with the benchmark's bar at the bottom (one capture of each).
So their nearly black pictures were the same shortage, textures thrown out while they were
drawn from; that last part is a guess, the pictures are what was seen.

The shared tests on that build, with the Windows 2000/XP side's five new `d9pixels` cases merged
in: `d9pixels` 120 of 122 with hardware vertex processing (5 cases new since 117 of 117) and
118 of 120 with software vertex processing, `d8pixels` 51 of 51, the Direct3D 7 tests as
before, skips 0. The two that fail are among the new cases and show older faults of this
driver: `mip_levels_managed` (a managed texture with mipmaps is drawn from its top level only)
and `stage_without_texture` (fixed-function stages that read a texture that is not set).

**Both fixed the same day (2026-11-27).**

- *Mipmaps of managed textures.* A Direct3D 9 runtime makes the video-memory copy of a mipmapped
  texture it manages as one surface (`DDSCAPS3_LIGHTWEIGHTMIPMAP` in the surface's third caps
  word) and leaves the levels below the top to the driver. The driver saw a texture of one
  level, so every managed texture, which is most textures of a Direct3D 9 program, was drawn
  without its mipmaps. The levels below are now read from the system-memory texture the runtime
  fills the copy from (`texture_levels`; noted at the texture blit, and kept when the OpenGL
  copy is given up for room). A trace of `mip_levels_managed` on Windows 98 shows the blit's
  target with the mark and the texture made with 7 levels; the case passes.
- *A stage without its texture.* A fixed-function stage that named a texture while none was set
  was switched off by itself and the stages after it went on. Direct3D 8 and 9 now follow
  their reference rasterizer: the stage is left out, with the ones after it, when its first
  colour argument is the texture itself, even if the operation does not read it; any other
  read of the missing texture gives opaque black. Direct3D 7 keeps its behaviour (its own tests
  pass with it). `stage_without_texture` had 6 of 8 samples wrong and passes.

The shared tests on the build with both (the same host and guest, the automatic checks on):
`d9pixels` 122 of 122 with hardware vertex processing and 120 of 120 with software vertex
processing (no cases new since 120 of 122 and 118 of 120), `d8pixels` 51 of 51, `tpixels` 18
of 18 cases with 14 of 14 pictures through the HAL device and the T&L HAL device, `tfog` 10 of
10 on both and 9 of 9 on the RGB device, `tlight` 15 of 15, `tstage` 9 of 9 on both (none new
in these), skips 0.
One 3DMark03 pass on that build with a capture every ten seconds (untimed, guest of 256 MB):
the four game tests, both CPU tests, both fill rate tests, the pixel shader test and Ragtroll
draw as in the pass before the two fixes, the skip counts are 0 after it, and it ends at 17111
3DMarks against 16637 in that earlier pass (both with captures running, so neither is a timed
result; no slowdown shows). The vertex shader test fell
into the gap between two series of captures: the driver's log has it running in its own device
and making its shaders, but its picture was not looked at in this pass.

**The long loads on a small guest: the disk, and textures kept twice (2026-11-27, issue 329).**
After the surface memory change the fourth game test still loaded for more than two minutes
on the guest of 256 MB, and the second CPU test for two and a half. Three things were measured.

*The disk.* The host's count of what the guest reads and writes on its disk, taken every ten
seconds through a run, shows a steady 7 MB written in each ten seconds through both waits,
about 120 MB at game test 4 and about 130 MB at the CPU test. Windows is paging memory out,
and 0.7 MB a second is all a Windows 98 disk writes without DMA (the host sees 512 bytes a
write). Windows 98 leaves DMA off. With it on for the disk (`display-driver.md`, Install; the
host then sees about 20 KB a write), the same run on the same driver, a capture every ten
seconds in both:

| 3DMark03, guest of 256 MB | DMA off | DMA on |
|---|---:|---:|
| Black screen before game test 4 | about 140 s | under 20 s |
| Black screen before the second CPU test | about 150 s | under 20 s |
| From the start to the score | about 870 s | about 580 s |
| The benchmark's result | 17111 | 24925 |

Timed, the host to itself, no captures: **25277 3DMarks** on the head of `windows` with DMA on.
The last timed result, 16781, was with DMA off and before the mipmap fix; the two columns
above are the fair pair. Every number of this section from here on is with DMA on.

*Textures twice in memory.* A Direct3D 9 runtime fills the textures it keeps in video memory
itself, by a blit from a texture in system memory: the working copies of the textures it
manages, and the default pool's through `UpdateTexture`. On this driver that video memory is
guest memory, so every such texture was in the guest twice, and the second copy was written
once and then only uploaded. The program cannot lock these textures; their surfaces say so
(`DDSCAPS2_NOTUSERLOCKABLE`, read from a trace: the copies of managed textures and the targets
of `UpdateTexture` both carry it). For those the blit now uploads from the source straight to
the texture on the GPU, at the moment of the blit as the copy would, and the texture's own
memory is never touched (`tex_blt_direct`). The first blit must be the whole texture, later
ones may be parts; a texture filled this way is never given up for room, since it could not be
made again. A Direct3D 8 runtime writes its copies itself (no blit reaches the driver), so
Direct3D 8 programs keep both copies.

| 3DMark03, guest of 256 MB, DMA on, a capture every ten seconds | before | textures straight to the GPU |
|---|---:|---:|
| Written to disk by the guest during the run | 369 MB | 162 MB |
| Read from disk during the run | 750 MB | 580 MB |
| Captures of a black screen before game test 3, game test 4, the second CPU test | 1, 1, 1 | 0, 0, 0 |
| The benchmark's result | 24925 | 25424 |
| Timed, the host to itself, no captures | 25277 | **25721** |

In one benchmark about 2,750 blits carry 2.2 GB of texture data this way. How the runs were
checked: in both passes with captures every test draws, the vertex shader test included, with
no capture the same as an earlier one inside a test; the benchmark's own time display advances
49.5 to 49.8 seconds between captures that the host took 50 seconds apart, in each game test;
the skip counts are 0 after every run; the pages flipped each second were read through the
timed runs. One capture of the second timed run fell into the pixel shader test by mistake
(the result is made of the game tests). The timed run was on the build before the last
correction, which only changes how a part of a DXT texture counts its blocks when its
rectangle is not on a block border.

*Direct3D 8 managed textures (2026-12-06, #337).* The Direct3D 8 runtime supplied with
DirectX 9.0c on Windows 98 SE and Me honors `D3DCAPS2_CANMANAGERESOURCE`. The driver now
offers it in the Direct3D 8 caps. Each managed texture face and mip level has one pageable
allocation in the guest. The application locks that allocation and the driver uploads from it
when drawing. A GPU copy can be evicted and rebuilt from those pixels. On Windows 95,
DirectX 8.0a keeps its own texture manager and still makes the working copy described above.
Run `d8pixels managed -noref` to check the top level, select a lower level, then restore the top.

*Memory the OpenGL library locks.* The memory behind Mesa's buffers is locked, because the
host reads and writes it; what is locked cannot be paged out. A development build now writes
the amount once a second, and the library logs each new peak with what it is made of (`RVD_LOG`).
In the game tests it reaches 71 MB: 25 to 33 MB of staging buffers for texture uploads, most of
them waiting in the cache of released buffers, 12 to 35 MB of vertex buffers, a few MB of chunks
for vertices from user memory. In the second CPU test it reaches 153 MB, 135 MB of it chunks
for the vertices the runtime hands over each frame, and 130 MB of that named by commands that
have not been sent yet: a whole frame's uploads wait in one batch. Textures hold 4 KB each.
Limited since (issue 336, [mesa.md](mesa.md#buffers-that-only-wait-2026-11-27)): the most a whole
benchmark holds is 70 MB now, the level of the game tests.

Three new `d9pixels` cases go with the change: `update_texture` (117: a texture in system
memory fills two of the default pool and is painted again without an update; each must keep
what it was given), `managed_update` (118: a managed texture painted again between draws, a
part and then all of it) and `managed_update_dxt` (119: the same with DXT1, whose parts travel
as blocks). All three pass before and after the change and match the reference rasterizer.
A repaint under `D3DLOCK_NO_DIRTY_UPDATE` was tried in 118 and taken out: a card goes on
drawing the old picture, the reference rasterizer draws the new one.

The shared tests on the final build (the same host and guest, the automatic checks on):
`d9pixels` 125 of 125 with hardware vertex processing (3 cases new since 122 of 122) and 123 of
123 with software vertex processing, `d8pixels` 51 of 51, `tpixels` 18 of 18 cases with 14 of
14 pictures through the HAL device and the T&L HAL device, `tfog` 10 of 10 on both and 9 of 9
on the RGB device, `tlight` 15 of 15, `tstage` 9 of 9 on both (none new in these), skips 0.

Tests on Windows 98 SE (DirectX 9.0c) on the build with the last fix, with the automatic checks
of the shared tests on (skip counts, and each picture against Microsoft's reference rasterizer):
`d9pixels` 117 of 117 with hardware vertex processing (1 case new since 115 of 116:
`up_buffer_end`) and 115 of 115 with software vertex processing; `d8pixels` 51 of 51 (none new
since 50 of 51); skips 0 in all of them. These ran on a second test host
(Intel Iris Xe); the 3DMark runs of this section are on the host with UHD 630, as before.

The two cases that failed before pass now because the reference no longer judges them. In both
the reference rasterizer fails the case's own samples on Windows 98, so the `ref` run keeps no
picture for them and they are judged by their samples and the skip counts alone
(`ref_not_kept=1` in each test's end line; "Automatic checks in the pixel tests" in
`docs/win2k/development.md`):

- `lit_far_light` (Direct3D 9, a light numbered 1000): the reference rasterizer draws the quad
  black on Windows 98 (it draws it lit on Windows XP); the driver draws the lit colour.
- `zbias` (Direct3D 8): the reference rasterizer leaves the biased quad behind the one in the
  same plane; the driver puts it in front, as the documentation of `D3DRS_ZBIAS` says.

Why the reference rasterizer differs in the two on Windows 98 is not known. One guess was checked
and did not hold: with 512 MB instead of 256 it still fails the far-light case.

#### The result checked from the host (2026-11-27)

A second test host showed a third of the first host's result on the same build, so the result
was checked from outside the guest on both. (The low result was a run with
`RIPPLE_D3D_SCANOUT=0` left on from taking pictures; the last table has that mode.)

Both hosts ran the same four driver files (compared byte for byte with one CD image, the head
of the day), 3DMark03 3.1.3 at its defaults (1024x768, no anti-aliasing, optimal texture
filtering), a copy of the same guest disk with DMA on, KVM, one processor, 256 MB,
`virtio-vga-gl`, `-rtc base=localtime,driftfix=slew`. The second host's processor needs the
guest patched with patcher9x ([display-driver.md](display-driver.md#test-vm-notes)). Skip
counts 0 after every run. Each scene from the benchmark's Details window, the host to itself:

| Scene | GeForce 9600 GT, Windows XP guest | Core i9-9900K, Intel UHD 630 | Core i7-1160G7, Intel Iris Xe |
|---|---:|---:|---:|
| Game test 1, Wings of Fury, fps | 974.0 | 289.0 (30%) | 279.6 (29%) |
| Game test 2, Battle of Proxycon, fps | 290.6 | 197.9 (68%) | 238.9 (82%) |
| Game test 3, Troll's Lair, fps | 194.9 | 176.2 (90%) | 163.0 (84%) |
| Game test 4, Mother Nature, fps | 163.1 | 205.9 (126%) | 181.1 (111%) |
| CPU test 1 (640x480), fps | 462.7 | 189.2 (41%) | 142.2 (31%) |
| CPU test 2 (640x480), fps | 101.4 | 31.7 (31%) | 27.1 (27%) |
| CPU score | | 1743 | 1398 |
| Fill rate, single / multi texturing, MTexels/s | | 7743.7 / 16274.1 (too high, see below) | 11650.6 / 22828.2 |
| Vertex shader, fps | | 63.0 | 53.3 |
| Pixel shader 2.0, fps | | 678.3 (too high, see below) | 797.9 |
| Ragtroll, fps | | 117.9 | 95.2 |
| 3DMarks | 33348 | 25698 | 25569 |

Furthest behind the card are CPU test 2, game test 1 and CPU test 1: the scenes with the most
work for the guest's processor in each frame (many small draws; in the CPU tests the runtime
runs the vertex shaders itself and hands over every vertex each frame).

Measured on the host through each run: the guest's debug lines stamped with the host's clock
(the page counter writes one a second by the guest's clock), the GPU time and, on the first
host, the GPU requests the kernel counts for the QEMU process, the CPU time of each QEMU
thread, and the GPU's clock. A second pass on each host adds a screenshot every second, from
which the benchmark's own time and frame counter were read at two points of each scene.

| Scene | Guest clock / host clock, first and second host | Benchmark's frame counter / driver's page flips | vCPU thread, share of one core | First host: GPU busy | Second host: GPU clock of 1100 MHz |
|---|---|---|---|---:|---:|
| Game test 1 | 0.999, 1.000 | 1.003, 1.003 | 103%, 104% | 37% | 235 |
| Game test 2 | 0.993, 0.999 | 1.000, 1.000 | 95%, 94% | 76% | 492 |
| Game test 3 | 0.995, 0.999 | 1.001, 1.002 | 96%, 96% | 74% | 315 |
| Game test 4 | 0.997, 1.000 | 1.001, 0.998 | 92%, 96% | 75% | 245 |
| CPU test 1 | 1.000, 0.999 | 1.002, 1.001 | 105%, 95% | 16% | 80 |
| CPU test 2 | 0.998, 0.997 | 1.001, 0.997 | 94%, 97% | 13% | 43 |

- **The limit is the guest's one processor.** Its thread is at 92 to 105 percent of a core in
  every scene on both hosts; QEMU's main thread, which executes the drawing commands, takes 19
  to 27 percent of another; neither GPU is full. The work to save is on the guest's side of each
  draw: the Direct3D runtime, this driver and Mesa in the guest.
- **The frames counted are frames drawn.** The benchmark's frame counter and the driver's page
  flips agree within 0.3 percent over the same host seconds. The display gets the newest
  finished frame about 57 times a second (the mini-VDD's 60 Hz timer), one flip in four to
  seven in the game tests, like a monitor with vsync off. The frames in between are rendered:
  for every counted frame the kernel sees 3.0 to 6.2 GPU requests completed and 0.8 to 4.8 ms
  of GPU time, and in frame-copy mode, where every frame's pixels are fetched and so must
  exist, it is 3.3 to 4.9 requests and 1.2 to 6.0 ms, the difference being the read-back. The
  scenes the GPU limits are also faster on the second host's faster GPU (fill rate 1.5 and 1.4
  times, pixel shader 1.18, game test 2 1.21) while the processor-bound ones are slower there.
  The host has no counter of frames; the count is the benchmark's and the driver's.
- **Pictures.** 640 screenshots a second apart on each host: every one taken inside a test
  differs from all others (540 and 512 distinct); the repeats are the desktop before the
  start, black and loading screens, and the score window.
- **A fault on the first host:** its guest clock runs slow in the three tests the GPU limits
  (fill rate single 0.82, multi 0.80, pixel shader 2.0 0.79 of the host's time), so those
  three numbers are too high there; by those ratios about 6330 and 13020 MTexels/s and
  536 fps. The second host's clock is right in them. They are not part of the 3DMark score.
  The same kind of fault as in 3DMark 2000's fill rate test (issue 322).
- Game test 4 above the card's figure: the checks cover it like the others. A guess, not
  checked: the card's run was limited by its guest's processor in that scene; the same
  measurements on a card run would settle it.

With `RIPPLE_D3D_SCANOUT=0` (every frame read back and copied into the guest's frame buffer,
the mode that lets QEMU's own screenshot see the picture), the same hosts and build:

| Frame-copy mode | Core i9-9900K, Intel UHD 630 | Core i7-1160G7, Intel Iris Xe |
|---|---:|---:|
| Game tests 1 to 4, fps | 94.2, 80.4, 72.4, 75.8 | 68.7, 59.8, 53.2, 57.3 |
| CPU tests 1 and 2, fps | 110.1, 27.4 | 67.9, 21.4 |
| 3DMarks | 10001 | 7435 |

A result from that mode is not the driver's result: start a timed run from a prompt where the
variable is not set.

### Vertex processing on the GPU (2026-11-26, `D3D8` = `"2"`)

With the registry value at `"2"` the Direct3D 8 and 9 devices report hardware transform and
lighting (`D3DDEVCAPS_HWTRANSFORMANDLIGHT`, eight lights, Direct3D 7's vertex processing caps;
no vertex shaders yet, so a device that wants them still gets the runtime's). The runtime then
sends untransformed vertices, with the world, view and projection matrices (`SETTRANSFORM`,
`MULTIPLYTRANSFORM`), the lights (`CREATELIGHT`, `SETLIGHT`), the material and the depth range,
and the HAL draws them through an ARB vertex program made from that state (`tnl_arb.c`): the
full transform, with OpenGL's y flip, z range and Direct3D's pixel centres folded into its matrix;
Direct3D 7 lighting (directional, point and spot lights, attenuation, range, material sources,
local viewer) with `LIT` for the specular term; vertex fog from view depth or range, table fog
from the depth buffer's z; texture coordinates from the vertex or made in view space (normal,
position, reflection vector), through the texture matrices, projected or not. Programs are made
per state key and kept (16 a context); their state sits in `program.env`, reloaded only where it
changed. While such programs draw, OpenGL's viewport and depth range are Direct3D's; transformed
vertices get the whole target and 0..1 back. A check on the build host compiles 266 key
variants with Mesa's parser. In UTM (DirectX 9.0c): `d9pixels` 42 of 42 and `d8pixels` 23 of 23
with `vertex_processing=hardware`, `d8pixels`' lit case included; d9pixels' vertex shader and
luminance cases report "not offered" there.

Fixed-function stages also sample cube maps and volumes now: the unit enables OpenGL's cube map
or 3D target for such a texture (OpenGL prefers them to 2D); before, the unit sampled whatever 2D
texture it held.

Vertex shaders, also with `"2"`: vs_1_1 for Direct3D 8 and vs_2_0 without flow control when the
runtime has announced version 9 (`vs_arb.c`). ARB vertex programs were modelled on Direct3D 8's
vertex shaders, so most instructions keep their names. The Direct3D 8 declaration that comes with
each shader (one stream: registers, types and skips) becomes generic attribute arrays: floats as
floats, D3DCOLOR as normalised bytes swapped from BGRA in the program, UBYTE4 and shorts as
integers. c0..c255 live in `program.env`, with the shader's `def` constants loaded over them;
`program.env` is shared with the fixed-function programs, so the HAL tracks whose state it holds.
When the context supports `glProgramEnvParameters4fvEXT` and the full Direct3D constant file,
the HAL sends consecutive dirty vertex constants together. Smaller contexts use the single-register
setter. The shader's `def` values are reapplied after the runtime's values.
a0 is kept as whole numbers in a temporary and loaded with ARL before each relative read (vs_2_0's
a0 has four components). ARB lacks |x|, `_sat`, `lrp`, `nrm`, `sgn` and `mova`'s rounding to the
nearest, so those are spelt out; `sincos` and flow control are refused. oPos becomes OpenGL's clip
position the way the fixed-function programs make it; oFog (or table fog from z / w) goes to the
fog unit or the fog coordinate. Test shaders using every vs_1_1 instruction and the vs_2_0
additions compile with Mesa on the build host.

Also: the runtime version that picks the shader caps is kept per process. In the DLL's shared
data, a Direct3D 8 program run after a Direct3D 9 one in the same boot was offered shader model 2.

On the rig (VM 230, DirectX 9.0c, `"2"`, untimed): `d9pixels` 48 of 49 with
`vertex_processing=hardware`, its five vs_2_0 cases on the GPU included; `vs1_inputs` fails
because the runtime refuses that case's declaration (UBYTE4 and SHORT2 inputs) when vertices are
processed in hardware, before the HAL sees it (open). `d8pixels` 23 of 23, offered vs_1_1 and
ps_1_3 after a Direct3D 9 program in the same boot. 3DMark 2001 SE picks "D3D Hardware T&L"
itself and runs to its score: **12066 3DMarks** at 1024x768x32. Dragothic 139.8 and 35.9 fps,
Lobby 298.3 and 69.3, Nature 119.5, High Polygon Count 52.9 and 49.1 MTriangles/s (40.0 and 20.3
with the runtime's vertex processing), Vertex Shader 172.1 fps, Pixel Shader 673.7, Environment
Bump Mapping 735.3, DOT3 673.9, Advanced Pixel Shader 99.9, Point Sprites 4.2 MSprites/s, fill
rate 10066.3 and 14673.8 MTexels/s (the Car Chase lines did not scroll into view in the
results dialog). Pictures checked through VNC; Car Chase's ground was dark until lights got
slots by Direct3D's index (3DMark's indices go far beyond 32), and its vertex shaders are vs_1_0.

**Timed baseline** (2026-11-26 09:40 EST, rig VM 230 alone, Windows 98 SE, DirectX 9.0c,
`D3D8` = `"2"`, the PR #209 build with the FOURCC fix, GPU minimum clock 1200 MHz with the
performance governor, no trace, one run, default settings 1024x768x32 "D3D Hardware T&L"):
**12134 3DMarks**. Car Chase 221.5 / 48.7 fps, Dragothic 140.0 / 35.6, Lobby 299.7 / 69.8,
Nature 122.1, fill rate 9986.6 / 14558.6 MTexels/s, High Polygon Count 53.6 / 49.0 MTriangles/s,
EMBM 734.3, DOT3 681.1, Vertex Shader 170.0, Pixel Shader 671.1, Advanced Pixel Shader 98.3,
Point Sprites 4.2 MSprites/s. The number later 9x speed work has to beat. Note Dragothic high
detail: 82.5 fps with the runtime's vertex processing, 35.6 with the GPU's.

**First speed changes** (same rig, VM and settings, one timed run each, each on top of the one
before; 2026-11-26 10:19 to 11:26 EST):

| Change | 3DMarks | Car Chase high | Dragothic high | Lobby high | Vertex Shader | Adv. Pixel Shader |
|---|---|---|---|---|---|---|
| Baseline | 12134 | 48.7 | 35.6 | 69.8 | 170.0 | 98.3 |
| 1: fixed-function state above c0..c95 | 12220 | 49.5 | 36.0 | 70.2 | 183.7 | 99.7 |
| A: a texture target keeps the flip chain | 12469 | 59.9 | 35.8 | 73.4 | 183.0 | 198.1 |
| B: textures rendered into stay on the GPU | **14716** | 75.5 | 54.9 | 150.3 | 183.9 | 605.9 |

The other tests stayed within a few percent. A per-draw trace of Dragothic found the cause: at
high detail it renders into ten 128x128 textures a frame, and each switch away from the flip
chain read both 3 MB chain pages back into memory (fixed by A), while each rendered texture was
read back and uploaded again (fixed by B: `glCopyTexSubImage2D` on the GPU, memory only when the
program locks the surface). A context now keeps 16 colour buffers so a frame's targets fit.
Pictures checked through VNC after B: Car Chase, Dragothic and Lobby at high detail and the
Advanced Pixel Shader lake (its reflections are such textures) look as before. Dragothic high is
still below the 82.5 fps of the runtime's own vertex processing.

**Vertex and index buffers in the driver's memory** (2026-11-26, timed 13:13 EST, same setup):
**30226 3DMarks** (14716 before). Car Chase 297.9 / 95.3 fps, Dragothic 534.4 / 271.6, Lobby
403.0 / 180.6, Nature 346.1, fill rate 10136.4 / 14293.2 MTexels/s, High Polygon Count 556.8 /
334.0 MTriangles/s (53.2 / 48.4 before), EMBM 938.0, DOT3 666.2, Vertex Shader 421.8, Pixel
Shader 661.2, Advanced Pixel Shader 749.7, Point Sprites 4.2 MSprites/s.

How it was found, without a profiler on the host: during Dragothic high detail the guest's
processor ran guest code 91% of the time while QEMU's main thread (virglrenderer and the host's
OpenGL) was busy only 47% (`/proc/<pid>/task/*/stat`), so the guest was the limit. Samples of the
guest's instruction pointer (`info registers` through `qm monitor`) put 27% in one `rep movsd` of
`msvcrt.dll`'s memcpy; stack samples (`stop`, `x /64wx $esp`, `cont`) and the code around the
return addresses in `ripplegl.dll` named the caller: Mesa's `u_vbuf_upload_buffers`, copying the
client-side vertex arrays of every draw, 170 KB to 1 MB a call. The draw trace showed why: the
runtime kept every vertex and index buffer in its own system memory (caps `DDSCAPS_SYSTEMMEMORY`),
so the HAL could not know when one changed and handed each draw's whole vertex range to OpenGL
again, about 4 MB a frame, mostly from buffers the program fills once.

Now, with hardware vertex processing (`D3D8` = `"2"`), the device reports driver-allocated
buffers (`D3DDEVCAPS_HWVERTEXBUFFER`, `D3DDEVCAPS_HWINDEXBUFFER`, and `DDSCAPS_EXECUTEBUFFER` in
DirectDraw's surface caps), and DirectDraw creates them through the driver's execute-buffer
callbacks (`DDHALINFO.lpDDExeBufCallbacks`). The driver allocates them in a heap in the shared
arena (DirectDraw may free one from another process), marks their surface records and counts
the Locks that may write. A draw from a buffer marked static (`DDSCAPS2_HINTSTATIC`) uses its
OpenGL buffer object, uploaded again only after a write; an indexed draw reads its indices from
the index buffer's object as they are. In the Dragothic run that is 12.7 MB uploaded in all, where
the old path copied about 1.9 GB. `D3D8Buffers` = `"0"` (same key) turns it off.

For draws with indices in guest memory, the HAL finds the referenced range once and passes it
to Mesa with `glDrawRangeElements` when available. A contiguous 16-bit list starting at zero
can be used in place. The HAL packs older flagged triangles and rebases nonzero indices.
For a sparse 16-bit list of transformed vertices with fog off, it converts only the positions
referenced by the list. Each position keeps its original slot alongside the other vertex attributes.

For 32 or more 16-bit indices on a CPU with MMX, the HAL compares four unsigned indices
at a time. Short lists, the last one to three indices and CPUs without MMX use the scalar
loop. The rebase and the range passed to Mesa are the same.

On nano (Win98 SE, virtual Pentium III, virgl, 2026-12-06), a measurement build based on
`af049056` timed both scans on the same game data, alternating their order. In 3DMark03
Wings of Fury, 15,372 paired scans took 8.41% fewer timestamp-counter ticks with MMX.
In CPU test 2, 40,847 pairs took 53.52% fewer. Every pair returned identical bounds.
These percentages measure time in the index scan. Test records: `cpu-two.e9` and
`cpu-paired.txt` in the coordinator's `tmp-codex-9x/tmp-round2` directory.

Traps: the callback table pointer in the HAL description is 16:16 like the other tables (a flat
address made DirectDraw allocate execute buffers in video memory itself, and reading before such
a buffer for a header faulted). Dynamic buffers stay on the old path: the runtime appends
DrawPrimitiveUP vertices to its own dynamic buffers after a single Lock, so their later writes are
not seen (d9pixels lost four cases until only static buffers went to buffer objects). Checked on
the rig: d9pixels 48/49 (the one failure is the known `vs1_inputs` declaration the runtime
refuses with hardware vertex processing), d8pixels 23/23, Dragothic at both details through VNC.

A kept list of the lights that are on (instead of scanning the 128 light slots each draw) was
measured on top of this and dropped: 30341 3DMarks, every test within 2% (eight lights 328.6
against 334.0 MTriangles/s).

**What limits Car Chase and Lobby now** (0.6.0, rig, untimed, 2026-11-26 17:40 EST). Both are
still limited by the guest's processor, not the host. During 20 s of each high-detail test,
QEMU's thread for the guest CPU was busy all the time (Car Chase 97% guest code, Lobby 96%), while
its main thread, where virglrenderer and the host's OpenGL run, was busy 23% and 19%. About 220
samples of the guest's instruction pointer each show no single hot spot:

| Where the guest's time goes | Car Chase high | Lobby high |
|---|---|---|
| 3DMark's own code (its EXE and engine) | ~22% | ~25% |
| Mesa in the guest (`ripplegl.dll`) | ~14% | ~10% |
| KERNEL32 and MSVCRT | ~17% | ~10% |
| Windows' ring 0 (VMM and VxDs) | ~8% | ~9% |
| the HAL (`rippledd.dll`) | ~5% | ~10% |

The HAL's share is almost all in `index_list`, which copies a draw's indices and rebases them to
their smallest one. Draws whose vertices are in a buffer object skip it. It is still used for:
- the runtime's dynamic buffers;
- DrawPrimitiveUP data;
- pre-transformed vertices.

Keeping dynamic buffers on the GPU too (renaming on `DDLOCK_DISCARDCONTENTS` instead of
uploading again) would remove most of it. The d9pixels cases that broke when dynamic buffers were
first given buffer objects (`ps_lit_fog`, `vs2_*`) are the test for that.

Advanced Pixel Shader's white boat and jetty: a trace with each draw's state (new trace lines)
showed nine draws a frame with no texture on the stage their shader samples, and about one
refused CanCreateSurface a frame. The refused format was FOURCC 63: for mipmapped Q8W8V8U8
textures the runtime names the format by its D3DFORMAT number instead of `DDPF_BUMPDUDV`. Such
surfaces have no bit count, so CreateSurface sizes them itself, and Lock and texture blits take
the texel size from the format. Since then the boat and jetty are shaded dark grey in the dusk
scene and the water shows its ripples; whether their flat look is right needs a reference
picture.

### What the current pixel tests found (2026-11-26, evening)

`d8pixels` and `d9pixels` had grown many cases on the Windows 2000/XP side since the copies used
for 0.6.0 were built. Rebuilt for Windows 98 (below) and run on the Intel host's VM 230 with
0.6.0 plus the flip-chain change, Direct3D 9 passed 57 cases and failed 10, and Direct3D 8
failed one of 27. What was wrong, in the order it was fixed:

| Case | What the program saw | Cause | Now |
|---|---|---|---|
| `luminance` | L8 and A8L8 not offered | no such formats | L8, A8L8 and A8 as OpenGL's luminance and alpha formats, which sample the way Direct3D does |
| `ps_unbound_stage` (Direct3D 8) | white from a stage without a texture | the fixed-function stand-in (white) was bound under pixel shaders too | opaque black under a pixel shader |
| `colorwrite` | all channels written | `D3DRS_COLORWRITEENABLE` ignored | `glColorMask` for draws; a clear and the upload of a CPU-written page write every channel |
| `points`, `lines_points`, `program_point` | no points at all | OpenGL's mode for points is 0, and the draw path took 0 for an unknown primitive type | point lists drawn; `D3DRS_POINTSIZE` between its minimum and maximum, point sprites, a shader's `oPts`, sizes scaled by distance; `MaxPointSize` 64 |
| `texture2048`, `rt2048` | white, and a refused render target | DirectDraw refuses a video memory surface wider than the display mode unless the driver has `DDCAPS2_WIDESURFACES`; a managed texture then gets no video memory copy and is drawn as if no texture were set | the capability is set (textures live in the linear system heap, which has no width). The same hit a 1024 wide texture at 800x600 |
| `stages8` | white | the caps said eight simultaneous fixed-function textures with a Direct3D 9 runtime; four are drawn | eight blend stages (pixel shader 2.0 needs their sampler states) and four simultaneous textures, as cards of the time reported |
| `cube_rt` | the last face's colour on +X, the others black | a cube map's faces and a texture's lower mipmap levels have surface handles of their own; only the top handle was known, so `SETRENDERTARGET` for another face found nothing | the copies of the records are entered under those handles; such a target is read back and its texture uploaded again when used |
| `vs2_streams`, `ff_streams` | one vertex stream offered | only stream 0 was read | streams 1 to 15 with hardware vertex processing: a vertex shader's inputs, and the fixed-function attributes of a declaration that comes without shader code, each from the vertex buffer of its stream at the same vertex; `MaxStreams` 16 |
| `index32` | 16-bit indices only | index buffers of 32-bit indices were refused | drawn; turned into 16-bit indices where a draw's range fits them |
| `ff_streams`, only in a full run | nothing drawn | the runtime gives a freed vertex buffer's handle to the next one, and the heap gives it the freed block: same handle, same address, and after one fill the same count of writes, so the old buffer's contents stayed on the GPU | a buffer announced again under a known handle is uploaded again |
| `clip_ff`, `clip_lit`, `clip_ps`, `clip_ps_lit`, `clip_vs` | user clip planes not offered | `SETCLIPPLANE` was skipped | six planes with hardware vertex processing: in world space for the fixed-function pipeline, in clip space under a vertex shader (see "User clip planes" below) |
| `interval_immediate` | no immediate presentation interval | the runtime takes it from the driver-only bit `D3DCAPS2_PRESENT_INTERVAL_IMMEDIATE` (0x00400000) in `Caps2`, not from the caps' `PresentationIntervals`, where the driver had put it | the bit is set. A program that asks for that interval was refused its device before |
| `vertex_point` | every point of a draw the size of `D3DRS_POINTSIZE` | the size in the vertex (`D3DFVF_PSIZE`) was skipped | read per point from untransformed vertices, also with `D3DRS_POINTSCALEENABLE` |
| `rhw_vertex_point` (added 2026-11-27) | the same for transformed vertices | no vertex program runs for transformed vertices, and their sizes (`D3DFVF_XYZRHW` with `D3DFVF_PSIZE`) were not read | each run of points of one size is drawn with that point size |
| the seven point cases, against the reference rasterizer (2026-11-27) | points of even sizes one pixel down and right of the reference's | Direct3D gives a point's square the pixels whose middles its left and top edges pass through, OpenGL the right and bottom ones | points are placed a quarter of a pixel up and left of other shapes (`POINT_SHIFT`), which keeps the edges of every whole size clear of the pixel middles |

With those: Direct3D 9 79 pass and 1 fail, Direct3D 8 31 of 31. The totals grew because cases
that were skipped as not offered run now, and because the tests gained cases on the way:
`static_indexed`, `scaled_point`, `ff_streams` and `vertex_point` in `d9pixels`, `ff_streams`
and three clip plane cases in `d8pixels`, and three from the Windows 2000/XP side
(`vs2_def_first`, `eviction_in_scene`, `rt_small_depth`), which pass here as they came.

Still failing then: the `vs1_inputs` declaration. It reads blend indices as
`D3DDECLTYPE_UBYTE4`, which a Direct3D 9 runtime allows only where the caps' `DeclTypes` name
it, and that field exists only in the caps of a driver with the Direct3D 9 interface. The same
held for the scissor test and vertex shader flow control: all three came with that interface
the next day ("The Direct3D 9 driver interface" above). Linear StretchRect was added on
2026-12-06. Other gaps recorded at the time: L16 textures, and bump environment mapping as a
fixed-function stage operation (`D3DTOP_BUMPENVMAP`; a pixel shader's `texbem` works): the
fixed-function stages are drawn with OpenGL's combine modes, which have no such operation, so
it needs a fragment program for the stages. Not read from a declaration without code: blend
weights and indices and the tweening inputs.

**User clip planes.** OpenGL defines no user clipping for an ARB vertex program's output, and
both the fixed-function pipeline and vertex shaders are such programs here. Mesa clips a
program's position all the same, against each plane taken to clip space: the plane given to
`glClipPlane` times the inverse of the modelview matrix of that moment (always the identity
here) times the inverse of the projection matrix (the `glOrtho` set for the target's size).
The driver therefore works each plane out in the clip space its programs write, which is
OpenGL's (y up, z from -w, the half pixel), and multiplies it by that projection matrix before
`glClipPlane`, so that Mesa's inverse gives it back. For the fixed-function pipeline the plane
is in world space and goes through the inverse of view times projection; under a vertex
shader it is in Direct3D's clip space already. This is done for each draw that clips (a 4x4
inverse and one product a plane), and `glClipPlane` is called only when the result differs
from what is loaded. Vertices the program transformed itself are not clipped by the planes.
This leans on Mesa's behaviour, which the driver's own OpenGL library is; `d8pixels` has a
case with a view and a projection that are not the identity, which a plane taken for the wrong
space fails.

The last row is a fault no single case shows: `ff_streams` passes when run alone (`d9pixels ps=80`) and
failed after the cases before it had made and freed their buffers. A case that fails only in
the full run points at state kept from an earlier case.

**The pixel tests alone are not enough.** One of these commits put braces around the indexed
branch of each draw path and kept deciding "indexed" by the index pointer. For indices in a GL
buffer object that pointer is a byte offset, 0 for a draw from the buffer's start; such draws
had only been made because the unbraced `glDrawElements` ran after every draw. Both pixel tests
still passed, while 3DMark 2001 SE lost most of its static geometry (Car Chase black but for
its HUD) and reported a score half as high again: 45745. The captures of that run showed it at
once. "Indexed" goes by the index count now, `d9pixels` has a case for such a draw
(`static_indexed`), and a benchmark number without a look at its frames counts for nothing.

**Building and running the tests for Windows 98.** `d8pixels.c` and `d9pixels.c` (in
`win2k/tools`) build with Visual C++ 6 and the DirectX 8 and 9 headers, `d3d9.dll` loaded at run
time: `cl /nologo /W3 /O2 /MT d9pixels.c /link /SUBSYSTEM:CONSOLE user32.lib gdi32.lib`. Give
every run its own output file. DirectDraw's helper process keeps the first redirected output
file of a boot open (see "The output file held after a test run" below); a later run into the
same name fails without a word, and reading the file shows the old run's results.

### 3DMark 2001 SE (2026-11-26, rig VM 230)

Windows 98 SE with DirectX 9.0c, the Direct3D 8 interface on, 1024x768 32-bit, the runtime's
software vertex processing; one untimed run per test, pictures checked through VNC. Car Chase
192.2 and 55.7 fps (low and high detail), Dragothic 223.0 and 82.5, Lobby 320.4 and 71.3, High
Polygon Count 40.0 and 20.3 MTriangles/s (one and eight lights), Vertex Shader 165.2 fps. With
the bump map formats: Nature 145.6 fps, Environment Bump Mapping 558.4 fps, DOT3 Bump Mapping
691.7, Pixel Shader 660.6, Advanced Pixel Shader 66.8, Point Sprites 8.6 MSprites/s; the fill-rate
tests run too. All pictures look right except Advanced Pixel Shader: its boat and jetty are plain
white and the water has no ripples (no shader was refused and no draw skipped; next to look at).
Once, the multi-texturing fill-rate test made 3DMark quit without a message, on a second
benchmark run in the same process after the game tests; two later fill-rate runs, one of them the
second in its process, finished.

On December 6 the retro rig's Win98 SE guest ran 3DMark 2001 SE build 330 with the
published Win9x 0.6.2 driver, software vertex processing and 1024×768×32. After
all seven game tests, the same process completed the single- and multi-texturing
fill-rate tests and displayed both results. The intermittent quit in #265 remains
unexplained. For another attempt, recover the original program and driver builds,
the saved test selection and order for both benchmark runs, and the vertex-processing
setting. Keep 3DMark open between runs and record which test was active if it exits.


## Depth bias and blend operations (2026-11-27)

Two render states the driver passed over, which the skip counters list as "not applied":

- **Depth bias.** Direct3D 7 and 8 have `D3DRS_ZBIAS`, 0 to 16: of two polygons in one plane
  the one with the higher value is in front (decals, shadows on the ground). Direct3D 9 has
  `D3DRS_DEPTHBIAS`, a float added to the depth in units of the depth range, and
  `D3DRS_SLOPESCALEDEPTHBIAS`. All three become OpenGL's polygon offset, whose unit is the
  smallest step of the depth buffer (24 bits on the GPU whatever the program's z-buffer is).
  Direct3D leaves the size of a ZBIAS step to the driver: 64 units here, 1/262144 of the depth
  range. The capabilities say so: `D3DPRASTERCAPS_ZBIAS` for Direct3D 7 and 8,
  `D3DPRASTERCAPS_DEPTHBIAS` and `D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS` on the Direct3D 9
  interface.
- **Blend operations.** `D3DRS_BLENDOP` (Direct3D 8 and 9): source and destination added,
  subtracted either way, or their minimum or maximum, as OpenGL's blend equation;
  `D3DPMISCCAPS_BLENDOP` in the capabilities.

Cases `zbias` and `blend_op` in `d8pixels`, `depth_bias` and `blend_op` in `d9pixels`; they
run where the capabilities offer the states.

## Skip counters (a development check, 2026-11-27)

A test that samples a few pixels passes when the driver quietly leaves something out next to
the samples, and a benchmark gives a score whatever was drawn. So `rippledd.dll` counts what it
skips or cannot do, and a run is to fail when a count rose. The counts are by kind, since
Windows started, one set for all processes (the DLL's data is shared):

| # | Kind | Counted when |
| - | ---- | ------------ |
| 0 | draw | a draw is not drawn: a Direct3D 8 or 9 draw the vertex path refuses (the debug port names the reason of a context's first one), vertices outside their buffer, no memory for the indices |
| 1 | command | a command of a command buffer is not understood, or runs past the buffer |
| 2 | shader | a vertex or pixel shader is not translated, a vertex declaration cannot be read, or a table of them is full |
| 3 | program | OpenGL refuses a program the driver wrote |
| 4 | target | a render target, a depth buffer or the OpenGL context cannot be drawn into |
| 5 | texture | a texture's format has no upload |
| 6 | copy | a copy or fill between surfaces or buffers is not done |
| 7 | state | a fixed-function stage operation without an OpenGL combine mode (drawn as `MODULATE`), a stage argument without a source (specular, the temporary register), more lights on than the driver keeps, a render state the driver does not apply set to a value that asks for something (texture wrapping, vertex blending, two-sided stencil, sRGB writes, separate alpha blending, line patterns, antialiased lines and edges) |

`RippleSkips(DWORD *out, DWORD count)`, exported by name, copies up to `count` of them and
returns how many it filled in. A program reads them with `LoadLibrary("rippledd.dll")` and
`GetProcAddress`, before and after what it wants checked.

`RippleFrames(void)`, exported the same way, returns how many pages `Flip` has shown since Windows
started. A benchmark's own frame rate can be held against it: read it once a second during a run
and the pages shown in a test's seconds must be the frames the program says it drew.

A program that loads the DLL for these exports is the first to run the DLL's process start-up
code: DirectDraw calls the HAL from every process without loading it there. That code used to
forget everything recorded under the process, including a Direct3D context it had already made,
and every later lock of the render target then returned the memory's old contents. It now keeps
the session a process already has.

**Pictures against Microsoft's reference rasterizer.** The shared pixel tests (`d8pixels`,
`d9pixels`) draw every case on the reference device first (`d9pixels ref`, pictures kept in
`refpix9`) and compare the driver's whole picture with it in the run after. On Windows 98 the
reference rasterizers come from the DirectX 9.0 SDK Update of October 2004, the last that names
Windows 98: `d3dref.dll`, `d3dref8.dll` and `d3dref9.dll` from its `Developer Runtime\Win9x`
folder, copied into `C:\WINDOWS\SYSTEM` of the test guest (Microsoft's files: test guests
only, never in this repository or a package). First result on Windows 98 SE with DirectX 9.0c
(2026-11-27): Direct3D 8, 44 of 44 pictures match; Direct3D 9, 97 of 104, the seven others
being the point cases in the table above. With the points placed as there: 104 of 104, and
Direct3D 7 (`tpixels`, against Microsoft's RGB rasterizer) 14 of 14 through the HAL device and
14 of 14 through the T&L HAL device.

Counting and the export are built in unless `DEVCHECKS=0` is set for `win9x/build.sh`.
`win9x/package.sh` sets it: a release carries neither.

That the counts do rise was checked with a render state from the list set on purpose
(`D3DRS_WRAP0`) before a draw: the state count went up by one, the test named the case it
happened in, and a second program read the same count.

Not counted: what the driver passes over without a message of its own, such as a render state
outside that list or a texture handle whose surface is gone. A count of zero says none of the
cases in the table happened, not that everything was drawn.

## Changing a driver in the test VM

Copying a new `rippledd.dll` or `ripplevd.vxd` over the old one fails while Windows has it
loaded (DirectDraw's helper process keeps the DLL), and the test VM's `AUTOEXEC.BAT` copy from
`D:` works only for a hard disk there: DOS has no CD-ROM driver when it runs. A batch file on
the test CD copies the new files to `C:` and lists them in `C:\WINDOWS\WININIT.INI` under
`[rename]` as `c:\windows\system\rippledd.dll=c:\rbt\rippledd.new` (no space at the end of
the line); Windows replaces them at the next start. Check that the debug port shows the new
build before measuring: a comparison that skipped this (3DMark 2000 above) measured the same
driver twice.

**The output file held after a test run** (2026-11-18): the first batch of test programs after
Windows starts ends with "Sharing violation" on the output file of the first program that used
DirectDraw (d3dtest, its output redirected to a file). The holder is DirectDraw's helper,
`DDHELP.EXE`, which DirectDraw starts for the first program that uses it: that program is
DDHELP's parent, nothing else from the run is still alive, and with DDHELP ended (a scratch
tool calling TerminateProcess) Retry goes on and the batch finishes, every test passed.
DirectDraw starts DDHELP with handle inheritance off, so the file reaches it some other way,
from the DOS prompt's redirection. Later batches in the same session don't see it, as DDHELP
is running already: a test batch starts one DirectDraw program without redirection first.
In earlier runs, answering that prompt froze the guest. On 2026-11-18 Retry and Abort both
returned control. On a separate cold boot, FIND on the first d3dtest output file reproduced
the prompt. Fail returned “Access denied” and the same DOS window ran a new keyboard command.
The original freeze remains unexplained.

## Things learnt the hard way

- **The DLL must be shared.** DirectDraw calls the HAL's functions from whichever program uses
  it, and its helper process (DDHELP) is what loads the DLL. Windows 9x puts a DLL into the
  part of the address space all processes see only if every section is marked shared and the
  base is above 2 GB (`rippledd.def`, `/BASE:0xB00B0000`, as the DDK's own build does).
  Without it the function addresses are only valid in DDHELP and DirectDraw silently runs
  without the HAL ("Invalid 32-bit callback in lpDriverCallbacks").
- **DCI 1.0 commands belong to the DIB engine.** DirectDraw gets the primary surface through
  DCI (`DCICOMMAND` with version 0x100); the escape handler passes those on. "Not ours" is a
  value that can't be a DCI error code (the DCI errors are negative, -1 among them).
- **A Lock function of our own.** Without one, DirectDraw's own lock path for the back buffer
  ended the program (inside DirectDraw, with Windows' 16-bit lock held, no exception visible).
  The HAL's Lock returns the address in the mapped frame buffer.
- **WaitForVerticalBlank with BLOCKBEGIN** waits for the *next* blank to start, also when one is
  on: otherwise a loop of waits returns at once.
- **Finding out why DirectDraw ignores a HAL.** `tools/win9x/ddinfo.c` prints DirectDraw's own
  record of the driver (flags such as "no hardware", the callbacks and heaps it took). The
  DirectX 7 SDK's debug runtime (archive.org, `dx7sdk-7001`) says why, but prints with
  OutputDebugString, and Windows 9x drops those messages while DirectDraw holds the 16-bit
  lock, where the checks run. A copy of its `ddraw.dll` with the message function sending its
  text to QEMU's debug port (port 0xE9, a 25-byte patch in the test VM only) showed every
  message. `tools/win9x/dbgrun.c` (a minimal debugger that keeps OutputDebugString text and
  exceptions) and `tools/win9x/setini.c` (sets `[DirectDraw] debug=9` in WIN.INI) help there.
- **Where a frame's time goes.** `set RIPPLE_D3D_PROFILE=1` before starting a Direct3D
  program: every 100 frames the HAL writes the time per frame and the time of reading the
  picture back from the GPU to QEMU's debug port (`rd3d: profile: ...`).
- **Finding where a program hangs.** `set DBGRUN_DUMP=5` before `dbgrun E9 PROGRAM` logs every
  thread of the program every 5 seconds on QEMU's debug port, which stays readable when the
  guest is stuck: where each thread is, the addresses on its stack inside a loaded module
  (module+offset, for `objdump` on the build host), and the owner of Windows' 16-bit lock.
  Windows 9x reports a thread blocked inside a system DLL at its return address into the
  caller. The lock (KERNEL32 hands out a pointer to it by ordinal 93 only) holds its owner as
  a ring 0 thread handle, which sits 0x50 bytes after the owner's thread information block
  (each thread's line shows it). `GetThreadSelectorEntry`, which finds that block, itself
  waits for the 16-bit lock, so dbgrun asks once per thread, early.

### Texture stage state goes to OpenGL only when it changes (2026-12-02)

Before a draw whose stage state or textures had changed, the HAL wrote the state of all eight
fixed-function units to OpenGL again: seven sampler parameters for every texture it bound,
the combiner of every stage in use (some fifteen `glTexEnv` calls each) and a disable for every
stage that was off already, about a hundred calls a time, nearly all of them repeating what
OpenGL had. Stack samples of 3DMark03's Wings of Fury (600 on the reference host and 600 on
a second host) showed those calls and what Mesa does behind them in the frame. Now

- a texture's OpenGL object remembers the sampler state it was last given (`sampler_same`),
- each unit remembers its combiner (operations, arguments, texture factor) and whether its 2D
  target is on, and a stage that has not changed costs no OpenGL call at all.

The fog unit is set by its own function and counts as unknown afterwards. Reference host,
Windows 98, USB controller off, one run each: Wings of Fury 493.8 to 518.4 fps, CPU test 1
270.1 to 275.3, vertex shader test 147.1 to 153.4, 3DMarks 29,774 to 30,008; the other game
tests (limited by that host's GPU) and CPU test 2 unchanged.

## Windows 95: Direct3D 8 and vertex processing on the GPU (2026-12-02, #258)

On Windows 95 OSR2.5 with DirectX 8.0a (the last DirectX for it) and vertex processing on the
GPU offered, the Direct3D 8 pixel test froze the whole system at its first draw of
untransformed vertices: no fault message, the processor busy inside the kernel. For a few hours
the HAL withheld vertex processing on the GPU on Windows 95 (b9c1cea); that is undone.

The cause: Windows 95 does not switch SSE on, so an SSE instruction there is an invalid-opcode
fault, and Mesa compiles the first fixed-function vertex program while the runtime holds the
Win16 lock, where the fault cannot be shown. QEMU's gdb stub with a hardware breakpoint on the
guest's invalid-opcode handler (ring 3, not V86) caught `movd %eax,%xmm0` in the toolchain's
`__strtof`. Mesa itself is built without SSE2, but llvm-mingw's precompiled runtime is not:
`win9x/mesa/build.sh` now also builds gdtoa's number parsing, mingw-w64's maths (pow, exp, log,
sin, cos, ldexp, frexp, round, fma and their float forms, the matherr hook) and its wide-string
printf, scanf, wcstod and wcstof without SSE, ahead of the static libraries. What still uses XMM
registers in ripplegl.dll: Mesa routines that check the processor first, and libc++/libunwind
internals (not met by the tests).

Windows 95 OSR2.5, DirectX 8.0a, KVM on an Intel host (patcher9x applied), `D3D8` = `"2"`
(now also the default): `d8pixa` 51 of 52 with `vertex_processing=hardware` (the one failure,
`ps_cmp`, is a 1.2 pixel shader, which the DirectX 8.0 runtime refuses before the driver sees
it). Direct3D 9 does not exist for Windows 95.
