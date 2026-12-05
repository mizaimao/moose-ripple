/*
 * Frame-time report of the GL bundle (moose-ripple). Debug log only: on when
 * /Library/Logs/RippleGL exists (the process's log is open) and RIPPLE_GL_FRAMETIMES isn't 0.
 *
 * Every 256 swaps of a context it writes to the process's log:
 *   - the spread of frame times (from the end of one swap to the end of the next): shortest, tenth, median, ninetieth and 99th
 *     percentile, longest, and how many frames took over twice the median;
 *   - the spread of the time inside the swap (the wait for the second GL thread, the flush to
 *     the host and the present);
 *   - what the slow frames (over twice the median) did, against the other frames: the time
 *     inside the swap and how much of it went to the second GL thread finishing the frame's
 *     calls, flushes to the host (they wait when the kernel's queue is full), uploads
 *     (texture and buffer data handed over, with their bytes), maps for writing (Mesa's upload
 *     buffers and the like: counted and timed, not sized, since a map covers more than is
 *     written), shader creations, new resources, maps for reading (they wait for the host),
 *     waits for the GPU to finish, waits for the second GL thread, and the kernel calls (SUBMIT,
 *     TRANSFER, fence WAIT, the present, telling WindowServer of a frame it has to fetch) and
 *     the swap-interval sleep; then the same for the longest frame alone.
 * With RIPPLE_GL_FRAMETIMES=2 also one line per slow frame with the time it ended (seconds
 * since 1970, the guest's clock), to line it up with traces on the host, and the virgl commands
 * per frame by type, slow frames against the others (counted in the winsys only then).
 * The same figures as the Vista/7 driver's Direct3D 9 timing report, so the lines compare.
 *
 * The counts come from wrappers around the Gallium calls of the context and the screen. They
 * run on whichever thread calls them (mostly the second GL thread), so the counters are atomic
 * and process-wide: with two contexts drawing at once, each frame sees both contexts' work.
 * A frame's counts are taken at the end of its swap, after the second GL thread has run all
 * the frame's calls. Shader compiles inside Mesa itself (glLinkProgram) are not counted, only
 * the creation of the driver's shader objects, which happens at the first draw with them.
 */
#include "cgl_frametimes.h"
#include "cgl_context.h"
#include "virgl/ripple/ripple_virgl_public.h"

#include "main/glthread.h"
#include "main/mtypes.h"
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
#include "util/os_time.h"
#include "util/u_atomic.h"
#include "util/u_debug.h"

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

extern FILE *ripple_gld_dbg_file(void);

enum {
   C_UPLOADS, C_UPLOAD_BYTES, C_UPLOAD_NS,
   C_WRITE_MAPS, C_WRITE_MAP_NS,
   C_SHADERS, C_SHADER_NS,
   C_RESOURCES, C_RESOURCE_NS,
   C_READS, C_READ_NS,
   C_GPU_WAITS, C_GPU_WAIT_NS,
   C_THREAD_WAITS,
   C_FLUSHES, C_FLUSH_NS,
   C_DRAIN_NS,
   C_PRESENT_NS, C_TELL_WS_NS, C_SLEEP_NS, C_LIMIT_NS,
   /* From the winsys (ripple_virgl_call_times), in its order: */
   C_SUBMITS, C_SUBMIT_NS, C_TRANSFERS, C_TRANSFER_NS, C_FENCE_WAITS, C_FENCE_WAIT_NS,
   C_COUNT
};

static uint64_t totals[C_COUNT];
_Static_assert(C_COUNT - C_SUBMITS == RIPPLE_VIRGL_TIMES, "winsys times out of step");
static int level = -1;          /* RIPPLE_GL_FRAMETIMES: 0 off, 1 the report, 2 also each slow frame */

#define WINDOW 256

struct ripple_frametimes {
   int64_t last_leave;          /* the previous swap's end, 0 before the first */
   int64_t window_start;
   uint64_t at_last[C_COUNT];   /* the totals at the end of the previous swap */
   unsigned thread_syncs;       /* Mesa's count of waits for the second GL thread, then */
   unsigned n;
   int64_t frame_ns[WINDOW], swap_ns[WINDOW];
   double end_wall[WINDOW];     /* when each frame ended, s since 1970 (RIPPLE_GL_FRAMETIMES=2) */
   /* RIPPLE_GL_FRAMETIMES=2: the virgl commands each frame submitted, by type. */
   uint64_t cmds_at_last[RIPPLE_VIRGL_CMD_TYPES];
   uint32_t (*cmds)[RIPPLE_VIRGL_CMD_TYPES];
   uint64_t counts[WINDOW][C_COUNT];
};

