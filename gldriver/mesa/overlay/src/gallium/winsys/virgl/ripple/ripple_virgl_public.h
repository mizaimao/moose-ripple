/*
 * The ripple virgl winsys: a gallium screen for the virgl driver over a moose-ripple GPU
 * connection (docs/kext-uapi.md in the moose-ripple repo).
 */
#ifndef RIPPLE_VIRGL_PUBLIC_H
#define RIPPLE_VIRGL_PUBLIC_H

#include <IOKit/IOKitLib.h>
#include <stdbool.h>

struct pipe_screen;
struct pipe_screen_config;
struct ripple_gpu_info;

/* `conn` is an open RIPPLE_GPU_CLIENT_TYPE connection and `info` its GET_INFO answer, with
 * backend RIPPLE_GPU_BACKEND_VIRGL. The screen owns the connection from here on: it is
 * closed when the screen is destroyed, or right away if this fails (NULL). `second_thread`:
 * the frontend will run Mesa's second GL thread on this screen's contexts, so the driver
 * offers the buffers that thread needs. */
struct pipe_screen *ripple_virgl_screen_create(io_connect_t conn,
                                               const struct ripple_gpu_info *info,
                                               const struct pipe_screen_config *config,
                                               bool second_thread);

/* The kernel connection behind a screen made here, for the frontend's own calls (surface
 * queries, DISPLAY), and the buffer handle of one of its resources. */
io_connect_t ripple_virgl_screen_connection(struct pipe_screen *screen);
struct pipe_resource;
uint32_t ripple_virgl_resource_handle(struct pipe_resource *res);
/* Resources shared between processes (BUFFER_SHARE, BUFFER_OPEN): share one under a key, and
 * open one that another process of this user shared, described by `templ` (target and size;
 * format NONE takes the buffer's own). NULL when there is none, or it doesn't fit. */
bool ripple_virgl_resource_share(struct pipe_resource *res, uint32_t key);
struct pipe_resource *ripple_virgl_resource_open(struct pipe_screen *screen, uint32_t key,
                                                 const struct pipe_resource *templ);
/* The kernel context this screen's commands run in. */
uint32_t ripple_virgl_screen_context(struct pipe_screen *screen);

/* Counts the work this process has sent towards the GPU (submits, uploads). If the count hasn't
 * changed, nothing on the GPU has changed either: the frontend uses it to skip showing a buffer
 * that is already on screen. */
unsigned ripple_virgl_work_count(void);

/* The time this process has spent in the kernel's SUBMIT, TRANSFER and fence WAIT calls so far,
 * for the frame-time report: calls and nanoseconds of each, in that order. A SUBMIT returns
 * when QEMU has taken the commands (it runs them on the host before it answers); a WAIT when
 * the host GPU has finished. */
enum { RIPPLE_VIRGL_SUBMITS, RIPPLE_VIRGL_SUBMIT_NS, RIPPLE_VIRGL_TRANSFERS,
       RIPPLE_VIRGL_TRANSFER_NS, RIPPLE_VIRGL_WAITS, RIPPLE_VIRGL_WAIT_NS, RIPPLE_VIRGL_TIMES };
void ripple_virgl_call_times(uint64_t out[RIPPLE_VIRGL_TIMES]);

/* Counts of the virgl commands submitted so far, by command type (VIRGL_CCMD_*), once switched
 * on (RIPPLE_GL_FRAMETIMES=2: the frame-time report compares slow frames with the others). */
#define RIPPLE_VIRGL_CMD_TYPES 80
void ripple_virgl_count_commands(void);
void ripple_virgl_command_counts(uint64_t out[RIPPLE_VIRGL_CMD_TYPES]);

/* Wait until the GPU has finished everything this process has sent it so far (submits and
 * uploads of every context). Costs nothing when that is already known. */
void ripple_virgl_wait_idle(struct pipe_screen *screen);

#endif
