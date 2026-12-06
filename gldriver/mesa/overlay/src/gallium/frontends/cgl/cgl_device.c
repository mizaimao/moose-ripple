/*
 * The GPU device behind the CGL frontend (moose-ripple, M4): one connection to the kext's
 * user client and one gallium screen per process, made on first use. GPU-neutral apart from
 * choosing the winsys by the backend the kernel reports (docs/kext-uapi.md, decision 0005).
 */
#include <stdbool.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "frontend/api.h"
#include "state_tracker/st_context.h"
#include "pipe/p_screen.h"
#include "util/simple_mtx.h"
#include "util/u_debug.h"
#include "util/u_memory.h"
#include "virgl/ripple/ripple_virgl_public.h"
#include "virgl/ripple/ripple_gpu_uapi.h"

#include "cgl_device.h"

static simple_mtx_t device_lock = SIMPLE_MTX_INITIALIZER;
static struct pipe_frontend_screen *device_fscreen;
static bool device_failed;
static uint32_t device_backend;   /* RIPPLE_GPU_BACKEND_* of the screen */

/* A reference to the accelerator service, kept for the life of the process. WindowServer drops
 * its own when a display is reconfigured (a change of resolution) and looks the service up
 * again, while its OpenGL side goes on using the port it had. With no other reference in the
 * process that port name dies at that moment: every surface WindowServer then asks for fails,
 * and it crashes in its fallback (known issue KI-11). */
static io_service_t device_service;

static int
ripple_cgl_get_param(struct pipe_frontend_screen *fscreen, enum st_manager_param param)
{
   return 0;
}

/* ---- The second GL thread ----------------------------------------------------------------- *
 * Mesa can run a context's GL calls on a thread of its own ("glthread"): the program's thread
 * only queues them, and the driver's work for a frame no longer holds the program up. Under
 * emulation, where the program's thread is the limit, OpenArena's timedemo ran 18 to 19%
 * faster with it (2026-11-26). What the frontend does about it is in cgl_dispatch.h.
 *
 * On by default for every program but WindowServer, in a guest with two processors or more
 * (the second thread needs one of its own). WindowServer keeps its calls on its own thread:
 * it gained nothing measurable from the second one, and it is the one process whose failure
 * takes the desktop with it. Switches, read once when a process makes its first context:
 *   RIPPLE_GL_THREAD=0 or 1 in a program's environment: off or on for that program;
 *   the file /Library/Logs/RippleGL/no-gl-thread: off for every program started after it;
 *   the file /Library/Logs/RippleGL/gl-thread: on for every program, WindowServer included
 *   (at its next start).
 * The environment wins over the files, no-gl-thread over gl-thread. */
#include <sys/sysctl.h>

bool
ripple_cgl_device_second_thread(void)
{
   static int wanted = -1;

   if (wanted < 0) {
      const char *env = getenv("RIPPLE_GL_THREAD");
      int cpus = 0;
      size_t size = sizeof(cpus);
      if (sysctlbyname("hw.activecpu", &cpus, &size, NULL, 0) != 0)
         cpus = 1;
      if (env)
         wanted = atoi(env) != 0;
      else if (access("/Library/Logs/RippleGL/no-gl-thread", F_OK) == 0)
         wanted = 0;
      else if (access("/Library/Logs/RippleGL/gl-thread", F_OK) == 0)
         wanted = 1;
      else
         wanted = cpus >= 2 && strcmp(getprogname(), "WindowServer") != 0;
   }
   return wanted;
}

/* Mesa calls this on the second GL thread when the thread starts. Nothing to prepare: no
 * window-system call is made from that thread (cgl_drawable.c shows a frame from the
 * program's thread). */
static void
ripple_cgl_set_background_context(struct st_context *st, struct util_queue_monitoring *info)
{
}