static inline void
add(unsigned which, uint64_t value)
{
   p_atomic_add(&totals[which], value);
}

/* ---- Wrappers: the driver's own functions, saved from the first context watched ---------- */

static void (*real_buffer_subdata)(struct pipe_context *, struct pipe_resource *, unsigned,
                                   unsigned, unsigned, const void *);
static void (*real_texture_subdata)(struct pipe_context *, struct pipe_resource *, unsigned,
                                    unsigned, const struct pipe_box *, const void *, unsigned,
                                    uintptr_t);
static void *(*real_buffer_map)(struct pipe_context *, struct pipe_resource *, unsigned,
                                unsigned, const struct pipe_box *, struct pipe_transfer **);
static void *(*real_texture_map)(struct pipe_context *, struct pipe_resource *, unsigned,
                                 unsigned, const struct pipe_box *, struct pipe_transfer **);
static void *(*real_create_fs)(struct pipe_context *, const struct pipe_shader_state *);
static void *(*real_create_vs)(struct pipe_context *, const struct pipe_shader_state *);
static void *(*real_create_gs)(struct pipe_context *, const struct pipe_shader_state *);
static struct pipe_resource *(*real_resource_create)(struct pipe_screen *,
                                                     const struct pipe_resource *);
static void (*real_flush)(struct pipe_context *, struct pipe_fence_handle **, unsigned);

static uint64_t
box_bytes(enum pipe_format format, const struct pipe_box *box)
{
   if (!box)
      return 0;
   return (uint64_t)util_format_get_blocksize(format) *
          util_format_get_nblocksx(format, box->width) *
          util_format_get_nblocksy(format, box->height) * MAX2(box->depth, 1);
}

static void
w_buffer_subdata(struct pipe_context *pipe, struct pipe_resource *res, unsigned usage,
                 unsigned offset, unsigned size, const void *data)
{
   int64_t t = os_time_get_nano();
   real_buffer_subdata(pipe, res, usage, offset, size, data);
   add(C_UPLOADS, 1);
   add(C_UPLOAD_BYTES, size);
   add(C_UPLOAD_NS, os_time_get_nano() - t);
}

static void
w_texture_subdata(struct pipe_context *pipe, struct pipe_resource *res, unsigned level,
                  unsigned usage, const struct pipe_box *box, const void *data, unsigned stride,
                  uintptr_t layer_stride)
{
   int64_t t = os_time_get_nano();
   real_texture_subdata(pipe, res, level, usage, box, data, stride, layer_stride);
   add(C_UPLOADS, 1);
   add(C_UPLOAD_BYTES, box_bytes(res->format, box));
   add(C_UPLOAD_NS, os_time_get_nano() - t);
}

/* A map for reading waits until the host has the data. */
static void
count_map(unsigned usage, int64_t t)
{
   int64_t ns = os_time_get_nano() - t;
   if (usage & PIPE_MAP_READ) {
      add(C_READS, 1);
      add(C_READ_NS, ns);
   } else {
      add(C_WRITE_MAPS, 1);
      add(C_WRITE_MAP_NS, ns);
   }
}

static void *
w_buffer_map(struct pipe_context *pipe, struct pipe_resource *res, unsigned level,
             unsigned usage, const struct pipe_box *box, struct pipe_transfer **transfer)
{
   int64_t t = os_time_get_nano();
   void *p = real_buffer_map(pipe, res, level, usage, box, transfer);
   count_map(usage, t);
   return p;
}

static void *
w_texture_map(struct pipe_context *pipe, struct pipe_resource *res, unsigned level,
              unsigned usage, const struct pipe_box *box, struct pipe_transfer **transfer)
{
   int64_t t = os_time_get_nano();
   void *p = real_texture_map(pipe, res, level, usage, box, transfer);
   count_map(usage, t);
   return p;
}

#define SHADER_WRAPPER(name, real)                                                        \
   static void *name(struct pipe_context *pipe, const struct pipe_shader_state *state)     \
   {                                                                                       \
      int64_t t = os_time_get_nano();                                                      \
      void *s = real(pipe, state);                                                         \
      add(C_SHADERS, 1);                                                                   \
      add(C_SHADER_NS, os_time_get_nano() - t);                                            \
      return s;                                                                            \
   }
SHADER_WRAPPER(w_create_fs, real_create_fs)
SHADER_WRAPPER(w_create_vs, real_create_vs)
SHADER_WRAPPER(w_create_gs, real_create_gs)

