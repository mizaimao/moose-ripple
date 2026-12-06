# M6: Core Image and real apps (notes)

Started 2026-11-11 about 02:45. Handoff acceptance: Core Image filters run on the
GPU (Quartz Composer, Photo Booth effects); iMovie and Front Row launch and work; performance
numbers for 2-3 period OpenGL games against the software renderer. Standing rules: nothing
may look worse than the reference (paired captures), and the performance numbers in
`perf-notes.md` may not get slower.

## Status (04:30)

| App | Apple's software renderer (VM 210 without our driver) | Ours |
|---|---|---|
| Quartz Composer (Arabesque.qtz, Shell.qtz) | refuses to start ("Unsupported configuration") | runs, 60 frames/s (Arabesque) |
| Core Image Fun House (Aqua Blue.jpg) | white window, no image | black window, no image |
| Angry Birds Rio (32-bit) | refuses ("OpenGL 2.0 renderer not supported") | runs, title screen right, 59 frames/s |
| Real Racing 2 intro movie | plays (1 frame/s of GL flushes; Core Animation) | black |
| Real Racing 2 after the intro | black, 1 frame/s, 100% CPU | 3D menu renders, garbled (five side-by-side copies, interlaced lines), 23-30 frames/s |
| Command & Conquer 3 launcher | right | same as software |
| Command & Conquer 3 game (Cider, 32-bit) | "Cannot locate the DVD-ROM" (needs its disc) | the same dialog behind the launcher (needs its disc) |
| Flurry screen saver (OpenGL, 1280x800) | 29 frames/s (its cap), ScreenSaverEngine 66% CPU | 27 frames/s, ScreenSaverEngine 4% CPU, WindowServer 9% |
| Front Row | (M5) | works (M5) |
| iMovie | not installed (no iLife on VM 210) | - |
| Photo Booth effects | no camera in the VM | - |

Desktop, menus, Exposé, Dashboard re-checked after every bundle change below: unchanged.
Frame meter with all M6 changes (VM 213 running next to it): Dashboard 27-30 / 10-13
screens/s peak / mean, Exposé 23-29 / 11-17, the same as after the clock test.

Captures (git-ignored, `img/`): `m6-{qe,sw}-*.png` copied from the runs above.

## Fixes so far (commits a983859, 3001b44, f0a1cd9)

1. **Public CGL pbuffers** (CGLCreatePBuffer) keep their size in words 6-7 of the drawable
   description, repeated in 14-15; WindowServer's cgls ones in 9-10 (raw words logged for the
   first attaches; WindowServer's confirmed: 9-10). All of Quartz Composer's were refused.
2. **GL_APPLE_object_purgeable** answered in the frontend (Mesa has no implementation; Quartz
   Composer's texture cache raised GL_INVALID_OPERATION per call). Nothing is discarded.
3. **CoreGraphics' own contexts in apps** (Core Image's): they never send 0x2bd at the end of
   creation, so they were taken over at their first drawable attach, after GLEngine had
   already made textures and framebuffers. Now object calls try the takeover once creation
   has ended (`rend == gc`), and GLEngine's texture/framebuffer bindings made before are
   copied into Mesa at the next call.
4. **CGLTexImagePBuffer** sends gliSetInteger(997, {ID, target, format, width, height,
   0x8367, source, levels}) through the plugin record's own gli table (OpenGL 10K549:
   ctx+0x17e8, +0x78, record +0x10, gliSetInteger at +0x48); hooked like the cgls one. The
   texture shares the pbuffer's colour buffer (st_context_teximage), as on a Mac: what is
   drawn into the pbuffer later shows in it. Pbuffers made for rectangle textures get
   rectangle colour buffers.
5. **CGLTexImageIOSurface2D** sends gliSetInteger(910, {IOSurface ID, target, internal
   format, width, height, format, type, plane}); the IOSurface's pixels are copied into the
   bound texture (Core Video's video frames).
6. **ARB programs**: Apple's parser takes `ALIAS name = fragment.texcoord[5];` (and of
   constants); rewritten to ATTRIB / PARAM before Mesa parses (Core Animation's YUV programs).
7. **GL_UNPACK_CLIENT_STORAGE_APPLE** accepted without an error outside WindowServer (Core
   Animation counts any GL error as a failed frame, "rendering error 500").
8. **GL_DOUBLE vertex attributes** reported unsupported to Mesa so u_vbuf converts them (the
   virgl driver passed 64-bit formats through).
9. Diagnostics: shader compile/link failures with the info log in the debug log; GL trace
   marks context switches (the marker follows the first call of the new context), uniform
   names and matrix values; `tools/winlist` (windows and bounds, no GUI scripting needed);
   `tools/gl-feature-check` (Core Animation's video path step by step, ours vs software).

## Open

- **Real Racing 2 intro (black).** Per frame: Core Video's context uploads the IOSurface frame,
  converts it with an ARB program into a new 1280x720 RGB rectangle pbuffer, ties a texture
  to it (CGLTexImagePBuffer) and detaches; Core Animation's window context binds that texture
  and draws it with a GLSL program through a 3D colour table, then swaps. Its presents stay
  transparent where the program writes alpha 1, so the draw doesn't land. `gl-feature-check`
  repeats the pattern (rectangle pbuffer, tie, double positions, the exact vertex layout and
  program, the 3D table) and gets the right pixel on ours; the difference left is that the
  game's window context draws into a window drawable and swaps.
- **Real Racing 2 menu garbled.** The game's own context. GL_SHORT vertices with a texture
  matrix work in `gl-feature-check`; not found yet. (Both Real Racing 2 entries: found and
  fixed 2026-11-12, see "a depth buffer the host could not make" at the end.)
- **Core Image Fun House:** Core Image issues no GL calls for drawImage into the view; the same
  on software (white). Not a regression; not understood. (2026-11-12: it shows the picture on
  our driver now, Aqua Blue.jpg, with either way of showing app windows.)
- **C&C 3 game:** needs its DVD on either renderer (a disc image would do).
- **App GL windows are read back** (the window path): every frame goes host -> guest -> window
  backing -> WindowServer upload. Angry Birds at 1280x800: about 20-30 ms per present. Sharing
  the app's GL surface with WindowServer on the GPU is the fix (a later performance item).
  (Done 2026-11-12: the kernel shows app windows itself, ioaccelerator-interface.md steps 1-9;
  Angry Birds Rio's title screen went from 32-39 to 58 frames/s.)

## Real Racing 2's intro, what was ruled out (04:30-05:20)

All in one thread. Per frame: Core Video's context A uploads the IOSurface frame (now works),
attaches a new rectangle pbuffer, converts with the ARB program (now parses), flushes, ties
texture N to the pbuffer; Core Animation's window context B binds N (the GL trace prints a
call before the context marker of its context), draws the quad with its GLSL program and the
3D colour table, and swaps. With `swapdebug`: B's swaps read back the centre of its back
buffer as 0,0,0,0 (after three opaque black ones at the start), viewport 1280x800, the
window framebuffer, no GL error. Ruled out by `gl-feature-check` (same contexts, pbuffer,
tie, exact program and vertex layout, into an FBO and into a context's own drawable: right
pixel), by the swap rectangle (always the full window; now honoured anyway), a copy instead
of the tie (also black), threads (one), viewport, culling, stencil, element buffers, blend.
Next idea: dump B's whole GL state at its draw (texture units, sampler state, program
uniforms as Mesa holds them) and compare with `gl-feature-check`'s.

## Game and app numbers against the software renderer (M6 acceptance)

Of the period OpenGL titles on VM 210, only Flurry runs on both renderers; Quartz Composer
and Angry Birds Rio refuse Apple's software renderer, Real Racing 2 shows only its intro
there (1 frame/s, 100% CPU afterwards), C&C 3 needs its disc.

| | software | ours |
|---|---|---|
| Flurry, frames/s (glFlush) | 29 | 27 |
| Flurry, ScreenSaverEngine CPU | 66% | 4% |
| Angry Birds Rio title screen, frames/s | refuses to start | 59 |
| Quartz Composer Arabesque, frames/s | refuses to start | 60 |
| Real Racing 2 menu, frames/s | 1 (black) | 23-30 (garbled) |

## Real Racing 2's intro, more (05:30-06:10)

- The pbuffers Core Video fills do hold the video (debug readback at the tie: brightest
  channel 190-235 a few seconds in), and Core Animation's quad is right: positions (0,40) to
  (1280,760), texture coordinates in pixels, texscale (1,1).
- In the game, with the tie, the window context's composite never lands (its surface stays
  alpha 0); with a copy instead of the tie (`pbuffer-copy`), it lands but samples black.
  Waiting for the GPU at the tie (`tie-finish`) changes nothing.
