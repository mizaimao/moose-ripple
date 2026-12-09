#ifndef RB2K_GPU_TRANSPORT_H
#define RB2K_GPU_TRANSPORT_H

/* Include miniport.h and video.h before this header. */
#include "rb2kprobe.h"
#include "ddsurface.h"
#include "rb2kcursor.h"
#include "rb2kd3d7.h"

/* Host state objects one colour context has created for Direct3D draws.
 * Each table maps a validated key to a fixed object handle range. */
enum { RB2K_D7_DSA_KEYS = 16, RB2K_D7_BLEND_KEYS = 8, RB2K_D7_SAMPLER_KEYS = 8,
       RB2K_D7_SHADER_KEYS = 16, RB2K_D8_SAMPLER_KEYS = 16, RB2K_D7_FF_KEYS = 32 };
typedef struct {
    ULONG keys[RB2K_D7_SHADER_KEYS > RB2K_D7_DSA_KEYS ? RB2K_D7_SHADER_KEYS : RB2K_D7_DSA_KEYS][6];
    ULONG used, next, bound;
} RB2K_D7_CACHE;
typedef struct {
    BOOLEAN pipeline;
    ULONG vertexShaders, boundVertex;   /* bit and value: 1 transformed input, 2 object space */
    ULONG rasters, boundRaster, clipRaster, viewTexture, viewTexture1;
    ULONG pointSize, pointFlags;        /* the point rasterizer's, once pointMade */
    BOOLEAN pointMade;
    /* Samplers and views bound together from slot zero; the renderer drops
     * the slots past the last set. boundViews counts views, boundView0 is the
     * view handle in slot zero. */
    ULONG boundSampler[2], boundSamplers, boundViews, boundView0;
    RB2K_D7_CACHE dsa, blend, sampler, sampler1, shader;   /* sampler1: texture stage one */
    /* Pixel shader draws: the texture in each stage's view, and their samplers. */
    ULONG psViews[RB2K_D8_SAMPLERS];
    RB2K_D7_CACHE psSampler;
    /* Vertex and pixel programs: the id of the program whose host shader this colour context
     * holds at ProgramBase plus the program's slot (0: none), and the pixel program bound
     * (its slot plus one; 0 after a fixed-function fragment shader). */
    ULONG programMade[RB2K_D8_PROGRAMS];
    ULONG boundProgram;
    ULONG psConstantProgram, psConstantCount, psFog, psFogColor, psFogStart, psFogEnd, psFogDensity;
    ULONG psConstants[32][4];
    /* Draws from host buffers: a vertex program's elements are an object of their own at
     * ElementsBase plus its slot (elementsMade, a bit a slot); boundElements is the slot plus
     * one of the object bound, 0 for the empty one of the draws that carry their vertices. */
    ULONG elementsMade[RB2K_D8_PROGRAMS / 32], boundElements;
    /* Object-space draws on host buffers (transform 4): a vertex shader and its elements for each
     * key (lighting and clip bits, then the fields' element words), FfBase plus the entry; ffUsed
     * entries, the next one replaced at ffNext. */
    ULONG ffKeys[RB2K_D7_FF_KEYS][1 + RB2K_D8_FF_FIELDS], ffUsed, ffNext;
    ULONG stencilRef;                   /* the reference value sent, plus 0x100 once sent */
    ULONG queryMade[RB2K_D9_QUERIES / 32];   /* occlusion query objects made in this context, a bit a slot */
    ULONG queryActive;                  /* the occlusion query counting in this context: its slot plus one */
} RB2K_D7_STATE;

/* Attachment to the colour contexts of images, one bit per slot of
 * RB2K_GPU.images. Destroying an image clears its bit everywhere, since the
 * next image in that slot has a context of its own. */
#define RB2K_SLOT_WORDS (RB2K_DD_SLOTS / 32)
typedef struct RB2K_IMAGE {
    ULONG id, width, height;
    BOOLEAN defined, hasSurface, uniform;
    ULONG color;
    BOOLEAN frameFailed;
    ULONG fencedAt;         /* 1 + the present count at this image's last fenced frame end */
    BOOLEAN depth16;
    BOOLEAN stencil8;       /* a depth image of 24 bits with 8 of stencil (with depth16 set) */
    struct RB2K_IMAGE *depthBuffer, *depthOwner;
    ULONG sampledBy[RB2K_SLOT_WORDS];   /* targets that sample this image, a bit per image slot */
    RB2K_D7_STATE d7;
} RB2K_IMAGE;

/* A Direct3D texture is a host resource without a context of its own. It
 * is attached to each colour context that samples it. */
typedef struct {
    ULONG id, width, height, levels, bytes;   /* bytes: counted against the texture budget */
    ULONG format;                               /* host format; 0 for B8G8R8A8 */
    ULONG faces;                                /* 1, or 6 for a cube map */
    ULONG depth;                                /* a volume's slices; 1 otherwise */
    ULONG attached[RB2K_SLOT_WORDS];    /* the colour contexts it is attached to, a bit per image slot */
} RB2K_TEXTURE;
/* A Direct3D 9 occlusion query slot (RB2K_D9_QUERIES). The host writes its answer, a
 * virgl_host_query_state, into the slot's 16 bytes of queryDma, the backing of resource. */
