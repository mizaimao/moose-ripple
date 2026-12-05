/*
 * Apple-only dispatch entries the CGL frontend implements itself (moose-ripple, M4), and the
 * report for entries nothing implements. GL_APPLE_fence is done with a flush or a finish
 * (flush_render): correct, if slower than real fences.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "main/mtypes.h"
#include "state_tracker/st_context.h"
#include "util/simple_mtx.h"
#include "util/u_debug.h"
#include "main/glthread.h"
#include "util/u_atomic.h"

#include "cgl_context.h"
#include "cgl_device.h"
#include "cgl_dispatch.h"
#include "cgl_drawable.h"
#include "cgl_frametimes.h"
#include "util/os_time.h"

void
ripple_cgl_unsupported(const char *name)
{
   /* Report each unsupported entry once per process. */
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static const char *seen[32];
   static unsigned nseen;

   simple_mtx_lock(&lock);
   for (unsigned i = 0; i < nseen; i++) {
      if (seen[i] == name) {
         simple_mtx_unlock(&lock);
         return;
      }
   }
   if (nseen < 32)
      seen[nseen++] = name;
   simple_mtx_unlock(&lock);
   fprintf(stderr, "RippleGLDriver: unsupported GL call %s (ignored)\n", name);
   ripple_gl_skip("GL call not implemented", name);
}

void GLAPIENTRY
ripple_cgl_gen_fences(void *rend, GLsizei n, GLuint *fences)
{
   /* `rend` can be GLEngine's context for one taken over: never write through it unmapped. */
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   static unsigned foreign;

   for (GLsizei i = 0; i < n; i++)
      fences[i] = ctx ? ++ctx->next_fence : ++foreign;
}

void GLAPIENTRY
ripple_cgl_delete_fences(void *rend, GLsizei n, const GLuint *fences)
{
}

/* The context's commands go to the GPU, and with `wait` the GPU finishes them, but a
 * single-buffered drawable is not shown: GL_APPLE_flush_render (glFlushRenderAPPLE,
 * glFinishRenderAPPLE) and the flushes behind GL_APPLE_fence. Mesa's own glFlush and glFinish
 * also present the front buffer. Core Image and WindowServer's compositor call
 * glFlushRenderAPPLE several times inside one frame, so unfinished frames reached the screen:
 * the Dashboard ripple flickered and a new widget went missing for a few frames (reported in
 * testing, 2026-11-11).
 *
 * Waiting: the flush sends what is queued (nothing goes out when nothing is), then the device
 * waits for all it has been sent, which costs nothing if it has waited for that already. A
 * flush that asks Mesa for a fence instead submits a buffer even when it is empty and then
 * waits on it, two round trips to the host each time; WindowServer tests its window textures
 * (glTestObjectAPPLE) four times before it lets an app touch a window's memory, so every
 * frame of an app drawing into a window paid eight (performance pass, 2026-11-12). */
static void
flush_render(bool wait)
{
   /* Mesa's current context, which RIPPLE_CGL_ENTER has just made the caller's: `rend` itself
    * can be GLEngine's context for one taken over (WindowServer's own contexts). */
   struct gl_context *gl = _glapi_get_context();

   if (!gl || !gl->st)
      return;
   st_context_flush(gl->st, 0, NULL, NULL, NULL);
   if (wait) {
      int64_t t = os_time_get_nano();
      ripple_cgl_device_wait_idle();
      ripple_frametimes_gpu_wait(os_time_get_nano() - t);
   }
}

void GLAPIENTRY
ripple_cgl_flush_render(void *rend)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(false);
}

void GLAPIENTRY
ripple_cgl_finish_render(void *rend)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(true);
}

void GLAPIENTRY
ripple_cgl_set_fence(void *rend, GLuint fence)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(false);
}

GLboolean GLAPIENTRY
ripple_cgl_is_fence(void *rend, GLuint fence)
{
   return fence != 0;
}

GLboolean GLAPIENTRY
ripple_cgl_test_fence(void *rend, GLuint fence)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(true);
   return GL_TRUE;
}

void GLAPIENTRY
ripple_cgl_finish_fence(void *rend, GLuint fence)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(true);
}

GLboolean GLAPIENTRY
ripple_cgl_test_object(void *rend, GLenum object, GLuint name)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(true);
   return GL_TRUE;
}

void GLAPIENTRY
ripple_cgl_finish_object(void *rend, GLenum object, GLuint name)
{
   RIPPLE_CGL_ENTER(rend);
   flush_render(true);
}

/* The second GL thread only pays when the program's thread can run ahead. Every call that
 * returns something (glGetError, glGetUniformLocation, glIsShader, a glGet the thread does not
 * track) makes the program's thread wait until the worker has run everything queued. Cinebench
 * R11.5 waits about 4,700 times a frame: the worker sits idle, the waits are pure cost, while
 * OpenArena (about 4 waits a frame) runs 19% faster with the thread. A context that gives the
 * thread up this way made Cinebench's OpenGL test 2.7% faster (rig VM 210, 4 Dec), OpenArena
 * unchanged. So a context that waits more than SYNCS_PER_FRAME times in each of
 * SYNC_HEAVY_FRAMES frames in a row gives its second thread up for good.
 * RIPPLE_GL_THREAD_DROP=0 in the environment keeps the thread regardless. */
#define SYNCS_PER_FRAME 200
#define SYNC_HEAVY_FRAMES 3

static void
drop_thread_if_waiting(struct ripple_cgl_context *ctx)
{
   static int on = -1;
   struct gl_context *gl = ctx->glctx;

   if (!gl->GLThread.enabled || ctx->direct)
      return;
   if (on < 0)
      on = debug_get_bool_option("RIPPLE_GL_THREAD_DROP", true);
   unsigned syncs = p_atomic_read(&gl->GLThread.stats.num_syncs);
   unsigned waits = syncs - ctx->syncs_at_swap;
   ctx->syncs_at_swap = syncs;
   if (waits <= SYNCS_PER_FRAME) {
      ctx->sync_heavy_frames = 0;
      return;
   }
   if (!on || ++ctx->sync_heavy_frames < SYNC_HEAVY_FRAMES)
      return;
   _mesa_glthread_disable(gl);
   extern FILE *ripple_gld_dbg_file(void);
   FILE *f = ripple_gld_dbg_file();
   if (f)
      fprintf(f, "second GL thread given up: %u waits for it in the last frame\n", waits);
}

/* Frame limit, RIPPLE_GL_FRAME_LATENCY=N (0: none; 1 to 3). After a frame is sent, a fence goes
 * after it; then the swap waits until the GPU has finished the frame N swaps back. Without it a
 * program runs ahead until the host GPU's queue is full, and then the host spins on that queue
 * while QEMU holds its big lock: a guest processor stands still for 40-80 ms (Cinebench R11.5
 * on the rig, 5 Dec). The wait here sleeps in the guest's kernel instead.
 * Default 2 (rig, 5 Dec, none / 2 / 1 in the order 0 2 1 1 2 0): Cinebench R11.5 p99 frame time
 * 64 and 58 ms -> 23 and 24 ms, no frame over twice the median, 1% fewer fps; OpenArena's
 * timedemo +2% at 1024x768, -1% at 640x480. Limit 1 cost OpenArena 18 to 24%. WindowServer
 * gets none unless its environment asks: its frames are the compositor's, paced by the
 * display, and holding it back would hold back every window. */
extern FILE *ripple_gld_dbg_file(void);

static int
frame_latency(void)
{
   static int n = -1;
   if (n < 0) {
      n = debug_get_num_option("RIPPLE_GL_FRAME_LATENCY",
                               strcmp(getprogname(), "WindowServer") ? 2 : 0);
      if (n < 0 || n > 3)
         n = 0;
      if (ripple_gld_dbg_file())
         fprintf(ripple_gld_dbg_file(), "frame limit: %d frame%s in flight%s\n", n,
                 n == 1 ? "" : "s", n ? "" : " (none: no limit)");
   }
   return n;
}

static void
limit_frames(struct ripple_cgl_context *ctx)
{
   int n = frame_latency();
   if (!n)
      return;
   unsigned i = ctx->frames_swapped++;
   ctx->frame_fences[i % 4] = ripple_cgl_device_frame_fence();
   if (i < (unsigned)n)
      return;
   uint64_t wait_for = ctx->frame_fences[(i - n) % 4];
   if (!wait_for)
      return;
   int64_t t = os_time_get_nano();
   ripple_cgl_device_wait_frame_fence(wait_for, 1000);
   ripple_frametimes_part(RIPPLE_FT_LIMIT, os_time_get_nano() - t);
}

void GLAPIENTRY
ripple_cgl_swap(void *rend)
{
   /* CGLFlushDrawable on a double-buffered context: present the back buffer. */
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   int64_t enter = os_time_get_nano();

   RIPPLE_CGL_ENTER(rend);
   if (ctx)
      drop_thread_if_waiting(ctx);
   ripple_cgl_client_storage_frame();
   if (ctx) {
      ripple_cgl_context_swap(ctx);
      limit_frames(ctx);
      ripple_frametimes_swap(ctx, enter, os_time_get_nano());
   }
}

/* ---- Debug trace of GL calls (gen_dispatch.py emits the calls) ------------------------- *
 * On when /Library/Logs/RippleGL/trace exists when the bundle loads: the first calls of each
 * entry with their arguments, and every 10 s the call counts, into
 * /Library/Logs/RippleGL/trace-PROGRAM-PID.log. A file /Library/Logs/RippleGL/burst logs the
 * following calls in full (see ripple_cgl_trace). */
#include <stdarg.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int ripple_cgl_tracing;
int ripple_cgl_skip_draws;
static FILE *trace_file;
static unsigned long trace_counts[1024];
static const char *trace_names[1024];
static time_t trace_last_dump;
static time_t trace_last_burst_check;
static time_t trace_burst_mtime;
static unsigned long trace_burst_left;     /* calls still to log in full (burst mode) */
static simple_mtx_t trace_lock = SIMPLE_MTX_INITIALIZER;

__attribute__((constructor)) static void
ripple_cgl_trace_init(void)
{
   const char *skip = getenv("RIPPLE_GL_SKIP_DRAWS");
   ripple_cgl_skip_draws = skip && atoi(skip);
   if (access("/Library/Logs/RippleGL/trace", F_OK) != 0)
      return;
   char path[256];
   snprintf(path, sizeof(path), "/Library/Logs/RippleGL/trace-%s-%d.log", getprogname(),
            (int)getpid());
   trace_file = fopen(path, "a");
   if (trace_file) {
      setvbuf(trace_file, NULL, _IOLBF, 0);
      ripple_cgl_tracing = 1;
      trace_last_dump = time(NULL);
   }
}

int
ripple_cgl_trace(unsigned index, const char *fmt, ...)
{
   int logged = 0;
   if (index >= 1024)
      return 0;
   simple_mtx_lock(&trace_lock);
   unsigned long n = ++trace_counts[index];
   if (!trace_names[index])
      trace_names[index] = fmt;
   time_t now = time(NULL);
   /* Burst: writing /Library/Logs/RippleGL/burst logs the next calls in full (the file may
    * hold their number; default 40000). Each new modification time starts one burst
    * (WindowServer runs as _windowserver and can't remove the file). */
   if (now != trace_last_burst_check) {
      trace_last_burst_check = now;
      struct stat st;
      if (stat("/Library/Logs/RippleGL/burst", &st) == 0 &&
          st.st_mtime != trace_burst_mtime) {
         trace_burst_mtime = st.st_mtime;
         unsigned long want = 0;
         FILE *b = fopen("/Library/Logs/RippleGL/burst", "r");
         if (b) {
            if (fscanf(b, "%lu", &want) != 1)
               want = 0;
            fclose(b);
         }
         trace_burst_left = want ? want : 40000;
         fprintf(trace_file, "---- burst %lu ----\n", trace_burst_left);
      }
   }
   if (n <= 6 || trace_burst_left) {
      va_list ap;
      va_start(ap, fmt);
      vfprintf(trace_file, fmt, ap);
      va_end(ap);
      fputc('\n', trace_file);
      if (trace_burst_left && --trace_burst_left == 0)
         fprintf(trace_file, "---- burst end ----\n");
      logged = 1;
   }
   if (now - trace_last_dump >= 10) {
      trace_last_dump = now;
      fprintf(trace_file, "---- counts ----\n");
      for (unsigned i = 0; i < 1024; i++) {
         if (trace_counts[i]) {
            const char *paren = strchr(trace_names[i], '(');
            fprintf(trace_file, "%8lu %.*s\n", trace_counts[i],
                    paren ? (int)(paren - trace_names[i]) : 40, trace_names[i]);
         }
      }
   }
   simple_mtx_unlock(&trace_lock);
   return logged;
}

/* Text passed to the GL (ARB programs, GLSL), logged after its call line. */
void
ripple_cgl_trace_text(const char *what, const void *text, int len)
{
   if (!text)
      return;
   if (len < 0)
      len = (int)strlen(text);
   simple_mtx_lock(&trace_lock);
   fprintf(trace_file, "  ---- %s, %d bytes ----\n%.*s\n  ---- end ----\n", what, len,
           len > 16384 ? 16384 : len, (const char *)text);
   simple_mtx_unlock(&trace_lock);
}

/* Float arrays (uniform matrices), logged after the call line. */
void
ripple_cgl_trace_floats(const GLfloat *v, int n)
{
   if (!v || n <= 0)
      return;
   simple_mtx_lock(&trace_lock);
   fprintf(trace_file, "  values:");
   for (int i = 0; i < n && i < 64; i++)
      fprintf(trace_file, " %g", (double)v[i]);
   fputc('\n', trace_file);
   simple_mtx_unlock(&trace_lock);
}

static bool cs_readable(const void *p, size_t len);

/* Client vertex arrays of floats or doubles: the first four vertices, logged after the call
 * line (a pointer that is an offset into a buffer object is not readable and is skipped). */
void
ripple_cgl_trace_vertices(GLint size, GLenum type, GLsizei stride, const void *pointer)
{
   size_t elem = type == GL_DOUBLE ? 8 : type == GL_FLOAT ? 4 : 0;
   if (!elem || size < 1 || size > 4 || !pointer)
      return;
   size_t step = stride ? (size_t)stride : elem * size;
   if (!cs_readable(pointer, step * 3 + elem * size))
      return;
   simple_mtx_lock(&trace_lock);
   fprintf(trace_file, "  vertices:");
   for (int v = 0; v < 4; v++) {
      const char *p = (const char *)pointer + step * v;
      fputc(' ', trace_file);
      fputc('(', trace_file);
      for (int c = 0; c < size; c++) {
         double d;
         if (type == GL_DOUBLE) {
            memcpy(&d, p + 8 * c, 8);
         } else {
            float f;
            memcpy(&f, p + 4 * c, 4);
            d = f;
         }
         fprintf(trace_file, c ? ", %g" : "%g", d);
      }
      fputc(')', trace_file);
   }
   fputc('\n', trace_file);
   simple_mtx_unlock(&trace_lock);
}

/* Small one- and two-channel images (lookup tables): their first rows, logged after the call
 * line. Tightly packed rows are assumed (enough for a look). */
void
ripple_cgl_trace_pixels(GLsizei w, GLsizei h, GLenum format, GLenum type, const void *pixels)
{
   if (!pixels || w <= 0 || h <= 0 || w > 4096)
      return;
   if (format == GL_BGRA && (type == GL_UNSIGNED_INT_8_8_8_8_REV || type == GL_UNSIGNED_BYTE)) {
      /* 32-bit images: eight samples of the first row (as 0xAARRGGBB). */
      if (!cs_readable(pixels, (size_t)w * 4))
         return;
      simple_mtx_lock(&trace_lock);
      fprintf(trace_file, "  row 0 samples:");
      for (int i = 0; i < 8; i++)
         fprintf(trace_file, " %08x", ((const uint32_t *)pixels)[(size_t)w * i / 8]);
      fputc('\n', trace_file);
      simple_mtx_unlock(&trace_lock);
      return;
   }
   if (format != GL_LUMINANCE && format != GL_ALPHA && format != GL_LUMINANCE_ALPHA &&
       format != GL_RED)
      return;
   unsigned comps = format == GL_LUMINANCE_ALPHA ? 2 : 1;
   unsigned size = type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_BYTE ? 1 :
                   type == GL_FLOAT ? 4 : 0;
   int rows = h < 4 ? h : 4;
   if (!size || !cs_readable(pixels, (size_t)w * comps * size * rows))
      return;
   simple_mtx_lock(&trace_lock);
   for (int y = 0; y < rows; y++) {
      fprintf(trace_file, "  row %d:", y);
      for (unsigned i = 0; i < w * comps; i++) {
         const char *p = (const char *)pixels + ((size_t)y * w * comps + i) * size;
         if (size == 2)
            fprintf(trace_file, " %u", *(const uint16_t *)p);
         else if (size == 1)
            fprintf(trace_file, " %u", *(const uint8_t *)p);
         else
            fprintf(trace_file, " %g", *(const float *)p);
      }
      fputc('\n', trace_file);
   }
   simple_mtx_unlock(&trace_lock);
}

/* ---- Apple-only enum values ------------------------------------------------------------- *
 * Hints Apple's GL accepts and Mesa refuses with GL_INVALID_ENUM: client storage, texture
 * storage hints, transform hint. WindowServer sets them on every texture and checks
 * glGetError, so they are taken here as no-ops (Mesa copies texture data anyway); everything
 * else goes on to Mesa. Also GL_NV_multisample_filter_hint's hint, which Apple's GL takes on
 * every renderer: the iTunes visualizer sets it, finds the error from Mesa's refusal at its next
 * glGetError and gives up, leaving the view black (issue 304). */
#define GL_UNPACK_CLIENT_STORAGE_APPLE   0x85B2
#define GL_TEXTURE_STORAGE_HINT_APPLE    0x85BC
#define GL_TRANSFORM_HINT_APPLE          0x85B1
#define GL_MULTISAMPLE_FILTER_HINT_NV    0x8534

void GLAPIENTRY
ripple_cgl_tex_parameteri(void *rend, GLenum target, GLenum pname, GLint param)
{
   if (pname == GL_TEXTURE_STORAGE_HINT_APPLE)
      return;
   RIPPLE_CGL_ENTER(rend);
   CALL_TexParameteri(GET_DISPATCH(), (target, pname, param));
}

void GLAPIENTRY
ripple_cgl_tex_parameterf(void *rend, GLenum target, GLenum pname, GLfloat param)
{
   if (pname == GL_TEXTURE_STORAGE_HINT_APPLE)
      return;
   RIPPLE_CGL_ENTER(rend);
   CALL_TexParameterf(GET_DISPATCH(), (target, pname, param));
}

void GLAPIENTRY
ripple_cgl_tex_parameteriv(void *rend, GLenum target, GLenum pname, const GLint *params)
{
   if (pname == GL_TEXTURE_STORAGE_HINT_APPLE)
      return;
   RIPPLE_CGL_ENTER(rend);
   CALL_TexParameteriv(GET_DISPATCH(), (target, pname, params));
}