- `gl-feature-check sequence` repeats the game's order frame by frame (window context with a
  3D table made with client storage; per frame a new rectangle RGB pbuffer drawn by context
  A, tied or copied while attached, detached; drawn through the table by the window context):
  right on ours for both, every frame (Apple's software renderer lags one frame tied).
  `window-check` does the same into a real window (NSOpenGLContext, swap rectangle on): right
  too, and the window shows it.
So the remaining difference is in Core Video's or Core Animation's own objects (the CVOpenGL
buffer pool's pbuffers, the CARenderer context), not in the GL path as such. Parked.

## Front Row (05:40)

Works on the current build (kext and bundle of 2085cab plus the cs-error switch): menu,
reflections, navigation ([capture](img/m6-qe-frontrow.png)). It has to be started with
Cmd+Esc (`qm sendkey 210 meta_l-esc` after a click on the desktop); `open -a "Front Row"`
starts the process but it never takes the screen, on any build (bisected through the M5-era
kext and bundle before that was clear). Desktop, menu, Dashboard re-captured: unchanged.
Frame meter (rig alone): Exposé 26-28 / 9-15 screens/s peak / mean, Dashboard 23-26 / 13.

Build note: after building an older commit from a git worktree, `scripts/build.sh` in the main
tree didn't rebuild (rsync -a gave dev.lan the older source mtimes, older than the objects).
Touch the sources, or build old commits elsewhere.

## Real Racing 2's menu, ruled out (05:45-06:00)

The garbling is in the GPU framebuffer itself: a dump of the game's back buffer at its swap
(`swapdump` switch: `/Library/Logs/RippleGL/swap-PID.ppm`) shows the same five side-by-side
copies with interlaced rows, so it isn't the window present path. Hiding S3TC
(`MESA_EXTENSION_OVERRIDE=-GL_EXT_texture_compression_s3tc`, game started from ssh) changes
the screen shown (the UI panels, top half only) but not the pattern. Each feature the menu
uses works on its own in `gl-feature-check` (ours and software agree): DXT1 uploads (`dxt`),
RGBA uploaded as GL_COMPRESSED_RGBA 2048x2048 with mipmaps (`generic`; we pick DXT5, Apple
DXT3), GL_SHORT attributes from a buffer object at stride 24 (`vbo`), GL_SHORT client arrays
with a texture matrix, a strip drawn from vertex 32. Colour buffers are always 32-bit. Open.

## Core Image filters and Photo Booth effects (06:00-06:20)

No iMovie (no iLife media on the NAS) and no camera, so (decided 05:10) Core Image is
covered with `tools/ci-effects` instead: a photo (Clown Fish.jpg, 480x300) through
1. 24 Core Image filters on our GPU context against Core Image's own software renderer, and
2. all 61 image-filter compositions in /System/Library/Compositions (Photo Booth's effects,
   the photo standing in for the camera) through QCRenderer, our renderer against Apple's
   software renderer.

It found three bugs, fixed:
- **Crash in Core Image** (`update_single_program_texture`, CurrentTex[-1]): Mesa's ARB parser
  kept the previous text's samplers in SamplersUsed when a program object got new text. Mesa
  patch 0006.
- **Abort in Core Image** (double free in `st_program_string_notify`): a vertex program
  re-specified twice freed base_serialized_nir again. Mesa patch 0007. Both still in upstream
  Mesa main (2026-11-11): candidates for an upstream report.
- **GL_APPLE_row_bytes** (pack and unpack row stride in bytes) was refused: now kept per
  context and applied as row length around uploads and readbacks (not in WindowServer).
  ASCII Art came out empty before.
- **CGLTexImagePBuffer** copies again by default: sharing the pbuffer's buffer showed Black &
  White, X-Ray and Line Screen upside down (a window-system buffer is stored flipped against a
  texture). Sharing is behind a debug switch (`pbuffer-tie`).

Results now:
- Filters: 23 of 24 within 1-2 levels of the software renderer or under 1% of pixels;
  CIEdges differs on 3.9% (edge thresholds, the same picture). (Before the copy change,
  CIComicEffect differed on 17.6% and CIZoomBlur on 1.1%.)
  Our GPU takes 2-90 ms per 480x300 frame here against software's 1-5 ms: each render is a
  round trip through QEMU (later performance pass).
- Photo Booth effects: 55 of 61 match (within 1-2 levels or under 1% of pixels). Differ:
  Concert (ours washed out: a blend or accumulator), Neon (17%, glow detail), Blue Print (4%),
  Comic Book (3%), Pointillize (2%, random dots), Pinch (5%, sub-pixel sampling; looks the
  same). Ours 0.4-0.8 ms per frame for most, software 2-3 ms.
- Contact sheets: [Photo Booth page 1](img/m6-booth-1.png), [filters page 3](img/m6-ci-filters-3.png).
- Re-checked after the change: desktop, menus, Dashboard, Quartz Composer (Arabesque 60 fps),
  Front Row. Frame meter: Dashboard 28 / 16.5 screens/s peak / mean, Exposé 21 / 7.4.

## Real Racing 2 intro, more ruled out (06:20-06:40)

- CGLTexImagePBuffer's copy is now sent at once (a flush after the copy): unsent, it reached the
  GPU after the next context's draw. Correct on its own; the intro stays black.
- At the window context's swaps (`swapdebug` now prints the raster state): scissor test,
  stencil, depth, alpha test, blend, logic op all off, colour mask full, draw buffer GL_BACK,
  the window framebuffer. Its frame (one full frame, attributed per context) is: clear 1280x720
  at y 40, glScissor(0,0,0,0) with the test off, bind the video texture (rectangle, unit 0) and
  the 3D table (unit 1), program 5, five interleaved attributes (double position), one
  GL_QUADS from client indices, unbind, swap. Nothing it draws reaches the back buffer.
- `window-check` with glScissor(0,0,0,0) too (WC_ZERO_SCISSOR=1): right.
- The game's element-buffer binds are its own context's, not Core Animation's.
Next: replay that frame's calls in-process from the window context (a debug switch that redoes
the draw with a known texture), to tell the program, the vertex data and the target apart.

## Dashboard: a widget being added flickered (2026-11-11 morning; fixed, 4292cff)

Seen live in testing: a widget being added flickers and can go missing for a few frames. A burst
of display frames during the ripple (`scripts/screen-vnc.sh -n 30`, tiled with
`tools/vncgrab/sheet.py`) showed it: frames with the ripple but no widget, and frames with
no ripple at all, between right ones (3 of 16 ripple frames without the widget).

Cause: WindowServer's display surface is single-buffered, and our driver put the screen on
the display at every flush of its context. dtrace on `ripple_cgl_device_display` in
WindowServer during one ripple (94 frames):

| Caller | Display updates |
|---|---|
| Core Image, `fe_gl_flush` / `fe_gl_unbind_texture_object` (glFlushRenderAPPLE, mid-frame) | 138 |
| `_CGXGLCompositeLayers` (glFlushRenderAPPLE, after the layers) | 94 |
| `CGXGLAccelFinish` (glFlush, the end of the frame) | 94 |

- `glFlushRenderAPPLE` was mapped to Mesa's `glFlush`. Apple defines it (GL_APPLE_flush_render)
  as a flush that does not show a single-buffered drawable.
- With that fixed, 56 updates still came from Mesa's own flush when another context becomes
  current (`_mesa_make_current`): WindowServer changes to Core Image's context mid-frame.
- The GL_APPLE_fence calls were done with `glFlush`/`glFinish` and showed the drawable too.

Now a single-buffered drawable is shown only by the program's `glFlush`, `glFinish` or a swap
(`present_ok` in the context, checked in `drawable_flush_front`); `glFlushRenderAPPLE`,
`glFinishRenderAPPLE` and the fence calls flush without showing. One display update per frame.

Checked on VM 210: the widget is in all 48 ripple frames of three runs (a pixel inside it,
`pngpix.py`). Desktop, File menu, Exposé, Dashboard, Front Row (menu, navigation, back),
gl-gears and `window-check` look as before. Not slower: Dashboard 71-74 / 37-44 frames/s and
29-31 / 13.4-17.1 screens/s (64-67 / 31-35 and 24.7-30.5 / 11-15.3 before), Exposé screens/s
21-28 / 8.6-13.4 over five runs (18-27 / 9.3-15.2), gl-gears 45-52 frames/s (40-45). Measured
while another job copied files on the rig at idle priority.

The first try crashed WindowServer at start: for WindowServer's own contexts the entry points
get GLEngine's context pointer, not ours (`ripple_cgl_context_for` maps it). `gen_fences` and
`swap_APPLE` had the same mistake and are fixed with it.

## Three points reported in testing, 2026-11-11 noon

Audit of the same day: [audit-2026-11-11.md](audit-2026-11-11.md).

**1. Black glitches at the button at the top right of a Finder window (fixed, 3f15659).**
Clicking it shows or hides the toolbar with an animation. For that AppKit puts an overlay
window in front, drawn by Core Animation with OpenGL: a snapshot of the window and its shadow
with transparent margins, on a surface Core Animation marks non-opaque
(`CGSSetSurfaceOpacity`, straight to the window server, not through CGL). Our driver shows a
GL surface through a private window bound to it, and that window was opaque: WindowServer
drew the surface without blending (RGB tiles, blend off), the margins black, for about ten
frames. Now the private window follows the surface.
- `CGSGetSurfaceOpacity` can't be used: in 10.6.8 it returns error 1001 for every non-NULL
  pointer (an inverted check). `gld_opacity.c` watches the setter instead, by pointing every
  loaded image's symbol pointer for it at a function that notes the setting.
- A non-opaque private window for every surface also worked, but gl-gears fell from about 48
  to about 30 frames/s (each present waited about 9 ms longer), so it is only done for
  surfaces that are non-opaque.
- A non-opaque window's pixels are colour-matched from the window's own colour space (pure
  green came out as 46 255 4), so it also gets the surface's colour space.
- Checked: 56 frames of the animation, both directions, none with black.

**2. Photo Booth (fixed, 3f15659).** Without a camera it should show a black view with "There
is no connected camera", a round shutter button and the photo strip. All three were white.
Core Animation draws all of an app's layer-backed views with one GL context and attaches it
to each view's surface in turn. The driver kept the private window (which holds a surface's
picture) with the context, so each attach to the next surface destroyed the previous one's.
The private window and the render targets now belong to the surface.
Also found there: the swap rectangle (Core Animation's partial updates) was applied upside
down; `swaprect-check` shows ours now matches Apple's software renderer pixel for pixel.
Live effects still need a camera to test.

**3. Real Racing 2, probe only (out of this milestone's scope).** Two separate problems, both
in the game's own process:
- *Intro video: nothing is drawn.* One cause found and fixed (33a9097): Core Animation's
  colour table for video is a 32x32x32 texture made with client storage, which the emulation
  did not cover for 3D textures. The frames Core Animation's context hands over are still
  empty (all zero, `presentdump`). Ruled out today with the trace: the vertices are right
  ((0,40) to (1280,760), `vertex_matrix` 2/1280, 2/800), the shaders compile and link (they
  use `highp`/`lowp`, which Mesa takes), the video texture is the one tied from the pbuffer.
  Not yet looked at: the uniforms `texscale0..2` and whether the tied texture is complete in
  the window context (a copy made in another context of the share group).
- *The game's own picture is sheared:* a 1280-wide image shown as five side-by-side copies,
  each a row lower, squeezed into the top fifth, which is a 1280-pixel row read 256 pixels at
  a time. This morning it was already like that in the game's draw buffer, before our present
  path (`swapdump`); not re-checked after today's changes. Ruled out: `GL_UNPACK_ROW_LENGTH`
  (the game sets 0, 32, 640, 1280 only), row bytes and `glPushClientAttrib` (never called),
  the winsys transfer stride.
- With point 1 fixed the intro no longer shows black but the sheared picture behind it (the
  video layer is transparent and empty).
- Estimate: one to two days. The intro needs the remaining state of one draw compared with a
  working copy (`window-check` already draws the same quad right, so the difference is
  small). The shear needs the game's frame path traced once from its render target to the
  screen; the tools for both exist now (`trace` with vertex data, `swapdump`, `presentdump`).

## Concert effect, narrowed down (2026-11-11 afternoon)

Still washed out on ours, but now located: it is the composition's image accumulator
(`QCImageAccumulator`), the only one among the 61 effects.
- `CI_EFFECTS_FRAMES=n` renders n frames before the compared one: with 0 ours matches the
  software renderer (largest difference 5), with 1 it is 1.8% of pixels off, with 2 94%, with
  6 or 12 99.6%. Each frame adds brightness that the software renderer does not add.
- Per frame the trace shows a texture tied twice to the output pbuffer itself (the previous
  picture fed back), blur passes in framebuffer objects cleared to 0.25 or 0.258 on all four
  channels, the same value as the textures' border colour with `GL_CLAMP_TO_BORDER` (Core
  Image's fill outside an image), and source-over blending into the pbuffer.
- Not the cause: sharing the pbuffer's buffer instead of copying it (`pbuffer-tie`: the same
  result), `glPushClientAttrib` (never called here).
- Mesa reports one `GL_INVALID_FRAMEBUFFER_OPERATION in glBegin` in the run: a draw into an
  incomplete framebuffer, not yet tied to a pass.
- Next: find which pass differs by reading back each pass's target on ours for frames 0 and
  1 (the first frame where the feedback counts), starting with the two feedback textures'
  alpha: a fill of 0.25 alpha blended over itself each frame converges to white unless
  something limits it, which is what the picture looks like.

## Real Racing 2 intro: where it stands (paused 2026-11-11 for the release)

Core Animation's window context in the game draws into a window framebuffer that Mesa reports
incomplete and 0x0 (status 0x8CD7), although its drawable holds a 1280x800 back texture: its
clears and the video quad are dropped, so its frames are empty. The game's own context on the
same window has a complete 1280x800 framebuffer. `swapdebug` now logs the framebuffer status and
the drawable behind each swap. Next step when resumed: why that framebuffer is never validated
to the drawable's size.

## The same measurements on the GeForce 9600 GT (VM 211, 2026-11-11 evening)

Apple's NVIDIA driver at 1920x1080 (the monitor offers 1080p, 720p and TV modes, no 1280x800;
switching to 1280x720 with `tools/setmode` hung WindowServer until a reboot). One Finder
window, the same scripts:
- Frame meter, peak / mean screens per second, three runs: Dashboard 22.1-24.9 / 10.8-11.9,
  Exposé 15.9-18.0 / 7.4-10.5, menus 1.0 / 0.4.