static struct pipe_resource *
w_resource_create(struct pipe_screen *screen, const struct pipe_resource *templat)
{
   int64_t t = os_time_get_nano();
   struct pipe_resource *r = real_resource_create(screen, templat);
   add(C_RESOURCES, 1);
   add(C_RESOURCE_NS, os_time_get_nano() - t);
   return r;
}

/* A flush hands the commands to the host; it waits when the kernel's queue is full. */
static void
w_flush(struct pipe_context *pipe, struct pipe_fence_handle **fence, unsigned flags)
{
   int64_t t = os_time_get_nano();
   real_flush(pipe, fence, flags);
   add(C_FLUSHES, 1);
   add(C_FLUSH_NS, os_time_get_nano() - t);
}

/* Put `wrapper` in `slot`, keeping the driver's function in `real`. Every context comes from
 * the same driver, so `real` is the same for all; a slot that already holds the wrapper (a
 * screen shared by contexts) is left alone. */
#define WRAP(slot, real, wrapper)                                                          \
   do {                                                                                    \
      if ((slot) && (slot) != (wrapper)) {                                                 \
         if (!(real))                                                                      \
            (real) = (slot);                                                               \
         if ((slot) == (real))                                                             \
            (slot) = (wrapper);                                                            \
      }                                                                                    \
   } while (0)

void
ripple_frametimes_watch(struct ripple_cgl_context *ctx, struct pipe_context *pipe)
{
   if (level < 0)
      level = ripple_gld_dbg_file() ? debug_get_num_option("RIPPLE_GL_FRAMETIMES", 1) : 0;
   int on = level > 0;
   if (!on || !pipe || ctx->frametimes)
      return;
   ctx->frametimes = calloc(1, sizeof(*ctx->frametimes));
   if (!ctx->frametimes)
      return;
   if (level >= 2) {
      ctx->frametimes->cmds = calloc(WINDOW, sizeof(*ctx->frametimes->cmds));
      ripple_virgl_count_commands();
   }
   WRAP(pipe->buffer_subdata, real_buffer_subdata, w_buffer_subdata);
   WRAP(pipe->texture_subdata, real_texture_subdata, w_texture_subdata);
   WRAP(pipe->buffer_map, real_buffer_map, w_buffer_map);
   WRAP(pipe->texture_map, real_texture_map, w_texture_map);
   WRAP(pipe->create_fs_state, real_create_fs, w_create_fs);
   WRAP(pipe->create_vs_state, real_create_vs, w_create_vs);
   WRAP(pipe->create_gs_state, real_create_gs, w_create_gs);
   WRAP(pipe->screen->resource_create, real_resource_create, w_resource_create);
   WRAP(pipe->flush, real_flush, w_flush);
}

void
ripple_frametimes_gpu_wait(int64_t ns)
{
   add(C_GPU_WAITS, 1);
   add(C_GPU_WAIT_NS, ns);
}

void
ripple_frametimes_drain(int64_t ns)
{
   add(C_DRAIN_NS, ns);
}

void
ripple_frametimes_part(unsigned part, int64_t ns)
{
   add(part == RIPPLE_FT_PRESENT ? C_PRESENT_NS : part == RIPPLE_FT_TELL_WS ? C_TELL_WS_NS :
       part == RIPPLE_FT_SLEEP ? C_SLEEP_NS : C_LIMIT_NS, ns);
}

void
ripple_frametimes_free(struct ripple_cgl_context *ctx)
{
   if (ctx->frametimes)
      free(ctx->frametimes->cmds);
   free(ctx->frametimes);
   ctx->frametimes = NULL;
}

/* ---- The report ------------------------------------------------------------------------- */

static int
compare_ns(const void *a, const void *b)
{
   int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
   return x < y ? -1 : x > y;
}