enum { RB2K_QUERY_IDLE, RB2K_QUERY_BEGUN, RB2K_QUERY_ENDED, RB2K_QUERY_KNOWN };
typedef struct {
    ULONG resource;                     /* a 16-byte VIRGL_BIND_CUSTOM buffer; 0 until made */
    ULONG attached[RB2K_SLOT_WORDS]; /* the colour contexts it is attached to, a bit per image slot */
    struct RB2K_IMAGE *image;           /* the context the query was begun in */
    ULONG state;                        /* RB2K_QUERY_* */
    ULONG after;                        /* ENDED: the count is the host's once a fence from this one on is answered */
    ULONG count;                        /* KNOWN: the samples that passed */
} RB2K_QUERY;
/* A vertex or index buffer of a Direct3D 8 or 9 program: a host buffer resource, attached like
 * a texture to each colour context that draws from it. handle is what the display driver
 * names it by (RB2K_D8_BUFFER_SLOT), id the host resource. */
typedef struct {
    ULONG handle, id, bytes, kind;
    ULONG attached[RB2K_SLOT_WORDS];
    BOOLEAN stream;     /* made with RB2K_D8_BUFFER_STREAM */
} RB2K_BUFFER;
/* A freed stream arena's host buffer, kept for the next arena of its size and kind. It is
 * handed out again once the fenced packet `after` has been answered: the frame that was open
 * when it was freed, and the one after it, have then been drawn. */
enum { RB2K_D8_KEPT = 12 };
typedef struct { RB2K_BUFFER buffer; ULONG after; } RB2K_KEPT_BUFFER;
/* The host memory textures may take together (gpu->textureBudget): megabytes from the registry
 * value RippleTextureMB, within these limits, RB2K_D7_TEXTURE_MB when it is not set. */
#define RB2K_D7_TEXTURE_MB 256
#define RB2K_D7_TEXTURE_MB_LEAST 16
#define RB2K_D7_TEXTURE_MB_MOST 1024
typedef struct {
    RB2K_IMAGE image;
    RB2K_RECT gpuPixels, gdiWrites[3];
    ULONG writeCount, writeTags[3];
    RB2K_RECT clip[RB2K_GL_MAX_RECTS];
    ULONG clipCount;
    BOOLEAN visible, inlineUploads;
    /* A program's full-screen image on the display instead of this one
     * (RB2K_RVD_OP_SCANOUT), until RB2K_RVD_OP_DESKTOP or until it goes. */
    ULONG scanout;
} RB2K_GL_DESKTOP;

typedef struct {
    PULONG pixels;
    ULONG width, height, pitchPixels, bytes, bitsPerPixel;
} RB2K_PRIMARY;

#define RB2K_SEGMENT_BYTES 65536UL
#define RB2K_MAX_SEGMENTS ((RB2K_DD_MAX_BYTES + RB2K_SEGMENT_BYTES - 1) / RB2K_SEGMENT_BYTES)
typedef struct {
    PUCHAR data;
    PHYSICAL_ADDRESS bus;
    ULONG allocated;
} RB2K_DMA_SEGMENT;

/* Frame packets the host may hold at once; a further one waits for the oldest (wait_job in
 * gpu_transport.c). Two until 3 December 2026: on the rig 3DMark03's game tests then spent a
 * fifth to two thirds of their time in that wait, in Wings of Fury with the host card idle a
 * third to half of the time. A frame of those tests is about 2.3 packets (its parts sent ahead
 * and its fenced end), so four slots were under two frames in flight; four gave Wings 494 to
 * 612 frames a second and the other game tests 9 to 13%, eight a further 3 to 9% (the host
 * card 94% busy for QEMU against 88%). Each slot takes a descriptor pair of the control queue
 * (FrameFirstDesc) and a packet buffer. */
enum { RB2K_D7_FLIGHT_SLOTS = 8 };
/* Of those, the fenced ends of frames. A frame that is a single packet (3DMark03's fill-rate
 * tests) would otherwise be queued eight deep: QEMU's main thread then sleeps on the host GPU
 * in seven of ten samples, the guest stands still at its next port access meanwhile (the
 * multi-texturing test fell to a third), and the screen is eight frames behind. */
enum { RB2K_D7_FLIGHT_FRAMES = 4 };
typedef struct {
    RB2K_IMAGE *image;
    RB2K_D3D7_COMPLETED work;
    ULONG fence;   /* zero: an unfenced packet, done once the host has read it */
    ULONG buffer;  /* the packet buffer it lies in while in flight, a free one otherwise */
} RB2K_D7_SUBMISSION;

/* Device-readable data chained after a request (at most RB2K_GPU_MAX_EXTENTS). */
#define RB2K_GPU_MAX_EXTENTS 13
typedef struct {
    PHYSICAL_ADDRESS bus;
    ULONG length;
} RB2K_GPU_EXTENT;

/* OpenGL (the RIPPLEVD interface, gpu_rvd.c) has its own staging, written and
 * read by the display DLL under its lock between requests. */
