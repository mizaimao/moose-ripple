/*
 * CGL contexts on Mesa (moose-ripple, M4): see cgl_context.c.
 */
#ifndef CGL_CONTEXT_H
#define CGL_CONTEXT_H

#include <stdbool.h>
#include <stdio.h>

#include "frontend/api.h"

struct gl_context;
struct st_context;
struct ripple_cgl_drawable;
struct ripple_frametimes;

/* What a pixel format asks for (filled from Apple's pixel format attributes). */
struct ripple_cgl_pixel_format {
   unsigned color_bits;          /* 32 (BGRA8) for now */
   unsigned depth_bits;          /* 0, 16, 24 or 32 */
   unsigned stencil_bits;        /* 0 or 8 */
   unsigned accum_bits;          /* 0 or 64 */
   unsigned samples;             /* 0 = no multisampling */
   bool aux_depth_stencil;       /* each auxiliary buffer has depth and stencil of its own */
   unsigned aux_buffers;         /* 0 to 4: GL_AUX0.. on the context's drawables (issue 303) */
   bool double_buffer;
};

#define RIPPLE_CGL_MAGIC 0x52434758u   /* "RCGX" */

struct ripple_cgl_context {
   struct gl_context *glctx;     /* these three first: struct ripple_cgl_rend in cgl_dispatch.h */
   unsigned magic;               /* RIPPLE_CGL_MAGIC: thunks can be handed a foreign rend */
   void *thread;                 /* the thread Mesa has it current on, or NULL (cgl_context.c,
                                  * "Whose context is current") */
   struct st_context *st;
   struct ripple_cgl_pixel_format pf;
   struct st_visual visual;      /* what its drawables are made of */
   struct ripple_cgl_drawable *draw;   /* window drawable, or NULL (FBOs only) */
   unsigned direct;              /* depth of RIPPLE_CGL_DIRECT_BEGIN (cgl_dispatch.h) */
   unsigned syncs_at_swap;       /* Mesa's count of waits for the second GL thread, last swap */
   unsigned sync_heavy_frames;   /* frames in a row that waited more than the limit */
   unsigned next_fence;          /* GL_APPLE_fence names (cgl_apple.c) */
   struct ripple_frametimes *frametimes;   /* frame-time report, or NULL (cgl_frametimes.c) */
   uint64_t frame_fences[4];     /* frame limit: a fence after each of the last frames (cgl_apple.c) */
   unsigned frames_swapped;
   /* The program's own glFlush, glFinish or swap is running: the only moments a single-buffered
    * drawable is shown (cgl_drawable.c, drawable_flush_front). `presented` is set when that
    * showed it. */
   bool present_ok, presented;
   /* Taken over from GLEngine after its first GL calls (cgl_takeover.c): GLEngine's context and
    * table, to copy its bindings into Mesa on the next call. */
   void *sync_gc;
   void **sync_table;
   /* Window offset (Quartz Extreme, cgl_apple.c): drawing into the screen through a rectangle
    * of it (WindowServer's display surface), window coordinates are shifted by (win_ox,
    * win_oy), the rectangle's GL bottom-left on the screen. */
   uint32_t win_surface;         /* the screen-region surface, or 0 */
   uint32_t attached_surface;    /* the accelerator surface it draws into (any kind), or 0 */
   unsigned surf_h;              /* that surface's height if it isn't the screen region: its
                                  * window coordinates start at the top left (cgl_apple.c) */
   unsigned flip_fbo;            /* scratch framebuffer object for surface textures */
   int win_ox, win_oy;
   unsigned win_w, win_h;
   /* Viewport and scissor as the program set them; Mesa holds them shifted while the window's
    * own framebuffer is bound, unshifted while a framebuffer object is. */
   int lv[4], ls[4];
   bool lv_set, ls_set;
   /* Those values saved by glPushAttrib, restored by glPopAttrib (cgl_apple.c). */
#define RIPPLE_CGL_ATTRIB_DEPTH 32
   struct {
      unsigned mask;
      int lv[4], ls[4];
      bool lv_set, ls_set;
   } attrib[RIPPLE_CGL_ATTRIB_DEPTH];
   unsigned attrib_depth;
   /* GL_UNPACK_CLIENT_STORAGE_APPLE as last set (refused, but emulated: cgl_apple.c). */
   bool client_storage;
   /* GL_APPLE_row_bytes (pack, unpack): rows that far apart in bytes, 0 = GL's own row length
    * (applied around uploads and readbacks, cgl_apple.c). */
   int pack_row_bytes, unpack_row_bytes;
   /* Those three as saved by glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT): Mesa restores its
    * own pixel store on the pop, and these have to go back with it (cgl_apple.c). */
#define RIPPLE_CGL_CLIENT_ATTRIB_DEPTH 16
   struct {
      unsigned mask;
      bool client_storage;
      int pack_row_bytes, unpack_row_bytes;
   } client_attrib[RIPPLE_CGL_CLIENT_ATTRIB_DEPTH];
   unsigned client_attrib_depth;
};

struct ripple_cgl_context *
ripple_cgl_context_create(const struct ripple_cgl_pixel_format *pf,
                          struct ripple_cgl_context *share);
void ripple_cgl_context_destroy(struct ripple_cgl_context *ctx);

/* Make `ctx` (or nothing) current for Mesa on the calling thread. */
bool ripple_cgl_context_make_current(struct ripple_cgl_context *ctx);
/* Is `ctx` the context Mesa has current on the calling thread? */
bool ripple_cgl_context_is_current(const struct ripple_cgl_context *ctx);

/* Before code outside the GL entries touches `ctx` or a drawable (attach, destroy): wait until
 * the second GL thread, if there is one, has run everything queued for `ctx` (may be NULL) and
 * for the context current on the calling thread. */
void ripple_cgl_quiesce(struct ripple_cgl_context *ctx);

/* The context for `rend` as libGL or CoreGraphics passes it (ours or GLEngine's), or NULL. */
struct ripple_cgl_context *ripple_cgl_context_for(void *rend);

/* Render into `d` from now on (NULL: no drawable). Rebinds if `ctx` is current here. */
void ripple_cgl_context_set_drawable(struct ripple_cgl_context *ctx,
                                     struct ripple_cgl_drawable *d);
/* Read from `read` until called again with NULL (`ctx` must be current). */
void ripple_cgl_context_set_read_drawable(struct ripple_cgl_context *ctx,
                                          struct ripple_cgl_drawable *read);

/* Pbuffers (CoreGraphics' "cgls" ones, which Core Image renders into in WindowServer), kept by
 * the GL plugin (ripple_gl_target.c): the drawable for an accelerator ID, or NULL. */
struct ripple_cgl_drawable *ripple_gld_pbuffer_lookup(uint32_t id, unsigned *width,
                                                      unsigned *height);

/* What the driver leaves out of what a program asked for, counted for the development checks
 * (ripple_gl_target.c): `kind` is a string constant, `detail` is copied. */
void ripple_gl_skip(const char *kind, const char *detail);
void ripple_gl_skips_print(FILE *f);

#endif