void GLAPIENTRY
ripple_cgl_tex_parameterfv(void *rend, GLenum target, GLenum pname, const GLfloat *params)
{
   if (pname == GL_TEXTURE_STORAGE_HINT_APPLE)
      return;
   RIPPLE_CGL_ENTER(rend);
   CALL_TexParameterfv(GET_DISPATCH(), (target, pname, params));
}

void GLAPIENTRY
ripple_cgl_hint(void *rend, GLenum target, GLenum mode)
{
   if (target == GL_TRANSFORM_HINT_APPLE || target == GL_MULTISAMPLE_FILTER_HINT_NV)
      return;
   RIPPLE_CGL_ENTER(rend);
   CALL_Hint(GET_DISPATCH(), (target, mode));
}

/* ---- Window offset: drawing into the screen through a rectangle of it -------------------- *
 * WindowServer composites each frame into its display surface shaped to the dirty rectangle,
 * in window coordinates relative to that rectangle; the drawable is the whole screen (it
 * reads it back for thumbnails). So window coordinates are shifted by the rectangle's GL
 * bottom-left on the screen, and the viewport and scissor queries give back what was set.
 * Only the window's own framebuffer is shifted: Core Image (the Dashboard ripple) renders
 * through framebuffer objects in their own coordinates, so binding one applies the viewport
 * and scissor unshifted, and binding the window again shifts them again. Reads and copies
 * are shifted only when they read the window. */
#include "main/mtypes.h"
#include "main/fbobject.h"
#include "main/glthread_marshal.h"      /* _mesa_glthread_BindFramebuffer */
#include "cgl_device.h"
#include "virgl/ripple/ripple_gpu_uapi.h"

void
ripple_cgl_refresh_window_offset(struct ripple_cgl_context *ctx)
{
   struct ripple_gpu_surface_info si;
   if (!ctx->win_surface || !ripple_cgl_device_surface_info(ctx->win_surface, &si))
      return;
   ctx->win_ox = si.x;
   ctx->win_oy = (int)si.screen_height - si.y - (int)si.height;
   ctx->win_w = si.width;
   ctx->win_h = si.height;
}

/* Does the window offset apply to `ctx` at all (the contexts of WindowServer's compositor)?
 * Only then do the entries below look at the context, which with the second GL thread on
 * means waiting for it (RIPPLE_CGL_DIRECT_BEGIN, cgl_dispatch.h). For every other context
 * they only hand the call on. */
static inline bool
has_offset(const struct ripple_cgl_context *ctx)
{
   return ctx && (ctx->win_surface || ctx->surf_h);
}

/* The context if the window offset applies to the framebuffer it draws into (read: reads
 * from), else NULL. */
static struct ripple_cgl_context *
offset_ctx(void *rend, bool read)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   if (!ctx || (!ctx->win_surface && !ctx->surf_h))
      return NULL;
   struct gl_framebuffer *fb = read ? ctx->glctx->ReadBuffer : ctx->glctx->DrawBuffer;
   return fb && _mesa_is_winsys_fbo(fb) ? ctx : NULL;
}

/* Where a rectangle in the program's window coordinates lands in the drawable. The screen
 * region: shifted to its place on the screen. Another accelerator surface: Apple's have the
 * GL origin at their top left, Mesa's drawables at the bottom left (WindowServer draws the
 * menu bar's 22 rows at y 0 of its 28-row background surface and means the top rows; at the
 * bottom they came out 6 rows low, VM 210 2026-11-10). For the screen region both agree as
 * long as the viewport is the region, which is how WindowServer draws. */
static inline int
win_x(const struct ripple_cgl_context *ctx, int x)
{
   return ctx->win_surface ? x + ctx->win_ox : x;
}

static inline int
win_y(const struct ripple_cgl_context *ctx, int y, int h)
{
   return ctx->win_surface ? y + ctx->win_oy : (int)ctx->surf_h - y - h;
}

/* Put the program's viewport and scissor into Mesa, mapped if drawing into the window. */
static void
apply_viewport_scissor(struct ripple_cgl_context *ctx, bool map)
{
   const int *v = ctx->lv, *s = ctx->ls;
   if (ctx->lv_set)
      CALL_Viewport(GET_DISPATCH(), (map ? win_x(ctx, v[0]) : v[0],
                                     map ? win_y(ctx, v[1], v[3]) : v[1], v[2], v[3]));
   if (ctx->ls_set)
      CALL_Scissor(GET_DISPATCH(), (map ? win_x(ctx, s[0]) : s[0],
                                    map ? win_y(ctx, s[1], s[3]) : s[1], s[2], s[3]));
}

void GLAPIENTRY
ripple_cgl_viewport(void *rend, GLint x, GLint y, GLsizei w, GLsizei h)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   bool direct = has_offset(ctx);
   if (direct)
      RIPPLE_CGL_DIRECT_BEGIN();
   if (ctx && w >= 0 && h >= 0) {
      ctx->lv[0] = x, ctx->lv[1] = y, ctx->lv[2] = w, ctx->lv[3] = h;
      ctx->lv_set = true;
      if (offset_ctx(rend, false)) {
         if (ctx->win_surface)
            ripple_cgl_refresh_window_offset(ctx);   /* a frame starts: the rectangle may be new */
         int my = win_y(ctx, y, h);
         x = win_x(ctx, x);
         y = my;
      }
   }
   CALL_Viewport(GET_DISPATCH(), (x, y, w, h));
   if (direct)
      RIPPLE_CGL_DIRECT_END();
}

void GLAPIENTRY
ripple_cgl_scissor(void *rend, GLint x, GLint y, GLsizei w, GLsizei h)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   bool direct = has_offset(ctx);
   if (direct)
      RIPPLE_CGL_DIRECT_BEGIN();
   if (ctx && w >= 0 && h >= 0) {
      ctx->ls[0] = x, ctx->ls[1] = y, ctx->ls[2] = w, ctx->ls[3] = h;
      ctx->ls_set = true;
      if (offset_ctx(rend, false)) {
         int my = win_y(ctx, y, h);
         x = win_x(ctx, x);
         y = my;
      }
   }
   CALL_Scissor(GET_DISPATCH(), (x, y, w, h));
   if (direct)
      RIPPLE_CGL_DIRECT_END();
}

/* /Library/Logs/RippleGL/fbodump (debug switch): every complete framebuffer object of a
 * context as a PPM (top row first, fbo-PID-CONTEXT-NAME.ppm), once per creation of that file,
 * at the context's next framebuffer bind; for looking at what was drawn off screen. Checked
 * once a second. */
#include "main/hash.h"
#include "main/texobj.h"
struct fbo_dump_list {
   unsigned n;
   GLuint names[256];
};

static void
fbo_dump_collect(void *data, void *user)
{
   struct gl_framebuffer *fb = data;
   struct fbo_dump_list *list = user;
   if (fb && fb->Name && list->n < 256)
      list->names[list->n++] = fb->Name;
}

/* Is a dump due for this context (the switch file is new to it)? Looks at no GL state. */
static bool
fbo_dump_due(void *rend)
{
   static time_t checked, mtime;
   static struct { void *ctx; time_t done; } seen[16];
   time_t now = time(NULL);
   if (now != checked) {
      struct stat st;
      checked = now;
      mtime = stat("/Library/Logs/RippleGL/fbodump", &st) == 0 ? st.st_mtime : 0;
   }
   if (!mtime)
      return false;
   unsigned i = 0;
   while (i < 15 && seen[i].ctx && seen[i].ctx != rend)
      i++;
   if (seen[i].ctx == rend && seen[i].done == mtime)
      return false;
   seen[i].ctx = rend;
   seen[i].done = mtime;
   return true;
}

static void
fbo_dump(void *rend)
{
   GET_CURRENT_CONTEXT(g);
   if (!g)
      return;

   struct fbo_dump_list list = { 0 };
   _mesa_HashWalk(&g->Shared->FrameBuffers, fbo_dump_collect, &list);
   struct gl_pixelstore_attrib saved = g->Pack;
   memset(&g->Pack, 0, sizeof(g->Pack));
   g->Pack.Alignment = 1;
   GLuint rfb = g->ReadBuffer ? g->ReadBuffer->Name : 0;
   for (unsigned k = 0; k < list.n; k++) {
      CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, list.names[k]));
      struct gl_framebuffer *fb = g->ReadBuffer;
      if (!fb || fb->Name != list.names[k] ||
          _mesa_check_framebuffer_status(g, fb) != GL_FRAMEBUFFER_COMPLETE_EXT)
         continue;
      unsigned w = fb->Width, h = fb->Height;
      uint8_t *px = w && h && w <= 8192 && h <= 8192 ? malloc((size_t)w * h * 4) : NULL;
      if (!px)
         continue;
      GLenum rb = fb->ColorReadBuffer;
      CALL_ReadBuffer(GET_DISPATCH(), (GL_COLOR_ATTACHMENT0_EXT));
      CALL_ReadPixels(GET_DISPATCH(), (0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px));
      CALL_ReadBuffer(GET_DISPATCH(), (rb));
      char path[160];
      snprintf(path, sizeof(path), "/Library/Logs/RippleGL/fbo-%d-%p-%u.ppm", (int)getpid(),
               rend, list.names[k]);
      FILE *f = fopen(path, "wb");
      if (f) {
         fprintf(f, "P6\n%u %u\n255\n", w, h);
         for (unsigned y = 0; y < h; y++)
            for (unsigned x = 0; x < w; x++)
               fwrite(px + ((size_t)(h - 1 - y) * w + x) * 4, 1, 3, f);
         fclose(f);
      }
      /* The alpha channel too, as a grey picture. */
      snprintf(path, sizeof(path), "/Library/Logs/RippleGL/fbo-%d-%p-%u-alpha.pgm", (int)getpid(),
               rend, list.names[k]);
      f = fopen(path, "wb");
      if (f) {
         fprintf(f, "P5\n%u %u\n255\n", w, h);
         for (unsigned y = 0; y < h; y++)
            for (unsigned x = 0; x < w; x++)
               fwrite(px + ((size_t)(h - 1 - y) * w + x) * 4 + 3, 1, 1, f);
         fclose(f);
      }
      free(px);
   }
   CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, rfb));
   g->Pack = saved;
}

/* /Library/Logs/RippleGL/texdump (debug switch, looked for once a second): what a program reads
 * back with glGetTexImage as GL_RGB bytes from a 2D texture of 256x256 or more, as
 * tex-PID-N.ppm (top row first), the first 8 of them; to see the frame a program compares
 * with a reference of its own (Cinebench's OpenGL check). */
static void
tex_dump_list(void *data, void *user)
{
   struct gl_texture_object *t = data;
   const struct gl_texture_image *img = t ? t->Image[0][0] : NULL;
   if (img)
      fprintf(user, "texture %u target 0x%x internal 0x%x base 0x%x mesa %s %ux%u levels %u "
              "min 0x%x mag 0x%x wrap 0x%x 0x%x aniso %g\n", t->Name, t->Target,
              img->InternalFormat, img->_BaseFormat, _mesa_get_format_name(img->TexFormat),
              img->Width, img->Height, t->_MaxLevel + 1, t->Sampler.Attrib.MinFilter,
              t->Sampler.Attrib.MagFilter, t->Sampler.Attrib.WrapS, t->Sampler.Attrib.WrapT,
              t->Sampler.Attrib.MaxAnisotropy);
}

/* While the texdump switch is on, a checksum of what the program hands to glTexImage2D for
 * level 0 of each RGBA byte texture, to compare with what the texture reads back as. */
static struct { GLuint name; uint32_t sum; } tex_uploads[512];
static unsigned tex_upload_count;

static bool
texdump_wanted(void)
{
   static time_t checked;
   static bool on;
   time_t now = time(NULL);
   if (now != checked) {
      checked = now;
      on = access("/Library/Logs/RippleGL/texdump", F_OK) == 0;
   }
   return on;
}

static uint32_t
tex_checksum(const uint8_t *p, size_t n)
{
   uint32_t h = 2166136261u;
   for (size_t i = 0; i < n; i++)
      h = (h ^ p[i]) * 16777619u;
   return h;
}

static void
tex_upload_note(struct gl_context *g, GLenum target, GLint level, GLsizei w, GLsizei h,
                GLenum format, GLenum type, const GLvoid *pixels)
{
   if (!g || !pixels || target != GL_TEXTURE_2D || level != 0 || format != GL_RGBA ||
       type != GL_UNSIGNED_BYTE || g->Unpack.BufferObj || g->Unpack.RowLength || w <= 0 ||
       h <= 0 || !texdump_wanted())
      return;
   struct gl_texture_object *t = _mesa_get_current_tex_object(g, target);
   if (!t || !t->Name)
      return;
   unsigned i = 0;
   while (i < tex_upload_count && tex_uploads[i].name != t->Name)
      i++;
   if (i == 512)
      return;
   if (i == tex_upload_count)
      tex_upload_count++;
   tex_uploads[i].name = t->Name;
   tex_uploads[i].sum = tex_checksum(pixels, (size_t)w * h * 4);
}

static void
tex_dump_collect(void *data, void *user)
{
   struct gl_texture_object *t = data;
   struct fbo_dump_list *list = user;
   if (t && t->Name && t->Target == GL_TEXTURE_2D && t->Image[0][0] &&
       t->Image[0][0]->_BaseFormat == GL_RGBA && list->n < 256)
      list->names[list->n++] = t->Name;
}

void GLAPIENTRY
ripple_cgl_get_tex_image(void *rend, GLenum target, GLint level, GLenum format, GLenum type,
                         GLvoid *pixels)
{
   static time_t checked;
   static bool on;
   static unsigned count;
   RIPPLE_CGL_ENTER(rend);
   CALL_GetTexImage(GET_DISPATCH(), (target, level, format, type, pixels));

   time_t now = time(NULL);
   if (now != checked) {
      checked = now;
      on = access("/Library/Logs/RippleGL/texdump", F_OK) == 0;
   }
   GET_CURRENT_CONTEXT(g);
   if (!on || !g || !pixels || count >= 8 || target != GL_TEXTURE_2D || format != GL_RGB ||
       type != GL_UNSIGNED_BYTE || g->Pack.BufferObj)
      return;
   GLint w = 0, h = 0;
   CALL_GetTexLevelParameteriv(GET_DISPATCH(), (target, level, GL_TEXTURE_WIDTH, &w));
   CALL_GetTexLevelParameteriv(GET_DISPATCH(), (target, level, GL_TEXTURE_HEIGHT, &h));
   if (w < 256 || h < 256)
      return;
   unsigned align = g->Pack.Alignment ? g->Pack.Alignment : 4;
   unsigned row = g->Pack.RowLength ? g->Pack.RowLength : w;
   size_t stride = ((size_t)row * 3 + align - 1) / align * align;
   char path[160];
   snprintf(path, sizeof(path), "/Library/Logs/RippleGL/tex-%d-%u.ppm", (int)getpid(), count++);
   FILE *f = fopen(path, "wb");
   if (!f)
      return;
   fprintf(f, "P6\n%d %d\n255\n", w, h);
   for (int y = h - 1; y >= 0; y--)
      fwrite((const uint8_t *)pixels + (size_t)y * stride, 1, (size_t)w * 3, f);
   fclose(f);

   /* With it, the context's textures at that moment (tex-PID-N.txt): which formats the
    * program's pictures are kept in. */
   snprintf(path, sizeof(path), "/Library/Logs/RippleGL/tex-%d-%u.txt", (int)getpid(), count - 1);
   f = fopen(path, "w");
   if (f) {
      _mesa_HashWalk(&g->Shared->TexObjects, tex_dump_list, f);

      /* And each 2D texture's alpha as it reads back: lowest, highest, and the share of texels
       * under 0.2, which tells a picture with holes cut by the alpha test from a solid one. */
      struct fbo_dump_list names = { 0 };
      _mesa_HashWalk(&g->Shared->TexObjects, tex_dump_collect, &names);
      struct gl_pixelstore_attrib saved = g->Pack;
      GLint bound = 0;
      memset(&g->Pack, 0, sizeof(g->Pack));
      g->Pack.Alignment = 1;
      CALL_GetIntegerv(GET_DISPATCH(), (GL_TEXTURE_BINDING_2D, &bound));
      for (unsigned k = 0; k < names.n; k++) {
         GLint tw = 0, th = 0;
         CALL_BindTexture(GET_DISPATCH(), (GL_TEXTURE_2D, names.names[k]));
         CALL_GetTexLevelParameteriv(GET_DISPATCH(), (GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &tw));
         CALL_GetTexLevelParameteriv(GET_DISPATCH(), (GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &th));
         uint8_t *px = tw > 0 && th > 0 && tw <= 4096 && th <= 4096 ?
                       malloc((size_t)tw * th * 4) : NULL;
         if (!px)
            continue;
         CALL_GetTexImage(GET_DISPATCH(), (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px));
         unsigned lo = 255, hi = 0;
         size_t under = 0, total = (size_t)tw * th;
         for (size_t i = 0; i < total; i++) {
            unsigned a = px[i * 4 + 3];
            lo = a < lo ? a : lo;
            hi = a > hi ? a : hi;
            under += a < 51;
         }
         fprintf(f, "alpha of texture %u (%dx%d): %u to %u, %.1f%% under 0.2; first texel "
                 "%u %u %u %u\n", names.names[k], tw, th, lo, hi, 100.0 * under / total,
                 px[0], px[1], px[2], px[3]);
         {  /* one texel by its coordinates, from the file texprobe ("s t"), default 0.5 0.5 */
            float ps = 0.5f, pt = 0.5f;
            FILE *pf = fopen("/Library/Logs/RippleGL/texprobe", "r");
            if (pf) {
               if (fscanf(pf, "%f %f", &ps, &pt) != 2)
                  ps = pt = 0.5f;
               fclose(pf);
            }
            int qx = (int)(ps * tw), qy = (int)(pt * th);
            qx = qx < 0 ? 0 : qx >= tw ? tw - 1 : qx;
            qy = qy < 0 ? 0 : qy >= th ? th - 1 : qy;
            const uint8_t *q = px + ((size_t)qy * tw + qx) * 4;
            fprintf(f, "texture %u texel at %.3f,%.3f: %u %u %u %u\n", names.names[k], ps, pt,
                    q[0], q[1], q[2], q[3]);
         }
         for (unsigned u = 0; u < tex_upload_count; u++)
            if (tex_uploads[u].name == names.names[k]) {
               uint32_t back = tex_checksum(px, total * 4);
               fprintf(f, "texture %u (%dx%d): handed over %08x, reads back %08x: %s\n",
                       names.names[k], tw, th, tex_uploads[u].sum, back,
                       back == tex_uploads[u].sum ? "the same" : "DIFFERENT");
            }
         free(px);
      }
      CALL_BindTexture(GET_DISPATCH(), (GL_TEXTURE_2D, bound));
      g->Pack = saved;
      fclose(f);
   }
}