#define RB2K_RVD_SEGMENTS 48
#define RB2K_INLINE_PACKET_BYTES 2048
/* Native Direct3D 7 command words gathered into one virgl submission. */
/* A scene packet: 256 KB, as large as Mesa's own virgl command buffers. Each
 * submit costs a fence, a host batch and a round trip; with draws carrying their
 * vertices as constants, 64 KB held only about ten draws. */
#define RB2K_PRESENT_INTERVAL_US 16667   /* a 60 Hz screen's frame */
#define RB2K_D7_EARLY_WORDS 2048     /* 8 KB: the measured setting (3DMark03 on the rig, 1 Dec 2026) */
#define RB2K_D7_FRAME_WORDS ((256UL * 1024 - 128) / sizeof(ULONG))

typedef struct {
    PVOID extension;
    PUCHAR common, notifyBase;
    PUSHORT doorbell;
    ULONG notifySize, multiplier;
    PUCHAR dma;
    PHYSICAL_ADDRESS bus;
    ULONG allocated;
    USHORT index, usedIndex;
    USHORT cursorIndex;
    PUSHORT cursorDoorbell;
    ULONG features, cursorResource;
    BOOLEAN cursorEnabled, cursorValid, cursorVisible;
    RB2K_CURSOR_SHAPE cursorShape;
    RB2K_CURSOR_STATS cursorStats;
    LONG busy, barrier;
    BOOLEAN owned, ready, enabledMaster, tested;
    ULONG nextId, fence, imageCount, hostFills, readbacks, uploads, hostCopies;
    BOOLEAN ddGpuSurfaces, nativeD3D7, plainSurfaces, d3d8, vertexShaders, d3d9Ddi, hostBuffers;
    /* DXT blocks as they are (RippleHostDxt), and the formats the host samples:
     * bit n for upload format n (RB2K_D7_BLOCKS_DXT*, RB2K_D7_TEXELS_*), known after the first ask. */
    BOOLEAN hostDxt, hostBlocksKnown;
    ULONG hostBlocks;
    struct {
        RB2K_IMAGE *target;
        RB2K_D3D7_COMPLETED pending;
        /* The words so far and where they lie: in the packet buffer d7Fill, behind the room for
         * the request header. The display driver appends buffer bytes there itself
         * (IOCTL_RB2K_D8_BUFFER_DIRECT); open.target is target's id. */
        RB2K_D7_OPEN_FRAME open;
    } d7Frame;
    RB2K_D3D7_COMPLETED d7Completed;
    RB2K_D7_SUBMISSION d7Submitted[RB2K_D7_FLIGHT_SLOTS];
    /* One buffer per packet in flight and one more, d7Fill, that the open frame is built in: a
     * frame's words are written once, where the host reads them. */
    RB2K_DMA_SEGMENT d7Packets[RB2K_D7_FLIGHT_SLOTS + 1];
    ULONG d7Fill;
    /* Requests sent together and not waited for (rb_gpu_async_begin): how many are still
     * unanswered, whether one was refused, and their buffer. */
    ULONG asyncPending;
    BOOLEAN asyncFailed;
    RB2K_DMA_SEGMENT asyncDma;
    RB2K_D7_FLIGHT d7Flight;
    ULONG d7Next;
    BOOLEAN d7WaitCurrent;
    RB2K_D7_PROFILE d7Profile;
    RB2K_PS_CONSTANT_STATS psConstantStats;
    RB2K_QUEUE_WAIT_STATS queueWait;
    /* A live flip chain on the VGA primary puts a frame on the screen once per
     * presentIntervalUs (gpu_surface.c): of a program's presents the one nearest each due time
     * is shown, into the page that is off the screen, and the others are held and replaced.
     * The page Windows was told is visible (logicalPage) and the one the display start
     * selects (visiblePage) are therefore two things. */
    ULONG presentIntervalUs;         /* from RipplePresentIntervalMs; 0: every present, as asked */
    PVOID presentDefer;
    BOOLEAN presentArmed, chainLive, presentHeld;
    BOOLEAN newestValid;             /* presentPending's image still holds that frame */
    BOOLEAN cpuPage[2];              /* written by the processor or a part present: its flip is real */
    BOOLEAN frameMarks;              /* RippleFrameMarks: F and U bytes on port 0xEA */
    ULONG newestPage, presentSerial, pageSerial[2];
    ULONG visiblePage, logicalPage;
    RB2K_DD_PRESENT presentPending;  /* the chain's newest whole-page present */
    LONGLONG presentDue, presentPrev;   /* the next due time; the last present's time (counter ticks) */
    void (*selectPage)(PVOID adapter, ULONG page);
    PVOID adapter;
    BOOLEAN tlPacked;        /* RippleTlPacked: passed on to the display driver (RB2K_DD_TL_PACKED) */
    BOOLEAN ffHost;          /* RippleD3D8FfHost (on unless 0): passed on as RB2K_DD_FF_HOST */
    BOOLEAN xfHost;          /* RippleD3D8XfHost (on unless 0): passed on as RB2K_DD_XF_HOST */
    BOOLEAN occlusion;       /* RippleD3D9Occlusion (on unless 0): passed on as RB2K_DD_OCCLUSION */
    BOOLEAN noDirectUploads; /* RippleD3D7DirectUploads=0: IOCTL_RB2K_D8_BUFFER_DIRECT is refused */
    BOOLEAN earlyIdleOnly;   /* RippleD3D7EarlyIdleOnly: no early packet while a frame's end is in flight */
    BOOLEAN depthMoveWait;   /* RippleDepthMoveWait: a depth buffer leaving a target waits for that target's frame */
    BOOLEAN drawsByCopy;     /* RippleDrawsByCopy: do not offer IOCTL_RB2K_D3D7_DRAWS_AT */
    BOOLEAN stallWait;       /* RippleStallWait: wait with VideoPortStallExecution as before (gpu_transport.c) */
    ULONG d7EarlyWords;      /* send an open frame's words ahead from this many on; 0 never */
    RB2K_D7_TIME *d7Measure; /* set only during a serialized native operation */
    BOOLEAN glEnabled;
    ULONG presents, presentReadbacks, presentBytes;
    RB2K_PRIMARY primary;
    RB2K_GL_DESKTOP glDesktop;
    RB2K_GL_STATS glStats;
    RB2K_GL_TIMING glTiming;
    RB2K_GL_PROFILE glProfile;
    /* Private to the synchronous miniport request. Keep the maximum copy
     * batch off the NT kernel stack. */
    union { ULONGLONG aligned; UCHAR bytes[RB2K_INLINE_PACKET_BYTES]; } copyPacket;
    RB2K_IMAGE images[RB2K_DD_SLOTS];
    RB2K_TEXTURE textures[RB2K_D7_TEXTURES];
    ULONG textureCount, textureBytes, textureBudget;
    RB2K_DMA_SEGMENT staging[RB2K_MAX_SEGMENTS];
    /* The image whose whole readback staging holds for further presents;
     * zero once staging or any image may have changed. */
    ULONG presentCache;
    ULONG presentCount;     /* DirectDraw presents so far */
    ULONG imageSamples;                 /* draws that sampled a render target texture */
    RB2K_DMA_SEGMENT rvdStaging[RB2K_RVD_SEGMENTS];
    ULONG rvdContexts;
    /* Direct3D 8 and 9 vertex and pixel programs as TGSI text, each in pool memory of its own
     * size; an id is a serial number and the slot (RB2K_D8_PROGRAM_SLOT), so a freed id is
     * never reused. programNext: where the search for a free slot starts. */
    struct {
        ULONG id, samplers, bytes;
        char *text;
        ULONG elementCount, elements[RB2K_D8_ELEMENTS];   /* a vertex program for host buffers (VPROGRAM) */
    } programs[RB2K_D8_PROGRAMS];
    /* Host vertex and index buffers, and counts for d7draw: made, bytes uploaded, draws. */
    RB2K_BUFFER buffers[RB2K_D8_BUFFERS];
    RB2K_KEPT_BUFFER kept[RB2K_D8_KEPT];
    ULONG fenceDone;        /* the newest fenced packet answered */
    RB2K_QUERY queries[RB2K_D9_QUERIES];
    RB2K_DMA_SEGMENT queryDma;      /* the host's answers to the queries, 16 bytes a slot */
    BOOLEAN noKeptBuffers;  /* RippleD3D8KeepArenas=0: every freed arena's host buffer goes */
    ULONG bufferSerial, bufferNext;
    ULONG programSerial, programNext;
    ULONG d8Step;       /* the step of a pixel shader draw being queued, for failures */
    /* The 32-bit desktop in guest memory (RipplePrimaryInMemory, gpu_primary.c): pages
     * made once and kept, and the host resource that scanout 0 shows (0 when none).
     * vgaPixels and vgaBytes keep the VGA view while the primary is elsewhere. */
    BOOLEAN primaryInMemory;
    PVOID memoryMdl;
    PULONG memoryPixels, vgaPixels;
    ULONG memoryBytes, vgaBytes, memoryResource, memoryWidth, memoryHeight;
    ULONG memoryBack, memoryVisible;   /* a flip chain's second page's resource; the page on scanout 0 */
    BOOLEAN memoryChain;   /* a flip chain is live: its presents are not read back into the pages */
    ULONG memoryStale;     /* pages (bit 0, bit 1) older than their resources until read back */
    ULONG memoryGlContext; /* the OpenGL context the desktop's resource is attached to (rb_memory_primary_gl) */
    RB2K_RECT memoryGlArea; /* what OpenGL frames left stale in page 0, when that is all that is stale */
    /* GDI's changes to the desktop's page, sent by a deferred worker (rb_memory_primary_defer)
     * a few milliseconds later as one rectangle; lock orders the transport between that
     * worker and the miniport's requests. */
    PVOID lock, memoryDefer;
    RB2K_RECT memoryPending;
    BOOLEAN memoryPendingSet, memoryArmed;
    ULONG memoryDeferred;  /* changes recorded, against memoryUploads sent */
    ULONG memoryUploads, memoryPixelsSent, memoryFailures, memoryPresents;
} RB2K_GPU;