/* One line of what `n` frames did, each on average (n = 1: that frame). */
static void
print_counts(FILE *f, const char *label, unsigned n, const uint64_t *sum, double swap_ms)
{
   if (!n)
      return;
   fprintf(f, "  %s: %.2f ms inside the swap (of it %.2f ms until the second GL thread had run "
           "the frame's calls); flushes %.1f (%.2f ms); uploads %.1f (%.0f KB, %.2f ms); "
           "maps for writing %.1f (%.2f ms); shaders created %.1f (%.2f ms); new resources %.1f (%.2f ms); reads %.1f (%.2f ms); "
           "waits for the GPU %.1f (%.2f ms); waits for the second GL thread %.1f; "
           "in the kernel: submits %.1f (%.2f ms), transfers %.1f (%.2f ms), fence waits %.1f "
           "(%.2f ms), present %.2f ms, telling WindowServer %.2f ms, swap-interval sleep %.2f ms, "
           "frame limit %.2f ms\n",
           label,
           swap_ms / n, sum[C_DRAIN_NS] / 1e6 / n, (double)sum[C_FLUSHES] / n,
           sum[C_FLUSH_NS] / 1e6 / n, (double)sum[C_UPLOADS] / n, sum[C_UPLOAD_BYTES] / 1024.0 / n,
           sum[C_UPLOAD_NS] / 1e6 / n, (double)sum[C_WRITE_MAPS] / n,
           sum[C_WRITE_MAP_NS] / 1e6 / n, (double)sum[C_SHADERS] / n, sum[C_SHADER_NS] / 1e6 / n,
           (double)sum[C_RESOURCES] / n, sum[C_RESOURCE_NS] / 1e6 / n, (double)sum[C_READS] / n,
           sum[C_READ_NS] / 1e6 / n, (double)sum[C_GPU_WAITS] / n, sum[C_GPU_WAIT_NS] / 1e6 / n,
           (double)sum[C_THREAD_WAITS] / n, (double)sum[C_SUBMITS] / n,
           sum[C_SUBMIT_NS] / 1e6 / n, (double)sum[C_TRANSFERS] / n, sum[C_TRANSFER_NS] / 1e6 / n,
           (double)sum[C_FENCE_WAITS] / n, sum[C_FENCE_WAIT_NS] / 1e6 / n,
           sum[C_PRESENT_NS] / 1e6 / n, sum[C_TELL_WS_NS] / 1e6 / n, sum[C_SLEEP_NS] / 1e6 / n,
           sum[C_LIMIT_NS] / 1e6 / n);
}

static void
report(struct ripple_frametimes *ft, int64_t now)
{
   FILE *f = ripple_gld_dbg_file();
   if (!f)
      return;
   int64_t t[WINDOW], s[WINDOW];
   memcpy(t, ft->frame_ns, sizeof(t));
   memcpy(s, ft->swap_ns, sizeof(s));
   qsort(t, WINDOW, sizeof(t[0]), compare_ns);
   qsort(s, WINDOW, sizeof(s[0]), compare_ns);
   const int64_t median = t[WINDOW / 2];
   uint64_t slow_sum[C_COUNT] = {0}, other_sum[C_COUNT] = {0};
   double slow_swap = 0, other_swap = 0;
   unsigned slow = 0, longest = 0;
   for (unsigned i = 0; i < WINDOW; i++) {
      bool is_slow = ft->frame_ns[i] > 2 * median;
      uint64_t *sum = is_slow ? slow_sum : other_sum;
      for (unsigned c = 0; c < C_COUNT; c++)
         sum[c] += ft->counts[i][c];
      if (is_slow) {
         slow++;
         slow_swap += ft->swap_ns[i] / 1e6;
      } else {
         other_swap += ft->swap_ns[i] / 1e6;
      }
      if (ft->frame_ns[i] > ft->frame_ns[longest])
         longest = i;
   }
   /* Percentiles as the Vista/7 report takes them from 256 frames. */
   fprintf(f, "frame times over %u frames (%.1f s): shortest %.2f, tenth %.2f, median %.2f, "
           "ninetieth %.2f, 99th %.2f, longest %.2f ms; %u frames over twice the median; "
           "inside the swap: median %.2f, ninetieth %.2f, 99th %.2f, longest %.2f ms\n",
           WINDOW, (now - ft->window_start) / 1e9, t[0] / 1e6, t[25] / 1e6, median / 1e6,
           t[230] / 1e6, t[253] / 1e6, t[255] / 1e6, slow, s[128] / 1e6, s[230] / 1e6,
           s[253] / 1e6, s[255] / 1e6);
   char label[64];
   snprintf(label, sizeof(label), "slow frames (%u), each", slow);
   print_counts(f, label, slow, slow_sum, slow_swap);
   snprintf(label, sizeof(label), "other frames (%u), each", WINDOW - slow);
   print_counts(f, label, WINDOW - slow, other_sum, other_swap);
   snprintf(label, sizeof(label), "longest frame (%.2f ms, frame %u of the %u)",
            ft->frame_ns[longest] / 1e6, longest + 1, WINDOW);
   print_counts(f, label, 1, ft->counts[longest], ft->swap_ns[longest] / 1e6);
   if (level < 2)
      return;
   /* The virgl command types where the slow frames differ most from the others, per frame. */
   if (ft->cmds && slow) {
      double s[RIPPLE_VIRGL_CMD_TYPES] = {0}, o[RIPPLE_VIRGL_CMD_TYPES] = {0};
      for (unsigned i = 0; i < WINDOW; i++)
         for (unsigned k = 0; k < RIPPLE_VIRGL_CMD_TYPES; k++)
            (ft->frame_ns[i] > 2 * median ? s : o)[k] += ft->cmds[i][k];
      fprintf(f, "  virgl commands per frame, slow frames / other frames (type: counts):");
      for (unsigned k = 0; k < RIPPLE_VIRGL_CMD_TYPES; k++) {
         s[k] /= slow;
         o[k] /= WINDOW - slow;
         if (s[k] >= 0.5 || o[k] >= 0.5)
            fprintf(f, " %u: %.1f/%.1f;", k, s[k], o[k]);
      }
      fputc('\n', f);
   }
   /* Each slow frame with its end on the wall clock, to line it up with traces on the host. */
   for (unsigned i = 0; i < WINDOW; i++) {
      if (ft->frame_ns[i] <= 2 * median)
         continue;
      const uint64_t *k = ft->counts[i];
      fprintf(f, "  slow frame %u ended %.6f: %.2f ms; swap %.2f, flushes %.2f, submits %.0f "
              "(%.2f), transfers %.2f, fence waits %.2f, present %.2f, telling WindowServer "
              "%.2f, sleep %.2f, frame limit %.2f, outside the counted calls %.2f ms\n", i + 1, ft->end_wall[i],
              ft->frame_ns[i] / 1e6, ft->swap_ns[i] / 1e6, k[C_FLUSH_NS] / 1e6,
              (double)k[C_SUBMITS], k[C_SUBMIT_NS] / 1e6, k[C_TRANSFER_NS] / 1e6,
              k[C_FENCE_WAIT_NS] / 1e6, k[C_PRESENT_NS] / 1e6, k[C_TELL_WS_NS] / 1e6,
              k[C_SLEEP_NS] / 1e6, k[C_LIMIT_NS] / 1e6,
              (ft->frame_ns[i] - (int64_t)(k[C_UPLOAD_NS] + k[C_WRITE_MAP_NS] + k[C_SHADER_NS] +
                                           k[C_RESOURCE_NS] + k[C_READ_NS] + k[C_GPU_WAIT_NS] +
                                           k[C_FLUSH_NS] + k[C_DRAIN_NS] + k[C_PRESENT_NS] +
                                           k[C_TELL_WS_NS] + k[C_SLEEP_NS] + k[C_LIMIT_NS])) / 1e6);
   }
}