void GLAPIENTRY
ripple_cgl_bind_framebuffer(void *rend, GLenum target, GLuint framebuffer)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   bool dump = target != GL_READ_FRAMEBUFFER_EXT && fbo_dump_due(rend);
   if (!dump && !has_offset(ctx)) {
      CALL_BindFramebufferEXT(GET_DISPATCH(), (target, framebuffer));
      return;
   }
   RIPPLE_CGL_DIRECT_BEGIN();
   if (dump)
      fbo_dump(rend);
   bool before = ctx && offset_ctx(rend, false);
   CALL_BindFramebufferEXT(GET_DISPATCH(), (target, framebuffer));
   /* Run at once here, not queued: Mesa's note of the bindings on this thread, which the
    * queueing call would have updated, is brought up to date by hand. */
   GET_CURRENT_CONTEXT(gl);
   if (gl && gl->GLThread.enabled)
      _mesa_glthread_BindFramebuffer(gl, target, framebuffer);
   if (has_offset(ctx)) {
      bool after = offset_ctx(rend, false) != NULL;
      if (before != after)
         apply_viewport_scissor(ctx, after);
   }
   RIPPLE_CGL_DIRECT_END();
}

void GLAPIENTRY
ripple_cgl_clear(void *rend, GLbitfield mask)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   if (!ctx || !ctx->win_surface) {     /* only a screen region needs a look at the context */
      CALL_Clear(GET_DISPATCH(), (mask));
      return;
   }
   RIPPLE_CGL_DIRECT_BEGIN();
   struct gl_context *gl = offset_ctx(rend, false) ? ctx->glctx : NULL;
   if (gl && !(gl->Scissor.EnableFlags & 1)) {
      /* Clearing "the window" means the rectangle, not the screen. */
      struct gl_scissor_rect saved = gl->Scissor.ScissorArray[0];
      CALL_Scissor(GET_DISPATCH(), (ctx->win_ox, ctx->win_oy, ctx->win_w, ctx->win_h));
      CALL_Enable(GET_DISPATCH(), (GL_SCISSOR_TEST));
      CALL_Clear(GET_DISPATCH(), (mask));
      CALL_Disable(GET_DISPATCH(), (GL_SCISSOR_TEST));
      CALL_Scissor(GET_DISPATCH(), (saved.X, saved.Y, saved.Width, saved.Height));
   } else {
      CALL_Clear(GET_DISPATCH(), (mask));
   }
   RIPPLE_CGL_DIRECT_END();
}

#include "main/glformats.h"
/* ---- GL_APPLE_row_bytes -------------------------------------------------------------------- *
 * Apple's GL takes the row stride of client images in bytes too: GL_PACK_ROW_BYTES_APPLE and
 * GL_UNPACK_ROW_BYTES_APPLE, which override the row length when nonzero. Mesa doesn't know them
 * (GL_INVALID_ENUM, and the stride was ignored: Core Image's and Quartz Composer's uploads and
 * readbacks of images with padded rows came out wrong or empty, M6). Kept per context and turned
 * into a row length and alignment around uploads and readbacks. In WindowServer too since
 * 2026-11-14 (it only ever sets 0, at the start of each pass; see "Errors nobody asked about"). */
#ifndef GL_PACK_ROW_BYTES_APPLE
#define GL_PACK_ROW_BYTES_APPLE   0x8A15
#define GL_UNPACK_ROW_BYTES_APPLE 0x8A16
#endif

struct row_bytes_saved {
   bool active;
   GLint row_length, alignment;
};

static void
row_bytes_apply(struct gl_pixelstore_attrib *ps, int row_bytes, GLenum format, GLenum type,
                struct row_bytes_saved *s)
{
   s->active = false;
   if (row_bytes <= 0)
      return;
   GLint bpp = _mesa_bytes_per_pixel(format, type);
   if (bpp <= 0)
      return;
   s->active = true;
   s->row_length = ps->RowLength;
   s->alignment = ps->Alignment;
   ps->RowLength = row_bytes / bpp;
   ps->Alignment = row_bytes % 8 == 0 ? 8 : row_bytes % 4 == 0 ? 4 : row_bytes % 2 == 0 ? 2 : 1;
}

static void
row_bytes_restore(struct gl_pixelstore_attrib *ps, const struct row_bytes_saved *s)
{
   if (!s->active)
      return;
   ps->RowLength = s->row_length;
   ps->Alignment = s->alignment;
}

/* ---- Errors nobody asked about ---------------------------------------------------------- *
 * A GL error stays set until the program calls glGetError, and programs call it after other
 * calls and blame those. So the Apple-only pixel-store names never raise one here:
 * - Core Animation counts any GL error as a failed frame ("rendering error 500") and drew
 *   nothing in Real Racing 2 (M6).
 * - WindowServer calls glGetError after it selects a layer's fragment program, and drops the
 *   program for that layer if it finds an error. It sets the row bytes at the start of every
 *   pass and client storage before every texture it makes, so the first layer of each pass
 *   and every layer drawn right after an upload of its texture lost its program. Most of its
 *   programs only copy the texture, where fixed-function drawing gives the same picture. But a
 *   window with a colour space of its own (Apple's software renderer's window is sRGB) gets a
 *   program that converts to the display's colours: it came out unconverted in those draws
 *   and converted in the others, two shades in one window (seen 2026-11-14).
 * The emulation (textures read from their memory again) works either way.
 * /Library/Logs/RippleGL/cs-error brings the errors back as they were, for comparisons (debug
 * switch, read when the program starts): client storage in every program, row bytes in
 * WindowServer. */
static bool
client_storage_quiet(void)
{
   static int quiet = -1;
   if (quiet < 0)
      quiet = access("/Library/Logs/RippleGL/cs-error", F_OK) != 0;
   return quiet;
}

static bool
in_window_server(void)
{
   static int ws = -1;
   if (ws < 0)
      ws = strcmp(getprogname(), "WindowServer") == 0;
   return ws;
}

void GLAPIENTRY
ripple_cgl_get_integerv(void *rend, GLenum pname, GLint *params)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   /* GL_AUX_BUFFERS: Mesa dropped auxiliary buffers and answers 0; Apple's GL answers how many
    * the drawable has, and programs that asked for some read it to see what they got. Ours are
    * renderbuffers in a window framebuffer's color attachment slots 0..3 (cgl_context.c, Mesa
    * patch 0017; issue 303). */
   if (pname == 0x0C00 /* GL_AUX_BUFFERS */ && params) {
      GET_CURRENT_CONTEXT(gl);
      struct gl_framebuffer *fb = gl ? gl->DrawBuffer : NULL;
      GLint n = 0;
      while (fb && _mesa_is_winsys_fbo(fb) && n < 4 &&
             fb->Attachment[BUFFER_COLOR0 + n].Renderbuffer)
         n++;
      *params = n;
      return;
   }
   /* GL_UNPACK_CLIENT_STORAGE_APPLE: WindowServer gets no answer, the value stays unwritten as
    * when Mesa refused the name. Answering it (with the tracked value) made WindowServer drop
    * the menu bar (VM 210, 2026-11-10): it saves this value around its own uploads, and what
    * it reads is part of what keeps it off its client-storage paths. */
   if (pname == GL_UNPACK_CLIENT_STORAGE_APPLE && ctx && params && client_storage_quiet()) {
      if (!in_window_server())
         *params = ctx->client_storage;
      return;
   }
   if ((pname == GL_PACK_ROW_BYTES_APPLE || pname == GL_UNPACK_ROW_BYTES_APPLE) && ctx && params) {
      *params = pname == GL_PACK_ROW_BYTES_APPLE ? ctx->pack_row_bytes : ctx->unpack_row_bytes;
      return;
   }
   CALL_GetIntegerv(GET_DISPATCH(), (pname, params));
   if (!ctx || (!ctx->win_surface && !ctx->surf_h) || !params)
      return;
   if (pname == GL_VIEWPORT && ctx->lv_set)
      memcpy(params, ctx->lv, sizeof(ctx->lv));
   else if (pname == GL_SCISSOR_BOX && ctx->ls_set)
      memcpy(params, ctx->ls, sizeof(ctx->ls));
}

/* Reads and copies from the window: map the source rectangle (height h). */
#define READ_OFFSET(rend, x, y, h)                                                       \
   do {                                                                                  \
      struct ripple_cgl_context *rctx_ = offset_ctx(rend, true);                         \
      if (rctx_) {                                                                       \
         (y) = win_y(rctx_, (y), (h));                                                   \
         (x) = win_x(rctx_, (x));                                                        \
      }                                                                                  \
   } while (0)

void GLAPIENTRY
ripple_cgl_read_pixels(void *rend, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
                       GLenum type, GLvoid *pixels)
{
   RIPPLE_CGL_ENTER(rend);
   READ_OFFSET(rend, x, y, h);
   struct ripple_cgl_context *rctx = ripple_cgl_context_for(rend);
   GET_CURRENT_CONTEXT(gl);
   struct row_bytes_saved rbs = { false };
   if (rctx && gl && gl->ReadBuffer && gl->ReadBuffer == gl->WinSysReadBuffer &&
       gl->ReadBuffer->_ColorReadBufferIndex == BUFFER_FRONT_LEFT)
      ripple_cgl_drawable_fill_front(rctx);
   /* Depth or stencil read while the read buffer is an auxiliary buffer with buffers of its
    * own (Mesa patch 0018 binds those for drawing only): the drawable's are read. */
   if (gl && gl->ReadBuffer && gl->ReadBuffer == gl->WinSysReadBuffer &&
       (format == GL_DEPTH_COMPONENT || format == GL_STENCIL_INDEX || format == GL_DEPTH_STENCIL) &&
       gl->ReadBuffer->_ColorReadBufferIndex >= BUFFER_COLOR0 &&
       gl->ReadBuffer->_ColorReadBufferIndex <= BUFFER_COLOR3 &&
       gl->ReadBuffer->Attachment[gl->ReadBuffer->_ColorReadBufferIndex + 4].Renderbuffer)
      ripple_gl_skip("depth or stencil read from an auxiliary buffer, the drawable's given",
                     "glReadPixels");
   if (rctx && gl)
      row_bytes_apply(&gl->Pack, rctx->pack_row_bytes, format, type, &rbs);
   CALL_ReadPixels(GET_DISPATCH(), (x, y, w, h, format, type, pixels));
   if (gl)
      row_bytes_restore(&gl->Pack, &rbs);
}

/* The copies: the same mapping, for the contexts it can apply to; these wait for the second GL
 * thread first (READ_OFFSET looks at the context), every other context only hands the call
 * on. COPY_OFFSET_END after the call. */
#define COPY_OFFSET_BEGIN(rend, x, y, h)                                                 \
   bool copy_direct_ = has_offset(ripple_cgl_context_for(rend));                         \
   if (copy_direct_) {                                                                   \
      RIPPLE_CGL_DIRECT_BEGIN();                                                         \
      READ_OFFSET(rend, x, y, h);                                                        \
   }
#define COPY_OFFSET_END()                                                                \
   do {                                                                                  \
      if (copy_direct_)                                                                  \
         RIPPLE_CGL_DIRECT_END();                                                        \
   } while (0)

void GLAPIENTRY
ripple_cgl_copy_pixels(void *rend, GLint x, GLint y, GLsizei w, GLsizei h, GLenum type)
{
   RIPPLE_CGL_ENTER(rend);
   COPY_OFFSET_BEGIN(rend, x, y, h);   /* the destination (raster position) is already shifted */
   CALL_CopyPixels(GET_DISPATCH(), (x, y, w, h, type));
   COPY_OFFSET_END();
}

void GLAPIENTRY
ripple_cgl_copy_tex_image1D(void *rend, GLenum target, GLint level, GLenum ifmt, GLint x,
                            GLint y, GLsizei w, GLint border)
{
   RIPPLE_CGL_ENTER(rend);
   COPY_OFFSET_BEGIN(rend, x, y, 1);
   CALL_CopyTexImage1D(GET_DISPATCH(), (target, level, ifmt, x, y, w, border));
   COPY_OFFSET_END();
}

void GLAPIENTRY
ripple_cgl_copy_tex_image2D(void *rend, GLenum target, GLint level, GLenum ifmt, GLint x,
                            GLint y, GLsizei w, GLsizei h, GLint border)
{
   RIPPLE_CGL_ENTER(rend);
   COPY_OFFSET_BEGIN(rend, x, y, h);
   CALL_CopyTexImage2D(GET_DISPATCH(), (target, level, ifmt, x, y, w, h, border));
   COPY_OFFSET_END();
}

void GLAPIENTRY
ripple_cgl_copy_tex_sub_image1D(void *rend, GLenum target, GLint level, GLint xoff, GLint x,
                                GLint y, GLsizei w)
{
   RIPPLE_CGL_ENTER(rend);
   COPY_OFFSET_BEGIN(rend, x, y, 1);
   CALL_CopyTexSubImage1D(GET_DISPATCH(), (target, level, xoff, x, y, w));
   COPY_OFFSET_END();
}

void GLAPIENTRY
ripple_cgl_copy_tex_sub_image2D(void *rend, GLenum target, GLint level, GLint xoff, GLint yoff,
                                GLint x, GLint y, GLsizei w, GLsizei h)
{
   RIPPLE_CGL_ENTER(rend);
   COPY_OFFSET_BEGIN(rend, x, y, h);
   CALL_CopyTexSubImage2D(GET_DISPATCH(), (target, level, xoff, yoff, x, y, w, h));
   COPY_OFFSET_END();
}

void GLAPIENTRY
ripple_cgl_copy_tex_sub_image3D(void *rend, GLenum target, GLint level, GLint xoff, GLint yoff,
                                GLint zoff, GLint x, GLint y, GLsizei w, GLsizei h)
{
   RIPPLE_CGL_ENTER(rend);
   COPY_OFFSET_BEGIN(rend, x, y, h);
   CALL_CopyTexSubImage3D(GET_DISPATCH(), (target, level, xoff, yoff, zoff, x, y, w, h));
   COPY_OFFSET_END();
}

/* ---- Surface textures (GLI parameters 997-999) ------------------------------------------- *
 * WindowServer's compositor gets what is behind a window for its background effects (the
 * translucent menu bar, menus, the Dashboard ripple) by binding a surface to the current
 * texture: cglsSetInteger(999, {surface, target, internal format, width, height}), straight to
 * GLEngine (cgl_takeover.c hooks it). GLEngine refuses it for us with kCGLBadState (its own
 * texture bindings never see ours), which left the texture without an image: drawn as plain
 * white (fixed function samples nothing and keeps the white vertex colour). Here the
 * surface's current pixels are copied into the bound texture: the screen region this context
 * composites from its window framebuffer, any other surface from its memory. */
static bool cs_readable(const void *p, size_t len);
static bool surface_frames_texture(struct ripple_cgl_context *ctx, uint32_t sid, GLenum target,
                                   GLenum ifmt, GLsizei w, GLsizei h, bool keep);
static unsigned surface_texture_logs;

#include "main/texobj.h"
#include "state_tracker/st_cb_texture.h"
#include "state_tracker/st_context.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "util/os_time.h"
#include "util/box.h"

/* Debug (the file /Library/Logs/RippleGL/swapdebug): one texel of a texture, read through the
 * scratch framebuffer object. For 3D textures `z` is the slice. */
static bool
pixel_debug(void)
{
   static int on = -1;
   if (on < 0)
      on = access("/Library/Logs/RippleGL/swapdebug", F_OK) == 0;
   return on;
}

static void
debug_texel(struct ripple_cgl_context *ctx, GLenum target, GLuint name, int z, int x, int y,
            GLubyte px[4])
{
   struct gl_context *gl = ctx->glctx;
   GLuint read_fb = gl->ReadBuffer ? gl->ReadBuffer->Name : 0;
   GLenum error = gl->ErrorValue;
   struct gl_pixelstore_attrib saved = gl->Pack;

   memset(px, 0, 4);
   if (!ctx->flip_fbo)
      CALL_GenFramebuffers(GET_DISPATCH(), (1, &ctx->flip_fbo));
   CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, ctx->flip_fbo));
   if (target == GL_TEXTURE_3D)
      CALL_FramebufferTexture3D(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                                 target, name, 0, z));
   else
      CALL_FramebufferTexture2D(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                                 target, name, 0));
   memset(&gl->Pack, 0, sizeof(gl->Pack));
   gl->Pack.Alignment = 1;
   CALL_ReadPixels(GET_DISPATCH(), (x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px));
   gl->Pack = saved;
   CALL_FramebufferTexture2D(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                              GL_TEXTURE_2D, 0, 0));
   CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, read_fb));
   gl->ErrorValue = error;
}

/* Copy the window framebuffer's rectangle (x, y, w, h) into the texture bound to `target`, top
 * row first: a surface texture has the surface's rows in memory order, like the memory path
 * below (the Dashboard ripple showed the desktop upside down with GL's order, VM 210
 * 2026-11-11). One blit through a scratch framebuffer object, rows reversed; the read
 * framebuffer is the window's. */
static void
copy_top_first(struct ripple_cgl_context *ctx, GLenum target, GLenum ifmt, int x, int y,
               int w, int h)
{
   struct gl_context *gl = ctx->glctx;
   struct gl_texture_object *tex = _mesa_get_current_tex_object(gl, target);
   if (!tex || !tex->Name)
      return;
   struct gl_pixelstore_attrib saved = gl->Unpack;
   memset(&gl->Unpack, 0, sizeof(gl->Unpack));
   gl->Unpack.Alignment = 4;
   CALL_TexImage2D(GET_DISPATCH(), (target, 0, ifmt, w, h, 0, GL_BGRA,
                                    GL_UNSIGNED_INT_8_8_8_8_REV, NULL));
   gl->Unpack = saved;
   if (!ctx->flip_fbo)
      CALL_GenFramebuffers(GET_DISPATCH(), (1, &ctx->flip_fbo));
   GLuint draw_fb = gl->DrawBuffer ? gl->DrawBuffer->Name : 0;
   bool scissor = gl->Scissor.EnableFlags & 1;
   CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_DRAW_FRAMEBUFFER_EXT, ctx->flip_fbo));
   CALL_FramebufferTexture2D(GET_DISPATCH(), (GL_DRAW_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                              target, tex->Name, 0));
   if (scissor)
      CALL_Disable(GET_DISPATCH(), (GL_SCISSOR_TEST));
   CALL_BlitFramebuffer(GET_DISPATCH(), (x, y, x + w, y + h, 0, h, w, 0, GL_COLOR_BUFFER_BIT,
                                         GL_NEAREST));
   if (scissor)
      CALL_Enable(GET_DISPATCH(), (GL_SCISSOR_TEST));
   CALL_FramebufferTexture2D(GET_DISPATCH(), (GL_DRAW_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT,
                                              target, 0, 0));
   CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_DRAW_FRAMEBUFFER_EXT, draw_fb));
}

