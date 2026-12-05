/*
 * The GPU device behind the CGL frontend: see cgl_device.c.
 */
#ifndef CGL_DEVICE_H
#define CGL_DEVICE_H

#include <stdbool.h>
#include <stdint.h>

struct pipe_frontend_screen;
struct ripple_gpu_info;
struct ripple_gpu_surface_info;

/* Is there a usable GPU, and what is it? Opens and closes a connection; cheap enough for
 * renderer enumeration, which happens in every process that uses OpenGL. */
bool ripple_cgl_device_info(struct ripple_gpu_info *info);

/* The process's gallium screen, made on first use; NULL if there is no usable GPU. */
struct pipe_frontend_screen *ripple_cgl_device_fscreen(void);

/* Do this process's contexts get a second GL thread (cgl_dispatch.h)? Decided once, before
 * the screen is made. */
bool ripple_cgl_device_second_thread(void);

/* Describe accelerator surface `id` (the kernel's surface clients), for drawables on them. */
bool ripple_cgl_device_surface_info(uint32_t id, struct ripple_gpu_surface_info *out);

/* Put `res` (finished and flushed) on the screen where accelerator surface `surface` is, by a
 * copy in the kernel's hands (kext-uapi SURFACE_PRESENT): false if the surface is not a plain
 * region of the screen now, or on an error. `top_first`: the texture's first row is the
 * picture's top row. */
struct pipe_resource;
/* `rect` (x, y, width, height, top-left origin) or NULL: only that part changes on screen. */
bool ripple_cgl_device_surface_present(uint32_t surface, struct pipe_resource *res, bool top_first,
                                       const uint32_t *rect);
/* For a compositor: `res` becomes the texture of a window's surface whose program presents
 * that way. The kernel keeps it filled with the surface's latest frame, top row first, until
 * the resource is destroyed (`keep`), or fills it now only. True if it holds a frame now. */
bool ripple_cgl_device_surface_texture(uint32_t surface, struct pipe_resource *res, bool keep);

/* Wait until the GPU has finished everything this process has sent it so far. Costs nothing
 * when nothing has been sent since the last wait. */
void ripple_cgl_device_wait_idle(void);

/* Frame limit (RIPPLE_GL_FRAME_LATENCY): a fence that passes when the host GPU has finished
 * everything sent so far (0: none, or the kernel is older than the call), and a wait for such a
 * fence as it is (up to `timeout_ms`), without a sync of what was sent after it. */
uint64_t ripple_cgl_device_frame_fence(void);
bool ripple_cgl_device_wait_frame_fence(uint64_t fence, uint32_t timeout_ms);

/* Show `res` (region x, y, w, h) on the display, or present it again; NULL gives the display
 * back to the console framebuffer. */
struct pipe_resource;
bool ripple_cgl_device_display(struct pipe_resource *res, unsigned x, unsigned y, unsigned w,
                               unsigned h);
struct pipe_context;
void ripple_cgl_device_display_dump(struct pipe_context *pipe, struct pipe_resource *res,
                                    bool bottom_up);

/* Quartz Extreme: put screen rectangle (x, y, w, h; top-left origin) into the screen texture
 * and show that. In `src` the rectangle is drawn GL-style with its bottom-left corner at
 * (src_x, src_y). */
struct st_context;
bool ripple_cgl_device_present_region(struct st_context *st, struct pipe_resource *src,
                                      int src_x, int src_y, int x, int y, unsigned w, unsigned h,
                                      unsigned screen_w, unsigned screen_h);

/* Destroy the screen (library termination). */
void ripple_cgl_device_release(void);

#endif