bool
ripple_cgl_device_info(struct ripple_gpu_info *info)
{
   io_service_t svc = IOServiceGetMatchingService(kIOMasterPortDefault,
                                                  IOServiceMatching(RIPPLE_GPU_SERVICE_CLASS));
   io_connect_t conn;
   size_t size = sizeof(*info);
   bool ok;

   if (!svc)
      return false;
   ok = IOServiceOpen(svc, mach_task_self(), RIPPLE_GPU_CLIENT_TYPE, &conn) == KERN_SUCCESS;
   IOObjectRelease(svc);
   if (!ok)
      return false;
   ok = IOConnectCallStructMethod(conn, RIPPLE_GPU_GET_INFO, NULL, 0, info, &size)
        == KERN_SUCCESS && info->api_version == RIPPLE_GPU_API_VERSION;
   IOServiceClose(conn);
   return ok;
}

static struct pipe_screen *
ripple_cgl_create_screen(void)
{
   io_service_t svc = IOServiceGetMatchingService(kIOMasterPortDefault,
                                                  IOServiceMatching(RIPPLE_GPU_SERVICE_CLASS));
   struct ripple_gpu_info info;
   io_connect_t conn;
   size_t size = sizeof(info);

   if (!svc)
      return NULL;
   kern_return_t kr = IOServiceOpen(svc, mach_task_self(), RIPPLE_GPU_CLIENT_TYPE, &conn);
   if (kr != KERN_SUCCESS) {
      IOObjectRelease(svc);
      return NULL;
   }
   if (!device_service)
      device_service = svc;             /* kept, see above */
   else
      IOObjectRelease(svc);
   if (IOConnectCallStructMethod(conn, RIPPLE_GPU_GET_INFO, NULL, 0, &info, &size)
       != KERN_SUCCESS || info.api_version != RIPPLE_GPU_API_VERSION) {
      IOServiceClose(conn);
      return NULL;
   }
   switch (info.backend) {
   case RIPPLE_GPU_BACKEND_VIRGL:
      device_backend = info.backend;
      /* owns conn from here */
      return ripple_virgl_screen_create(conn, &info, NULL, ripple_cgl_device_second_thread());
   default:
      debug_printf("ripple: unknown GPU backend %u\n", info.backend);
      IOServiceClose(conn);
      return NULL;
   }
}

struct pipe_frontend_screen *
ripple_cgl_device_fscreen(void)
{
   struct pipe_frontend_screen *fscreen;

   simple_mtx_lock(&device_lock);
   if (!device_fscreen && !device_failed) {
      /* Report OpenGL 2.1 and GLSL 1.20, as Apple's 10.6 drivers do (HANDOFF M4); Mesa's
       * extensions stay available. Read once by Mesa, before the first context; a value the
       * user set wins. */
      setenv("MESA_GL_VERSION_OVERRIDE", "2.1", 0);
      setenv("MESA_GLSL_VERSION_OVERRIDE", "120", 0);
      /* Games of the time that copy the extension list into a fixed-size buffer get only the
       * extensions of their era (Mesa's year limit), so the list is as long as Apple's drivers
       * gave them. Ours has 179 extensions in 4,496 characters, Apple's software renderer 110
       * in 2,624; Halo 2.0.4 overwrote its stack with the rest and crashed at its settings
       * dialog (the list it reads is 3,322 characters with the limit). Programs can't be given
       * an environment when started from the Finder, hence the table; a value set wins. */
      static const struct { const char *program, *year; } era[] = {
         { "Halo", "2009" },
      };
      for (unsigned i = 0; i < ARRAY_SIZE(era); i++)
         if (!strcmp(getprogname(), era[i].program))
            setenv("MESA_EXTENSION_MAX_YEAR", era[i].year, 0);
      /* Debug runs (the bundle's log directory exists): Mesa's own messages, e.g. "User
       * error: GL_INVALID_VALUE in glTexImage2D(...)", which name the call behind an app's
       * "rendering error 501", go to /Library/Logs/RippleGL/mesa-PROGRAM-PID.log (opened at
       * the first message). Mesa ignores MESA_LOG_FILE in set-user-id processes such as
       * WindowServer, whose messages then go to its stderr. */
      if (!getenv("MESA_DEBUG") && access("/Library/Logs/RippleGL", W_OK) == 0) {
         char path[256];
         snprintf(path, sizeof(path), "/Library/Logs/RippleGL/mesa-%s-%d.log", getprogname(),
                  (int)getpid());
         setenv("MESA_DEBUG", "ripple", 0);
         setenv("MESA_LOG_FILE", path, 0);
      }
      struct pipe_screen *screen = ripple_cgl_create_screen();
      if (screen) {
         device_fscreen = CALLOC_STRUCT(pipe_frontend_screen);
         if (device_fscreen) {
            device_fscreen->screen = screen;
            device_fscreen->get_param = ripple_cgl_get_param;
            device_fscreen->set_background_context = ripple_cgl_set_background_context;
         } else {
            screen->destroy(screen);
         }
      }
      device_failed = !device_fscreen;
   }
   fscreen = device_fscreen;
   simple_mtx_unlock(&device_lock);
   return fscreen;
}