/* Something other than a DirectDraw image keeps the transport running: an OpenGL
 * context, or the desktop in guest memory, whose scanout a reset would drop. */
#define rb_gpu_held(gpu) ((gpu)->rvdContexts || (gpu)->memoryResource)

/* The desktop in guest memory: two pages (a flip chain's) of 1920x1200 at 32 bits (rb2kmp.c). */
#define RB2K_MEMORY_PRIMARY_BYTES (2 * 1920UL * 1200 * 4)
VP_STATUS rb_memory_primary_show(RB2K_GPU *gpu, ULONG width, ULONG height, BOOLEAN clear);
VP_STATUS rb_memory_primary_upload(RB2K_GPU *gpu, ULONG page, const RB2K_RECT *rect);
VP_STATUS rb_memory_primary_flip(RB2K_GPU *gpu, ULONG page);
void rb_memory_primary_clear_back(RB2K_GPU *gpu);
VP_STATUS rb_memory_primary_read(RB2K_GPU *gpu, ULONG page);
void rb_memory_primary_defer(RB2K_GPU *gpu, const RB2K_RECT *rect);
void rb_memory_primary_deferred(PVOID gpu);
void rb_memory_primary_chain(RB2K_GPU *gpu, BOOLEAN live);
VP_STATUS rb_memory_primary_gl(RB2K_GPU *gpu, const RB2K_GL_FRAME *frame);
VP_STATUS rb_memory_primary_present(RB2K_GPU *gpu, ULONG image, ULONG srcX, ULONG srcY, const RB2K_RECT *to);
void rb_memory_primary_hide(RB2K_GPU *gpu);