/* Debug: /Library/Logs/RippleGL/pbuffer-tie makes CGLTexImagePBuffer share the pbuffer's colour
 * buffer instead of copying it. Off: a window-system drawable's buffer is stored upside down
 * relative to a texture, so shared it showed Photo Booth's Black & White, X-Ray and Line Screen
 * effects upside down (M6, ci-effects); the copy goes through GL and comes out right. */
static bool
pbuffer_tie_debug(void)
{
   static int on = -1;
   if (on < 0)
      on = access("/Library/Logs/RippleGL/pbuffer-tie", F_OK) == 0;
   return on;
}

static int surface_texture_now(struct ripple_cgl_context *ctx, uint32_t sid, GLenum target,
                               GLenum ifmt, GLsizei w, GLsizei h, bool bind, GLenum source);

int
ripple_cgl_surface_texture(struct ripple_cgl_context *ctx, uint32_t sid, GLenum target,
                           GLenum ifmt, GLsizei w, GLsizei h, bool bind, GLenum source)
{
   if (unlikely(ripple_cgl_tracing))      /* in the GL trace too (index past the table's) */
      ripple_cgl_trace(1000, "surface_texture(%u, %#x, %#x, %d, %d)", sid, target, ifmt, w, h);
   RIPPLE_CGL_ENTER(ctx);
   RIPPLE_CGL_DIRECT_BEGIN();           /* it works on the context itself */
   int ret = surface_texture_now(ctx, sid, target, ifmt, w, h, bind, source);
   RIPPLE_CGL_DIRECT_END();
   return ret;
}

static int
surface_texture_now(struct ripple_cgl_context *ctx, uint32_t sid, GLenum target, GLenum ifmt,
                    GLsizei w, GLsizei h, bool bind, GLenum source)
{
   extern FILE *ripple_gld_dbg_file(void);
   FILE *log = surface_texture_logs < 300 ? ripple_gld_dbg_file() : NULL;
   struct ripple_gpu_surface_info si;
   const char *how = "unknown surface";
   int ret = 10008;                     /* kCGLBadValue */
   unsigned pw = 0, ph = 0;

   struct gl_context *gl = ctx->glctx;
   GLenum error = gl->ErrorValue;
   gl->ErrorValue = GL_NO_ERROR;
   memset(&si, 0, sizeof(si));
   struct ripple_cgl_drawable *pb = ripple_gld_pbuffer_lookup(sid, &pw, &ph);
   bool have_si = !pb && ripple_cgl_device_surface_info(sid, &si);
   if (w <= 0 || h <= 0 || (!pb && !have_si)) {
      /* nothing to read */
   } else if (pb && bind && ripple_cgl_drawable_color(pb, source) && pbuffer_tie_debug()) {
      /* CGLTexImagePBuffer (997) with the pbuffer-tie switch: the texture shares the pbuffer's
       * colour buffer, so what is drawn into the pbuffer later shows in it, but upside down
       * (see pbuffer_tie_debug). Apps seen so far (Core Image, Core Video) tie after drawing. */
      ripple_cgl_drawable_resolve(pb, ctx->st->pipe, source);   /* multisampled: issue 325 */
      struct pipe_resource *res = ripple_cgl_drawable_color(pb, source);
      st_context_teximage(ctx->st, target, 0, res->format, res, false);
      static int tie_finish = -1;
      if (tie_finish < 0)
         tie_finish = access("/Library/Logs/RippleGL/tie-finish", F_OK) == 0;
      if (tie_finish) {
         /* Debug: wait until the GPU has done this context's work before the texture is
          * used elsewhere. */
         struct pipe_fence_handle *fence = NULL;
         struct pipe_screen *screen = ctx->st->pipe->screen;
         ctx->st->pipe->flush(ctx->st->pipe, &fence, 0);
         if (fence) {
            screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE);
            screen->fence_reference(screen, &fence, NULL);
         }
      }
      si.width = res->width0;
      si.height = res->height0;
      how = sid == ctx->attached_surface ? "tied to its own pbuffer" : "tied to a pbuffer";
      ret = 0;
      static int tie_debug = -1;
      static unsigned tie_logged;
      if (tie_debug < 0)
         tie_debug = access("/Library/Logs/RippleGL/swapdebug", F_OK) == 0;
      unsigned tn = tie_logged++;
      if (tie_debug && log && (tn < 3 || (tn % 30 == 0 && tn < 3000))) {
         /* What the pbuffer holds now: its centre pixel and the brightest of a few. */
         struct pipe_context *pipe = ctx->st->pipe;
         st_context_flush(ctx->st, 0, NULL, NULL, NULL);
         struct pipe_box box;
         struct pipe_transfer *tr = NULL;
         u_box_2d(0, 0, res->width0, res->height0, &box);
         const uint8_t *m = pipe->texture_map(pipe, res, 0, PIPE_MAP_READ, &box, &tr);
         if (m) {
            const uint8_t *c = m + (size_t)(res->height0 / 2) * tr->stride + (res->width0 / 2) * 4;
            unsigned bright = 0;
            for (unsigned gy = 0; gy < 8; gy++)
               for (unsigned gx = 0; gx < 8; gx++) {
                  const uint8_t *p = m + (size_t)(gy * res->height0 / 8) * tr->stride +
                                     (gx * res->width0 / 8) * 4;
                  for (int k = 0; k < 3; k++)
                     bright = p[k] > bright ? p[k] : bright;
               }
            fprintf(log, "RippleGLDriver: tie %u: pbuffer %ux%u format %u target %u, centre %02x %02x "
                    "%02x %02x, brightest %u\n", sid, res->width0, res->height0, res->format,
                    res->target, c[0], c[1], c[2], c[3], bright);
            pipe->texture_unmap(pipe, tr);
         }
      }
   } else if (pb) {
      /* A pbuffer (cglsTexImagePBuffer 998, CGLTexImagePBuffer 997): usually rendered by
       * another context (Core Image's in WindowServer); read from it for the copy, through the
       * window-system read framebuffer. A GL drawable, rows bottom first like the texture: no
       * flip. If it is this context's own drawable (Real Racing 2's Core Animation layers, M6),
       * read it as it is, from the buffer drawn into. */
      bool own = sid == ctx->attached_surface;
      GLuint read_fb = gl->ReadBuffer ? gl->ReadBuffer->Name : 0;
      if (!own)
         ripple_cgl_context_set_read_drawable(ctx, pb);
      CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, 0));
      GLenum saved_read = gl->ReadBuffer ? gl->ReadBuffer->ColorReadBuffer : GL_NONE;
      GLenum draw_buf = own && gl->WinSysDrawBuffer ? gl->WinSysDrawBuffer->ColorDrawBuffer[0]
                                                   : GL_NONE;
      if (draw_buf != GL_NONE)
         CALL_ReadBuffer(GET_DISPATCH(), (draw_buf));
      CALL_CopyTexImage2D(GET_DISPATCH(), (target, 0, ifmt, 0, 0, MIN2((unsigned)w, pw),
                                           MIN2((unsigned)h, ph), 0));
      static unsigned copies;
      unsigned cn = copies++;
      if (pixel_debug() && log && (cn < 4 || cn % 60 == 0)) {
         /* What the pbuffer holds where it is read, and what the texture got. */
         GLubyte src[4] = { 0 }, dst[4] = { 0 };
         struct gl_pixelstore_attrib saved_pack = gl->Pack;
         memset(&gl->Pack, 0, sizeof(gl->Pack));
         gl->Pack.Alignment = 1;
         CALL_ReadPixels(GET_DISPATCH(), (pw / 2, ph / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, src));
         gl->Pack = saved_pack;
         struct gl_texture_object *to = _mesa_get_current_tex_object(gl, target);
         if (to && to->Name)
            debug_texel(ctx, target, to->Name, 0, pw / 2, ph / 2, dst);
         fprintf(log, "RippleGLDriver: pbuffer copy %u: pbuffer %u centre %u %u %u %u -> texture %u "
                 "centre %u %u %u %u (read buffer 0x%x, own %d)\n", cn, sid, src[0], src[1], src[2],
                 src[3], to ? to->Name : 0, dst[0], dst[1], dst[2], dst[3], draw_buf, own);
      }
      if (draw_buf != GL_NONE)
         CALL_ReadBuffer(GET_DISPATCH(), (saved_read));
      CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, read_fb));
      if (!own)
         ripple_cgl_context_set_read_drawable(ctx, NULL);
      /* Send the copy now: the texture is usually drawn by another context next (Core Video
       * fills it, Core Animation's window context draws it), whose commands reach the GPU in
       * their own order; unsent, the copy arrived a frame late and the texture was black
       * (Real Racing 2's intro, M6). Apple's GL flushes here too. */
      if (bind)
         st_context_flush(ctx->st, 0, NULL, NULL, NULL);
      si.width = pw;
      si.height = ph;
      how = own ? "its own pbuffer" : "a pbuffer";
      ret = 0;
   } else if (sid == ctx->attached_surface) {
      /* The surface this context draws into: what has been drawn there so far, read from the
       * window framebuffer, from the buffer WindowServer draws into. For the screen region
       * being composited (the drawable is the whole screen) at the region's place. Its memory,
       * if it has any, is only written at the next present. */
      GLuint read_fb = gl->ReadBuffer ? gl->ReadBuffer->Name : 0;
      CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, 0));
      GLenum saved_read = gl->ReadBuffer->ColorReadBuffer;
      GLenum draw_buf = gl->WinSysDrawBuffer ? gl->WinSysDrawBuffer->ColorDrawBuffer[0] : GL_NONE;
      if (draw_buf != GL_NONE)
         CALL_ReadBuffer(GET_DISPATCH(), (draw_buf));
      if (sid == ctx->win_surface)
         ripple_cgl_refresh_window_offset(ctx);
      int x = win_x(ctx, 0), y = win_y(ctx, 0, h);   /* the surface's top-left rows */
      copy_top_first(ctx, target, ifmt, x, y, w, h);
      if (draw_buf != GL_NONE)
         CALL_ReadBuffer(GET_DISPATCH(), (saved_read));
      CALL_BindFramebufferEXT(GET_DISPATCH(), (GL_READ_FRAMEBUFFER_EXT, read_fb));
      how = sid == ctx->win_surface ? "the window region" : "the drawable";
      ret = 0;
      if (have_si && sid != ctx->win_surface && si.backing_address) {
         /* A surface with memory: WindowServer works on that memory with the CPU next (the
          * translucent menu bar: Core Image over what was drawn here), so bring it up to date
          * now, not at the next present. */
         ripple_cgl_context_swap(ctx);
         how = "the drawable, memory updated";
      }
   } else if (have_si && (si.flags & RIPPLE_GPU_SURFACE_FRAMES) &&
              surface_frames_texture(ctx, sid, target, ifmt, w, h, bind)) {
      /* A window whose program presents through the kernel: see surface_frames_texture. */
      how = bind ? "its frames, kept up to date by the kernel" : "its latest frame";
      ret = 0;
   } else if (have_si && si.backing_address && si.row_bytes >= (uint32_t)w * 4 &&
              (uint32_t)h <= si.height &&
              cs_readable((const void *)(uintptr_t)si.backing_address,
                          (size_t)si.row_bytes * (h - 1) + (size_t)w * 4)) {
      /* A surface with memory in this process: its rows as they are. Surface memory is in
       * GL's row order, bottom row first (presents write it that way, ripple_gl_target.c),
       * which is what a surface texture is: WindowServer flips its own transform before
       * drawing one. */
      struct gl_pixelstore_attrib saved = gl->Unpack;
      memset(&gl->Unpack, 0, sizeof(gl->Unpack));
      gl->Unpack.Alignment = 4;
      gl->Unpack.RowLength = si.row_bytes / 4;
      CALL_TexImage2D(GET_DISPATCH(), (target, 0, ifmt, w, h, 0, GL_BGRA,
                                       GL_UNSIGNED_INT_8_8_8_8_REV,
                                       (const void *)(uintptr_t)si.backing_address));
      gl->Unpack = saved;
      how = "its memory";
      ret = 0;
      if (log && w >= 42) {
         /* A picture of the left end (x 14-41), one character per pixel, memory row 0 first:
          * # dark, + mid, . light, space transparent. */
         const uint8_t *m = (const uint8_t *)(uintptr_t)si.backing_address;
         for (GLsizei r = 0; r < h; r++) {
            char line[29];
            for (int x = 14; x < 42; x++) {
               uint32_t p = *(const uint32_t *)(m + (size_t)si.row_bytes * r + 4 * x);
               unsigned v = (p >> 8) & 0xff, a = p >> 24;
               line[x - 14] = a < 0x20 ? ' ' : v < 100 ? '#' : v < 200 ? '+' : '.';
            }
            line[28] = 0;
            fprintf(log, "RippleGLDriver:   row %2d |%s|\n", r, line);
         }
      }
      if (log) {
         const uint8_t *m = (const uint8_t *)(uintptr_t)si.backing_address;
         fprintf(log, "RippleGLDriver: surface %u memory: row 1 %08x %08x, middle row %08x %08x, "
                 "last row %08x\n", sid, *(const uint32_t *)(m + si.row_bytes + 4 * (w / 3)),
                 *(const uint32_t *)(m + si.row_bytes + 4 * (w / 2)),
                 *(const uint32_t *)(m + (size_t)si.row_bytes * (h / 2) + 4 * (w / 3)),
                 *(const uint32_t *)(m + (size_t)si.row_bytes * (h / 2) + 4 * (w / 2)),
                 *(const uint32_t *)(m + (size_t)si.row_bytes * (h - 1) + 4 * (w / 3)));
      }
   } else {
      how = "no readable pixels";
   }
   GLenum ours = gl->ErrorValue;
   gl->ErrorValue = error;              /* the program never sees our calls */
   if (log) {
      surface_texture_logs++;
      fprintf(log, "RippleGLDriver: surface texture: surface %u (%ux%u at %d,%d, flags 0x%x, "
              "memory 0x%llx row bytes %u) -> target 0x%x format 0x%x %dx%d from %s, GL error "
              "0x%x\n", sid, si.width, si.height, si.x, si.y, si.flags,
              (unsigned long long)si.backing_address, si.row_bytes, target, ifmt, w, h, how, ours);
   }
   return ret;
}

/* ---- Client storage (GL_APPLE_client_storage), emulated ---------------------------------- *
 * Apple's GL reads a client-storage texture's memory when it draws. WindowServer relies on that
 * for app GL surfaces under Quartz Extreme: it makes tiles of the surface's shared memory once
 * and never uploads them again, so with Mesa's copy at glTexImage2D the window kept whatever
 * the memory held then (Front Row all white, gl-gears frozen). Mesa never sees the enum; 2D
 * and rectangle textures specified while it is set are
 * remembered with their memory and unpack state. Until the program updates one itself
 * (glTexSubImage2D, as WindowServer does for ordinary windows), it is uploaded again from that
 * memory the first time it is bound in each frame (frames end at glFlush and swaps), if the
 * memory is still mapped and readable; otherwise it is forgotten. */
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include "util/u_atomic.h"
#include "main/context.h"
#include "main/glformats.h"
#include "main/image.h"
#include "main/texobj.h"
#include "state_tracker/st_context.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "util/os_time.h"
#include "util/box.h"

#define CS_MAX 2048

/* IOSurface calls, looked up at run time (OpenGL.framework loads IOSurface.framework). */
#include <dlfcn.h>
typedef void *ripple_iosurface_ref;
static struct {
   int state;                            /* 0: not looked up yet, 1: all there, -1: not */
   ripple_iosurface_ref (*lookup)(uint32_t);
   int (*lock)(ripple_iosurface_ref, uint32_t, uint32_t *);
   int (*unlock)(ripple_iosurface_ref, uint32_t, uint32_t *);
   size_t (*plane_count)(ripple_iosurface_ref);
   void *(*base)(ripple_iosurface_ref);
   void *(*plane_base)(ripple_iosurface_ref, size_t);
   size_t (*row_bytes)(ripple_iosurface_ref);
   size_t (*plane_row_bytes)(ripple_iosurface_ref, size_t);
   uint32_t (*seed)(ripple_iosurface_ref);
   void (*release)(const void *);
} ios;

static bool
ios_api(void)
{
   if (!ios.state) {
      ios.lookup = dlsym(RTLD_DEFAULT, "IOSurfaceLookup");
      ios.lock = dlsym(RTLD_DEFAULT, "IOSurfaceLock");
      ios.unlock = dlsym(RTLD_DEFAULT, "IOSurfaceUnlock");
      ios.plane_count = dlsym(RTLD_DEFAULT, "IOSurfaceGetPlaneCount");
      ios.base = dlsym(RTLD_DEFAULT, "IOSurfaceGetBaseAddress");
      ios.plane_base = dlsym(RTLD_DEFAULT, "IOSurfaceGetBaseAddressOfPlane");
      ios.row_bytes = dlsym(RTLD_DEFAULT, "IOSurfaceGetBytesPerRow");
      ios.plane_row_bytes = dlsym(RTLD_DEFAULT, "IOSurfaceGetBytesPerRowOfPlane");
      ios.seed = dlsym(RTLD_DEFAULT, "IOSurfaceGetSeed");
      ios.release = dlsym(RTLD_DEFAULT, "CFRelease");
      ios.state = ios.lookup && ios.lock && ios.unlock && ios.plane_count && ios.base &&
                  ios.plane_base && ios.row_bytes && ios.plane_row_bytes && ios.seed &&
                  ios.release ? 1 : -1;
   }
   return ios.state > 0;
}

struct cs_tex {
   struct gl_texture_object *obj;   /* NULL: free slot */
   const struct gl_shared_state *shared; /* the share group `obj` lives in */
   GLenum target, format, type;
   GLsizei width, height;
   GLsizei depth;                        /* 0 for 2D and rectangle textures */
   const GLvoid *pixels;
   struct gl_pixelstore_attrib unpack;   /* BufferObj always NULL */
   unsigned gen;                         /* frame of the last upload */
   bool explicit_update;                 /* the program updates it: leave it alone */
   uint8_t *shadow;                      /* the memory as last uploaded (rows packed), or NULL */
   size_t shadow_size;
   /* A texture that is an IOSurface (CGLTexImageIOSurface2D): `ios` is the surface, kept
    * until the texture goes; `pixels` is unused. Copied again when the surface's change
    * counter has moved since the last copy. */
   ripple_iosurface_ref ios;
   uint32_t ios_plane, ios_seed;
   struct ios_image *image;              /* the GPU image it shares, or NULL */
};

/* An IOSurface that is a texture in this process: one GPU image for every texture tied to it,
 * in any context (see ripple_cgl_iosurface_texture). `seed` is the surface's change counter at
 * the last copy from its memory into the image. */
struct ios_image {
   uint32_t id, plane;                   /* id 0: free */
   GLenum target;
   GLsizei width, height;
   struct pipe_resource *res;            /* a reference */
   unsigned users;                       /* cs_tex entries on it */
   uint32_t seed;
};
#define IOS_IMAGES_MAX 64
static struct ios_image ios_images[IOS_IMAGES_MAX];
/* Shadow copies in all: unchanged memory isn't uploaded again (Dashboard re-uploaded about 40
 * unchanged textures a frame, each a round trip through QEMU; performance stage 2026-11-11). */
