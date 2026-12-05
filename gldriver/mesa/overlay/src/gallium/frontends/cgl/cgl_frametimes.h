/*
 * Frame-time report of the GL bundle (debug log only): the spread of frame times and of the time
 * inside the swap, and what the slow frames did. See cgl_frametimes.c.
 */
#ifndef RIPPLE_CGL_FRAMETIMES_H
#define RIPPLE_CGL_FRAMETIMES_H

#include <stdint.h>

struct pipe_context;
struct ripple_cgl_context;

/* On a new context: count and time its uploads, shader and resource creations and read maps.
 * Does nothing unless the debug log is on and RIPPLE_GL_FRAMETIMES isn't 0. */
void ripple_frametimes_watch(struct ripple_cgl_context *ctx, struct pipe_context *pipe);

/* A wait until the GPU has finished everything sent (glFinishRenderAPPLE and the like). */
void ripple_frametimes_gpu_wait(int64_t ns);
void ripple_frametimes_drain(int64_t ns);
/* Parts of the present, timed where they happen (cgl_drawable.c). */
enum { RIPPLE_FT_PRESENT, RIPPLE_FT_TELL_WS, RIPPLE_FT_SLEEP, RIPPLE_FT_LIMIT };
void ripple_frametimes_part(unsigned part, int64_t ns);

/* Around a swap of a watched context: `enter` and `leave` from os_time_get_nano(). */
void ripple_frametimes_swap(struct ripple_cgl_context *ctx, int64_t enter, int64_t leave);

void ripple_frametimes_free(struct ripple_cgl_context *ctx);

#endif