void rb_gpu_find(RB2K_GPU *gpu, PVOID extension, ULONG slot,
                 PVIDEO_ACCESS_RANGE registers, PVIDEO_PORT_CONFIG_INFO config);
void rb_gpu_probe(RB2K_GPU *gpu, RB2K_GPU_RESULT *result);
BOOLEAN rb_gl_record_time(RB2K_GPU *gpu, ULONG operation, LONGLONG start, BOOLEAN ok);
VP_STATUS rb_gpu_submit(RB2K_GPU *gpu, const void *request, ULONG bytes,
                        void *reply, ULONG capacity, PULONG received);
VP_STATUS rb_gpu_submit_extents(RB2K_GPU *gpu, const void *request, ULONG bytes,
                                const RB2K_GPU_EXTENT *extents, ULONG count,
                                void *reply, ULONG capacity, PULONG received);
ULONG *rb_gpu_scene_words(RB2K_GPU *gpu);
VP_STATUS rb_gpu_async_begin(RB2K_GPU *gpu, const void *const *requests, const ULONG *bytes, ULONG count);
BOOLEAN rb_gpu_async_pending(RB2K_GPU *gpu);
VP_STATUS rb_gpu_async_wait(RB2K_GPU *gpu);
VP_STATUS rb_gpu_submit_scene(RB2K_GPU *gpu, ULONG count, const RB2K_D3D7_COMPLETED *work,
                              BOOLEAN fenced);
VP_STATUS rb_gpu_poll_scenes(RB2K_GPU *gpu);
BOOLEAN rb_gpu_scenes_only_fenced(const RB2K_GPU *gpu);
VP_STATUS rb_gpu_wait_image(RB2K_GPU *gpu, const RB2K_IMAGE *image);
VP_STATUS rb_gpu_reserve_staging(RB2K_GPU *gpu, ULONG bytes);
VP_STATUS rb_gpu_start(RB2K_GPU *gpu, RB2K_GPU_RESULT *result);
#define RB2K_CURSOR_DMA_PIXELS 12288
VP_STATUS rb_gpu_cursor_command(RB2K_GPU *gpu, const void *data, ULONG bytes);
VP_STATUS rb_gpu_cursor_pixels(RB2K_GPU *gpu);
VP_STATUS rb_cursor_restore(RB2K_GPU *gpu);
void rb_cursor_forget(RB2K_GPU *gpu);
VP_STATUS rb_cursor_io(RB2K_GPU *gpu, PVIDEO_REQUEST_PACKET packet);
VP_STATUS rb_gpu_stop(RB2K_GPU *gpu);
void rb_gpu_pixel(RB2K_GPU *gpu, RB2K_GPU_RESULT *result);
BOOLEAN rb_gpu_create_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result,
                            const RB2K_IMAGE *image, const char *name, ULONG nameBytes, BOOLEAN scanout);
