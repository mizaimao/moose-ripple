#ifndef RB2K_D3D7_H
#define RB2K_D3D7_H

/* Read-only display escape for distinguishing native draws from the RGB
 * software device. Counts completed host operations and live D3D objects. */
#define RB2K_D3D7_STATS_ESCAPE 0x52420020
typedef struct {
    ULONG version, contexts, targets, clears, triangles;
} RB2K_D3D7_STATS;
#define RB2K_D3D7_STATS_VERSION 1
#define RB2K_D3D7_PROFILE_ESCAPE 0x52420021
/* A present's fenceTicks is its readback from the host; the rest is the copy
 * to the screen. */
enum { RB2K_D7_CLEAR, RB2K_D7_DRAW, RB2K_D7_READ, RB2K_D7_UPLOAD, RB2K_D7_FLUSH, RB2K_D7_PRESENT, RB2K_D7_OTHER, RB2K_D7_OPS };
/* The miniport's host object caches per render target, by kind. */
enum { RB2K_CACHE_DSA, RB2K_CACHE_BLEND, RB2K_CACHE_SHADER, RB2K_CACHE_SAMPLER, RB2K_CACHE_SAMPLER1,
       RB2K_CACHE_VS_PROGRAM, RB2K_CACHE_PS_SHADER, RB2K_CACHE_PS_SAMPLER, RB2K_CACHE_KINDS };
typedef struct {
    LONGLONG ticks, queueTicks, fenceTicks;
    ULONG calls, submits, fences, bytes, failed;
} RB2K_D7_TIME;
/* Frame pacing: the time from each present to the next, counted by size, for each stretch of
 * presents: a new one starts after about two seconds without a present (2^RB2K_PACE_GAP_SHIFT
 * counter ticks) and when a program closes its Direct3D device, so a test of a benchmark is a
 * stretch. Only scene frames are counted by size: a frame with fewer than RB2K_PACE_SCENE_DRAWS
 * draws is a light frame (a menu, a loading screen, drawn hundreds of times a second or held
 * for the length of the loading), and light frames and the scene frame after one are counted
 * apart. Times are counter ticks. Bucket 0 holds times under 2^RB2K_PACE_FIRST_SHIFT ticks;
 * from there on two buckets cover each doubling (from 2^k and from 1.5 times 2^k). */