void
ripple_cgl_device_release(void)
{
   simple_mtx_lock(&device_lock);
   if (device_fscreen) {
      st_screen_destroy(device_fscreen);
      device_fscreen->screen->destroy(device_fscreen->screen);
      FREE(device_fscreen);
      device_fscreen = NULL;
   }
   device_failed = false;
   simple_mtx_unlock(&device_lock);
}

/* The screen's own kernel connection (the frontend's calls share it with the winsys). */
static io_connect_t
device_connection(void)
{
   struct pipe_frontend_screen *fscreen = ripple_cgl_device_fscreen();

   if (!fscreen)
      return 0;
   switch (device_backend) {
   case RIPPLE_GPU_BACKEND_VIRGL:
      return ripple_virgl_screen_connection(fscreen->screen);
   default:
      return 0;
   }
}

extern FILE *ripple_gld_dbg_file(void);

static bool frame_fences_refused;    /* a kernel from before FENCE: no frame limit */

uint64_t
ripple_cgl_device_frame_fence(void)
{
   io_connect_t conn = device_connection();
   uint64_t out = 0;
   uint32_t out_cnt = 1;

   if (!conn || frame_fences_refused)
      return 0;
   if (IOConnectCallScalarMethod(conn, RIPPLE_GPU_FENCE, NULL, 0, &out, &out_cnt) !=
       KERN_SUCCESS) {
      frame_fences_refused = true;
      if (ripple_gld_dbg_file())
         fprintf(ripple_gld_dbg_file(), "frame limit: the kernel has no FENCE call; off\n");
      return 0;
   }
   return out;
}

bool
ripple_cgl_device_wait_frame_fence(uint64_t fence, uint32_t timeout_ms)
{
   io_connect_t conn = device_connection();
   uint64_t in[3] = { fence, timeout_ms, RIPPLE_GPU_WAIT_THIS_ONLY }, out = 0;
   uint32_t out_cnt = 1;

   if (!conn || !fence)
      return true;
   return IOConnectCallScalarMethod(conn, RIPPLE_GPU_WAIT, in, 3, &out, &out_cnt) ==
          KERN_SUCCESS && out;
}

bool
ripple_cgl_device_surface_info(uint32_t id, struct ripple_gpu_surface_info *out)
{
   io_connect_t conn = device_connection();
   uint64_t in = id;
   size_t size = sizeof(*out);

   return conn && IOConnectCallMethod(conn, RIPPLE_GPU_SURFACE_INFO, &in, 1, NULL, 0, NULL, NULL,
                                      out, &size) == KERN_SUCCESS;
}