#define CS_SHADOW_MAX (128u << 20)
static size_t cs_shadow_bytes;

static struct cs_tex cs_texs[CS_MAX];
static unsigned cs_used;                 /* slots in use are below this */
static unsigned cs_gen = 1;
static simple_mtx_t cs_lock = SIMPLE_MTX_INITIALIZER;

static struct cs_tex *
cs_find(const struct gl_texture_object *obj)
{
   for (unsigned i = 0; i < cs_used; i++)
      if (cs_texs[i].obj == obj)
         return &cs_texs[i];
   return NULL;
}

static void
cs_forget(const struct gl_texture_object *obj)
{
   struct cs_tex *t = obj ? cs_find(obj) : NULL;
   if (t) {
      t->obj = NULL;
      if (t->image && --t->image->users == 0) {
         pipe_resource_reference(&t->image->res, NULL);
         t->image->id = 0;
      }
      t->image = NULL;
      if (t->ios)
         ios.release(t->ios);
      t->ios = NULL;
      free(t->shadow);
      cs_shadow_bytes -= t->shadow_size;
      t->shadow = NULL;
      t->shadow_size = 0;
      while (cs_used && !cs_texs[cs_used - 1].obj)
         cs_used--;
   }
}

/* The whole range mapped and readable in this task. */
static bool
cs_readable(const void *p, size_t len)
{
   mach_vm_address_t addr = (mach_vm_address_t)(uintptr_t)p, end = addr + len;
   while (addr < end) {
      mach_vm_address_t a = addr;
      mach_vm_size_t size = 0;
      vm_region_basic_info_data_64_t info;
      mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
      mach_port_t object = MACH_PORT_NULL;
      if (mach_vm_region(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64,
                         (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS ||
          a > addr || !(info.protection & VM_PROT_READ))
         return false;
      addr = a + size;
   }
   return true;
}

/* The surface of a window whose program shows its frames through the kernel
 * (ripple_cgl_device_surface_present) as the texture bound to `target`. WindowServer attaches
 * such a surface to a texture once, when it first draws the window itself
 * (CGXGLCreateSurfaceTextureReference, parameter 997), and from then on only draws with that
 * texture each time the program flushes the surface: it expects the texture to be the surface,
 * as it is on Apple's drivers. A copy of the frame made here would stay on screen for good (a
 * window that had moved showed its last frame from before the move, VM 210 2026-11-12). So the
 * texture gets storage of its own and the kernel keeps that filled, a copy on the GPU at each
 * present, until the texture is deleted. Without `keep` (998, 999) the frame is copied once. */
static bool
surface_frames_texture(struct ripple_cgl_context *ctx, uint32_t sid, GLenum target, GLenum ifmt,
                       GLsizei w, GLsizei h, bool keep)
{
   struct gl_context *gl = ctx->glctx;
   struct gl_texture_object *tex = _mesa_get_current_tex_object(gl, target);
   if (!tex || !tex->Name)
      return false;
   struct gl_pixelstore_attrib saved = gl->Unpack;
   memset(&gl->Unpack, 0, sizeof(gl->Unpack));
   gl->Unpack.Alignment = 4;
   CALL_TexImage2D(GET_DISPATCH(), (target, 0, ifmt, w, h, 0, GL_BGRA,
                                    GL_UNSIGNED_INT_8_8_8_8_REV, NULL));
   gl->Unpack = saved;
   simple_mtx_lock(&cs_lock);
   cs_forget(tex);                      /* never uploaded from memory again */
   simple_mtx_unlock(&cs_lock);
   if (!tex->pt) {
      _mesa_test_texobj_completeness(gl, tex);
      st_finalize_texture(gl, ctx->st->pipe, tex, 0);
   }
   if (!tex->pt)
      return false;
   /* The buffer exists on the GPU from its creation, and nothing of ours is queued for it: the
    * kernel's copy can go ahead of this context's pending commands. An empty texture (no frame
    * presented yet) is filled at the first present. */
   ripple_cgl_device_surface_texture(sid, tex->pt, keep);
   return true;
}

/* The same for a 3D texture (registered only with plain unpack state): the whole image. */
static bool
cs_refresh3d(struct gl_context *glctx, struct cs_tex *t)
{
   GLint stride = _mesa_image_row_stride(&t->unpack, t->width, t->format, t->type);
   if (stride <= 0)
      return false;
   size_t size = (size_t)stride * t->height * t->depth;
   if (!cs_readable(t->pixels, size))
      return false;
   if (t->shadow && t->shadow_size == size) {
      if (!memcmp(t->pixels, t->shadow, size))
         return true;
   } else if (!t->shadow && cs_shadow_bytes + size <= CS_SHADOW_MAX) {
      t->shadow = malloc(size);
      if (t->shadow) {
         t->shadow_size = size;
         cs_shadow_bytes += size;
      }
   }
   if (t->shadow && t->shadow_size == size)
      memcpy(t->shadow, t->pixels, size);
   struct gl_pixelstore_attrib saved = glctx->Unpack;
   GLenum error = glctx->ErrorValue;
   glctx->Unpack = t->unpack;
   CALL_TexSubImage3D(GET_DISPATCH(), (t->target, 0, 0, 0, 0, t->width, t->height, t->depth,
                                       t->format, t->type, t->pixels));
   glctx->Unpack = saved;
   glctx->ErrorValue = error;
   return true;
}

/* Debug (swapdebug): every 3D client-storage texture, its memory and what the texture itself
 * holds in the middle. */
void
ripple_cgl_cs_debug(struct ripple_cgl_context *ctx, FILE *f)
{
   simple_mtx_lock(&cs_lock);
   for (unsigned i = 0; i < cs_used; i++) {
      struct cs_tex *t = &cs_texs[i];
      if (!t->obj || !t->depth)
         continue;
      size_t size = (size_t)t->width * t->height * t->depth * 4;
      size_t mid = (((size_t)(t->depth / 2) * t->height + t->height / 2) * t->width +
                    t->width / 2) * 4;
      unsigned long nonzero = 0;
      uint32_t word = 0;
      bool readable = cs_readable(t->pixels, size);
      if (readable) {
         const uint8_t *m = t->pixels;
         for (size_t k = 0; k < size; k++)
            nonzero += m[k] != 0;
         memcpy(&word, m + mid, 4);
      }
      GLubyte px[4];
      debug_texel(ctx, GL_TEXTURE_3D, t->obj->Name, t->depth / 2, t->width / 2, t->height / 2, px);
      fprintf(f, "RippleGLDriver:   3D client-storage texture %u %dx%dx%d format 0x%x type 0x%x: "
              "memory %s, %lu of %lu bytes nonzero, middle word 0x%08x; the texture's middle "
              "texel reads %u %u %u %u; last refresh in frame %u of %u, shadow %s\n", t->obj->Name,
              t->width, t->height, t->depth, t->format, t->type, readable ? "readable" : "gone",
              nonzero, (unsigned long)size, word, px[0], px[1], px[2], px[3], t->gen, cs_gen,
              t->shadow ? "kept" : "none");
   }
   simple_mtx_unlock(&cs_lock);
}

/* Upload `t` again from its memory; its texture is bound to its target. */
static bool
cs_refresh(struct gl_context *glctx, struct cs_tex *t)
{
   if (t->depth)
      return cs_refresh3d(glctx, t);
   const GLubyte *first = _mesa_image_address2d(&t->unpack, t->pixels, t->width, t->height,
                                                t->format, t->type, 0, 0);
   GLint stride = _mesa_image_row_stride(&t->unpack, t->width, t->format, t->type);
   GLint bpp = _mesa_bytes_per_pixel(t->format, t->type);
   if (!first || stride <= 0 || bpp <= 0 ||
       !cs_readable(first, (size_t)stride * (t->height - 1) + (size_t)bpp * t->width))
      return false;
   /* Unchanged since the last upload: nothing to do. */
   size_t row = (size_t)bpp * t->width, size = row * t->height;
   if (t->shadow && t->shadow_size == size) {
      GLsizei y = 0;
      while (y < t->height && !memcmp(first + (size_t)stride * y, t->shadow + row * y, row))
         y++;
      if (y == t->height)
         return true;
   } else if (!t->shadow && cs_shadow_bytes + size <= CS_SHADOW_MAX) {
      t->shadow = malloc(size);
      if (t->shadow) {
         t->shadow_size = size;
         cs_shadow_bytes += size;
      }
   }
   if (t->shadow && t->shadow_size == size)
      for (GLsizei y = 0; y < t->height; y++)
         memcpy(t->shadow + row * y, first + (size_t)stride * y, row);
   struct gl_pixelstore_attrib saved = glctx->Unpack;
   GLenum error = glctx->ErrorValue;
   glctx->Unpack = t->unpack;
   CALL_TexSubImage2D(GET_DISPATCH(), (t->target, 0, 0, 0, t->width, t->height, t->format,
                                       t->type, t->pixels));
   glctx->Unpack = saved;
   glctx->ErrorValue = error;          /* the program never sees this upload */
   return true;
}

/* The same for a texture that is an IOSurface: copy the surface in again if it has changed.
 * Its texture is bound to its target. */
static void
ios_refresh(struct gl_context *glctx, struct cs_tex *t)
{
   uint32_t seed = ios.seed(t->ios);
   uint32_t *last = t->image ? &t->image->seed : &t->ios_seed;   /* shared: once for all */
   if (seed == *last || ios.lock(t->ios, 1 /* kIOSurfaceLockReadOnly */, NULL) != 0)
      return;
   const void *pixels = ios.plane_count(t->ios) > 0 ? ios.plane_base(t->ios, t->ios_plane)
                                                    : ios.base(t->ios);
   if (pixels) {
      struct gl_pixelstore_attrib saved = glctx->Unpack;
      GLenum error = glctx->ErrorValue;
      glctx->Unpack = t->unpack;
      CALL_TexSubImage2D(GET_DISPATCH(), (t->target, 0, 0, 0, t->width, t->height, t->format,
                                          t->type, pixels));
      glctx->Unpack = saved;
      glctx->ErrorValue = error;       /* the program never sees this upload */
      t->ios_seed = seed;
      *last = seed;
      static unsigned copies;
      extern FILE *ripple_gld_dbg_file(void);
      if (ripple_gld_dbg_file() && (++copies <= 4 || copies % 256 == 0))
         fprintf(ripple_gld_dbg_file(), "RippleGLDriver: IOSurface texture %u copied again "
                 "(%u such copies so far)\n", t->obj->Name, copies);
   }
   ios.unlock(t->ios, 1, NULL);
}

static bool
cs_target(GLenum target)
{
   return target == GL_TEXTURE_2D || target == GL_TEXTURE_RECTANGLE_ARB || target == GL_TEXTURE_3D;
}

void GLAPIENTRY
ripple_cgl_pixel_storei(void *rend, GLenum pname, GLint param)
{
   RIPPLE_CGL_ENTER(rend);
   if (pname == GL_PACK_ROW_BYTES_APPLE || pname == GL_UNPACK_ROW_BYTES_APPLE) {
      struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
      if (ctx && param >= 0)
         *(pname == GL_PACK_ROW_BYTES_APPLE ? &ctx->pack_row_bytes : &ctx->unpack_row_bytes) = param;
      if (client_storage_quiet() || !in_window_server())
         return;
   }
   if (pname == GL_UNPACK_CLIENT_STORAGE_APPLE) {
      struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
      if (ctx)
         ctx->client_storage = param != 0;
      if (client_storage_quiet())
         return;
   }
   CALL_PixelStorei(GET_DISPATCH(), (pname, param));
}

void GLAPIENTRY
ripple_cgl_pixel_storef(void *rend, GLenum pname, GLfloat param)
{
   RIPPLE_CGL_ENTER(rend);
   if (pname == GL_PACK_ROW_BYTES_APPLE || pname == GL_UNPACK_ROW_BYTES_APPLE) {
      ripple_cgl_pixel_storei(rend, pname, (GLint)param);
      return;
   }
   if (pname == GL_UNPACK_CLIENT_STORAGE_APPLE) {
      struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
      if (ctx)
         ctx->client_storage = param != 0.0f;
      if (client_storage_quiet())
         return;
   }
   CALL_PixelStoref(GET_DISPATCH(), (pname, param));
}

static void tex_image2D_body(struct ripple_cgl_context *ctx, struct gl_context *glctx, GLenum target,
                             GLint level, GLenum internalformat, GLsizei width, GLsizei height,
                             GLint border, GLenum format, GLenum type, const GLvoid *pixels);

/* ---- GL_APPLE_ycbcr_422 ------------------------------------------------------------------ *
 * Photo Booth uploads every camera frame as a 4:2:2 YCbCr rectangle texture (format
 * GL_YCBCR_422_APPLE, internal format GL_RGB) without looking for the extension, which every
 * Apple driver has. Mesa doesn't know the format: the upload failed (GL_INVALID_ENUM), the
 * texture stayed empty and the live view black (issue 11). Such uploads are turned into RGBA
 * here, with the BT.601 video-range matrix Mesa uses for its own YCbCr formats.
 * GL_UNSIGNED_SHORT_8_8_APPLE holds luma in the high byte of each 16-bit value, so on this
 * little-endian machine the bytes are Cb Y0 Cr Y1 ('2vuy'); the _REV type holds Y0 Cb Y1 Cr
 * ('yuvs'). `gl-feature-check ycbcr` compares the result with Apple's software renderer. Not
 * covered: a pixel unpack buffer (left to Mesa, which refuses it as before), client storage
 * (the converted copy is uploaded once; later changes to the program's memory are not seen),
 * IOSurface textures in this format. The extension is not added to the extension string: Core
 * Video converts video frames on the GPU itself when it is missing, which is quicker than
 * this conversion on the processor. */
#ifndef GL_YCBCR_422_APPLE
#define GL_YCBCR_422_APPLE 0x85B9
#endif
#ifndef GL_UNSIGNED_SHORT_8_8_APPLE
#define GL_UNSIGNED_SHORT_8_8_APPLE 0x85BA
#define GL_UNSIGNED_SHORT_8_8_REV_APPLE 0x85BB
#endif

static inline uint8_t
ycbcr_clamp(int v)
{
   return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/* `w` x `h` texels of a YCbCr upload as packed RGBA bytes (malloc'd), or NULL when this upload
 * isn't one to convert. */
static uint8_t *
ycbcr_to_rgba(const struct gl_pixelstore_attrib *unpack, int row_bytes, GLsizei w, GLsizei h,
              GLenum type, const GLvoid *pixels)
{
   if (w <= 0 || h <= 0 || !pixels || unpack->BufferObj ||
       (type != GL_UNSIGNED_SHORT_8_8_APPLE && type != GL_UNSIGNED_SHORT_8_8_REV_APPLE))
      return NULL;
   size_t stride;
   if (row_bytes > 0) {
      stride = (size_t)row_bytes;
   } else {
      size_t len = unpack->RowLength > 0 ? (size_t)unpack->RowLength : (size_t)w;
      size_t align = unpack->Alignment > 0 ? (size_t)unpack->Alignment : 1;
      stride = (len * 2 + align - 1) / align * align;
   }
   const uint8_t *src = (const uint8_t *)pixels + (size_t)unpack->SkipRows * stride +
                        (size_t)unpack->SkipPixels * 2;
   uint8_t *out = malloc((size_t)w * h * 4);
   if (!out)
      return NULL;
   bool rev = (type == GL_UNSIGNED_SHORT_8_8_REV_APPLE) != (unpack->SwapBytes != 0);
   for (GLsizei y = 0; y < h; y++) {
      const uint8_t *s = src + (size_t)y * stride;
      uint8_t *d = out + (size_t)y * w * 4;
      for (GLsizei x = 0; x < w; x++, d += 4) {
         const uint8_t *p = s + (size_t)(x & ~1) * 2;   /* the four bytes of the pair */
         bool whole = (x | 1) < w;                      /* an odd width's last pair is half */
         int luma, cb, cr;
         if (!rev) {
            cb = p[0];
            luma = p[1 + (x & 1) * 2];
            cr = whole ? p[2] : 128;
         } else {
            luma = p[(x & 1) * 2];
            cb = p[1];
            cr = whole ? p[3] : 128;
         }
         int c = 298 * (luma - 16) + 128;
         d[0] = ycbcr_clamp((c + 409 * (cr - 128)) >> 8);
         d[1] = ycbcr_clamp((c - 100 * (cb - 128) - 208 * (cr - 128)) >> 8);
         d[2] = ycbcr_clamp((c + 516 * (cb - 128)) >> 8);
         d[3] = 255;
      }
   }
   static bool logged;
   extern FILE *ripple_gld_dbg_file(void);
   if (!logged && ripple_gld_dbg_file()) {
      logged = true;
      fprintf(ripple_gld_dbg_file(), "RippleGLDriver: YCbCr 4:2:2 upload (%s, %dx%d, %zu bytes a "
              "row) turned into RGBA\n", rev ? "Y0 Cb Y1 Cr" : "Cb Y0 Cr Y1", w, h, stride);
   }
   return out;
}

/* glTexImage2D or, with `sub`, glTexSubImage2D of a YCbCr image, converted. False: not such
 * an upload, or one left to Mesa. */
static bool
ycbcr_upload(struct ripple_cgl_context *ctx, struct gl_context *glctx, bool sub, GLenum target,
             GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height,
             GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
   if (format != GL_YCBCR_422_APPLE || !glctx || glctx->Unpack.BufferObj)
      return false;
   uint8_t *rgba = ycbcr_to_rgba(&glctx->Unpack, ctx ? ctx->unpack_row_bytes : 0, width,
                                 height, type, pixels);
   if (!rgba && pixels)
      return false;                     /* a type that isn't 4:2:2: Mesa's error, as before */
   struct gl_pixelstore_attrib saved = glctx->Unpack;
   memset(&glctx->Unpack, 0, sizeof(glctx->Unpack));
   glctx->Unpack.Alignment = 1;
   if (sub) {
      CALL_TexSubImage2D(GET_DISPATCH(), (target, level, x, y, width, height, GL_RGBA,
                                          GL_UNSIGNED_BYTE, rgba));
   } else {
      bool cs = ctx && ctx->client_storage;
      if (ctx)
         ctx->client_storage = false;   /* the copy goes away: nothing to read again */
      tex_image2D_body(ctx, glctx, target, level, internalformat, width, height, border, GL_RGBA,
                       GL_UNSIGNED_BYTE, rgba);
      if (ctx)
         ctx->client_storage = cs;
   }
   glctx->Unpack = saved;
   free(rgba);
   return true;
}

void GLAPIENTRY
ripple_cgl_tex_image2D(void *rend, GLenum target, GLint level, GLenum internalformat,
                       GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type,
                       const GLvoid *pixels)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   GET_CURRENT_CONTEXT(glctx);
   if (ycbcr_upload(ctx, glctx, false, target, level, internalformat, 0, 0, width, height,
                    border, format, type, pixels))
      return;
   struct row_bytes_saved rbs = { false };
   if (ctx && glctx)
      row_bytes_apply(&glctx->Unpack, ctx->unpack_row_bytes, format, type, &rbs);
   /* A 24-bit depth texture is kept in the 32-bit depth format, as Apple's software renderer
    * does. Read back, a 24-bit depth buffer comes from the GPU side with its low 8 bits lost,
    * while the 32-bit format comes back whole. Cinebench R11.5 measures depth precision by
    * reading back, took 16 bits for its scene, and near surfaces fought (its reference check
    * failed; `gl-feature-check depth` shows the read-back). Where the 32-bit format is not
    * there, Mesa falls back to the 24-bit one as before. Debug: RIPPLE_GL_DEPTH24=1 in the
    * environment keeps the 24-bit format, to see what a host's read-back does.
    * A 16-bit depth texture is kept in the 32-bit format too, as Apple's software renderer
    * does: with 16 bits, a depth-peeling pass that draws the same surface again (Cinebench's
    * glass) passed in about half the pixels it should discard (issue 308). */
   static int keep24 = -1;
   if (keep24 < 0) {
      const char *env = getenv("RIPPLE_GL_DEPTH24");
      keep24 = env && atoi(env);
   }
   if ((internalformat == GL_DEPTH_COMPONENT24 || internalformat == GL_DEPTH_COMPONENT16) && !keep24)
      internalformat = GL_DEPTH_COMPONENT32;
   tex_image2D_body(ctx, glctx, target, level, internalformat, width, height, border, format,
                    type, pixels);
   if (glctx)
      row_bytes_restore(&glctx->Unpack, &rbs);
}

static void
tex_image2D_body(struct ripple_cgl_context *ctx, struct gl_context *glctx, GLenum target,
                 GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border,
                 GLenum format, GLenum type, const GLvoid *pixels)
{
   CALL_TexImage2D(GET_DISPATCH(), (target, level, internalformat, width, height, border,
                                    format, type, pixels));
   tex_upload_note(glctx, target, level, width, height, format, type, pixels);
   if (level != 0 || !cs_target(target))
      return;
   if (!glctx)
      return;
   struct gl_texture_object *obj = _mesa_get_current_tex_object(glctx, target);
   if (!obj)
      return;
   simple_mtx_lock(&cs_lock);
   cs_forget(obj);
   /* Made as asked (the refused enum leaves an error pending, so ErrorValue can't tell). */
   const struct gl_texture_image *img = obj->Image[0][0];
   if (ctx && ctx->client_storage && pixels && width > 0 && height > 0 && obj->Name &&
       !glctx->Unpack.BufferObj && img && img->Width == (GLuint)width &&
       img->Height == (GLuint)height) {
      struct cs_tex *t = cs_find(NULL);
      if (!t && cs_used < CS_MAX)
         t = &cs_texs[cs_used++];
      if (t) {
         t->obj = obj;
         t->shared = glctx->Shared;
         t->target = target;
         t->format = format;
         t->type = type;
         t->width = width;
         t->height = height;
         t->depth = 0;
         t->pixels = pixels;
         t->unpack = glctx->Unpack;
         t->unpack.BufferObj = NULL;
         t->gen = cs_gen;
         t->explicit_update = false;
      }
   }
   simple_mtx_unlock(&cs_lock);
}

/* 3D textures made with client storage: Core Animation's colour table for video is one, and it
 * can fill the memory after glTexImage3D (Real Racing 2's intro drew black: every lookup gave
 * 0; audit 2026-11-11). Level 0 with plain unpack state only. */
void GLAPIENTRY
ripple_cgl_tex_image3D(void *rend, GLenum target, GLint level, GLenum internalformat,
                       GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format,
                       GLenum type, const GLvoid *pixels)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   CALL_TexImage3D(GET_DISPATCH(), (target, level, internalformat, width, height, depth, border,
                                    format, type, pixels));
   GET_CURRENT_CONTEXT(glctx);
   if (level != 0 || target != GL_TEXTURE_3D || !glctx)
      return;
   struct gl_texture_object *obj = _mesa_get_current_tex_object(glctx, target);
   if (!obj)
      return;
   const struct gl_pixelstore_attrib *u = &glctx->Unpack;
   bool plain = !u->BufferObj && !u->SkipPixels && !u->SkipRows && !u->SkipImages &&
                (!u->RowLength || u->RowLength == width) &&
                (!u->ImageHeight || u->ImageHeight == height) && !u->SwapBytes && !u->LsbFirst;
   simple_mtx_lock(&cs_lock);
   cs_forget(obj);
   const struct gl_texture_image *img = obj->Image[0][0];
   if (ctx && ctx->client_storage && pixels && plain && width > 0 && height > 0 && depth > 0 &&
       obj->Name && img && img->Width == (GLuint)width && img->Height == (GLuint)height &&
       img->Depth == (GLuint)depth) {
      struct cs_tex *t = cs_find(NULL);
      if (!t && cs_used < CS_MAX)
         t = &cs_texs[cs_used++];
      if (t) {
         t->obj = obj;
         t->shared = glctx->Shared;
         t->target = target;
         t->format = format;
         t->type = type;
         t->width = width;
         t->height = height;
         t->depth = depth;
         t->pixels = pixels;
         t->unpack = *u;
         t->unpack.BufferObj = NULL;
         t->gen = cs_gen;
         t->explicit_update = false;
         static unsigned logged;
         extern FILE *ripple_gld_dbg_file(void);
         if (logged++ < 8 && ripple_gld_dbg_file())
            fprintf(ripple_gld_dbg_file(), "RippleGLDriver: client storage 3D texture %u: %dx%dx%d, "
                    "read again from %p each frame\n", obj->Name, width, height, depth, pixels);
      }
   }
   simple_mtx_unlock(&cs_lock);
}

void GLAPIENTRY
ripple_cgl_tex_sub_image3D(void *rend, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                           GLint zoffset, GLsizei width, GLsizei height, GLsizei depth,
                           GLenum format, GLenum type, const GLvoid *pixels)
{
   RIPPLE_CGL_ENTER(rend);
   if (cs_used && target == GL_TEXTURE_3D) {
      GET_CURRENT_CONTEXT(glctx);
      struct gl_texture_object *obj = _mesa_get_current_tex_object(glctx, target);
      simple_mtx_lock(&cs_lock);
      struct cs_tex *t = obj ? cs_find(obj) : NULL;
      if (t)
         t->explicit_update = true;       /* the program updates it itself */
      simple_mtx_unlock(&cs_lock);
   }
   CALL_TexSubImage3D(GET_DISPATCH(), (target, level, xoffset, yoffset, zoffset, width, height,
                                       depth, format, type, pixels));
}

void GLAPIENTRY
ripple_cgl_tex_sub_image2D(void *rend, GLenum target, GLint level, GLint xoffset,
                           GLint yoffset, GLsizei width, GLsizei height, GLenum format,
                           GLenum type, const GLvoid *pixels)
{
   RIPPLE_CGL_ENTER(rend);
   if (cs_used && cs_target(target)) {
      GET_CURRENT_CONTEXT(glctx);
      struct gl_texture_object *obj = _mesa_get_current_tex_object(glctx, target);
      simple_mtx_lock(&cs_lock);
      struct cs_tex *t = obj ? cs_find(obj) : NULL;
      if (t)
         t->explicit_update = true;
      simple_mtx_unlock(&cs_lock);
   }
   struct ripple_cgl_context *rctx = ripple_cgl_context_for(rend);
   GET_CURRENT_CONTEXT(gl);
   if (ycbcr_upload(rctx, gl, true, target, level, 0, xoffset, yoffset, width, height, 0, format,
                    type, pixels))
      return;
   struct row_bytes_saved rbs = { false };
   if (rctx && gl)
      row_bytes_apply(&gl->Unpack, rctx->unpack_row_bytes, format, type, &rbs);
   CALL_TexSubImage2D(GET_DISPATCH(), (target, level, xoffset, yoffset, width, height, format,
                                       type, pixels));
   if (gl)
      row_bytes_restore(&gl->Unpack, &rbs);
}

void GLAPIENTRY
ripple_cgl_bind_texture(void *rend, GLenum target, GLuint texture)
{
   RIPPLE_CGL_ENTER(rend);
   CALL_BindTexture(GET_DISPATCH(), (target, texture));
   if (!cs_used || !texture || !cs_target(target))
      return;
   /* From here on the context is looked at, and the bind has to have happened: with the
    * second GL thread on, wait for it (a process without such textures never comes here). */
   RIPPLE_CGL_DIRECT_BEGIN();
   GET_CURRENT_CONTEXT(glctx);
   struct gl_texture_object *obj = _mesa_get_current_tex_object(glctx, target);
   simple_mtx_lock(&cs_lock);
   struct cs_tex *t = obj ? cs_find(obj) : NULL;
   if (t && t->ios) {
      if (!t->explicit_update)
         ios_refresh(glctx, t);
   } else if (t && !t->explicit_update && t->gen != cs_gen && !glctx->Unpack.BufferObj) {
      t->gen = cs_gen;
      if (!cs_refresh(glctx, t))
         cs_forget(obj);
   }
   simple_mtx_unlock(&cs_lock);
   RIPPLE_CGL_DIRECT_END();
}

void GLAPIENTRY
ripple_cgl_delete_textures(void *rend, GLsizei n, const GLuint *textures)
{
   RIPPLE_CGL_ENTER(rend);
   if (cs_used && n > 0 && textures) {
      RIPPLE_CGL_DIRECT_BEGIN();        /* the names are looked up in the context */
      GET_CURRENT_CONTEXT(glctx);
      simple_mtx_lock(&cs_lock);
      for (GLsizei i = 0; i < n; i++)
         if (textures[i])
            cs_forget(_mesa_lookup_texture(glctx, textures[i]));
      simple_mtx_unlock(&cs_lock);
      RIPPLE_CGL_DIRECT_END();
   }
   CALL_DeleteTextures(GET_DISPATCH(), (n, textures));
}

/* A context is about to be destroyed: when it is the last of its share group, the group's
 * textures go with it, deleted or not, and so must what is remembered about them (a later
 * texture at the same address would be taken for the old one). */
void
ripple_cgl_client_storage_context_gone(struct gl_context *glctx)
{
   if (!glctx || !glctx->Shared || glctx->Shared->RefCount > 1)
      return;
   simple_mtx_lock(&cs_lock);
   for (unsigned i = cs_used; i-- > 0;)
      if (cs_texs[i].obj && cs_texs[i].shared == glctx->Shared)
         cs_forget(cs_texs[i].obj);
   simple_mtx_unlock(&cs_lock);
}

void
ripple_cgl_client_storage_frame(void)
{
   p_atomic_inc(&cs_gen);              /* a frame ends: client memory is read again */
}

/* glFlush and glFinish: on a single-buffered drawable they also show it (Apple's GL; the
 * display surface WindowServer composites into is one, and its frame ends with glFlush). The
 * context is Mesa's current one, which RIPPLE_CGL_ENTER has just made the caller's (`rend`
 * can be GLEngine's context for one taken over). */
static struct ripple_cgl_context *
entered_context(void)
{
   struct gl_context *gl = _glapi_get_context();

   return gl && gl->st ? gl->st->frontend_context : NULL;
}

void GLAPIENTRY
ripple_cgl_flush(void *rend)
{
   RIPPLE_CGL_ENTER(rend);
   struct ripple_cgl_context *ctx = entered_context();
   ripple_cgl_client_storage_frame();
   if (ctx)
      ctx->present_ok = true;
   CALL_Flush(GET_DISPATCH(), ());
   if (ctx)
      ctx->present_ok = false;
}

void GLAPIENTRY
ripple_cgl_finish(void *rend)
{
   RIPPLE_CGL_ENTER(rend);
   struct ripple_cgl_context *ctx = entered_context();
   if (ctx)
      ctx->present_ok = true;
   CALL_Finish(GET_DISPATCH(), ());
   if (ctx)
      ctx->present_ok = false;
}

/* ---- GL_APPLE_float_pixels -------------------------------------------------------------- *
 * WindowServer marks its compositor floating-point capable only if the extension string has
 * GL_APPLE_float_pixels (docs/re/qe-display-surface.md); its enums are those of
 * ARB_texture_float and ARB_half_float_pixel, which Mesa implements. So the name can be added
 * whenever Mesa has ARB_texture_float. Off by default (M6 work): with it WindowServer moves
 * drawing to Core Image on the GPU and the menu bar came out black (VM 210, 2026-11-10).
 * Opt in with RIPPLE_FLOAT_PIXELS=1, or for WindowServer the file
 * /Library/Logs/RippleGL/float_pixels when it starts. */
#include <unistd.h>
static bool
float_pixels_wanted(void)
{
   static int wanted = -1;
   if (wanted < 0) {
      const char *e = getenv("RIPPLE_FLOAT_PIXELS");
      wanted = (e && *e == '1') || access("/Library/Logs/RippleGL/float_pixels", F_OK) == 0;
   }
   return wanted;
}

/* ---- Extensions a program can use ------------------------------------------------------- *
 * A program on 10.6 reaches GL functions through the OpenGL framework, which exports only the
 * functions of the extensions Apple's own drivers had. Mesa offers many more, and a program
 * that believes the extension string and looks such a function up by name gets NULL: Google
 * Chrome 49's GPU process called glFenceSync, glGenVertexArrays and 30 others that way and
 * crashed at address 0 every time it started, so Chrome drew without the GPU (issue 299). An
 * extension whose functions the program cannot reach is left out of the string; Mesa keeps it
 * (the framework's own code does not use these). Each entry names one function the extension
 * cannot do without. RIPPLE_GL_ALL_EXTENSIONS=1 keeps the whole list, for comparisons. */
static const struct { const char *ext, *fn; } ext_needs[] = {
   { "GL_ARB_sync", "glFenceSync" },
   { "GL_ARB_vertex_array_object", "glGenVertexArrays" },
   { "GL_ARB_map_buffer_range", "glMapBufferRange" },
   { "GL_ARB_texture_storage", "glTexStorage2D" },
   { "GL_EXT_texture_storage", "glTexStorage2DEXT" },
   { "GL_ARB_texture_storage_multisample", "glTexStorage2DMultisample" },
   { "GL_ARB_texture_multisample", "glTexImage2DMultisample" },
   { "GL_ARB_timer_query", "glQueryCounter" },
   { "GL_EXT_timer_query", "glGetQueryObjecti64vEXT" },
   { "GL_ARB_get_program_binary", "glGetProgramBinary" },
   { "GL_ARB_robustness", "glGetGraphicsResetStatusARB" },
   { "GL_KHR_robustness", "glGetGraphicsResetStatus" },
   { "GL_EXT_direct_state_access", "glMatrixLoadfEXT" },
   { "GL_ARB_direct_state_access", "glCreateBuffers" },
   { "GL_ARB_blend_func_extended", "glBindFragDataLocationIndexed" },
   { "GL_ARB_shader_image_load_store", "glMemoryBarrier" },
   { "GL_EXT_shader_image_load_store", "glMemoryBarrierEXT" },
   { "GL_ARB_program_interface_query", "glGetProgramInterfaceiv" },
   { "GL_KHR_blend_equation_advanced", "glBlendBarrierKHR" },
   { "GL_OES_EGL_image", "glEGLImageTargetTexture2DOES" },
   { "GL_ARB_copy_buffer", "glCopyBufferSubData" },
   { "GL_ARB_instanced_arrays", "glVertexAttribDivisorARB" },
   { "GL_ARB_draw_instanced", "glDrawArraysInstancedARB" },
   { "GL_ARB_sampler_objects", "glGenSamplers" },
   { "GL_KHR_debug", "glDebugMessageCallback" },
   { "GL_ARB_debug_output", "glDebugMessageCallbackARB" },
   { "GL_ARB_invalidate_subdata", "glInvalidateFramebuffer" },
   { "GL_ARB_uniform_buffer_object", "glGetUniformBlockIndex" },
   { "GL_ARB_texture_buffer_object", "glTexBufferARB" },
   { "GL_ARB_separate_shader_objects", "glUseProgramStages" },
   { "GL_ARB_vertex_attrib_binding", "glBindVertexBuffer" },
   { "GL_ARB_ES2_compatibility", "glReleaseShaderCompiler" },
   { "GL_ARB_clear_buffer_object", "glClearBufferData" },
   { "GL_ARB_clear_texture", "glClearTexImage" },
   { "GL_ARB_buffer_storage", "glBufferStorage" },
   { "GL_ARB_copy_image", "glCopyImageSubData" },
   { "GL_ARB_draw_indirect", "glDrawArraysIndirect" },
   { "GL_ARB_multi_draw_indirect", "glMultiDrawArraysIndirect" },
   { "GL_ARB_transform_feedback2", "glBindTransformFeedback" },
   { "GL_ARB_transform_feedback3", "glDrawTransformFeedbackStream" },
   { "GL_EXT_transform_feedback", "glBeginTransformFeedbackEXT" },
   { "GL_ARB_viewport_array", "glViewportArrayv" },
   { "GL_ARB_base_instance", "glDrawArraysInstancedBaseInstance" },
   { "GL_ARB_draw_elements_base_vertex", "glDrawElementsBaseVertex" },
   { "GL_ARB_provoking_vertex", "glProvokingVertex" },
   { "GL_EXT_provoking_vertex", "glProvokingVertexEXT" },
   { "GL_ARB_color_buffer_float", "glClampColorARB" },
   { "GL_EXT_draw_buffers2", "glColorMaskIndexedEXT" },
   { "GL_ARB_draw_buffers_blend", "glBlendFunciARB" },
   { "GL_ARB_sample_shading", "glMinSampleShadingARB" },
   { "GL_ARB_texture_view", "glTextureView" },
   { "GL_ARB_internalformat_query", "glGetInternalformativ" },
   { "GL_ARB_framebuffer_no_attachments", "glFramebufferParameteri" },
   { "GL_ARB_multi_bind", "glBindBuffersBase" },
   { "GL_ARB_polygon_offset_clamp", "glPolygonOffsetClamp" },
   { "GL_EXT_polygon_offset_clamp", "glPolygonOffsetClampEXT" },
   { "GL_ARB_clip_control", "glClipControl" },
   { "GL_ARB_texture_barrier", "glTextureBarrier" },
   { "GL_NV_texture_barrier", "glTextureBarrierNV" },
   { "GL_ARB_tessellation_shader", "glPatchParameteri" },
   { "GL_ARB_compute_shader", "glDispatchCompute" },
   { "GL_ARB_shader_atomic_counters", "glGetActiveAtomicCounterBufferiv" },
   { "GL_ARB_get_texture_sub_image", "glGetTextureSubImage" },
   { "GL_ARB_indirect_parameters", "glMultiDrawArraysIndirectCountARB" },
   { "GL_EXT_gpu_shader4", "glBindFragDataLocationEXT" },
   { "GL_ARB_gpu_shader_fp64", "glUniform1d" },
   { "GL_ARB_shader_subroutine", "glGetSubroutineIndex" },
   { "GL_EXT_framebuffer_blit", "glBlitFramebufferEXT" },
   { "GL_EXT_framebuffer_multisample", "glRenderbufferStorageMultisampleEXT" },
   { "GL_ARB_framebuffer_object", "glGenerateMipmap" },
   { "GL_EXT_texture_integer", "glClearColorIiEXT" },
   { "GL_EXT_draw_instanced", "glDrawArraysInstancedEXT" },
   { "GL_ARB_occlusion_query", "glGenQueriesARB" },
   { "GL_ARB_vertex_buffer_object", "glBindBufferARB" },
};

/* `mesa` without the extensions this program cannot reach, into `out` (as long as `mesa`). */
static void
reachable_extensions(const char *mesa, char *out)
{
   static int all = -1;
   if (all < 0) {
      const char *e = getenv("RIPPLE_GL_ALL_EXTENSIONS");
      all = e && *e == '1';
   }
   /* Looked up in the OpenGL framework, as programs do (our own bundle's symbols are no help). */
   static void *gl;
   if (!gl)
      gl = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_NOLOAD);
   out[0] = 0;
   unsigned hidden = 0;
   char names[512] = "";
   for (const char *p = mesa; *p;) {
      while (*p == ' ')
         p++;
      size_t n = strcspn(p, " ");
      if (!n)
         break;
      bool keep = true;
      for (unsigned i = 0; !all && keep && i < sizeof(ext_needs) / sizeof(ext_needs[0]); i++)
         if (strlen(ext_needs[i].ext) == n && !strncmp(p, ext_needs[i].ext, n) &&
             gl && !dlsym(gl, ext_needs[i].fn)) {
            keep = false;
            hidden++;
            if (strlen(names) + n + 2 < sizeof(names)) {
               strcat(names, " ");
               strncat(names, p, n);
            }
         }
      if (keep) {
         if (out[0])
            strcat(out, " ");
         strncat(out, p, n);
      }
      p += n;
   }
   extern FILE *ripple_gld_dbg_file(void);
   static bool logged;
   if (!logged && ripple_gld_dbg_file()) {
      logged = true;
      /* The length matters too: games of the time copy the list into a fixed-size buffer. */
      fprintf(ripple_gld_dbg_file(), "RippleGLDriver: extension list %zu characters; %u left out "
              "(no entry point in this program):%s\n", strlen(out), hidden, names);
   }
}