#define RB2K_PACE_SEGMENTS 32
#define RB2K_PACE_BUCKETS 23
#define RB2K_PACE_FIRST_SHIFT 22
#define RB2K_PACE_GAP_SHIFT 33
#define RB2K_PACE_SCENE_DRAWS 16
typedef struct {
    LONGLONG start, total, longest;     /* its first present; the scene frames' times summed; the longest */
    LONGLONG lightTotal;                /* the light frames' times summed */
    ULONG frames, lightFrames, buckets[RB2K_PACE_BUCKETS];     /* all presents; the light ones; scene frames by time */
    /* Scene frames of 100 ms and more: those with a texture upload in them, those with a host
     * shader made in them (a frame may be in both), and those with neither. */
    ULONG longUploads, longShaders, longOther;
} RB2K_PACE_SEGMENT;
typedef struct {
    LONGLONG frequency;
    RB2K_D7_TIME op[RB2K_D7_OPS];
    /* The last refused draw record: the step (RB2K_D7_SITE_*), its status,
     * the transport stage of a command failure, and refusals so far; then
     * the same for the first refusal. */
    ULONG failSite, failStatus, failStage, failCount;
    ULONG firstSite, firstStatus, firstStage;
    /* The first failed surface request (its IOCTL code, status and the image
     * or texture id it named) and the first failed host command (transport
     * stage and status), with the number of each. */
    ULONG requestFailures, firstRequest, firstRequestStatus, firstRequestId;
    ULONG commandFailures, firstCommandStage, firstCommandStatus;
    /* Cache lookups by kind: found, a free handle, an old entry replaced (its
     * host object destroyed and made again); host shaders made and their text. */
    ULONG caches[RB2K_CACHE_KINDS][3];
    ULONG shaders, shaderBytes;
    ULONG codeAt;       /* where rb_gpu_frame_reserve was loaded, to place samples */
    /* Host vertex and index buffers: made, freed, upload records and their bytes (which wrap at
     * 4 GB), and the draws that read their vertices from them. */
    ULONG buffersMade, buffersFreed, bufferUploads, bufferBytes, bufferDraws;
    /* Frame pacing by stretch (the last one takes what comes after it is reached). */
    LONGLONG paceLast;
    ULONG paceSegment;
    /* Draw records so far, their count at the last present, and whether that frame was light. */
    ULONG paceRecords, paceDraws, paceLight;
    ULONG paceUploads, paceShaders;     /* texture uploads and host shaders made at the last present */
    RB2K_PACE_SEGMENT pace[RB2K_PACE_SEGMENTS];
    /* The desktop in guest memory: frames copied into its pages, copies that failed, the pages
     * older than their host resources (bit 0, bit 1), and whether a flip chain is live. */
    ULONG memoryPresents, memoryFailures, memoryStale, memoryChain;
    /* Slow scene frames (RB2K_SLOW_MS and longer), the first RB2K_SLOW_FRAMES of them: what
     * happened between the present before and theirs. Measurement build only. */
    LONGLONG slowOps[RB2K_D7_OPS], slowFence, slowQueue, slowThrottle;
    ULONG slowUploadBytes, slowShaderBytes, slowBufferUploads, slowCount;
    struct {
        ULONG segment, atMs, ms10;              /* stretch, ms since its start, frame time (0.1 ms) */
        ULONG uploads, uploadKB, shaders, shaderBytes, bufferUploads, draws;
        ULONG opMs10[RB2K_D7_OPS];              /* time inside each kind of request (0.1 ms) */
        ULONG fenceMs10, queueMs10, throttleMs10;
    } slow[160];
} RB2K_D7_PROFILE;
#define RB2K_SLOW_FRAMES 160
#define RB2K_SLOW_MS 50
typedef struct {
    ULONG writes, reused;
    ULONGLONG bytesAvoided;
} RB2K_PS_CONSTANT_STATS;
/* Where a present of the default primary spends its time, since boot (the profile escape returns
 * it for a buffer of this size). A readback is three requests, each waited for: attaching guest
 * memory (answered once the host has run every draw queued before it), the transfer (the host GPU
 * finishes the frame and copies it out) and the detach (the cost of a request alone). copyTicks is
 * the copy into the VGA page, flipTicks the page selections. Notifications of the control queue:
 * the first of a request (kicks), repeats while waiting (nudges), with the time inside the
 * register write, and the 10 us stalls between looks at the queue (polls). earlySubmits counts
 * the parts of a frame sent ahead of its end (RippleD3D7EarlyWords). */
typedef struct {
    LONGLONG frequency;
    LONGLONG attachTicks, transferTicks, detachTicks, copyTicks;
    LONGLONG kickTicks, nudgeTicks, flipTicks;
    ULONG readbacks, kicks, nudges, flips, polls, earlySubmits;
    /* Whole-page presents of a live flip chain: held back; held ones the timer or a request
     * showed later; and all that were put on the screen. */
    ULONG presentsHeld, presentsLate, presentsShown, reserved;
} RB2K_QUEUE_WAIT_STATS;
enum { RB2K_D7_SITE_RECORD = 1, RB2K_D7_SITE_PROGRAM, RB2K_D7_SITE_DEPTH, RB2K_D7_SITE_TEXTURE,
       RB2K_D7_SITE_VERTEX, RB2K_D7_SITE_COMMAND, RB2K_D7_SITE_STEP = 16 };   /* STEP + step in the draw */
/* A refused render target texture (site TEXTURE): the detail is 32 + 16*why
 * + stage. why: no such image (or the target itself), the image's own frame
 * failed, attaching it to the target failed, submitting its frame failed. */
enum { RB2K_D7_IMAGE_MISSING, RB2K_D7_IMAGE_FAILED, RB2K_D7_IMAGE_ATTACH, RB2K_D7_IMAGE_FLUSH };
#define RB2K_D7_REFUSE_IMAGE(why, stage) (32 + 16*(why) + (stage))
#define RB2K_D3D7_FLIGHT_ESCAPE 0x52420022
typedef struct {
    LONGLONG frequency, throttleTicks, accessTicks;
    ULONG limit, peak, pending, queued, completed, throttleWaits, accessWaits, failed;
} RB2K_D7_FLIGHT;
/* Read-only counts of what the native path drew or set aside, in triangles
 * unless named otherwise. A skipped draw is consumed and leaves the target
 * unchanged; the reason is the first unsupported feature found. */