bool
ripple_cgl_device_surface_present(uint32_t surface, struct pipe_resource *res, bool top_first,
                                  const uint32_t *rect)
{
   struct pipe_frontend_screen *fscreen = ripple_cgl_device_fscreen();
   io_connect_t conn = device_connection();
   uint64_t in[8] = { surface, 0, 0, top_first ? RIPPLE_GPU_PRESENT_TOP_FIRST : 0 }, out = 0;
   uint32_t out_cnt = 1;

   if (!fscreen || !conn || !res)
      return false;
   switch (device_backend) {
   case RIPPLE_GPU_BACKEND_VIRGL:
      in[1] = ripple_virgl_resource_handle(res);
      in[2] = ripple_virgl_screen_context(fscreen->screen);
      break;
   }
   if (!in[1] || !in[2])
      return false;
   /* A swap rectangle (issue 235): four more values. A kext from before refuses the longer call;
    * then the whole frame is shown, as before. */
   if (rect) {
      in[3] |= RIPPLE_GPU_PRESENT_RECT;
      for (unsigned k = 0; k < 4; k++)
         in[4 + k] = rect[k];
      if (IOConnectCallScalarMethod(conn, RIPPLE_GPU_SURFACE_PRESENT, in, 8, &out, &out_cnt) ==
          KERN_SUCCESS)
         return out == 1;
      in[3] &= ~(uint64_t)RIPPLE_GPU_PRESENT_RECT;
      out_cnt = 1;
   }
   return IOConnectCallScalarMethod(conn, RIPPLE_GPU_SURFACE_PRESENT, in, 4, &out, &out_cnt) ==
          KERN_SUCCESS && out == 1;
}

bool
ripple_cgl_device_surface_texture(uint32_t surface, struct pipe_resource *res, bool keep)
{
   io_connect_t conn = device_connection();
   uint64_t in[3] = { surface, 0, keep ? 0 : RIPPLE_GPU_TEXTURE_ONCE }, out = 0;
   uint32_t out_cnt = 1;

   if (!conn || !res)
      return false;
   switch (device_backend) {
   case RIPPLE_GPU_BACKEND_VIRGL:
      in[1] = ripple_virgl_resource_handle(res);
      break;
   }
   if (!in[1])
      return false;
   return IOConnectCallScalarMethod(conn, RIPPLE_GPU_SURFACE_TEXTURE, in, 3, &out, &out_cnt) ==
          KERN_SUCCESS && out == 1;
}

void
ripple_cgl_device_wait_idle(void)
{
   struct pipe_frontend_screen *fscreen = ripple_cgl_device_fscreen();

   if (!fscreen)
      return;
   switch (device_backend) {
   case RIPPLE_GPU_BACKEND_VIRGL:
      ripple_virgl_wait_idle(fscreen->screen);
      break;
   }
}

bool
ripple_cgl_device_display(struct pipe_resource *res, unsigned x, unsigned y, unsigned w,
                          unsigned h)
{
   /* The buffer last shown and the backend's work count then: showing the same buffer again
    * with nothing sent to the GPU since changes nothing on screen, and costs the host a read-out
    * of the whole screen. WindowServer does that in most frames: it flushes the screen, then
    * switches to another surface, which presents the screen again (performance stage,
    * 2026-11-11). */
   static simple_mtx_t shown_lock = SIMPLE_MTX_INITIALIZER;
   static uint32_t shown_handle;
   static unsigned shown_work, shown_x, shown_y, shown_w, shown_h;
   io_connect_t conn = device_connection();
   uint32_t handle = 0;
   unsigned work = 0;
   bool ok;

   switch (device_backend) {
   case RIPPLE_GPU_BACKEND_VIRGL:
      handle = res ? ripple_virgl_resource_handle(res) : 0;
      work = ripple_virgl_work_count();
      break;
   }
   if (!conn || (res && !handle))
      return false;
   simple_mtx_lock(&shown_lock);
   if (handle && handle == shown_handle && work == shown_work &&
       x == shown_x && y == shown_y && w == shown_w && h == shown_h) {
      simple_mtx_unlock(&shown_lock);
      return true;
   }
   uint64_t in[5] = { handle, x, y, w, h };
   ok = IOConnectCallScalarMethod(conn, RIPPLE_GPU_DISPLAY, in, 5, NULL, NULL) == KERN_SUCCESS;
   shown_handle = ok ? handle : 0;
   shown_work = work;
   shown_x = x;
   shown_y = y;
   shown_w = w;
   shown_h = h;
   simple_mtx_unlock(&shown_lock);
   return ok;
}