/* IEEE single encodings of channel/255 for channel 0 to 255, rounded to nearest (rb_gpu_channel). */
static const ULONG rbChannelBits[256] = {
    0x00000000UL, 0x3b808081UL, 0x3c008081UL, 0x3c40c0c1UL, 0x3c808081UL, 0x3ca0a0a1UL,
    0x3cc0c0c1UL, 0x3ce0e0e1UL, 0x3d008081UL, 0x3d109091UL, 0x3d20a0a1UL, 0x3d30b0b1UL,
    0x3d40c0c1UL, 0x3d50d0d1UL, 0x3d60e0e1UL, 0x3d70f0f1UL, 0x3d808081UL, 0x3d888889UL,
    0x3d909091UL, 0x3d989899UL, 0x3da0a0a1UL, 0x3da8a8a9UL, 0x3db0b0b1UL, 0x3db8b8b9UL,
    0x3dc0c0c1UL, 0x3dc8c8c9UL, 0x3dd0d0d1UL, 0x3dd8d8d9UL, 0x3de0e0e1UL, 0x3de8e8e9UL,
    0x3df0f0f1UL, 0x3df8f8f9UL, 0x3e008081UL, 0x3e048485UL, 0x3e088889UL, 0x3e0c8c8dUL,
    0x3e109091UL, 0x3e149495UL, 0x3e189899UL, 0x3e1c9c9dUL, 0x3e20a0a1UL, 0x3e24a4a5UL,
    0x3e28a8a9UL, 0x3e2cacadUL, 0x3e30b0b1UL, 0x3e34b4b5UL, 0x3e38b8b9UL, 0x3e3cbcbdUL,
    0x3e40c0c1UL, 0x3e44c4c5UL, 0x3e48c8c9UL, 0x3e4ccccdUL, 0x3e50d0d1UL, 0x3e54d4d5UL,
    0x3e58d8d9UL, 0x3e5cdcddUL, 0x3e60e0e1UL, 0x3e64e4e5UL, 0x3e68e8e9UL, 0x3e6cecedUL,
    0x3e70f0f1UL, 0x3e74f4f5UL, 0x3e78f8f9UL, 0x3e7cfcfdUL, 0x3e808081UL, 0x3e828283UL,
    0x3e848485UL, 0x3e868687UL, 0x3e888889UL, 0x3e8a8a8bUL, 0x3e8c8c8dUL, 0x3e8e8e8fUL,
    0x3e909091UL, 0x3e929293UL, 0x3e949495UL, 0x3e969697UL, 0x3e989899UL, 0x3e9a9a9bUL,
    0x3e9c9c9dUL, 0x3e9e9e9fUL, 0x3ea0a0a1UL, 0x3ea2a2a3UL, 0x3ea4a4a5UL, 0x3ea6a6a7UL,
    0x3ea8a8a9UL, 0x3eaaaaabUL, 0x3eacacadUL, 0x3eaeaeafUL, 0x3eb0b0b1UL, 0x3eb2b2b3UL,
    0x3eb4b4b5UL, 0x3eb6b6b7UL, 0x3eb8b8b9UL, 0x3ebababbUL, 0x3ebcbcbdUL, 0x3ebebebfUL,
    0x3ec0c0c1UL, 0x3ec2c2c3UL, 0x3ec4c4c5UL, 0x3ec6c6c7UL, 0x3ec8c8c9UL, 0x3ecacacbUL,
    0x3ecccccdUL, 0x3ecececfUL, 0x3ed0d0d1UL, 0x3ed2d2d3UL, 0x3ed4d4d5UL, 0x3ed6d6d7UL,
    0x3ed8d8d9UL, 0x3edadadbUL, 0x3edcdcddUL, 0x3edededfUL, 0x3ee0e0e1UL, 0x3ee2e2e3UL,
    0x3ee4e4e5UL, 0x3ee6e6e7UL, 0x3ee8e8e9UL, 0x3eeaeaebUL, 0x3eececedUL, 0x3eeeeeefUL,
    0x3ef0f0f1UL, 0x3ef2f2f3UL, 0x3ef4f4f5UL, 0x3ef6f6f7UL, 0x3ef8f8f9UL, 0x3efafafbUL,
    0x3efcfcfdUL, 0x3efefeffUL, 0x3f008081UL, 0x3f018182UL, 0x3f028283UL, 0x3f038384UL,
    0x3f048485UL, 0x3f058586UL, 0x3f068687UL, 0x3f078788UL, 0x3f088889UL, 0x3f09898aUL,
    0x3f0a8a8bUL, 0x3f0b8b8cUL, 0x3f0c8c8dUL, 0x3f0d8d8eUL, 0x3f0e8e8fUL, 0x3f0f8f90UL,
    0x3f109091UL, 0x3f119192UL, 0x3f129293UL, 0x3f139394UL, 0x3f149495UL, 0x3f159596UL,
    0x3f169697UL, 0x3f179798UL, 0x3f189899UL, 0x3f19999aUL, 0x3f1a9a9bUL, 0x3f1b9b9cUL,
    0x3f1c9c9dUL, 0x3f1d9d9eUL, 0x3f1e9e9fUL, 0x3f1f9fa0UL, 0x3f20a0a1UL, 0x3f21a1a2UL,
    0x3f22a2a3UL, 0x3f23a3a4UL, 0x3f24a4a5UL, 0x3f25a5a6UL, 0x3f26a6a7UL, 0x3f27a7a8UL,
    0x3f28a8a9UL, 0x3f29a9aaUL, 0x3f2aaaabUL, 0x3f2babacUL, 0x3f2cacadUL, 0x3f2dadaeUL,
    0x3f2eaeafUL, 0x3f2fafb0UL, 0x3f30b0b1UL, 0x3f31b1b2UL, 0x3f32b2b3UL, 0x3f33b3b4UL,
    0x3f34b4b5UL, 0x3f35b5b6UL, 0x3f36b6b7UL, 0x3f37b7b8UL, 0x3f38b8b9UL, 0x3f39b9baUL,
    0x3f3ababbUL, 0x3f3bbbbcUL, 0x3f3cbcbdUL, 0x3f3dbdbeUL, 0x3f3ebebfUL, 0x3f3fbfc0UL,
    0x3f40c0c1UL, 0x3f41c1c2UL, 0x3f42c2c3UL, 0x3f43c3c4UL, 0x3f44c4c5UL, 0x3f45c5c6UL,
    0x3f46c6c7UL, 0x3f47c7c8UL, 0x3f48c8c9UL, 0x3f49c9caUL, 0x3f4acacbUL, 0x3f4bcbccUL,
    0x3f4ccccdUL, 0x3f4dcdceUL, 0x3f4ececfUL, 0x3f4fcfd0UL, 0x3f50d0d1UL, 0x3f51d1d2UL,
    0x3f52d2d3UL, 0x3f53d3d4UL, 0x3f54d4d5UL, 0x3f55d5d6UL, 0x3f56d6d7UL, 0x3f57d7d8UL,
    0x3f58d8d9UL, 0x3f59d9daUL, 0x3f5adadbUL, 0x3f5bdbdcUL, 0x3f5cdcddUL, 0x3f5ddddeUL,
    0x3f5ededfUL, 0x3f5fdfe0UL, 0x3f60e0e1UL, 0x3f61e1e2UL, 0x3f62e2e3UL, 0x3f63e3e4UL,
    0x3f64e4e5UL, 0x3f65e5e6UL, 0x3f66e6e7UL, 0x3f67e7e8UL, 0x3f68e8e9UL, 0x3f69e9eaUL,
    0x3f6aeaebUL, 0x3f6bebecUL, 0x3f6cecedUL, 0x3f6dedeeUL, 0x3f6eeeefUL, 0x3f6feff0UL,
    0x3f70f0f1UL, 0x3f71f1f2UL, 0x3f72f2f3UL, 0x3f73f3f4UL, 0x3f74f4f5UL, 0x3f75f5f6UL,
    0x3f76f6f7UL, 0x3f77f7f8UL, 0x3f78f8f9UL, 0x3f79f9faUL, 0x3f7afafbUL, 0x3f7bfbfcUL,
    0x3f7cfcfdUL, 0x3f7dfdfeUL, 0x3f7efeffUL, 0x3f800000UL
};
/* Every vertex colour goes through here, eight channels a vertex: a table, not a call. */
#define rb_gpu_channel(channel) (rbChannelBits[(channel) & 255])
ULONG *rb_gpu_frame_reserve(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image, ULONG count);
BOOLEAN rb_gpu_frame_words(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image,
                           const ULONG *words, ULONG count);