#define RB2K_D3D7_DRAW_ESCAPE 0x52420023
/* The same escape accepts this shorter report for buffer write notifications.
 * Its counters span display modes, like the host buffer totals. */
typedef struct {
    ULONG created, tracked, locks, unlocks, blits, cleanChunks;
} RB2K_D8_WRITESTATS;
/* Development draw-queue and transformed-vertex counts across mode changes.
 * Each nonempty queue contributes to exactly one flush reason. */
enum { RbBatchFull, RbBatchTarget, RbBatchRequest, RbBatchReturn, RbBatchReasons };
typedef struct {
    ULONG flush[RbBatchReasons], records7, records8, buffered, uploads;
    ULONGLONG bytes;
    ULONG tlDraws, indexed16, indexed32, userDraws, gatheredDraws, sparseDraws;
    ULONGLONG rangeVertices, emittedVertices;
    ULONGLONG gpuDraws, inputVertices, packedVertices;
    /* Processor cycles of transformed stream draws by phase: before the index range, the range,
     * set-up, table fill, gather, draw queue room and copies, the draw record. */
    ULONGLONG tlTicks[8];
    ULONGLONG blockDraws;   /* placed draws sent as their index range in one copy */
} RB2K_D7_BATCHSTATS;
#define RB2K_D7_VERTEX_SITES 20
enum { RB2K_D7_SKIP_FILL, RB2K_D7_SKIP_STENCIL, RB2K_D7_SKIP_STAGE1, RB2K_D7_SKIP_VERTEX,
       RB2K_D7_SKIP_TEXTURE, RB2K_D7_SKIP_COMBINER, RB2K_D7_SKIP_PRIMITIVE, RB2K_D7_SKIP_CLEAR,
       RB2K_D7_SKIPS };
enum { RB2K_D7_IGNORED_FOG, RB2K_D7_IGNORED_COLORKEY, RB2K_D7_IGNORED_CLIPPLANE,
       RB2K_D7_IGNORED_MIPMAP, RB2K_D7_IGNORED_LIGHTING, RB2K_D7_IGNORED };