/* ---- The screen texture (Quartz Extreme, M5) -------------------------------------------- *
 * WindowServer renders each frame's dirty rectangle into its display surface; the frame on
 * screen is this persistent screen-sized texture, each rectangle copied into its place on the
 * GPU, then shown with DISPLAY. Rows run bottom-up in both, as GL draws them. */
#include "pipe/p_context.h"
#include "pipe/p_state.h"
#include "util/box.h"
#include "util/u_inlines.h"

static struct pipe_resource *screen_tex;
static simple_mtx_t screen_tex_lock = SIMPLE_MTX_INITIALIZER;

/* /Library/Logs/RippleGL/displaydump: the whole screen as it goes to the display (the screen
 * texture, or WindowServer's display buffer), read back from the GPU, as display.ppm (top row
 * first), at the next present after each new modification time of that file. It shows what the
 * host gets where no capture on the host is possible (a GL display under WSLg). Called just
 * before the buffer is shown. */
#include <sys/stat.h>
#include <time.h>
#include "util/os_time.h"

extern FILE *ripple_gld_dbg_file(void);

void
ripple_cgl_device_display_dump(struct pipe_context *pipe, struct pipe_resource *res,
                               bool bottom_up)
{
   static time_t done, checked;
   struct stat st;
   time_t now = time(NULL);

   /* /Library/Logs/RippleGL/displayburst (debug switch, issue: Call of Duty 2 flicker): the next
    * 240 frames shown after each new modification time of that file, one line each in the
    * program's log: which buffer, a checksum of 64x48 samples and how many of them are dark.
    * A frame that goes black or stale between good ones shows up as a run of other numbers. */
   static time_t burst_done, burst_checked;
   static unsigned burst_left, burst_n;
   if (now != burst_checked) {
      burst_checked = now;
      if (stat("/Library/Logs/RippleGL/displayburst", &st) == 0 && st.st_mtime != burst_done) {
         burst_done = st.st_mtime;
         burst_left = 240;
         burst_n = 0;
      }
   }
   if (burst_left && ripple_gld_dbg_file()) {
      struct pipe_transfer *bx = NULL;
      unsigned bw = res->width0, bh = res->height0;
      const uint8_t *bm = pipe_texture_map(pipe, res, 0, 0, PIPE_MAP_READ, 0, 0, bw, bh, &bx);
      if (bm) {
         uint32_t sum = 0;
         unsigned dark = 0;
         for (unsigned sy = 0; sy < 48; sy++)
            for (unsigned sx = 0; sx < 64; sx++) {
               const uint8_t *px = bm + (size_t)(sy * bh / 48) * bx->stride + (size_t)(sx * bw / 64) * 4;
               sum = sum * 31 + (px[0] | px[1] << 8 | px[2] << 16);
               if (px[0] + px[1] + px[2] < 48)
                  dark++;
            }
         pipe_texture_unmap(pipe, bx);
         fprintf(ripple_gld_dbg_file(), "burst %u: res %p %ux%u sum %08x dark %u/3072 t %.3f\n",
                 burst_n, (void *)res, bw, bh, sum, dark, os_time_get_nano() / 1e9);
      }
      burst_n++;
      burst_left--;
   }

   if (now == checked)                        /* at most once a second */
      return;
   checked = now;
   if (stat("/Library/Logs/RippleGL/displaydump", &st) != 0 || st.st_mtime == done)
      return;
   done = st.st_mtime;

   struct pipe_transfer *xfer = NULL;
   unsigned w = res->width0, h = res->height0;
   bool rgba = res->format == PIPE_FORMAT_R8G8B8A8_UNORM ||
               res->format == PIPE_FORMAT_R8G8B8X8_UNORM;
   const uint8_t *map = pipe_texture_map(pipe, res, 0, 0, PIPE_MAP_READ, 0, 0, w, h, &xfer);
   if (!map)
      return;
   FILE *f = fopen("/Library/Logs/RippleGL/display.ppm.part", "wb");
   if (f) {
      fprintf(f, "P6\n%u %u\n255\n", w, h);
      uint8_t *line = malloc((size_t)w * 3);
      for (unsigned y = 0; line && y < h; y++) {
         const uint8_t *row = map + (size_t)(bottom_up ? h - 1 - y : y) * xfer->stride;
         for (unsigned x = 0; x < w; x++) {                     /* B G R A, or R G B A */
            line[3 * x] = row[4 * x + (rgba ? 0 : 2)];
            line[3 * x + 1] = row[4 * x + 1];
            line[3 * x + 2] = row[4 * x + (rgba ? 2 : 0)];
         }
         fwrite(line, 1, (size_t)w * 3, f);
      }
      free(line);
      fclose(f);
      rename("/Library/Logs/RippleGL/display.ppm.part", "/Library/Logs/RippleGL/display.ppm");
   }
   pipe_texture_unmap(pipe, xfer);
}