void
ripple_frametimes_swap(struct ripple_cgl_context *ctx, int64_t enter, int64_t leave)
{
   struct ripple_frametimes *ft = ctx->frametimes;
   if (!ft)
      return;
   uint64_t now_totals[C_COUNT];
   for (unsigned c = 0; c < C_SUBMITS; c++)
      now_totals[c] = p_atomic_read(&totals[c]);
   ripple_virgl_call_times(&now_totals[C_SUBMITS]);
   unsigned syncs = p_atomic_read(&ctx->glctx->GLThread.stats.num_syncs);
   now_totals[C_THREAD_WAITS] = 0;
   /* A frame runs from the end of one swap to the end of the next, so that the swap time and
    * the counts belong to the same frame as its length: a long swap makes its own frame long. */
   if (ft->last_leave) {
      unsigned i = ft->n++;
      ft->frame_ns[i] = leave - ft->last_leave;
      ft->swap_ns[i] = leave - enter;
      if (ft->cmds) {
         uint64_t now_cmds[RIPPLE_VIRGL_CMD_TYPES];
         ripple_virgl_command_counts(now_cmds);
         for (unsigned k = 0; k < RIPPLE_VIRGL_CMD_TYPES; k++) {
            ft->cmds[i][k] = (uint32_t)(now_cmds[k] - ft->cmds_at_last[k]);
            ft->cmds_at_last[k] = now_cmds[k];
         }
      }
      if (level >= 2) {
         struct timeval tv;
         gettimeofday(&tv, NULL);
         ft->end_wall[i] = tv.tv_sec + tv.tv_usec / 1e6;
      }
      for (unsigned c = 0; c < C_COUNT; c++)
         ft->counts[i][c] = now_totals[c] - ft->at_last[c];
      ft->counts[i][C_THREAD_WAITS] = syncs - ft->thread_syncs;
      if (ft->n == WINDOW) {
         report(ft, leave);
         ft->n = 0;
         ft->window_start = leave;
      }
   } else {
      ft->window_start = leave;
   }
   ft->last_leave = leave;
   memcpy(ft->at_last, now_totals, sizeof(now_totals));
   ft->thread_syncs = syncs;
}