const GLubyte *GLAPIENTRY
ripple_cgl_get_string(void *rend, GLenum name)
{
   /* Mesa keeps a string per context: one copy per string, kept for the process's life (a
    * caller may hold on to it). */
   static simple_mtx_t lock = SIMPLE_MTX_INITIALIZER;
   static struct { const GLubyte *mesa; char *ext; } cache[16];

   RIPPLE_CGL_ENTER(rend);
   const GLubyte *s = CALL_GetString(GET_DISPATCH(), (name));
   if (name == GL_RENDERER && s) {
      /* Apple style, "<GPU> OpenGL Engine", from the host GPU's name in Mesa's string ("virgl
       * (Mesa Intel(R) UHD Graphics 630 (CFL GT2))" gives "Intel UHD Graphics 630 OpenGL
       * Engine"). Core Image picks its GPU tier by such names ("Intel ", "ATI Radeon HD",
       * "NVIDIA GeForce GT ", ...) and renders on the CPU for names it doesn't know, where it
       * can't read WindowServer's textures (the menu bar's tint and the Dashboard ripple).
       * Override: RIPPLE_GL_RENDERER or the file /Library/Logs/RippleGL/renderer. */
      static char renderer[128];
      static int renderer_read;
      simple_mtx_lock(&lock);
      if (!renderer_read) {
         renderer_read = 1;
         const char *env = getenv("RIPPLE_GL_RENDERER");
         FILE *f = env ? NULL : fopen("/Library/Logs/RippleGL/renderer", "r");
         if (env)
            snprintf(renderer, sizeof(renderer), "%s", env);
         else if (f && fgets(renderer, sizeof(renderer), f))
            renderer[strcspn(renderer, "\n")] = 0;
         if (f)
            fclose(f);
         if (!renderer[0]) {
            const char *p = (const char *)s;
            char gpu[96];
            size_t n = 0;
            if (!strncmp(p, "virgl (", 7))
               p += 7;
            /* A Windows host through WSL2: Mesa's Direct3D 12 driver names itself "D3D12
             * (<adapter>)"; the adapter is the GPU (#19: "D3D12 OpenGL Engine" sent Core
             * Image to the CPU). */
            if (!strncmp(p, "D3D12 (", 7))
               p += 7;
            if (!strncmp(p, "Mesa ", 5))
               p += 5;
            for (; *p && *p != ')' && n < sizeof(gpu) - 1; p++) {
               if (!strncmp(p, "(R)", 3) || !strncmp(p, "(TM)", 4)) {
                  p = strchr(p, ')');
                  continue;
               }
               if (*p == '(')
                  break;                    /* " (CFL GT2)": the code name */
               gpu[n++] = *p;
            }
            while (n && gpu[n - 1] == ' ')
               n--;
            gpu[n] = 0;
            /* A host that doesn't name its GPU (UTM's virglrenderer on ANGLE: plain "virgl")
             * would leave Core Image on the CPU, with an opaque menu bar. Give it the tier the
             * driver is tested with (#18: menu bar translucent in UTM with this name). */
            if (!strcmp(gpu, "virgl"))
               n = (size_t)snprintf(gpu, sizeof(gpu), "Intel virgl");
            if (n)
               snprintf(renderer, sizeof(renderer), "%s OpenGL Engine", gpu);
         }
      }
      simple_mtx_unlock(&lock);
      if (renderer[0])
         return (const GLubyte *)renderer;
      return s;
   }
   if (name != GL_EXTENSIONS || !s)
      return s;
   /* What is added: GL_APPLE_client_storage (emulated, see "Client storage" above) and
    * GL_APPLE_texture_range (accepted, no effect), which Core Image requires before it uses the
    * GPU; GL_APPLE_float_pixels (opt-in, above); and for experiments the names in
    * RIPPLE_GL_EXTENSIONS or the file /Library/Logs/RippleGL/extensions (read once). */
   static char extra[512];
   static int extra_read;
   simple_mtx_lock(&lock);
   if (!extra_read) {
      extra_read = 1;
      GET_CURRENT_CONTEXT(glctx);
      if (!strstr((const char *)s, "GL_APPLE_client_storage"))
         strcat(extra, " GL_APPLE_client_storage");
      if (!strstr((const char *)s, "GL_APPLE_texture_range"))
         strcat(extra, " GL_APPLE_texture_range");
      if (float_pixels_wanted() && glctx->Extensions.ARB_texture_float)
         strcat(extra, " GL_APPLE_float_pixels");
      const char *env = getenv("RIPPLE_GL_EXTENSIONS");
      char file[256] = "";
      FILE *f = env ? NULL : fopen("/Library/Logs/RippleGL/extensions", "r");
      if (f) {
         size_t n = fread(file, 1, sizeof(file) - 1, f);
         file[n] = 0;
         fclose(f);
      }
      const char *more = env ? env : file;
      for (const char *p = more; *p;) {
         while (*p == ' ' || *p == '\n' || *p == '\t')
            p++;
         size_t n = strcspn(p, " \n\t");
         if (n && strlen(extra) + n + 2 < sizeof(extra)) {
            strcat(extra, " ");
            strncat(extra, p, n);
         }
         p += n;
      }
   }
   const GLubyte *r = s;
   for (unsigned i = 0; i < 16; i++) {
      if (cache[i].mesa == s) {
         r = (const GLubyte *)cache[i].ext;
         break;
      }
      if (!cache[i].mesa) {
         size_t n = strlen((const char *)s), m = strlen(extra);
         char *e = malloc(n + m + 1);
         if (e) {
            reachable_extensions((const char *)s, e);
            strcat(e, extra);
            cache[i].mesa = s;
            cache[i].ext = e;
            r = (const GLubyte *)e;
         }
         break;
      }
   }
   simple_mtx_unlock(&lock);
   return r;
}

