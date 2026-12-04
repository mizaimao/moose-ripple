/*
 * Window drawables for the CGL frontend: see cgl_drawable.c.
 */
#ifndef CGL_DRAWABLE_H
#define CGL_DRAWABLE_H

#include <stddef.h>
#include <stdint.h>

#include "frontend/api.h"

struct ripple_cgl_context;
struct pipe_context;

/* Put a finished frame (BGRA8, premultiplied, top row first) into the window. */
typedef void (*ripple_cgl_present_fn)(void *data, const uint8_t *pixels, unsigned stride,
                                      unsigned width, unsigned height);

struct ripple_cgl_drawable {
   struct pipe_frontend_drawable base;     /* first: Mesa hands this pointer back */
   struct st_visual visual;
   unsigned width, height;
   struct pipe_resource *textures[ST_ATTACHMENT_COUNT];
   /* Multisampled (visual.samples > 1, issue 325): Mesa draws into msaa[] for the colour
    * buffers, and textures[] holds their resolved pictures, which every present, flip and copy
    * here uses (resolve before each). Depth and accumulation are multisampled in textures[]. */
   struct pipe_resource *msaa[ST_ATTACHMENT_COUNT];
   ripple_cgl_present_fn present;
   void *present_data;
   bool gpu_display;                        /* present by putting the texture on the display */
   bool swap_rect_on;                       /* kCGLCESwapRectangle: a swap shows only swap_rect */
   int swap_rect[4];                        /* x, y (from the bottom), width, height */
   bool front_unfilled;                     /* front texture made after a swap, not yet given the
                                             * back buffer's picture (issue 306) */
   bool screen_region;                      /* present into the screen texture at region */
   uint32_t region_surface;                 /* its accelerator surface: region read at present */
   uint32_t present_surface;                /* a window's accelerator surface: the kernel puts
                                             * each frame on the screen itself (0: not this way) */
   bool present_vsync;                      /* ...at most one frame per display refresh */
   int64_t last_present;
   void (*present_refused)(void *data);     /* the kernel did not show a frame: WindowServer is
                                             * drawing the window itself and has to be told */
   void *present_refused_data;
   bool rect;                               /* colour buffers are rectangle textures (pbuffers) */
   uint8_t *pixels;                         /* readback buffer */
   size_t pixels_size;
};

/* A drawable with the context's visual; size 0x0 until set. */
struct ripple_cgl_drawable *ripple_cgl_drawable_create(const struct ripple_cgl_context *ctx);
void ripple_cgl_drawable_set_size(struct ripple_cgl_drawable *d, unsigned width, unsigned height);
void ripple_cgl_drawable_set_present(struct ripple_cgl_drawable *d, ripple_cgl_present_fn fn,
                                     void *data);
/* Present by showing the colour texture itself on the display (zero copy; for the display
 * surface WindowServer composites into) instead of reading it back. */
void ripple_cgl_drawable_set_gpu_display(struct ripple_cgl_drawable *d, bool on);
void ripple_cgl_drawable_fill_front(struct ripple_cgl_context *ctx);
void ripple_cgl_drawable_set_swap_rect(struct ripple_cgl_drawable *d, bool on, const int rect[4]);
/* The drawable's color buffer for GL_FRONT or GL_BACK (the other if it has only one), or NULL
 * before its first use. */
struct pipe_resource *ripple_cgl_drawable_color(struct ripple_cgl_drawable *d, unsigned source);
/* A multisampled drawable: the resolved picture of GL_FRONT or GL_BACK made current in
 * textures[] with `pipe`, before ripple_cgl_drawable_color's buffer is used. Nothing otherwise. */
void ripple_cgl_drawable_resolve(struct ripple_cgl_drawable *d, struct pipe_context *pipe,
                                 unsigned source);
/* Colour buffers as rectangle textures (a pbuffer made for GL_TEXTURE_RECTANGLE: textures tied to
 * it sample its buffer as a rectangle; a 2D buffer gave the host an invalid view, M6). */
void ripple_cgl_drawable_set_rect(struct ripple_cgl_drawable *d, bool rect);
/* Quartz Extreme: the drawable holds a rectangle of the screen, accelerator surface `surface`
 * (drawn at the drawable's bottom-left). Presenting reads the surface's current rectangle (it is
 * reshaped more often than re-attached), puts the drawing there in the screen texture and shows
 * that (cgl_device.c). surface 0 ends it. */
void ripple_cgl_drawable_set_screen_region(struct ripple_cgl_drawable *d, uint32_t surface);
/* A window whose surface the kernel shows by itself (bound as accelerated; gld_window.c). */
void ripple_cgl_drawable_set_surface_present(struct ripple_cgl_drawable *d, uint32_t surface,
                                             bool vsync, void (*refused)(void *data),
                                             void *data);
void ripple_cgl_drawable_destroy(struct ripple_cgl_drawable *d);

/* CGLFlushDrawable (swap_APPLE): present the back buffer (or the front, single-buffered). */
void ripple_cgl_context_swap(struct ripple_cgl_context *ctx);

#endif