#define RB2K_D7_OPCODES 100
typedef struct {
    ULONG version, drawn, drawCalls, skippedCalls;
    ULONG skipped[RB2K_D7_SKIPS], ignored[RB2K_D7_IGNORED];
    /* Vertex skips by the check that made them (in source order), and the
     * vertex format and stream stride of the last one. */
    ULONG vertexSites[RB2K_D7_VERTEX_SITES], vertexFvf, vertexStride;
    /* Textures not registered: no video memory at creation, the table full;
     * and the most registered at once. */
    ULONG regNoMemory, regFull, regPeak;
    /* The last texture registered without memory: its caps, caps2 and format flags; and the
     * texture transform flags (D3DTSS_TEXTURETRANSFORMFLAGS) of the last texture-transform skip. */
    ULONG noMemoryCaps, noMemoryCaps2, noMemoryFormat, transformFlags;
    ULONG textures, uploads, uploadBytes, checks, uploadFailures, checkFailures;
    ULONG opcodes[RB2K_D7_OPCODES];
    ULONG registered[8];        /* texture registrations by decoded format, zero unsupported */
    ULONG videoTextures, texBlts, texBltFailures, drawFailures;
    ULONG dp2Calls, dp2Failures, lastFailure, lastFailureOp;
    /* Diagnostics: why vertex data was refused, the last refused range,
     * the last host draw error and the distinct drawn state combinations. */
    ULONG badPositions, failSites[8];
    ULONG lastRange[10];        /* op, first, low, high, available, offset, linear, flags, stride, count */
    ULONG lastDrawError, lastDrawState[8];
    ULONG stateOverflow, beyondCalls, beyondVertices;   /* draws past the vertex window, triangles skipped */
    /* The last 32 command buffers: flags, vertex offset, length,
     * kernel surface, its address and size, requested size, lowest start,
     * highest start plus index, result. Recording stops 16 buffers after the
     * first draw that indexes past the stated window. */
    ULONG transformTypes[32];   /* SETTRANSFORM types received; 31 counts any other */
    /* Texture surfaces refused at CanCreateSurface or CreateSurface, with
     * the last one's caps, description flags, size, pixel format (flags << 8
     * | bits) and surface count; mipmapped and managed textures registered. */
    ULONG surfaceRefused, refusedCaps, refusedFlags, refusedWidth, refusedHeight, refusedFormat, refusedCount;
    ULONG regMipmaps, regManaged;
    ULONG lightsBeyond;   /* SETLIGHT records for a light that found no slot (more than 32 on at once) */
    /* Mipmapped textures registered with a full chain, and why a chain stopped
     * early: no attach list, no attached surface, not a mipmap, size, memory. */
    ULONG mipChains, mipStops[5];
    /* Display-driver time: whole DrawPrimitives2 calls, and within them the
     * once-a-scene texture reads and checksums and the texture uploads. */
    LONGLONG frequency, dp2Ticks, checkTicks, uploadTicks;
    LONGLONG copyTicks, drawTicks;   /* the command-buffer copy; draw requests to the miniport */
    ULONG drawRequests;              /* IOCTL_RB2K_D3D7_DRAWS requests carrying the draws */
    ULONG textureWrites, checksSkipped;   /* texture locks and blits seen; checks they saved */
    ULONG blankSamples;   /* shader draws that sampled a stage with no texture (read as 0,0,0,1) */
    /* DirectDraw setup per desktop depth (8, 16, 32 bits): DrvGetDirectDrawInfo
     * calls, its failures, the last failure's reason (1 no lock, 2 no mapping,
     * 3 capability query failed), and DrvEnableDirectDraw failures. */
    ULONG ddModes[3][4];
    ULONG historyStop, historyNext;
    ULONG history[32][10];
    struct {
        ULONG colorStage, alphaStage, blend, alphaTest, depthState, cull, shade, fvf, texFormat, transform;
        ULONG calls, primitives;
    } states[64];
    /* The Direct3D 8 interface: GetDriverInfo2 requests by type (31 counts
     * any other), the DirectX version the runtime announced, context
     * creations by the runtime's input handle value (7 counts any other),
     * buffers registered, draws from vertex streams, and the first DirectX 8
     * commands: opcode, record count, DrawPrimitives2 flags and the first
     * four record words. */
    ULONG d8Requests[32], d8Version, d8ContextKinds[8], d8Buffers, d8StreamDraws;
    ULONG d8TraceCount, d8Trace[64][7];
    ULONG d8LogCount, d8Log[24][2];     /* the first GetDriverInfo2 requests: type, expected size */
    /* Pixel shaders given to the miniport, those refused by reason (the
     * translator's codes; 7 counts other failures), the token behind the
     * last refusal, and pixel shader draw records queued. */
    ULONG psCreated, psFailed[8], psLastDetail, psDraws;
    /* Vertex shaders created, and the last four (by creation count modulo 4): handle, declaration and
     * code bytes, then the first 45 words of declaration and code. */
    ULONG vsCreated, vsLog[4][48];
    /* Vertex programs made, shaders refused by reason, the token behind the
     * last refusal, triangles drawn with a vertex program, those of them with
     * the texture stages as their pixel program, and stage programs refused. */
    ULONG vsTranslated, vsFailed[8], vsLastDetail, vsDraws, vsStageDraws, stageFailed;
    /* The first six pixel shaders (handle, bytes, the first 42 words), and the
     * state combinations of draws with a vertex program: vertex and pixel
     * shader handles, blend, alpha test, fog, depth state, draw calls. */
    ULONG psLogCount, psLog[6][44], comboCount, combos[24][7];
    /* State block operations by D3DHAL_STATESET* code (6 counts others), and
     * blocks that could not grow. */
    ULONG stateSets[7], blockFailures;
    ULONG blockUploads;                 /* compressed textures sent as blocks for the host to decode */
    ULONG blockStatus;                  /* the last failure status of such an upload */
    ULONG cubeTextures;                 /* cube maps registered */
    ULONG volumeTextures;               /* volume textures registered */
    /* Full-screen chains: flips, those that showed a drawn image, chain
     * front images made, blits touching a chain surface; the last eight flips
     * (current and target page offsets, their image ids, result) and render
     * target changes (image id). */
    ULONG flips, flipPresents, chainFronts, chainBacks, chainBlts, flipLog[8][8], targets, targetLog[8];
    ULONG targetFailures;               /* render targets set by a handle no image has */
    /* The last eight DirectDraw locks: caps, size (width << 16 | height),
     * fpVidMem, the address returned (0 when Windows locks it), result. */
    ULONG locks, lockLog[8][8];
    /* Issue 327: the full-screen chain's events in order, kind << 24 | clear count, local, global,
     * a word more, and the image id | page address: 1 flip (more: the target's local), 2 lock
     * (flags), 3 render target set (handle), 4 handle registered (handle), 5 the drawn image
     * copied into the locked page (page), 6 lock done (result), 7 unlock (locked pages), 8 blit
     * (local: destination, global: source; result). */
    ULONG chainEvents, chainLog[48][5];
    ULONG drawnLocks, drawnWrites;   /* chain locks given the image Direct3D drew, and written back (issue 327) */
    ULONG targetTextures;               /* render target textures registered */
    /* Texture skips by reason: no such handle, not usable (format, owner,
     * kind), the target itself, not ready (read or upload failed). */
    ULONG texSkips[4];
    /* The Direct3D 9 interface: draws whose declaration and shader could not be made into
     * a Direct3D 8 shader or vertex format, and commands accepted but not carried out
     * (RB2K_D9_IGNORED_...). */
    ULONG d9Unresolved, d9Ignored[8];
    /* The last eight surface creations: caps, size (width << 16 | height),
     * count, slots in use << 8 | where it ended (0 done, 1 no slot, 2 host
     * image refused), result. */
    ULONG creates, createLog[8][5];
    /* Least-recently-used eviction: host textures freed to make room, new
     * textures that needed it, and the last refusal's status. */
    ULONG evictions, evictedCreates, roomStatus;
    ULONG codeAt;       /* where rb_d7_drawstats was loaded, to place samples */
    /* Draws from host buffers (RippleHostBuffers): taken; left to the draws that carry their
     * vertices, by reason (RB2K_HOST_LEFT_*); buffers made; chunks summed; upload records and
     * their bytes (which wrap at 4 GB); index ranges scanned and taken from the last scan. */
    ULONG hostDraws, hostLeft[8], hostBuffers, hostSummed, hostUploads, hostUploadBytes, hostScans, hostScanHits;
    /* The last events of the host buffers, oldest overwritten first: a kind (RB2K_HOST_LOG_*) and
     * seven words (see host_log in display_d3d7.c); hostLogCount counts all of them. */
    ULONG hostLogCount, hostLog[48][8];
    /* Times a buffer was found rewritten, streams of draws that went to a stream arena, and
     * arenas made. */
    ULONG hostRewrites, hostStreamed, hostArenas;
    /* Ranges not summed and not streamed again because the same call of DrawPrimitives2 had done it. */
    ULONG hostSumSkips, hostStreamHits;
    /* Uploads written straight into the miniport's open frame (IOCTL_RB2K_D8_BUFFER_DIRECT), the
     * times the miniport was asked for that, and the times it refused. */
    ULONG hostDirect[3];
    /* Vertex shaders that could not be made into programs for host buffers: how many, by the
     * translator's reason (then: refused by the miniport or without elements), the last one's
     * detail, elements and text bytes, and the declarations of the first four. */
    ULONG hostProgramFails, hostProgramReasons[9], hostProgramDetail, hostProgramElements, hostProgramBytes;
    ULONG hostProgramDecl[4][24];
    /* Draws and clears refused for their surfaces: how many, and the last one: why (1 no render
     * target, 2 the target is a depth buffer, 3 no such depth buffer, 4 it is not a depth
     * buffer, 5 it is smaller than the target), the target image and its size (width << 16 |
     * height), the depth buffer and its size, and the depth states then (depth test, depth
     * write << 1, stencil << 2). */
    ULONG surfaceRefusals, surfaceRefusal[6];
    /* Draws that went ahead without their depth buffer because it is smaller than the target and
     * they use neither the depth test nor the stencil (then the record above is theirs too, and
     * a refusal with why 5 is a draw or the depth part of a clear that was left out). */
    ULONG smallDepthDraws;
    /* Lightweight mipmaps drawn from their top level (RB2K_D7_IGNORED_MIPMAP at a shader stage):
     * draws, the last one's texture (width << 16 | height, format, handle, lower), then blits to
     * a lightweight mipmap that brought no lower levels: the source had one level, the sizes
     * differed, the source was a face or lightweight itself, and the last such source's size. */
    ULONG lwDraws, lwSize, lwFormat, lwHandle, lwLower, lwBltOneLevel, lwBltSize, lwBltOther, lwBltSrcSize;
    /* Why a fixed-function draw did not go to host buffers (ff_why), at shader_triangles [0] and
     * for draws that stay in triangles [1]: 0 no stream (user memory, inline, several), 1 pixel
     * shader, 2 transformed positions, 3 points or lines, 4 flat shading, 5 sized points,
     * 6 gathered layout, 7 switched off, 8 went on (host route tried), 9 texture transform
     * with fewer than four coordinates. Draws, not primitives. */
    ULONG ffWhy[2][10];
    /* Transformed-vertex draws by their vertex buffer (ff_why): static since its last such draw,
     * rewritten, writes not tracked; draws and vertex bytes. */
    ULONG xfCount[3], xfBytes[3];
    /* Direct3D 9 occlusion queries (RB2K_D9_OCC_*): made, begun on the host, answered with the
     * host's count, answered as visible without one (no slot, no render target, the host's
     * count lost), polls of the miniport, polls that asked it for a fence. */
    ULONG occlusion[6];
    /* CreateSurfaceEx with no memory (a system-memory surface going): for a registered texture,
     * for a mipmap sublevel (not registered on its own), for anything else. The last mipmap chain
     * that stopped at a size (mipStops[3]): the top's size (width << 16 | height), the level, the
     * size wanted and the size found there, the top's pixel format flags and FourCC. */
    ULONG noMemoryKnown, noMemorySublevel, noMemoryOther;
    ULONG sizeStop[6];
    /* The first sixteen of those stops: the top's size, the level << 16 | the level count the
     * chain's attachments went on to (0 when not walked), and the size found at the level. */
    ULONG sizeStops, sizeStopLog[16][3];
    /* The same stops' whole chains from the top, by first attachments: width << 16 | height per
     * surface, then the number of attachments the stopping level's parent holds (in [15]). */
    ULONG sizeStopChain[16][16];
} RB2K_D7_DRAWSTATS;
enum { RB2K_D9_OCC_MADE, RB2K_D9_OCC_BEGUN, RB2K_D9_OCC_COUNTED, RB2K_D9_OCC_VISIBLE, RB2K_D9_OCC_POLLS, RB2K_D9_OCC_FENCES };
enum { RB2K_D7_FAIL_RANGE, RB2K_D7_FAIL_VBCAPS, RB2K_D7_FAIL_LINEAR, RB2K_D7_FAIL_ADDRESS,
       RB2K_D7_FAIL_PROBE, RB2K_D7_FAIL_IMMEDIATE, RB2K_D7_FAIL_LENGTH, RB2K_D7_FAIL_OTHER };