/* ---- Program limits ---------------------------------------------------------------------- *
 * Core Image reads the same limits for vertex and fragment programs before it uses the GPU,
 * including the ALU/TEX/indirection ones ARB_fragment_program defines only for fragment
 * programs. Apple's GL answers them for vertex programs; Mesa raises GL_INVALID_ENUM, and Core
 * Image then renders on the CPU (where it can't read WindowServer's textures: the menu bar's
 * tint came out plain white, VM 210 2026-11-11). Vertex programs get the instruction limit
 * as their ALU limit and no texture instructions. */
void GLAPIENTRY
ripple_cgl_get_programiv(void *rend, GLenum target, GLenum pname, GLint *params)
{
   RIPPLE_CGL_ENTER(rend);
   if (target == GL_VERTEX_PROGRAM_ARB && params &&
       pname >= GL_MAX_PROGRAM_ALU_INSTRUCTIONS_ARB &&
       pname <= GL_MAX_PROGRAM_NATIVE_TEX_INDIRECTIONS_ARB) {
      if (pname == GL_MAX_PROGRAM_ALU_INSTRUCTIONS_ARB)
         CALL_GetProgramivARB(GET_DISPATCH(), (target, GL_MAX_PROGRAM_INSTRUCTIONS_ARB, params));
      else if (pname == GL_MAX_PROGRAM_NATIVE_ALU_INSTRUCTIONS_ARB)
         CALL_GetProgramivARB(GET_DISPATCH(),
                              (target, GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB, params));
      else
         *params = 0;
   } else {
      CALL_GetProgramivARB(GET_DISPATCH(), (target, pname, params));
   }
   /* Mesa says "unlimited" (INT_MAX) for the native instruction limits; Apple's drivers give
    * real numbers, and Core Image's arithmetic on INT_MAX goes wrong. */
   bool limit = (pname >= GL_MAX_PROGRAM_ALU_INSTRUCTIONS_ARB &&
                 pname <= GL_MAX_PROGRAM_NATIVE_TEX_INDIRECTIONS_ARB) ||
                (pname >= GL_MAX_PROGRAM_INSTRUCTIONS_ARB && pname <= GL_MAX_PROGRAM_ENV_PARAMETERS_ARB);
   if (params && limit && *params > 65535)
      *params = 16384;
}

/* ---- glPushAttrib / glPopAttrib and the window offset ------------------------------------ *
 * Mesa restores the viewport and scissor on glPopAttrib, but the program's own values (lv,
 * ls) that the window offset is applied to are kept here: WindowServer blurs a menu's
 * background through a framebuffer object between glPushAttrib(GL_VIEWPORT_BIT) and
 * glPopAttrib, and with the stale viewport the menu was drawn squeezed and misplaced when it
 * went back to the screen (VM 210, 2026-11-11). So the values are saved and restored here too,
 * and re-applied for the framebuffer bound after the pop. */

/* glPushClientAttrib / glPopClientAttrib: the pixel store state the frontend keeps itself
 * (client storage, row bytes) is saved and restored with Mesa's. Left as set, a program that
 * pushes, sets row bytes for one upload and pops had every later upload read with that row
 * length (audit 2026-11-11). */
void GLAPIENTRY
ripple_cgl_push_client_attrib(void *rend, GLbitfield mask)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   CALL_PushClientAttrib(GET_DISPATCH(), (mask));
   if (!ctx)
      return;
   if (ctx->client_attrib_depth < RIPPLE_CGL_CLIENT_ATTRIB_DEPTH) {
      unsigned i = ctx->client_attrib_depth;
      ctx->client_attrib[i].mask = mask;
      ctx->client_attrib[i].client_storage = ctx->client_storage;
      ctx->client_attrib[i].pack_row_bytes = ctx->pack_row_bytes;
      ctx->client_attrib[i].unpack_row_bytes = ctx->unpack_row_bytes;
   }
   ctx->client_attrib_depth++;
}

void GLAPIENTRY
ripple_cgl_pop_client_attrib(void *rend)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   CALL_PopClientAttrib(GET_DISPATCH(), ());
   if (!ctx || !ctx->client_attrib_depth)
      return;
   ctx->client_attrib_depth--;
   if (ctx->client_attrib_depth >= RIPPLE_CGL_CLIENT_ATTRIB_DEPTH)
      return;
   unsigned i = ctx->client_attrib_depth;
   if (ctx->client_attrib[i].mask & GL_CLIENT_PIXEL_STORE_BIT) {
      ctx->client_storage = ctx->client_attrib[i].client_storage;
      ctx->pack_row_bytes = ctx->client_attrib[i].pack_row_bytes;
      ctx->unpack_row_bytes = ctx->client_attrib[i].unpack_row_bytes;
   }
}

void GLAPIENTRY
ripple_cgl_push_attrib(void *rend, GLbitfield mask)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   CALL_PushAttrib(GET_DISPATCH(), (mask));
   if (!ctx)
      return;
   if (ctx->attrib_depth < RIPPLE_CGL_ATTRIB_DEPTH) {
      ctx->attrib[ctx->attrib_depth].mask = mask;
      memcpy(ctx->attrib[ctx->attrib_depth].lv, ctx->lv, sizeof(ctx->lv));
      memcpy(ctx->attrib[ctx->attrib_depth].ls, ctx->ls, sizeof(ctx->ls));
      ctx->attrib[ctx->attrib_depth].lv_set = ctx->lv_set;
      ctx->attrib[ctx->attrib_depth].ls_set = ctx->ls_set;
   }
   ctx->attrib_depth++;
}

void GLAPIENTRY
ripple_cgl_pop_attrib(void *rend)
{
   struct ripple_cgl_context *ctx = ripple_cgl_context_for(rend);
   RIPPLE_CGL_ENTER(rend);
   CALL_PopAttrib(GET_DISPATCH(), ());
   if (!ctx || !ctx->attrib_depth)
      return;
   ctx->attrib_depth--;
   if (ctx->attrib_depth >= RIPPLE_CGL_ATTRIB_DEPTH)
      return;
   GLbitfield mask = ctx->attrib[ctx->attrib_depth].mask;
   bool restored = false;
   if (mask & GL_VIEWPORT_BIT) {
      memcpy(ctx->lv, ctx->attrib[ctx->attrib_depth].lv, sizeof(ctx->lv));
      ctx->lv_set = ctx->attrib[ctx->attrib_depth].lv_set;
      restored = true;
   }
   if (mask & GL_SCISSOR_BIT) {
      memcpy(ctx->ls, ctx->attrib[ctx->attrib_depth].ls, sizeof(ctx->ls));
      ctx->ls_set = ctx->attrib[ctx->attrib_depth].ls_set;
      restored = true;
   }
   /* Mesa put back whatever it had then (shifted or not, for the framebuffer bound at the
    * push); put the program's values in again for the framebuffer bound now. */
   if (restored && has_offset(ctx)) {
      RIPPLE_CGL_DIRECT_BEGIN();        /* after the pop itself, and looking at the context */
      apply_viewport_scissor(ctx, offset_ctx(rend, false) != NULL);
      RIPPLE_CGL_DIRECT_END();
   }
}

/* GL_APPLE_object_purgeable. Quartz Composer marks its cached image textures purgeable and
 * asks for them back (M6, 2026-11-11); Mesa has no implementation, so each call raised
 * GL_INVALID_OPERATION. The data is never discarded here: an object made purgeable reports the
 * state asked for, and comes back retained. */
GLenum GLAPIENTRY
ripple_cgl_object_purgeable(void *rend, GLenum objectType, GLuint name, GLenum option)
{
   return option == GL_RELEASED_APPLE ? GL_RELEASED_APPLE : GL_VOLATILE_APPLE;
}

GLenum GLAPIENTRY
ripple_cgl_object_unpurgeable(void *rend, GLenum objectType, GLuint name, GLenum option)
{
   return GL_RETAINED_APPLE;
}

/* GL_APPLE_texture_range: where the program would like a range of texture memory kept (the
 * extension string offers it, as Core Image asks for it). Only a hint, with nothing to do here:
 * accepted, no effect. It reached the unsupported-call stub, and with the development checks
 * every WindowServer, Safari and Chrome process reported a skip for it (2026-11-27). */
void GLAPIENTRY
ripple_cgl_texture_range(void *rend, GLenum target, GLsizei length, const GLvoid *pointer)
{
}

void GLAPIENTRY
ripple_cgl_get_object_parameteriv(void *rend, GLenum objectType, GLuint name, GLenum pname,
                                  GLint *params)
{
   if (params && pname == GL_PURGEABLE_APPLE)
      *params = GL_FALSE;
}

/* Shader compile and program link failures, with Mesa's info log, in the debug log (once per
 * object name; M6: a game's draws failed with GL_INVALID_OPERATION and nothing said why). */
static void
log_glsl_failure(const char *what, GLuint name, bool program)
{
   extern FILE *ripple_gld_dbg_file(void);
   FILE *f = ripple_gld_dbg_file();
   if (!f)
      return;
   GLint ok = GL_TRUE;
   if (program)
      CALL_GetProgramiv(GET_DISPATCH(), (name, GL_LINK_STATUS, &ok));
   else
      CALL_GetShaderiv(GET_DISPATCH(), (name, GL_COMPILE_STATUS, &ok));
   if (ok)
      return;
   static unsigned logged;
   if (logged++ >= 40)
      return;
   char buf[2048];
   GLsizei len = 0;
   buf[0] = 0;
   if (program)
      CALL_GetProgramInfoLog(GET_DISPATCH(), (name, sizeof(buf) - 1, &len, buf));
   else
      CALL_GetShaderInfoLog(GET_DISPATCH(), (name, sizeof(buf) - 1, &len, buf));
   buf[len > 0 && len < (GLsizei)sizeof(buf) ? len : 0] = 0;
   fprintf(f, "RippleGLDriver: %s %u failed: %s\n", what, name, buf);
}

/* /Library/Logs/RippleGL/shadersub (debug switch, read at every glShaderSource): pairs of lines,
 * a text to find in each GLSL shader a program hands over and the text to put in its place
 * (an empty second line takes the text out). To remove or change one term of a program's
 * shaders and see what that does to its picture (Cinebench's glass, issue 154). */
static char *
shader_replace_all(char *text, const char *find, const char *with)
{
   size_t flen = strlen(find), wlen = strlen(with), hits = 0;
   for (const char *p = strstr(text, find); p; p = strstr(p + flen, find))
      hits++;
   if (!hits)
      return text;
   char *out = malloc(strlen(text) + hits * wlen + 1), *o = out;
   if (!out)
      return text;
   const char *s = text;
   for (const char *p = strstr(s, find); p; p = strstr(s, find)) {
      memcpy(o, s, (size_t)(p - s));
      o += p - s;
      memcpy(o, with, wlen);
      o += wlen;
      s = p + flen;
   }
   strcpy(o, s);
   free(text);
   return out;
}