bool
ripple_cgl_device_present_region(struct st_context *st, struct pipe_resource *src,
                                 int src_x, int src_y, int x, int y, unsigned w, unsigned h,
                                 unsigned screen_w, unsigned screen_h)
{
   struct pipe_frontend_screen *fscreen = ripple_cgl_device_fscreen();
   struct pipe_context *pipe = st->pipe;
   bool ok;

   if (!fscreen || !src || !screen_w || !screen_h)
      return false;
   simple_mtx_lock(&screen_tex_lock);
   if (screen_tex && (screen_tex->width0 != screen_w || screen_tex->height0 != screen_h))
      pipe_resource_reference(&screen_tex, NULL);
   if (!screen_tex) {
      struct pipe_resource t;
      memset(&t, 0, sizeof(t));
      t.target = PIPE_TEXTURE_2D;
      t.format = PIPE_FORMAT_B8G8R8A8_UNORM;
      t.width0 = screen_w;
      t.height0 = screen_h;
      t.depth0 = 1;
      t.array_size = 1;
      t.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_SCANOUT;
      screen_tex = fscreen->screen->resource_create(fscreen->screen, &t);
   }
   /* Clip the rectangle (screen coordinates, top-left origin) to the screen and to what the
    * source holds, then place it: GL rows are bottom-up, so its bottom edge is at
    * screen_h - (y + h). */
   int x0 = x, y0 = y, x1 = x + (int)w, y1 = y + (int)h;
   if (x0 < 0) x0 = 0;
   if (y0 < 0) y0 = 0;
   if (x1 > (int)screen_w) x1 = screen_w;
   if (y1 > (int)screen_h) y1 = screen_h;
   ok = screen_tex != NULL;
   if (ok && x1 > x0 && y1 > y0) {
      struct pipe_box box;
      int sx = src_x + (x0 - x), sh_ = y1 - y0;
      int sy = src_y + (int)h - (y1 - y);      /* source rows from the bottom */
      if (sx + (x1 - x0) <= (int)src->width0 && sy >= 0 && sy + sh_ <= (int)src->height0) {
         u_box_2d(sx, sy, x1 - x0, sh_, &box);
         pipe->resource_copy_region(pipe, screen_tex, 0, x0, screen_h - y1, 0, src, 0, &box);
      }
   }
   if (ok)
      ripple_cgl_device_display_dump(pipe, screen_tex, true);   /* rows bottom-up, as GL draws */
   simple_mtx_unlock(&screen_tex_lock);
   if (!ok)
      return false;
   st_context_flush(st, 0, NULL, NULL, NULL);
   return ripple_cgl_device_display(screen_tex, 0, 0, screen_w, screen_h);
}
