# Prior art

Recorded 2026-11-10. Read-only: copy no code. Reading
copies, where we have them: [references.md](references.md).

| Project | What it does | Where it differs from moose-ripple |
|---|---|---|
| **VMsvga2** (SourceForge, Zenith432) | VMware SVGA driver for OS X guests incl. 10.6: framebuffer, accelerator user clients, a GL bundle that forwards `gld*` calls to Apple's GMA 950 and software renderers | VMware only. Read only, copy no code (copy at `.tools/src/vmsvga2-r166`). Its licence is unclear: 52 of the 54 source files in trunk carry Zenith432's MIT permission text, but SourceForge lists the project as SimPL-2.0, 11 user-client files add Apple copyright lines ("Portions Copyright (c) Apple"), and the allocator (`AC/VMsvga2Allocator.cpp/.h`, A.G. McDowell, "All rights reserved") has no licence grant at all (counted 2026-12-04) |
| **Virtual Intel Mac** (github.com/nfzerox/VirtualIntelMacOnAppleSilicon, commit `12fe65e8`) | Tiger to High Sierra guests with OpenGL forwarded to a macOS host's OpenGL through QEMU's apple-gfx-pci and Apple's ParavirtualizedGraphics (`Source/PassthroughOpenGL`: a GLD engine, shared-memory render targets, IOSurface publication), guest drivers derived from VMsvga2 | macOS hosts only; MIT as stated, but the VMsvga2-derived parts carry VMsvga2's license problem. Copy at `.tools/src/VirtualIntelMacOnAppleSilicon`; not studied in depth |
| **startergo/VMQemuVGA** | Reported: a virtio-gpu/QXL kext for 10.6.8 under QEMU/UTM with virgl transport, Mesa cross-built for 10.6 x86_64 with a `virgl_iokit_winsys` over ten user-client selectors; clears and textured triangles read back byte-exact. 3D was per-app, through a substitute OpenGL.framework, not system-wide (no WindowServer / Quartz Extreme). Known bug: the cursor fails with GL scanout on virtio-vga-gl | **UNVERIFIED**: the repo returns 404 on GitHub now; this is from a search-engine summary only. Closest in transport to our M3; differs in integration (ours goes through Apple's GL plugin interface and WindowServer) |
| startergo/Mesa-VirGL | Mesa fork (presumably the above's Mesa side) | Public; not examined |
| startergo/VMsvga2-modern | VMsvga2 variant | Public; not examined |
| startergo/homebrew-qemu-virgl-kosmickrisp, startergo/homebrew-virglrenderer | QEMU with virgl on macOS hosts | Relevant to the later Apple silicon target (decision 0008) |

What stays ours: system-wide integration through Apple's GL plugin interface and WindowServer
(M4/M5), clean-room, GPU-agnostic, on any host with QEMU + virgl.

## Virtual Intel Mac: per-release findings

Notes for a later port past 10.6.8, read 2026-12-04 from the copy at commit `12fe65e8`
(`Source/PassthroughOpenGL`) and from the research report `tmp-public/research-10.5-to-10.9.md`.
They are its authors' measurements on their own GLEngine replacement, not ours; each needs
checking on our own guest before we rely on it. Read for facts only, copy no code.

| Release | Finding | Where (in our copy) |
|---|---|---|
| 10.5 | The compositor asks for pixel formats with private attributes 20, 21 and 22 (`{Window,20,8,21,8,22,8,Depth,0,Stencil,0}`) | `passthrough-opengl-gli.c` |
| 10.5 | Core Animation gates even its ordinary desktop layers on the ARB spelling of texture combine | `passthrough-opengl-client.c` |
| 10.5 | Core Image uses the reported video memory in bytes as its tiling budget | in the report only; not found in our copy |
| 10.6 | The compositor flushes its GL primary without the later `IOAccelFlushSurfaceOnFramebuffers` handoff; worked around below 10.7 only | in the report only; not found in our copy |
| 10.6 to 10.10 | A context that spans several GL engines (screens) leaves a one-record hole between engines and the second screen overwrites the first engine's procedure table; they patch the instruction in the running process. Their comment names Lion to Yosemite, but their code also carries a 10.6 x86_64 pattern ("the same one-record hole seen on later releases"); our 10.6.8 contexts have not hit it | `native-cgl-recovery.c` |
| 10.6, 10.7 | Ordinary window backings scroll on the CPU between GL frames | `cgs-drawable.c` (Lion) |
| 10.7, 10.8 | A core-profile request arrives as bit 0x10 of pixel-record byte 3 (masked with 0x11) and means GL 3.2; from 10.9 the family is 8 for GL3 and 0x10 for GL4 | `passthrough-opengl-gli.c` |
| 10.8 | CoreGraphics' `cgls` code issues private GLI key 300 before it samples queued drawable writes, and `cglsAttachSurface` writes its own surface record | `passthrough-opengl-gli.c` |
| 10.8 | WindowServer starts GLEngine through `cgls` before OpenGL.framework is loaded (matters to our `dlsym(RTLD_DEFAULT, "CGLSelectDispatch")` in `cgl_takeover.c`) | in the report only; not found in our copy |
| 10.9 | Native Intel accepts GLI key 300 with value 0 | `passthrough-opengl-gli.c` |
| all | A renderer string per release ("Intel GMA X3100" for 10.5 up to "Intel HD Graphics 4000" for 10.8 and 10.9), because period Core Image's renderer-family tables do not know newer names and fall back to the CPU (Tiger crashed) | `passthrough-opengl-client.c` |
| all | One prebuilt guest payload per release: tiger, leopard, snowleopard, lion, mountainlion, mavericks, yosemite, elcapitan, sierra, highsierra | `Source/prebuilt/PassthroughOpenGL/` |