BOOLEAN rb_gpu_frame_flush(RB2K_GPU *gpu, RB2K_GPU_RESULT *result);
BOOLEAN rb_gpu_frame_close(RB2K_GPU *gpu, RB2K_GPU_RESULT *result);
BOOLEAN rb_gpu_d7_draw(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image,
                       const RB2K_D3D7_DRAW *draw, const RB2K_TEXTURE *texture, const RB2K_TEXTURE *texture1);
BOOLEAN rb_gpu_d7_valid(const RB2K_D3D7_DRAW *draw);
BOOLEAN rb_gpu_d8_valid(const RB2K_D3D8_DRAW *draw);
BOOLEAN rb_gpu_d8_draw(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image, const RB2K_D3D8_DRAW *draw,
                       const char *program, ULONG programBytes, const char *vertexProgram, ULONG vertexBytes,
                       RB2K_TEXTURE *const *textures);
BOOLEAN rb_gpu_d7_samples(const RB2K_D3D7_DRAW *draw, ULONG stage);
RB2K_TEXTURE *rb_gpu_texture(RB2K_GPU *gpu, ULONG id);
ULONG rb_gpu_host_blocks(RB2K_GPU *gpu);
BOOLEAN rb_gpu_texture_create(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_TEXTURE *texture);
BOOLEAN rb_gpu_copy_layer(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG image, ULONG texture, ULONG layer, ULONG side);
BOOLEAN rb_gpu_copy_image_rect(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG image, ULONG destination,
                               ULONG srcX, ULONG srcY, ULONG dstX, ULONG dstY, ULONG width, ULONG height,
                               BOOLEAN wait);
BOOLEAN rb_gpu_texture_attach(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_TEXTURE *texture,
                              const RB2K_IMAGE *image);
BOOLEAN rb_gpu_image_attach(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *source, const RB2K_IMAGE *target);
BOOLEAN rb_gpu_texture_upload(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, const RB2K_TEXTURE *texture,
                              const RB2K_IMAGE *image, ULONG level, ULONG face, ULONG y, ULONG rows, PVOID texels);