- Flurry: 30 frames/s (glFlush), 2.3% of a CPU. Quartz Composer Arabesque: 58 frames/s,
  47% of a CPU. Angry Birds Rio title screen (full screen): 60 frames/s, 13% of a CPU.
- `ci-effects`: filters 23 of 24 match software rendering (CIEdges 2.6% of pixels), 1.0-3.2 ms
  a frame; Photo Booth effects 54 of 61 match, 0.2-0.3 ms for most. The 7 that differ: Blue
  Print 4.3%, City Lights 4.1%, Comic Book 3.4%, Concert 93.6%, Neon 17.0%, Pinch 78.3%,
  Pointillize 2.4%. So Concert, Neon, Pinch and the others differ on real hardware too: most of
  our differences are a GPU's, not our driver's.
- Calculator's window is silver-grey with light keys here; on our driver its body is black
  (issue #12).

## Real Racing 2 and Chess: a depth buffer the host could not make (2026-11-12)

Both faults of Real Racing 2 (black intro, garbled menu) and Chess's black board had one cause.
The frontend gave every pixel format with a stencil buffer a `Z24_UNORM_S8_UINT` depth buffer
without asking the screen. virglrenderer has `S8_UINT_Z24_UNORM` but not that one: it logged
"unknown format is 19" and made nothing, QEMU still answered the creation with success, and
the first command that used the buffer (CREATE_SURFACE for the depth attachment) failed as
"Illegal resource". virglrenderer then drops the rest of that command buffer and leaves the
process's context in error, so later commands, of every GL context in the process, are lost
more or less at random: the game's own picture came out in pieces, and Core Video's and Core
Animation's draws for the intro never happened.

Fix: the depth, stencil and accumulation formats of a window or pbuffer are chosen from what
the screen supports (`cgl_context.c`, `depth_stencil_format`). Real Racing 2 plays its intro
and draws its 3D menu right, at 56 frames/s; Chess shows its board.
`gl-feature-check stencil` draws with the stencil and depth buffers of such a drawable and
reads the result back; `tex3d` and `yuv` (Core Video's real conversion program) came out of
the search and pass on both renderers.

How it was found, and two traps on the way:
- **The host says what it refuses.** On a Proxmox host, QEMU's output is in the journal:
  `journalctl | grep -E 'vrend|unknown format'` showed one "Illegal resource" per start of
  the game. Look there first when something draws black or in pieces. The new debug switch
  `/Library/Logs/RippleGL/reslog` logs every buffer a process makes and destroys, to look the
  number up.
- **The swap debug log damaged what it inspected.** It called Mesa's completeness test, which
  is for framebuffer objects, on a window framebuffer; for one without a depth buffer (Core
  Animation's) that leaves it 0x0 and incomplete. The "incomplete framebuffer" recorded above
  as where the intro stood was this log's own doing. Fixed.
- **Read-backs lie once the host context is in error.** A read-back is a command too; when
  the host drops it, glReadPixels returns whatever the staging memory held, here the video
  frame uploaded just before. A scratch texture cleared to a known colour read back as video
  data. So pixel values logged from inside a broken process prove nothing.

## Real Racing 2 in UTM: a host without S3TC (2026-11-12)

On the Proxmox rig the fix above was enough. In UTM on an Apple-silicon Mac the game's menu
still came out wrong: the 2D menu right, the car and scenery covered in coloured block noise,
and nothing in the host's output.

Cause: the host there (ANGLE, OpenGL ES on Metal) offers no S3TC texture compression, so our
renderer did not list `GL_EXT_texture_compression_s3tc` and refused DXT uploads with
GL_INVALID_ENUM. Every Mac GPU of the time has S3TC, and the game uploads DXT textures without
asking. `gl-feature-check dxt` showed it in one run: "upload error 0x500, s3tc NOT listed".

Fix: the CGL frontend sets Mesa's `allow_compressed_fallback` option (`cgl_context.c`), as
Mesa's own frontends do by default. With it Mesa lists the extension and decodes such textures
on the CPU when the host cannot take them. A host with S3TC is not affected (the rig still
gets DXT natively; `dxt` and `generic` give the same results as before). In UTM the menu is
drawn right at 57 to 59 frames/s, and Chess shows its board.

In a race the game makes about 12 frames/s in UTM. Played in testing the same day: playable
at that rate. Open, for the performance pass: its render thread uses a whole
emulated CPU: about a third in the game's own lens flare test
(`M3GMesh::IntersectsWithLineFast`), about a third in our draw path (sampler state encoding and
a new transfer for each vertex upload), and four more threads poll with `usleep`.

Later (2026-11-25): the CPU decode is now a block at a time (`ripple_s3tc.h`, patch 0011; the
same decoder as the Vista/7 driver's, same texels as Mesa's on 20 million random ones). Measured
in UTM (ripple-sl1068, the same boot, with the debug switches `dxtstats` and `dxtmesa`): the game's
start to its menu decodes 132 DXT uploads, 15.4 million texels, in 0.33 s against 1.47 s with
Mesa's unpack. Its last upload comes about 171 s after launch either way, so the decode was a
small part of that wait; most of it lies elsewhere.

Looking at a guest's screen without a screenshot from the host: two debug switches write what
the driver has, as PPM files in `/Library/Logs/RippleGL/` (`scripts/sheet.sh` converts them).
`touch displaydump` gives the whole screen at WindowServer's next redraw (`display.ppm`);
while an app's window is shown by the kernel WindowServer does not redraw, and `touch swapdump`
gives each app's frame at its next swap instead (`swap-PID-CONTEXT.ppm`). The log lines alone
were not enough here: they showed presents at a good rate while the picture was wrong.
For a flicker, `touch displayburst` logs one line per frame sent to the display for the next
240 (buffer, a checksum of 64x48 sample points, how many of them are dark) in the program's log;
two buffers alternating with different sums is a frame-by-frame flicker that single dumps miss
(Call of Duty 2, 6 Dec: every second frame black).

## Video: a texture made from an IOSurface has to follow the surface (2026-11-13)

Seen in testing in UTM: the Welcome movie, at first boot and again in QuickTime Player, showed
only its first few frames, over and over. It was the same on the Proxmox host, where earlier
checks of "a movie in QuickTime Player" had rested on single screenshots, which cannot show
frames repeating.

Cause: `CGLTexImageIOSurface2D` (GLI parameter 910) copied the surface's pixels into the texture
once, on the assumption that Core Video makes a texture for every frame. It does not: it keeps
a pool of IOSurfaces for a movie (16), makes one texture for each the first time it is shown,
and from then on only decodes into the surfaces and binds the textures. Counted with dtrace
during 10 s of playback: 18 calls for about 200 frames shown.

What Apple's drivers do, measured with `gl-feature-check iosurface` (two textures on two
surfaces; the surfaces are refilled, the textures bound and drawn again): on the GeForce 9600 GT
the textures show the new contents; Apple's software renderer keeps the first ones (Core Video
must take another path there, movies play on it).

Fix (`cgl_apple.c`): the surface is remembered with its texture, in the table the
client-storage textures are in, and at a later bind it is copied in again when the surface's
seed (`IOSurfaceGetSeed`, its change counter) has moved. The texture forgets the surface when it
is deleted or given another image, and a share group's entries go with its last context.
Not covered: a texture that stays bound from frame to frame and is never bound again.

Checked on the dev VM: the test gives the 9600 GT's result; the Welcome movie plays through in
QuickTime Player at its 24 frames/s (the same scenes as on the 9600 GT, in screenshots a second
apart); Real Racing 2's intro, which goes through QTKit, as before.

## Screenshots inside the guest were black (2026-11-13)

`screencapture`, Cmd-Shift-3 and anything else that asks WindowServer for a picture of the
screen got a black picture of the right size with Quartz Extreme on, while the display itself
was right.

How WindowServer takes it, traced with dtrace on its IOKit calls (`CGXHWCaptureDesktop`,
CoreGraphics 10.6.8): no OpenGL read-back at all. It opens a surface on the accelerator, gives
it an id (SetIDMode, windowed, 32 bit), a shape over the whole screen together with a backing
of its own (SetShapeBackingAndLength: options 0x7, row bytes 5120, 4 096 000 bytes for
1280x800), takes a write lock in the backing (WriteLockOptions 0), unlocks, and reads the
backing. So a lock on a surface that has only ever existed on the screen is expected to hand
out what the screen shows there. Our kext handed the backing back as it came: zeroes.

Fix (`RippleSurfaceClient::fetchScreen`): at the first lock of a new surface that came with a
backing, the screen's pixels under the surface are put into the backing: a copy on the GPU
from the displayed buffer into a buffer over the client's memory, then that buffer read back,
in a context the accelerator keeps for its own copies. Only with a GPU buffer on the display,
and only for the first lock, so a window that draws into its backing itself is left alone
after that.

Checked on the dev VM: `screencapture -x` and Cmd-Shift-3 give the same picture as the host's
view of the screen (desktop, Chess, a dialog, a GPU-drawn and a software-drawn gl-gears
window); a capture takes 0.16 s; the software-drawn gl-gears window, whose surface has a
backing too, runs as before (58.8 frames/s). 10.6's `screencapture` has no option for a single
window or a rectangle from the command line; the interactive selection (Cmd-Shift-4) was not
tried.

## A software-drawn GL window in two shades: GL errors nobody asked about (2026-11-14, #27)

`gl-gears -s -f 3 -c` (Apple's software renderer, three frames, then a second window crosses
it) left the band the other window had passed in other colours than the rest: blue
(48,48,242) became (46,0,242), red (194,24,0) became (192,0,1), green (0,174,43) became
(27,178,43). The GeForce 9600 GT shows one shade throughout, so it was ours.

What the colours are. The second set is the first converted from sRGB to the display's
profile; computed with the profile's numbers the three come out as (46,1,242), (192,0,3) and
(28,178,44). (The display has no EDID, so Mac OS X made a profile with the Generic RGB
primaries and the sRGB curve.) So the window of Apple's software renderer carries sRGB, and
WindowServer converts it when it composites: sometimes.

Why only sometimes (GL trace of WindowServer, `trace` and `burst` switches). WindowServer
draws every layer through an ARB fragment program. Most only copy the texture; a layer with a
colour space of its own gets one with two rows of a lookup texture and a matrix between them
(here `{0.974914, 0.0274256, -0.00217372}`, `{-0.0200152, 1.05412, -0.0342239}`,
`{0.00168316, 0.00158642, 0.996996}`). Around each program it does this:

    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, id);
    glGetError();                       /* an error: no program for this layer */
    glEnable(GL_FRAGMENT_PROGRAM_ARB);  /* or, for a new one, glProgramStringARB first */

