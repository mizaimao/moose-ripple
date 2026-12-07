moose-ripple @VERSION@ display driver for Windows 9x
Windows 95 OSR2.5, Windows 98 Second Edition and Windows Me

Install or update

1. Configure the VM with QEMU's virtio-vga-gl display and enable host 3D
   acceleration. Where you write QEMU's arguments yourself, add
   ioeventfd=on to that device (-device virtio-vga-gl,ioeventfd=on):
   without it the guest's clock loses time while the host draws, and
   the driver then waits for every display update. Give the VM a
   Pentium II or newer processor model (QEMU's -cpu pentium2,
   pentium3 or later); RIPPLEGL.DLL stops at its first draw on an
   older one. If the guest uses no USB device, give the VM no USB
   controller: Windows 98's USB driver also makes its clock lose time.
   Attach the ISO as a CD or extract the ZIP to a folder Windows can
   read. Both contain the same eight files.
2. In Control Panel > System > Device Manager, find the PCI display
   adapter with vendor ID 1AF4 and device ID 1050. If a fresh installation
   shows only generic VGA and there is no PCI bus under System devices,
   use Control Panel > Add New Hardware > System devices and select PCI
   bus. Let Windows detect the devices and restart when prompted. Keep
   the original Windows installation files available.
3. In the hardware wizard for the PCI display adapter, choose Have Disk
   and browse to RIPPLE9X.INF on the CD or in the extracted folder.
   Select "moose-ripple virtio-vga". To update an existing installation,
   open the adapter's properties in Device Manager, select the Driver
   tab, then Update Driver or Change Driver and Have Disk.
4. Restart Windows. In Display Properties > Settings, choose 16-bit or
   32-bit colour. If only 640x480 appears, check the monitor type.
   The INF reports version @VERSION@.0.

If Windows reports that the display adapter conflicts with another
device, Device Manager still lists an earlier display adapter, for
example Cirrus Logic from before the VM's display was changed. Remove
that entry under Display adapters and restart.

Direct3D 7 textures

The HAL and T&L HAL support 8-bit indexed textures with editable palettes.
Fixed-function environment bump mapping supports signed V8U8 offsets and
luminance maps in L6V5U5 and X8L8V8U8 format.

Direct3D 8 and 9

Since 0.6.0 the driver offers the Direct3D 8 and 9 driver interface by
default: pixel shaders 1.1 to 1.3 and 2.0, vertex shaders 1.1 and 2.0
(including static flow control in Direct3D 9), fixed-function vertex
processing on the GPU, DXT, cube, volume and bump map textures.
Programs need Microsoft's
DirectX 8.1 runtime, or DirectX 9.0c (December 2006 is the last that
installs on Windows 98 and Me) for Direct3D 9. On Windows 95 the last
runtime is DirectX 8.0a, so programs that ask for 8.1 or 9 (3DMark 2001
SE and 3DMark03, for example) do not install there.

To go back to the behaviour of earlier releases, where the DirectX
runtime processes vertices itself and drives the Direct3D 7 interface,
set this registry value and restart Windows:

  HKEY_LOCAL_MACHINE\Software\moose-ripple
  "D3D8"="0"

"1" offers the Direct3D 8 interface with the runtime's vertex
processing; "2", or no value, is the default.

DirectX runtime

DirectDraw and Direct3D acceleration need DirectX 7 or later. With the
DirectX 6.1 that ships with Windows 98 SE, DirectDraw offers no video
memory or page flipping. On Windows 98 SE and Me, install DirectX 9.0c
(December 2006) and restart. On Windows 95 OSR2.5, install DirectX 7 or
8.0a (the last for Windows 95) and restart; it also supplies DirectInput
and MSVCRT.DLL. The
Internet Explorer 4 installation included with OSR2.5 also supplies
MSVCRT.DLL for OpenGL. OpenGL itself needs no DirectX.

Hard disk: switch DMA on

Windows 95, 98 and Me leave DMA off for an IDE hard disk, and the VM
then writes to its disk at under 1 MB a second. Programs that need more
memory than the guest has (most Direct3D 9 programs on a guest of
256 MB) then take minutes to load and stutter. In Control Panel >
System > Device Manager > Disk drives, open the disk's Properties, tick
DMA on the Settings tab and restart Windows.

Full-screen Direct3D games

By default, 3D rendering runs on the host and the finished frame is
shown from the GPU for full-screen programs. RIPPLE_D3D_SCANOUT=0 in a
Windows DOS prompt, before starting the program from that prompt, copies
each frame to the guest VGA display instead (much slower: every frame
is read back). For DOS games using planar VGA or custom display starts,
boot Windows fresh.

What is tested, and what is not

Developed and measured on Windows 98 Second Edition. Tested there:
3DMark 2000, 3DMark 2001 SE and 3DMark03 (every test runs and draws),
seven demos of the time through OpenGL and Direct3D 7 (Quake III Arena,
Unreal Tournament, Half-Life: Uplink, Serious Sam, Expendable, Re-Volt,
Tomb Raider: The Last Revelation) and the project's own pixel tests,
which are compared with Microsoft's reference rasterizer.

Windows Me, tested for this release: the driver's own checks, the
Quake III Arena demo and 3DMark 2001 SE, every test drawing; the pixel
tests passed there with the build of 3 December (Direct3D 9 125 of 125,
Direct3D 8 52 of 52 against the reference rasterizer).

Windows 95 OSR2.5, tested for this release: the driver's own checks,
OpenGL, DirectDraw and Direct3D 7, and the Direct3D 8 pixel tests with
DirectX 8.0a (51 of 52 on 2 December; the last case needs 8.1), and
the Quake III Arena demo. Quake III needs a network adapter for its
local game even when playing alone: on a Windows 95 VM without one it
stops with "Disconnected from server" after loading the map. Give the
VM a network card, or start it with +set net_noudp 1.

On Windows 95, the first DirectDraw game after startup can switch to
16-bit colour directly. If you still use 0.6.2, change the desktop
resolution once at the current colour depth before starting the game.
You can switch back to your usual resolution immediately.

Not tested: Direct3D 8 and 9 games (those paths have run benchmarks and
tests only). Most games of the time have not been tried.

Speed: 3DMark03 3.1.3 at its defaults on a Windows 98 SE guest with one
processor and 256 MB, frames a second on a Core i9-9900K with Intel
UHD 630, ioeventfd=on and no USB controller (a GeForce 9600 GT in a
Windows XP guest in brackets): game tests 627.7, 242.2, 205.2, 231.7
(974.0, 290.6, 194.9, 163.1), CPU tests 340.1 and 47.8 (462.7, 101.4),
32170 3DMarks (33348). The guest's one processor is the limit in game
test 1 and the CPU tests, not the host's GPU. The display is updated
about 57 times a second; frames in between are rendered and not shown,
as with vsync off. docs/win9x/display-driver.md and directdraw.md have
the checks behind these figures.

Windows desktops can use 1920x1200 and 2560x1440 at 32 bits on virtio-vga.
Choose a monitor profile that supports the resolution for fullscreen games.
The mini-VDD displays desktops larger than VGA memory from guest system RAM.

Shader model 3.0 is unavailable. DirectX 8.0a on Windows 95 keeps a second
guest copy of managed textures. Later Direct3D 8 runtimes can use one copy.

Source and installation guide

https://github.com/mizaimao/moose-ripple/tree/win9x-v@VERSION@
See docs/win9x/display-driver.md for setup and docs/win9x/directdraw.md
for test results and compatibility details. LICENSE.TXT and THIRDPTY.TXT
contain the distribution notices.
