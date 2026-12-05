/*
 * ripple_gpu_uapi.h: the user-client API between user space (Mesa winsys, test tools) and a
 * moose-ripple GPU kext. GPU-neutral by design (docs/decisions/0005): the kernel provides
 * device info, capability blobs, contexts, mappable buffers, command submission, transfers
 * and fences; what a command stream, a capability blob or a buffer's creation parameters
 * mean is up to the backend named in ripple_gpu_info.backend. Documented in docs/kext-uapi.md.
 *
 * Plain C, shared by the kext and user space. All structures are naturally aligned and
 * identical for i386 and x86_64 user space.
 */
#ifndef RIPPLE_GPU_UAPI_H
#define RIPPLE_GPU_UAPI_H

#include <stdint.h>

/* IOServiceOpen() type for the GPU client on the RippleAccelerator service. Not 0..4, which
 * Apple's graphics stack uses for IOAccelerator clients (surface, GL, 2D, ...). */
#define RIPPLE_GPU_CLIENT_TYPE      0x52504731u     /* 'RPG1' */
#define RIPPLE_GPU_SERVICE_CLASS    "RippleAccelerator"
#define RIPPLE_GPU_API_VERSION      2               /* 2: SURFACE_PRESENT, SURFACE_TEXTURE.
                                                       Added since without a new version (a
                                                       kext from before refuses them, and the
                                                       GL bundle then does without): FENCE,
                                                       WAIT's flags */

/* Backends (ripple_gpu_info.backend). Each defines its command stream, capability blobs
 * and buffer parameters. */
#define RIPPLE_GPU_BACKEND_VIRGL    1               /* QEMU virtio-gpu with virglrenderer */

/* External method selectors (IOConnectCallMethod). */
enum ripple_gpu_method {
    RIPPLE_GPU_GET_INFO        = 0, /* out struct: ripple_gpu_info */
    RIPPLE_GPU_GET_CAPS        = 1, /* in scalars: caps id, version; out struct: the blob */
    RIPPLE_GPU_CONTEXT_CREATE  = 2, /* in scalar: flags; out scalar: context handle */
    RIPPLE_GPU_CONTEXT_DESTROY = 3, /* in scalar: context handle */
    RIPPLE_GPU_BUFFER_CREATE   = 4, /* in struct: ripple_gpu_buffer_create; out scalars: handle, size */
    RIPPLE_GPU_BUFFER_DESTROY  = 5, /* in scalar: buffer handle */
    RIPPLE_GPU_SUBMIT          = 6, /* in struct: ripple_gpu_submit + handles + commands; out scalar: fence */
    RIPPLE_GPU_TRANSFER        = 7, /* in struct: ripple_gpu_transfer; out scalar: fence */
    RIPPLE_GPU_WAIT            = 8, /* in scalars: fence, timeout ms, and optionally RIPPLE_GPU_WAIT_*;
                                       out scalar: 1 signalled, 0 not */
    RIPPLE_GPU_DISPLAY         = 9, /* in scalars: buffer (0 = back to the console), x, y, w, h */
    RIPPLE_GPU_SURFACE_INFO    = 10, /* in scalar: surface id; out struct: ripple_gpu_surface_info */
    RIPPLE_GPU_SURFACE_PRESENT = 11, /* in scalars: surface id, buffer, context, RIPPLE_GPU_PRESENT_*;
                                        out scalar: 1 shown, 0 the surface is not a plain region
                                        of the screen now (show it another way) */
    RIPPLE_GPU_SURFACE_TEXTURE = 12, /* in scalars: surface id, buffer (one of the caller's; 0 = none),
                                        RIPPLE_GPU_TEXTURE_*. From now on the kernel keeps that
                                        buffer filled with the surface's latest presented frame,
                                        top row first (one buffer per surface; with ONCE it only
                                        copies the frame there now). out scalar: 1 it holds a
                                        frame now, 0 none presented yet */
    RIPPLE_GPU_BUFFER_SHARE    = 13, /* in scalars: buffer handle, key (not 0). Other connections of the
                                        same user can now open the buffer by that key; a newer
                                        buffer shared under the same key takes it over */
    RIPPLE_GPU_BUFFER_OPEN     = 14, /* in scalar: key; out scalars: buffer handle, backing size;
                                        out struct: ripple_gpu_buffer_create (size, params as
                                        created). BUFFER_DESTROY lets go of it again */
    RIPPLE_GPU_FENCE           = 15, /* out scalar: a fence that passes when the host GPU has
                                        finished everything the device was sent before it (0:
                                        nothing sent yet). Queued, not waited for: wait for it
                                        with WAIT and RIPPLE_GPU_WAIT_THIS_ONLY */
    RIPPLE_GPU_METHOD_COUNT
};