and with an error it draws the layer with fixed-function texturing instead (a new program is
deleted again). The error it found was not from the program. Our bundle refused two
Apple-only pixel-store names in WindowServer with `GL_INVALID_ENUM`, on purpose since M5:
`GL_UNPACK_ROW_BYTES_APPLE`, which WindowServer sets to 0 at the start of every pass, and
`GL_UNPACK_CLIENT_STORAGE_APPLE`, which it sets before every texture it makes. The error
stayed set until the next `glGetError`, which is the one after the first program of the pass.
So the first layer of every pass, and every layer drawn right after an upload of its texture,
lost its program. For the copying programs that changes nothing to see. For the converted
window it meant: unconverted when its program flushed a frame (upload, then draw) and when it
was the lowest layer of a pass (an uncovered strip inside it), converted otherwise. In the
12 s of the test WindowServer made and deleted 51 programs and drew the window's tiles 17
times without and 25 times with the conversion.

Fix (`cgl_apple.c`, "Errors nobody asked about"): neither name raises an error any more, in
any program. Row bytes are kept per context in WindowServer too, as elsewhere. The query of
the client-storage state still gives WindowServer no answer (the value stays unwritten, as it
was with the error): answering it made WindowServer drop the menu bar in M5, and that was not
tried again. `/Library/Logs/RippleGL/cs-error` brings the old errors back for comparisons.