BOOLEAN rb_gpu_texture_free(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_TEXTURE *texture, BOOLEAN flush);
void rb_gpu_texture_forget(RB2K_GPU *gpu);
void rb_gpu_slot_forget(RB2K_GPU *gpu, const RB2K_IMAGE *image);
RB2K_BUFFER *rb_gpu_buffer(RB2K_GPU *gpu, ULONG handle);
BOOLEAN rb_gpu_buffer_create(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_BUFFER *buffer);
BOOLEAN rb_gpu_buffer_attach(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_BUFFER *buffer, const RB2K_IMAGE *image);
BOOLEAN rb_gpu_buffer_free(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_BUFFER *buffer, BOOLEAN flush);
void rb_gpu_buffer_forget(RB2K_GPU *gpu);
BOOLEAN rb_gpu_query(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image, ULONG op, ULONG slot);
VP_STATUS rb_gpu_queries(RB2K_GPU *gpu, BOOLEAN flush, RB2K_D9_QUERY_RESULTS *out);
void rb_gpu_query_forget(RB2K_GPU *gpu, BOOLEAN free);
BOOLEAN rb_gpu_buffer_write(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image, RB2K_BUFFER *buffer,
                            ULONG offset, ULONG bytes, const UCHAR *data);
BOOLEAN rb_gpu_prepare_target(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image);
BOOLEAN rb_gpu_depth_target(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *color, RB2K_IMAGE *depth);
BOOLEAN rb_gpu_clear_buffers(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image,
                             ULONG flags, ULONG color, ULONG depthBits, ULONG stencil);
BOOLEAN rb_gpu_sync_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image);
BOOLEAN rb_gpu_order_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, RB2K_IMAGE *image);
/* The surface objects of a colour context: its image and the depth buffer attached to it. The
 * host keeps every kind of object of a context under one set of numbers (a second object made
 * with a number replaces the first, and destroying a number destroys whatever has it), so
 * these two share the numbering of the shaders and state objects in gpu_triangle.c. */
enum { RB2K_D7_COLOR_VIEW = 1, RB2K_D7_DEPTH_VIEW = 2 };
BOOLEAN rb_gpu_draw_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG id,
                          ULONG color, BOOLEAN createSurface, RB2K_IMAGE *frameTarget, ULONG depthView);
BOOLEAN rb_gpu_transfer_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result,
                              const RB2K_IMAGE *image, PVOID pixels, BOOLEAN readback);
BOOLEAN rb_gpu_transfer_box(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG resource,
                            ULONG x, ULONG y, ULONG width, ULONG height, PVOID upload);
BOOLEAN rb_gpu_copy_frame_rects(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG context, ULONG source,
                                ULONG destination, const RB2K_RECT *rects, ULONG count,
                                LONG originX, LONG originY, BOOLEAN attach);
BOOLEAN rb_gpu_copy_rects(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG destination,
                          ULONG source, const RB2K_RECT *rects, ULONG count,
                          LONG originX, LONG originY, RB2K_GL_PROFILE *profile);
BOOLEAN rb_gpu_blit_rect(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG destination, ULONG source,
                         const RB2K_RECT *to, const RB2K_RECT *from, BOOLEAN linear);
BOOLEAN rb_gpu_primary_transfer(RB2K_GPU *gpu, RB2K_GPU_RESULT *result,
                                const RB2K_RECT *rect, BOOLEAN readback);
VP_STATUS rb_gpu_inline_uploads(RB2K_GPU *gpu, const RB2K_RECT *rects, ULONG count);
BOOLEAN rb_gpu_show_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG resource, ULONG width, ULONG height,
                          BOOLEAN select);
BOOLEAN rb_gpu_show_desktop(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, BOOLEAN select);
VP_STATUS rb_gl_present(RB2K_GPU *gpu, const RB2K_GL_FRAME *frame);
void rb_gl_record_reader(RB2K_GPU *gpu, ULONG tag, const RB2K_RECT *rect);
VP_STATUS rb_gl_access(RB2K_GPU *gpu, const RB2K_RECT *rect, ULONG access, ULONG tag);
VP_STATUS rb_gl_flush(RB2K_GPU *gpu);
VP_STATUS rb_gl_scanout(RB2K_GPU *gpu, ULONG resource, ULONG width, ULONG height);
VP_STATUS rb_gl_desktop(RB2K_GPU *gpu);
VP_STATUS rb_gl_finish(RB2K_GPU *gpu);
BOOLEAN rb_gpu_destroy_image(RB2K_GPU *gpu, RB2K_GPU_RESULT *result, ULONG id);
VP_STATUS rb_gpu_surface_io(RB2K_GPU *gpu, PVIDEO_REQUEST_PACKET packet);
VP_STATUS rb_gpu_surface_reset(RB2K_GPU *gpu);
VP_STATUS rb_gpu_present_catch_up(RB2K_GPU *gpu);
VP_STATUS rb_gpu_present_page(RB2K_GPU *gpu, ULONG page);
VP_STATUS rb_gpu_rvd_io(RB2K_GPU *gpu, PVIDEO_REQUEST_PACKET packet);
void rb_gpu_rvd_sweep(RB2K_GPU *gpu);
#endif