#define RB2K_D7_DRAWSTATS_VERSION 8
enum { RB2K_HOST_LOG_REGISTER = 1, RB2K_HOST_LOG_RELEASE, RB2K_HOST_LOG_MADE, RB2K_HOST_LOG_UPLOAD, RB2K_HOST_LOG_DRAW,
       RB2K_HOST_LOG_REWRITTEN };
enum { RB2K_HOST_LEFT_SHADE, RB2K_HOST_LEFT_PROGRAM, RB2K_HOST_LEFT_STREAM, RB2K_HOST_LEFT_BUFFER, RB2K_HOST_LEFT_INDEX,
       RB2K_HOST_LEFT_RANGE, RB2K_HOST_LEFT_READ, RB2K_HOST_LEFT_USER };
enum { RB2K_D9_IGNORED_SCISSOR, RB2K_D9_IGNORED_TARGETS, RB2K_D9_IGNORED_BLT, RB2K_D9_IGNORED_FILL,
       RB2K_D9_IGNORED_QUERY, RB2K_D9_IGNORED_CONSTANTS, RB2K_D9_IGNORED_FREQUENCY, RB2K_D9_IGNORED_MIPS };
#define RB2K_D3D7_QUERY_LIMIT 24
typedef struct {
    RB2K_D3D7_STATS totals;
    ULONG surfaceCalls, contextCalls, clearCalls, commandCalls;
    ULONG lastCommand, lastError, errorOffset;
    ULONG halInfoCalls, enableCalls, nativeEnabled, callbackQueries, surfaceQueries;
    ULONG queryCount, queryIds[RB2K_D3D7_QUERY_LIMIT];
} RB2K_D3D7_DIAGNOSTICS;

#endif