Checked on the dev VM, same bundle with the switch on and off:

| | errors as before | now |
|---|---|---|
| gears window after the crossing | two shades | one: red (192,0,1), blue (46,0,242) everywhere |
| draws of the window's tile with its program | 25 of 42 | 42 of 42 |
| `glGetError` giving an error (Exposé and Dashboard runs, dtrace) | 1250 of 6091 | 0 of 8065 |
| programs deleted again | 189 | 0 |
| passes and screen updates in those runs | 392 and 392 | 378 and 378 |

Desktop, a Finder window with its shadow and an open menu are the same picture pixel for
pixel before and after, except the Dock's shelf (one level in places) and the clock; Exposé
and Dashboard look the same. Frame pacing is unchanged (`scripts/pace-run.sh`, two runs each:
Exposé 78-80 against 78-89 screen updates per second in bursts, Dashboard 66-68 against
66-67, median gap 10 ms in all of them).

One number did change, and it is not a slowdown: WindowServer's own frame counter (the frame
meter's frames/s) reads about half of what it did, see `perf-notes.md`.

## The RSS Visualizer seam: a borrowed drawable reset the viewport (2026-11-14, #26)

The RSS Visualizer screen saver showed a soft vertical seam at about 64% of the picture's
width (first seen in UTM; a GeForce 9600 GT draws it without). It is on the Proxmox host too,
so not a matter of OpenGL ES hosts: in screenshots of the preview the columns' mean green
holds still for about 6 pixels and catches up within 3 (about 1.4 levels).