void GLAPIENTRY
ripple_cgl_shader_source(void *rend, GLhandleARB shader, GLsizei count,
                         const GLcharARB **string, const GLint *length)
{
   RIPPLE_CGL_ENTER(rend);
   FILE *f = count > 0 && string ? fopen("/Library/Logs/RippleGL/shadersub", "r") : NULL;
   char *text = NULL;
   if (f) {
      static char lines[16][512];
      unsigned n = 0;
      while (n < 16 && fgets(lines[n], sizeof(lines[n]), f)) {
         lines[n][strcspn(lines[n], "\r\n")] = 0;
         n++;
      }
      fclose(f);
      size_t total = 0;
      for (GLsizei i = 0; i < count; i++)
         total += !string[i] ? 0 : length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
      text = malloc(total + 1);
      if (text) {
         char *o = text;
         for (GLsizei i = 0; i < count; i++) {
            size_t len = !string[i] ? 0 :
                         length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
            memcpy(o, string[i], len);
            o += len;
         }
         *o = 0;
         for (unsigned p = 0; p < n; p += 2)
            if (lines[p][0])
               text = shader_replace_all(text, lines[p], p + 1 < n ? lines[p + 1] : "");
      }
   }
   if (text) {
      const GLcharARB *one = text;
      CALL_ShaderSource(GET_DISPATCH(), ((GLuint)(uintptr_t)shader, 1, &one, NULL));
      free(text);
   } else {
      CALL_ShaderSource(GET_DISPATCH(), ((GLuint)(uintptr_t)shader, count, string, length));
   }
}

void GLAPIENTRY
ripple_cgl_compile_shader(void *rend, GLhandleARB shader)
{
   RIPPLE_CGL_ENTER(rend);
   CALL_CompileShader(GET_DISPATCH(), ((GLuint)(uintptr_t)shader));
   log_glsl_failure("compile of shader", (GLuint)(uintptr_t)shader, false);
}

void GLAPIENTRY
ripple_cgl_link_program(void *rend, GLhandleARB program)
{
   RIPPLE_CGL_ENTER(rend);
   CALL_LinkProgram(GET_DISPATCH(), ((GLuint)(uintptr_t)program));
   log_glsl_failure("link of program", (GLuint)(uintptr_t)program, true);
}

/* ARB programs. Apple's parser takes "ALIAS name = fragment.texcoord[5];", an alias of a
 * binding; the ARB specs (and Mesa) only alias a declared name, so Mesa refused the program
 * and every draw with it failed (Core Animation's YUV video programs, Real Racing 2's intro,
 * M6). Such an ALIAS is the same as ATTRIB (fragment.*, vertex.*), PARAM (program.*, state.*,
 * a constant {...}) or OUTPUT (result.*, as Halo's vertex programs alias their outputs):
 * rewritten to that before Mesa parses the text. NULL if nothing changed. */
static bool
arb_word_at(const char *s, GLsizei len, GLsizei i, const char *word)
{
   size_t n = strlen(word);
   return i + (GLsizei)n <= len && !memcmp(s + i, word, n);
}

static char *
arb_fix_alias(const char *s, GLsizei len, GLsizei *out_len)
{
   char *out = NULL;
   GLsizei o = 0;
   bool start = true;                   /* at the start of a statement */
   for (GLsizei i = 0; i < len; i++) {
      if (start && arb_word_at(s, len, i, "ALIAS") && i + 5 < len &&
          (s[i + 5] == ' ' || s[i + 5] == '\t')) {
         GLsizei j = i + 5;
         while (j < len && s[j] != '=' && s[j] != ';')
            j++;
         if (j < len && s[j] == '=') {
            j++;
            while (j < len && (s[j] == ' ' || s[j] == '\t'))
               j++;
            const char *with = NULL;
            if (arb_word_at(s, len, j, "fragment.") || arb_word_at(s, len, j, "vertex."))
               with = "ATTRIB";
            else if (arb_word_at(s, len, j, "program.") || arb_word_at(s, len, j, "state.") ||
                     arb_word_at(s, len, j, "{"))
               with = "PARAM";
            else if (arb_word_at(s, len, j, "result."))
               with = "OUTPUT";
            if (with) {
               if (!out) {
                  out = malloc((size_t)len * 2 + 16);
                  if (!out)
                     return NULL;
                  memcpy(out, s, i);
                  o = i;
               }
               memcpy(out + o, with, strlen(with));
               o += strlen(with);
               i += 4;                  /* past "ALIAS" */
               start = false;
               continue;
            }
         }
      }
      char c = s[i];
      if (out)
         out[o++] = c;
      if (c == ';' || c == '\n')
         start = true;
      else if (c != ' ' && c != '\t' && c != '\r')
         start = false;
   }
   if (out)
      *out_len = o;
   return out;
}

void GLAPIENTRY
ripple_cgl_program_string(void *rend, GLenum target, GLenum format, GLsizei len,
                          const GLvoid *string)
{
   RIPPLE_CGL_ENTER(rend);
   char *fixed = NULL;
   GLsizei fixed_len = len;
   bool alias = false;               /* no memmem on 10.6 */
   for (GLsizei i = 0; string && i + 5 <= len && !alias; i++)
      alias = arb_word_at(string, len, i, "ALIAS");
   if (alias)
      fixed = arb_fix_alias(string, len, &fixed_len);
   CALL_ProgramStringARB(GET_DISPATCH(), (target, format, fixed ? fixed_len : len,
                                          fixed ? fixed : string));
   extern FILE *ripple_gld_dbg_file(void);
   RIPPLE_CGL_DIRECT_BEGIN();           /* the program as the call above has left it */
   GET_CURRENT_CONTEXT(gl);
   /* A program Mesa's parser refused: the program draws without it (Halo quit after one).
    * Counted for the development checks; its text and Mesa's message go to the debug log. The
    * GL error itself stays for the program to read. */
   if (gl && gl->Program.ErrorPos != -1) {
      ripple_gl_skip("ARB program refused", target == GL_FRAGMENT_PROGRAM_ARB ? "fragment" :
                     target == GL_VERTEX_PROGRAM_ARB ? "vertex" : "other");
      if (ripple_gld_dbg_file()) {
         const char *text = fixed ? fixed : (const char *)string;
         GLsizei n = fixed ? fixed_len : len;
         fprintf(ripple_gld_dbg_file(), "RippleGLDriver: ARB program refused at byte %d: %s\n"
                 "  ---- program, %d bytes ----\n%.*s\n  ---- end ----\n", gl->Program.ErrorPos,
                 gl->Program.ErrorString ? gl->Program.ErrorString : "", (int)n,
                 n > 16384 ? 16384 : (int)n, text ? text : "");
      }
   }
   free(fixed);
   if (!ripple_gld_dbg_file()) {
      RIPPLE_CGL_DIRECT_END();
      return;
   }
   /* Debug log: a sampler the program uses without a texture target recorded for its unit
    * (Mesa then indexes CurrentTex[-1] at the next draw; Core Image crashed so, M6). */
   struct gl_program *prog = !gl ? NULL : target == GL_FRAGMENT_PROGRAM_ARB ?
      gl->FragmentProgram.Current : target == GL_VERTEX_PROGRAM_ARB ? gl->VertexProgram.Current : NULL;
   if (prog) {
      GLbitfield used = prog->SamplersUsed;
      while (used) {
         unsigned s = u_bit_scan(&used);
         unsigned unit = prog->SamplerUnits[s];
         if (!prog->TexturesUsed[unit])
            fprintf(ripple_gld_dbg_file(), "RippleGLDriver: program %u (target 0x%x) uses sampler "
                    "%u, unit %u, with no texture target (SamplersUsed 0x%x)\n", prog->Id, target,
                    s, unit, prog->SamplersUsed);
      }
   }
   RIPPLE_CGL_DIRECT_END();
}

/* CGLTexImageIOSurface2D: gliSetInteger(910, {IOSurface ID, target, internal format, width,
 * height, format, type, plane}) (OpenGL 10K549). Core Video hands video frames to GL this way
 * (Real Racing 2's intro: 640x720 BGRA holding 1280x720 2vuy, converted by Core Animation's ARB
 * programs, M6); the call went to GLEngine and the textures stayed empty.
 * On Apple's drivers such a texture is the surface: what is written to the surface later shows
 * in the texture. Core Video counts on that. It keeps a pool of surfaces (16 for a movie),
 * makes one texture for each the first time it is shown, and from then on only decodes into
 * the surfaces and binds the textures. With a single copy here a movie showed its first 16
 * frames over and over. So the surface is copied into the texture now, and the pair is
 * remembered like a client-storage texture: at each later bind the surface's change counter
 * (its seed) says whether to copy again (ios_refresh), until the texture is deleted or given
 * another image. Not covered: a texture left bound from frame to frame and never bound again.
 *
 * A surface tied to textures in two contexts of one process is one GPU image for all of them:
 * Core Animation draws a layer into a surface through a framebuffer object in one context and
 * draws that surface into the window from another. With a copy for each texture, what was
 * drawn into one never reached the other, and Photo Booth's live camera view stayed black
 * (issue 11). So the first texture tied to a surface gets the copy from its memory, the image
 * is remembered (ios_images), and later textures tied to the same surface, size and target
 * share that image as Mesa shares an EGL image; the memory is copied in again only when the
 * surface's seed has moved since the last copy. Surfaces with planes are not shared.
 *
 * The same between processes (issue 298): Safari shows a plug-in's drawing, and Chrome its GPU
 * process's, through surfaces the other process draws into on the GPU, and that drawing never
 * reaches the surface's memory. So a new image is also shared with the kernel under the
 * surface's ID (BUFFER_SHARE, docs/kext-uapi.md), and a process that has no image of a surface
 * yet opens the one another process shared, if target and size fit; only then does it make
 * its own. An opened image is not copied into from memory (the other process's drawing is
 * there); a later change of the memory is, as above. */
#include "main/image.h"
#include "virgl/ripple/ripple_virgl_public.h"
#include "main/teximage.h"
#include "state_tracker/st_cb_eglimage.h"
#include "frontend/api.h"
#include "util/u_inlines.h"

static struct ios_image *
ios_image_find(uint32_t id, uint32_t plane)
{
   for (unsigned i = 0; i < IOS_IMAGES_MAX; i++)
      if (ios_images[i].id == id && ios_images[i].plane == plane && ios_images[i].res)
         return &ios_images[i];
   return NULL;
}

/* The texture bound to `target` becomes `res`, as glEGLImageTargetTexture2DOES does it. */
static bool
ios_image_bind(struct gl_context *gl, struct gl_texture_object *obj, GLenum target, GLenum ifmt,
               struct pipe_resource *res)
{
   if (!obj->Name || obj->Immutable || res->target != gl_target_to_pipe(target))
      return false;
   _mesa_lock_texture(gl, obj);
   struct gl_texture_image *img = _mesa_get_tex_image(gl, obj, target, 0);
   if (img) {
      st_FreeTextureImageBuffer(gl, img);
      struct st_egl_image stimg;
      memset(&stimg, 0, sizeof(stimg));
      stimg.texture = res;              /* the caller holds a reference meanwhile */
      stimg.format = res->format;
      stimg.internalformat = ifmt;
      st_bind_egl_image(gl, obj, img, &stimg, false, true);
      _mesa_dirty_texobj(gl, obj);
      gl->Shared->HasExternallySharedImages = true;
   }
   _mesa_update_fbo_texture(gl, obj, 0, 0);
   _mesa_unlock_texture(gl, obj);
   return img && obj->pt == res;
}

int
ripple_cgl_iosurface_texture(struct ripple_cgl_context *ctx, const uint32_t *v)
{
   if (!ios_api())
      return 10008;                          /* kCGLBadValue */
   uint32_t id = v[0], plane = v[7];
   GLenum target = v[1], ifmt = v[2], format = v[5], type = v[6];
   GLsizei w = (GLsizei)v[3], h = (GLsizei)v[4];
   ripple_iosurface_ref s = ios.lookup(id);
   if (!s)
      return 10008;
   RIPPLE_CGL_ENTER(ctx);
   RIPPLE_CGL_DIRECT_BEGIN();           /* it works on the context itself; END at the return */
   struct gl_context *gl = ctx->glctx;
   bool planar = ios.plane_count(s) > 0;
   int ret = 10008;
   struct gl_pixelstore_attrib unpack;
   memset(&unpack, 0, sizeof(unpack));
   uint32_t seed = ios.seed(s);              /* before the copy: a change during it counts */
   struct gl_texture_object *obj = cs_target(target) && target != GL_TEXTURE_3D
      ? _mesa_get_current_tex_object(gl, target) : NULL;

   /* Already an image in this process: share it. */
   struct pipe_resource *share = NULL;
   uint32_t share_seed = 0;
   if (obj && obj->Name && !planar) {
      simple_mtx_lock(&cs_lock);
      struct ios_image *im = ios_image_find(id, plane);
      if (im && im->target == target && im->width == w && im->height == h) {
         pipe_resource_reference(&share, im->res);
         share_seed = im->seed;
      }
      simple_mtx_unlock(&cs_lock);
   }
   /* Not yet: the image another process shared under the surface's ID, if it fits. */
   bool opened = false;
   if (!share && obj && obj->Name && !planar && !getenv("RIPPLE_GL_NO_IOSURFACE_SHARING")) {
      struct pipe_resource templ;
      memset(&templ, 0, sizeof(templ));
      templ.target = gl_target_to_pipe(target);
      templ.format = PIPE_FORMAT_NONE;           /* the shared image's own */
      templ.width0 = w;
      templ.height0 = h;
      templ.depth0 = 1;
      templ.array_size = 1;
      templ.bind = PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET;
      share = ripple_virgl_resource_open(ctx->st->pipe->screen, id, &templ);
      opened = share != NULL;
      share_seed = seed;                         /* its drawing is on the GPU: no copy now */
   }
   bool shared = share && ios_image_bind(gl, obj, target, ifmt, share);
   pipe_resource_reference(&share, NULL);
   opened = opened && shared;
   bool copy = !shared || seed != share_seed;

   if (copy && ios.lock(s, 1 /* kIOSurfaceLockReadOnly */, NULL) == 0) {
      const void *pixels = planar ? ios.plane_base(s, plane) : ios.base(s);
      size_t rb = planar ? ios.plane_row_bytes(s, plane) : ios.row_bytes(s);
      GLint bpp = _mesa_bytes_per_pixel(format, type);
      if (pixels && bpp > 0 && rb % bpp == 0 && rb / bpp >= (size_t)w) {
         struct gl_pixelstore_attrib saved = gl->Unpack;
         unpack.Alignment = 1;
         unpack.RowLength = rb / bpp;
         gl->Unpack = unpack;
         if (shared)
            CALL_TexSubImage2D(GET_DISPATCH(), (target, 0, 0, 0, w, h, format, type, pixels));
         else
            CALL_TexImage2D(GET_DISPATCH(), (target, 0, ifmt, w, h, 0, format, type, pixels));
         gl->Unpack = saved;
         ret = 0;
      }
      ios.unlock(s, 1, NULL);
   } else if (!copy) {
      ret = 0;
      unpack.Alignment = 1;                  /* for later copies (ios_refresh) */
      GLint bpp = _mesa_bytes_per_pixel(format, type);
      unpack.RowLength = bpp > 0 ? (GLint)(ios.row_bytes(s) / bpp) : 0;
   }
   /* A new image: it must exist on the GPU before another context can share it, and other
    * processes get it under the surface's ID, with the copy from memory sent ahead. */
   bool exported = false;
   if (ret == 0 && !shared && obj && obj->Name && !planar) {
      if (!obj->pt) {
         _mesa_test_texobj_completeness(gl, obj);
         st_finalize_texture(gl, ctx->st->pipe, obj, 0);
      }
      if (obj->pt && obj->pt->target == gl_target_to_pipe(target) &&
          obj->pt->width0 == (unsigned)w && obj->pt->height0 == (unsigned)h &&
          !getenv("RIPPLE_GL_NO_IOSURFACE_SHARING")) {
         exported = ripple_virgl_resource_share(obj->pt, id);
         if (exported)
            ctx->st->pipe->flush(ctx->st->pipe, NULL, 0);
      }
   }

   /* Remember the pair (the reference from the lookup is kept with it). */
   const struct gl_texture_image *img = obj ? obj->Image[0][0] : NULL;
   bool kept = false;
   simple_mtx_lock(&cs_lock);
   if (obj)
      cs_forget(obj);
   if (ret == 0 && obj && obj->Name && img && img->Width == (GLuint)w && img->Height == (GLuint)h) {
      struct cs_tex *t = cs_find(NULL);
      if (!t && cs_used < CS_MAX)
         t = &cs_texs[cs_used++];
      if (t) {
         t->obj = obj;
         t->shared = gl->Shared;
         t->target = target;
         t->format = format;
         t->type = type;
         t->width = w;
         t->height = h;
         t->depth = 0;
         t->pixels = NULL;
         t->unpack = unpack;
         t->gen = cs_gen;
         t->explicit_update = false;
         t->ios = s;
         t->ios_plane = plane;
         t->ios_seed = seed;
         kept = true;
         /* Its GPU image: the shared one, or a new entry for this surface. */
         struct ios_image *im = planar ? NULL : ios_image_find(id, plane);
         if (!planar && !im && obj->pt) {
            for (unsigned i = 0; i < IOS_IMAGES_MAX && !im; i++)
               if (!ios_images[i].res)
                  im = &ios_images[i];
            if (im) {
               im->id = id;
               im->plane = plane;
               im->target = target;
               im->width = w;
               im->height = h;
               im->users = 0;
               pipe_resource_reference(&im->res, obj->pt);
            }
         }
         if (im && im->res == obj->pt) {      /* else another image under this ID: a copy */
            im->users++;
            if (copy)
               im->seed = seed;
            t->image = im;
         }
      }
   }
   simple_mtx_unlock(&cs_lock);
   if (!kept)
      ios.release(s);
   static unsigned logged;
   extern FILE *ripple_gld_dbg_file(void);
   if (ripple_gld_dbg_file() && logged++ < 20)
      fprintf(ripple_gld_dbg_file(), "RippleGLDriver: IOSurface %u texture: target 0x%x format "
              "0x%x/0x%x/0x%x %dx%d plane %u: %s%s%s%s\n", id, target, ifmt, format, type, w, h,
              plane, ret ? "refused" : opened ? "opens another process's image" :
              shared ? "shares the image" : "copied", shared && copy ? ", copied in again" : "",
              exported ? ", shared with other processes" : "", kept ? ", followed from now on" : "");
   if (ret) {
      char detail[48];
      snprintf(detail, sizeof(detail), "target 0x%x format 0x%x/0x%x plane %u", target, format,
               type, plane);
      ripple_gl_skip("IOSurface texture refused", detail);
   }
   RIPPLE_CGL_DIRECT_END();
   return ret;
}