struct ripple_gpu_info {
    uint32_t api_version;           /* RIPPLE_GPU_API_VERSION */
    uint32_t backend;               /* RIPPLE_GPU_BACKEND_* */
    uint32_t num_caps;              /* capability blobs available */
    uint32_t caps_ids[8];           /* their ids (backend-defined) */
    uint32_t caps_versions[8];      /* highest version of each */
    char     name[48];              /* human-readable device name */
};

/* IOConnectMapMemory type for the console framebuffer's pixels (32-bit, rows of
 * RippleRowBytes; for 2D blitters that work on the frame directly). Buffer handles stay below
 * this. */
#define RIPPLE_GPU_MEMORY_FRAMEBUFFER 0x80000000u

/* Buffer: GPU-side object with a guest-memory backing the client can map with
 * IOConnectMapMemory(connection, handle, ...). `params` are backend-defined. */
struct ripple_gpu_buffer_create {
    uint64_t size;                  /* bytes of backing memory (page-rounded by the kernel) */
    uint32_t flags;                 /* none defined yet; 0 */
    uint32_t params_size;           /* bytes used in params */
    uint8_t  params[64];
};

/* Submit: followed in the same input by num_handles uint32 buffer handles (buffers the
 * commands use), then cmd_size bytes of backend-defined commands (a multiple of 4). */
struct ripple_gpu_submit {
    uint32_t context;
    uint32_t num_handles;
    uint32_t cmd_size;
    uint32_t flags;                 /* none defined yet; 0 */
};

#define RIPPLE_GPU_TO_DEVICE        0   /* backing memory -> GPU object */
#define RIPPLE_GPU_FROM_DEVICE      1   /* GPU object -> backing memory */

struct ripple_gpu_transfer {
    uint32_t context;
    uint32_t buffer;
    uint32_t direction;             /* RIPPLE_GPU_TO_DEVICE or RIPPLE_GPU_FROM_DEVICE */
    uint32_t level;
    uint32_t x, y, z, width, height, depth;
    uint32_t stride, layer_stride;  /* layout in the backing memory; 0 = backend default */
    uint64_t offset;                /* byte offset in the backing memory */
};

/* An accelerator surface (the standard IOAccelerator surface client, type 0): what a GL
 * driver needs to render for it. Backing addresses are only given to the task that owns the
 * surface (its own memory). */
/* WAIT flags. */
#define RIPPLE_GPU_WAIT_THIS_ONLY   0x1     /* wait for that fence to pass as it is, without a sync
                                               of everything queued since (a frame limit waits for
                                               an earlier frame, not for the one just sent) */

/* SURFACE_PRESENT flags. */
#define RIPPLE_GPU_PRESENT_TOP_FIRST 0x1    /* the buffer's first row is the picture's top row
                                               (otherwise its bottom row, as OpenGL draws) */
#define RIPPLE_GPU_PRESENT_RECT     0x2     /* four more scalars follow: x, y, width, height of the
                                               part of the picture to show (top-left origin);
                                               the rest of the screen keeps what it showed */

/* SURFACE_TEXTURE flags. */
#define RIPPLE_GPU_TEXTURE_ONCE     0x1     /* copy the latest frame now, don't keep the buffer */

#define RIPPLE_GPU_SURFACE_BACKING  0x1     /* has CPU backing; backing_address valid for the owner */
#define RIPPLE_GPU_SURFACE_SCREEN   0x2     /* a region of the screen (shaped without backing): what is
                                             * drawn goes on the display at x, y */
#define RIPPLE_GPU_SURFACE_FRAMES   0x4     /* a GPU client presents its frames on it (SURFACE_PRESENT):
                                             * SURFACE_TEXTURE gives them to a compositor */
struct ripple_gpu_surface_info {
    uint32_t id;
    uint32_t flags;                 /* RIPPLE_GPU_SURFACE_* */
    uint32_t width, height;         /* buffer size in pixels */
    uint32_t row_bytes;             /* of the backing */
    int32_t  x, y;                  /* screen position of buffer pixel (0,0) */
    uint32_t screen_width, screen_height;
    uint32_t shape_seq;             /* counts shape calls (for debugging the frame order) */
    uint64_t backing_address;       /* in the owner's address space, or 0 */
};

/* ---- Backend: virgl ------------------------------------------------------------------------
 * Command stream: virgl protocol (third_party/virgl/virgl_protocol.h).
 * Capability blobs: virgl capsets (id 1 = virgl_caps_v1, id 2 = virgl_caps_v2).
 * Buffer params: struct ripple_virgl_buffer_params (a virgl resource). */
struct ripple_virgl_buffer_params {
    uint32_t target;                /* pipe_texture_target: 0 buffer, 2 2D texture, ... */
    uint32_t format;                /* virgl_formats */
    uint32_t bind;                  /* VIRGL_BIND_* */
    uint32_t width, height, depth, array_size, last_level, nr_samples, flags;
};

#endif