How the saver draws (GL trace, and the new `fbodump` switch, which writes every framebuffer
object of a context to `fbo-PID-CONTEXT-NAME.ppm` with its alpha as `-alpha.pgm`): a 512x512
grey cloud image from the composition, which tiles seamlessly (first against last column
differ by 1.0 on average, neighbours inside by 0.85), goes through Core Image into a 512x512
texture; Quartz Composer draws that texture twice with `GL_REPEAT` and a moving offset into
another 512x512 texture, and maps the result onto a sphere. The Core Image texture was the
wrong one: its first and last columns differed by 17 to 35 levels, its first and last rows by
39 to 61. Tiled, it showed its joins, and the scrolled copies carried them into the picture.

Why. Core Image works in contexts of its own on 551x551 buffers and draws the result with
the caller's context: a 512x512 quad, texture coordinates 0 to 512, into the 512x512 texture,
with the viewport the caller had set (512x512). dtrace on the bundle showed that draw going
out with a 551x551 viewport, which no call of the program had set in that context: the
picture came out 551/512 too large, so only 476 of its 512 columns and rows landed in the
texture. The viewport came from Mesa. A context without a drawable (Quartz Composer's here)
is made current on Mesa's placeholder framebuffer. When such a context reads from a pbuffer,
our frontend lends it that pbuffer as its drawable for the moment
(`ripple_cgl_context_set_read_drawable`), and Mesa, seeing the context on a real drawable
for the first time, sets "the initial viewport and scissor box" to the drawable's size:
551x551, over what the program had set.

Fix (`cgl_context.c`): while a context without a drawable borrows one, Mesa is told its
viewport is initialised already; a context that later gets a window of its own is still
initialised to that window's size.

Checked on the Proxmox host: the Core Image texture tiles again (first against last column
0.6 to 1.3, like its neighbours; rows 1.4 to 2.2), the composed picture has no step, and in
two screenshots of the preview no column step stands out (largest 0.21 against a median of
0.055, at scattered places; before 0.3 to 0.4 always in the same columns). Desktop, a window,
a menu, Exposé and Dashboard look as before; `ci-check` gives the same pixels on the GPU as
in software. Not run again in UTM: the fault and the fix are in the guest's part and the
same on every host.

## Cinebench R11.5's OpenGL check (2026-11-25, issue 154)

`CINEBENCH OSX -cb_opengl` compares one frame of its scene (frame 710, 900x650, read back with
`glGetTexImage`) with a reference picture it ships (`plugins/bench/ogl/oglref_710.tif`) and
refuses to give a score when too many pixels differ. With the driver: 25,729 wrong pixels,
"reference match 95.60%", test failed. The pictures were looked at through two new debug
switches (`/Library/Logs/RippleGL/texdump`: what a program reads back with `glGetTexImage`,
and the context's textures) and the existing call trace.

First cause, fixed. Before the test Cinebench measures depth precision: it draws a slope of
0.0001 into a depth texture of 32, 24 and 16 bits and reads it back as floats. Ours returned
a 24-bit depth buffer with its low 8 bits lost, so 24 bits looked like 16, Cinebench took a
16-bit depth buffer for its scene, and near surfaces fought along every edge. The buffer
itself keeps 24 bits (a surface 0.000003 nearer shows); only the read-back is short. The
value that comes back is the 24-bit depth with its low byte zero, on every path
(`glGetTexImage` as floats or integers, `glReadPixels`), while the 32-bit format reads back
whole: the loss is on the host renderer's side, in how it hands a 24-bit depth buffer back.
Fix in the GL frontend: a program's 24-bit depth texture is kept in the 32-bit depth format,
as Apple's software renderer does (it reports 32 bits for all three). `gl-feature-check depth`
shows it: 7 different values in the row before, 64 after, like software.

After it: 20,241 wrong pixels, 96.54%, still failed. Our frame now equalled the reference
exactly everywhere (compared pixel by pixel) except on one building: its window panes and
shop front are black in the reference and carried an extra neutral grey in ours (84 to 151 of
255, the same in every run, the same with the texture cache off).

Second cause, fixed: one of our own speed trims. Found by editing the program's shaders at
run time (new debug switch `/Library/Logs/RippleGL/shadersub`: a text to find in every GLSL
shader and its replacement), one Cinebench run per question:

- the grey is the facade material's highlight term; with that one lookup forced to 0 the count
  falls to 3,629. The facade program has three `sampler2D` uniforms (a highlight table on unit
  0, two pictures on units 1 and 2), and the highlight lookup read a white mask picture instead
  of its table;
- every texture reads back exactly as Cinebench handed it over (checksums, `texdump`), and the
  same three-sampler program alone draws right (`gl-feature-check samplers`), as do depth
  peeling (`peel`), the highlight tables (`redlum`) and 1D lookups (`tex1d`);
- Mesa patch 0011 (2026-11-13) made the virgl driver skip sampler-state binds that repeat
  what is bound. With every bind sent again the count is 3,625. Tried one event at a time
  (`RIPPLE_GL_SAMPLER_FORGET`): the host needs the bind after new sampler views, and after
  nothing else (not after a shader bind, a framebuffer change, a blit, a clear or a flush).

Why: when the host renderer (virglrenderer 0.10.4 here) gets a new sampler view it binds
that texture on whichever texture unit happens to be active, which can be another sampler's
unit, and it puts every unit right again at the next draw only for the slots a sampler-state
bind has marked. Mesa sends such a bind after every change of textures, which is what the
patch took out. The patch now forgets what is bound whenever sampler views or a shader are
set, so those binds go out again; only binds with no texture change in between are still
skipped, which is little.

With both fixes: 3,625 wrong pixels, "reference match 99.38% (test successful)", and
Cinebench's OpenGL score is 33.23 frames/s (Proxmox host, 1280x800, 4 CPUs). Checked on the
same boot with the old behaviour switched back on for comparison (`RIPPLE_GL_SAMPLER_FORGET=1`):
OpenArena's timedemo 99.6 against 99.8 frames/s, the 24 Core Image filters 85.9 and 76.8 ms
against 78.9 and 78.1, the Photo Booth effects 47.8 against 48.3 ms. Programs that showed a
wrong texture on some surface before may have had this cause.

## The two host behaviours behind the Cinebench fixes, on a newer host (2026-11-25)

Checked once on a second Intel UHD 630 host with QEMU 10.0.13, virglrenderer 1.1.0 and Mesa
25.0.7 (the Proxmox host has virglrenderer 0.10.4), with a copy of the same guest:

- **Sampler views.** With the sampler binds as they were before the correction
  (`RIPPLE_GL_SAMPLER_FORGET=1`) Cinebench's reference check gives the same picture as with
  it: 3,625 pixels off, test successful. On the Proxmox host that setting draws the glass
  with the wrong texture. So the newer renderer does not need the repeated bind.
- **Depth read-back.** With the 24-bit depth format kept (`RIPPLE_GL_DEPTH24=1`, a debug
  switch added for this check) a 24-bit depth texture still gets 32 bits there: the host does
  not offer the 24-bit format for textures, and `gl-feature-check depth` reads 64 different
  values back in both cases. On the Proxmox host the 24-bit format is offered and comes back
  with its low 8 bits lost.

Both workarounds stay: they cost nothing measurable and Proxmox 8 ships the old renderer.
Neither behaviour is there to report against the current renderer.

## Border colours on a host without them (2026-11-26, issue 206)

Core Image gives its rectangle textures `GL_CLAMP_TO_BORDER` and a border colour, mostly
transparent black: a filter that reads outside its input picture gets nothing there. UTM's
host renderer is OpenGL ES through ANGLE, and virglrenderer logs "Sampler border color setting
requested but not supported" for every such sampler; the lookup falls back to the texture's
edge. Seen with `ci-effects` and a picture larger than the 480x300 it renders (a filter then
reads past the edge on two sides only, which the usual picture hides less well): blurs stayed
opaque at the edge, a twirl or pinch smeared the edge pixels into the area that should be
empty. The same run on a host with desktop OpenGL has none of it.

Mesa patch `0014` does the border in the fragment program on such hosts, the way Mesa's state
tracker already does `GL_CLAMP` for drivers without it:

- `st_get_tex_border` finds, for an ARB or fixed-function fragment program, the sampler units
  that clamp to their border in s and in t, and those among them that filter linearly. The
  three bitmasks are part of the fragment variant's key. A texture or sampler change that
  alters them asks for another variant (`st_invalidate_state`).
- The variant gets a pass (`lower_tex_border` in `st_program.c`) that, after each lookup of
  such a sampler, mixes the result with the border colour by how much of the lookup lies
  outside the texture: all or nothing with nearest filtering, and with linear filtering the
  half-texel ramp the filter itself gives at a border (the host's clamp to the edge supplies
  the texel side of that mix). The texture's size comes from a size query in the shader.
- The border colour comes in as a new state variable, `STATE_TEX_BORDER_COLOR` with the
  texture unit, so a changed colour is a changed constant and not another variant.
- It is on when the host has no rectangle textures, which among the hosts this build draws
  on is the OpenGL ES one. `RIPPLE_GL_BORDER_TEST=1` or `=0` in a program's environment
  forces it on or off.

Not covered: GLSL programs (their sampler units can change after the link), vertex programs,
and 3D and cube textures. Whether a real program needs the GLSL case was looked at the same
day with call traces from launch into play: Real Racing 2, Cinebench R11.5 and Angry Birds
Rio all draw with GLSL programs and none of them ever sets `GL_CLAMP_TO_BORDER` or a border
colour (they use repeat and clamp to edge). The system's own users of border colours, Core
Image and WindowServer, draw with ARB programs. So the GLSL case is left open until a
program shows it.

UTM on an M1 Max, the fix off and on by that variable, ours against the software renderer,
pixels off by more than 16 levels on more than 1% of the picture:

| | off | on |
|---|---|---|
| 24 filters, 960x600 picture | 7 differ (twirl 10.9%, pinch 9.4%, Gaussian blur and gloom 8.0%, motion blur 6.2%, edge work 1.7%, pointillize 1.5%) | 1 (edge work 1.5%) |
| 24 filters, the usual picture | 9 | 2 (edges 3.9%, edge work 1.8%) |
| 61 Photo Booth effects | 9 | 5 (Blue Print, Comic Book, Concert, Neon, Pinch) |

With it on, UTM shows the differences the Intel hosts show (the edge filters, and the effects
that differ on a real GeForce too) and no others. Looked at: the paired twirl and pinch
pictures, and after a restart the desktop with the menu bar, a window with its shadow and
Dashboard. OpenArena's timedemo in UTM: 20.0 frames/s with the test off and 20.0 with it on.

Checked against real border colours on the second Intel host by forcing the test on there:
the counts stay as they are (0 of 24 with the larger picture, 1 of 24 and 6 of 61 with the
usual one). The test is not bit-identical to the host's own border: a twirl and a pinch then
differ from the software renderer on 0.2 to 0.3% of the pixels (by up to 65 levels) where
they did not before.

## Games and programs of the time, with the development checks (2026-11-27)

Run with `tools/sl-checks/check-run.sh` around each (driver skips, kext errors, host renderer
errors) and the picture looked at:

- **Halo 2.0.4** (UTM, it needs a sound device and a real CD drive): first it crashed at its
  settings dialog. It copies the extension list into a fixed-size buffer; ours had 179
  extensions in 4,496 characters (Apple's software renderer 110 in 2,624), and the rest
  overwrote its stack (a pointer of 0x5f657275, "ure_"). Mesa's year limit, set for Halo by
  program name, gives it 3,322 characters. Then it quit when its game started: its vertex
  programs alias outputs (`ALIAS oPos = result.position;`), which Apple's parser takes and
  Mesa's refuses; the ALIAS rewrite now turns `result.*` into `OUTPUT`. A refused ARB
  program now counts as a skip and its text goes to the debug log. Now it reaches its menu,
  full screen, with 0 skips.
- **Auxiliary buffers** (Blender 2.49, Halo, Call of Duty 2 ask for them): given as
  renderbuffers in a window framebuffer's color attachment slots 0..3, named GL_AUX0..3 (Mesa
  patch 0017). Apple's software renderer crashes in its first clear of a pbuffer with an
  auxiliary buffer, so `gl-feature-check aux` checks against the colours each read should have.
- **Pass:** Neverball 1.5.3, Armagetron 0.2.8.3.3, Stellarium 0.11.2, Hedgewars 0.9.17, VLC
  1.1.12 (Intel Iris Xe host), Nexuiz 2.5.2 (UTM; on a guest without a sound device it loops
  asking CoreAudio for one), Blender 2.49b, the BioShock and Quake 4 demos (Proxmox host).
- **Fails the checks:** Cinebench R11.5 asks for multisampling and for auxiliary buffers with
  their own depth and stencil (132 skips, issue 325); its own picture check passes (99.38%).
  On the Iris Xe host (QEMU 11.1.3) it hangs the guest, on main's build too: three processors
  wait in `mp_rendezvous_action`, one in `mp_kdp_wait`. It doesn't hang on the Proxmox host.
- **Not ours:** Frets on Fire stops in Python's Objective-C bridge on 10.6 before any GL.
