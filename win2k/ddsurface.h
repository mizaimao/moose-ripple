/* Private display DLL to miniport interface for offscreen surfaces.
 * Rows are tightly packed. XRGB uses four bytes per pixel and Z16 uses two.
 * WRITE takes the surface ID followed immediately by that many bytes. */
#ifndef RB2K_DDSURFACE_H
#define RB2K_DDSURFACE_H
/* Host images cover the largest screen mode, 1600x1200 or 1680x1050. */
#define RB2K_DD_MAX_WIDTH 1680UL
#define RB2K_DD_MAX_HEIGHT 1200UL
#define RB2K_DD_MAX_BYTES (RB2K_DD_MAX_WIDTH * RB2K_DD_MAX_HEIGHT * 4)
/* VIDEO_MODE_INFORMATION.DriverSpecificAttributeFlags: the mode's desktop lives in guest
 * memory, not VGA memory (RipplePrimaryInMemory; GDI's changes go to the host). */
#define RB2K_MODE_PRIMARY_IN_MEMORY 0x1
/* Offscreen surfaces, render targets and depth buffers may be larger than the screen: Direct3D 9
 * programs make 2048x2048 render target textures (3DMark05's shadow maps). Readback staging keeps
 * the screen's size (its attach request fits one queue packet); those larger than the screen are
 * read and written through it in bands of rows (rb_gpu_transfer_image, issue 272). */
#define RB2K_DD_TARGET_SIDE 2048UL
/* Host images at once: render targets (a full-screen chain takes two),
 * depth buffers and render target textures (3DMark 2001 SE alone makes more
 * than a dozen small ones). Each is a virgl context. */
#define RB2K_DD_SLOTS 256
#define RB2K_DD_HOST_SURFACES 1
#define RB2K_DD_NATIVE_D3D7 2
#define RB2K_DD_Z16_STORAGE 4
#define RB2K_DD_Z16_RENDER 8
#define RB2K_DD_PLAIN_SURFACES 16   /* plain 2D offscreen surfaces too */
#define RB2K_DD_D3D8 32             /* the Direct3D 8 driver interface */
#define RB2K_DD_VERTEX_SHADERS 64   /* vertex shaders on the host GPU */
#define RB2K_DD_Z24S8 128           /* depth buffers of 24 bits with 8 of stencil */
/* What a draw packet's vertices are, taken in order: triangles, lines (two each) or points. */
#define RB2K_PRIM_TRIANGLES 0
#define RB2K_PRIM_LINES 1
#define RB2K_PRIM_POINTS 2
/* Point draws: sprites (texture coordinates replaced across the point), and a
 * size per vertex from the vertex program in place of pointSize. */
#define RB2K_POINT_SPRITE 1
#define RB2K_POINT_PER_VERTEX 2
/* Fixed-function points whose sizes the host vertex shader works out (RB2K_D3D8_DRAW only, object
 * space or transformed, with RB2K_POINT_PER_VERTEX): each vertex brings a size as the first
 * component of the draw's last coordinate set (coordSets is at least 2), and the result is kept
 * within pointRange. With RB2K_POINT_SCALED (object space only) the size is first scaled by the
 * distance d from the eye, as D3DRS_POINTSCALEENABLE asks: viewport height x size x
 * sqrt(1 / (A + B d + C d d)), pointScale holding A, B and C. */
#define RB2K_POINT_SIZED 4
#define RB2K_POINT_SCALED 8
#define RB2K_POINT_SIZE_MAX 0x42800000UL    /* 64.0 */
#define RB2K_DD_D3D9_DDI 256        /* the Direct3D 9 driver interface (with vertex shaders) */
#define RB2K_DD_HOST_BUFFERS 512    /* vertex and index buffers kept on the host (with vertex shaders) */
#define RB2K_DD_LARGE_DRAW_QUEUE 1024   /* accepts a 256 KiB payload in D3D7_DRAWS */
#define RB2K_DD_DRAWS_AT 2048           /* accepts IOCTL_RB2K_D3D7_DRAWS_AT */
#define RB2K_DD_TL_PACKED 4096          /* RippleTlPacked: transformed vertices are repacked field by field as before (measuring) */
#define RB2K_DD_FF_HOST 8192            /* object-space fixed-function draws on host buffers (transform 4); RippleD3D8FfHost=0 turns it off */
#define RB2K_DD_XF_HOST 16384           /* and transformed-vertex draws too (field 0 FLOAT4); RippleD3D8XfHost=0 turns it off */
#define RB2K_DD_OCCLUSION 32768         /* Direct3D 9 occlusion queries (IOCTL_RB2K_D9_QUERIES); RippleD3D9Occlusion=0 turns it off */
#define RB2K_DD_IOCTL(n) CTL_CODE(FILE_DEVICE_VIDEO,n,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define IOCTL_RB2K_DD_QUERY   RB2K_DD_IOCTL(0x901)
#define IOCTL_RB2K_DD_CREATE  RB2K_DD_IOCTL(0x902)
#define IOCTL_RB2K_DD_FILL    RB2K_DD_IOCTL(0x903)
#define IOCTL_RB2K_DD_READ    RB2K_DD_IOCTL(0x904)
#define IOCTL_RB2K_DD_WRITE   RB2K_DD_IOCTL(0x905)
#define IOCTL_RB2K_DD_DESTROY RB2K_DD_IOCTL(0x906)
#define IOCTL_RB2K_DD_COPY    RB2K_DD_IOCTL(0x907)
#define IOCTL_RB2K_DD_PRESENT RB2K_DD_IOCTL(0x908)
/* As a present, into the page it names, now: neither paced nor shown (a lock of a full-screen
 * chain's surface wants what Direct3D drew into its image; issue 327). */
#define IOCTL_RB2K_DD_PAGE_COPY RB2K_DD_IOCTL(0x930)
/* What the miniport holds on the host right now (issue 457: does a program leave anything
 * behind?). No input; RB2K_DD_ALIVE out. Also the display escape RB2K_DD_ALIVE_ESCAPE. */
#define IOCTL_RB2K_DD_ALIVE RB2K_DD_IOCTL(0x931)
#define RB2K_DD_ALIVE_ESCAPE 0x52420025
typedef struct {
    ULONG images, imageSlots, imageBytes;    /* DirectDraw images (each a colour or depth context): the count kept, slots with an id, their pixels' bytes */
    ULONG textures, textureSlots, textureBytes, textureBudget;  /* Direct3D textures: count kept, slots with an id, bytes against the budget */
    ULONG textureAttachments;                /* texture-to-context attachments, summed */
    ULONG programs, programBytes;            /* Direct3D 8/9 shader programs (TGSI text in pool memory) */
    ULONG buffers, bufferBytes, keptBuffers, keptBytes;   /* host vertex/index buffers, and freed arenas kept */
    ULONG queries;                           /* occlusion query slots with a host resource */
    ULONG rvdContexts, memoryResource, nextId;   /* OpenGL contexts; the desktop's resource; the next host resource id */
    ULONG ffKeys, elementSets;               /* fixed-function shaders and host-buffer vertex elements made, over all contexts */
    /* The present path's state (issue 457: is anything left set after a program?). flags: bit 0
     * memoryChain, 1 chainLive, 2 presentArmed, 3 presentHeld, 4 newestValid, 5 cpuPage[0],
     * 6 cpuPage[1], 7 memoryPendingSet, 8 memoryArmed, 9 primaryInMemory, 10 frameMarks, 11 glEnabled,
     * 12 glDesktop.visible. */
    ULONG memoryGlContext, memoryStale, presentCache, flags;
    ULONG presents, presentReadbacks, presentBytes, presentCount, presentIntervalUs;
    ULONG memoryBack, memoryVisible, visiblePage, logicalPage, newestPage;
    ULONG memoryUploads, memoryPixelsSent, memoryPresents, memoryFailures;
    ULONG primaryWidth, primaryHeight, primaryBits, glScanout;
} RB2K_DD_ALIVE;
#define IOCTL_RB2K_DD_UNIFORM RB2K_DD_IOCTL(0x909)
#define IOCTL_RB2K_DD_FLIP_INFO RB2K_DD_IOCTL(0x90a)
#define IOCTL_RB2K_DD_FLIP      RB2K_DD_IOCTL(0x90b)
#define IOCTL_RB2K_DD_FLIP_RELEASE RB2K_DD_IOCTL(0x90c)
#define IOCTL_RB2K_DD_FLIP_ACQUIRE RB2K_DD_IOCTL(0x90d)
#define IOCTL_RB2K_D3D7_CLEAR RB2K_DD_IOCTL(0x913)
#define IOCTL_RB2K_D3D7_PROFILE RB2K_DD_IOCTL(0x914)
#define IOCTL_RB2K_D3D7_FLUSH RB2K_DD_IOCTL(0x915)
#define IOCTL_RB2K_D3D7_COMPLETED RB2K_DD_IOCTL(0x916)
#define IOCTL_RB2K_D3D7_FLIGHT RB2K_DD_IOCTL(0x917)
#define IOCTL_RB2K_DD_CREATE_Z16 RB2K_DD_IOCTL(0x918)
#define IOCTL_RB2K_DD_CREATE_Z24S8 RB2K_DD_IOCTL(0x922)
#define IOCTL_RB2K_DD_STRETCH RB2K_DD_IOCTL(0x923)
#define IOCTL_RB2K_D3D7_ZCLEAR RB2K_DD_IOCTL(0x919)
#define IOCTL_RB2K_D3D7_DRAW RB2K_DD_IOCTL(0x91b)
#define IOCTL_RB2K_D3D7_TEXTURE RB2K_DD_IOCTL(0x91c)
#define IOCTL_RB2K_D3D7_TEXTURE_FREE RB2K_DD_IOCTL(0x91d)
/* Several draws to one target: the target id, then records of a ULONG byte
 * count and an RB2K_D3D7_DRAW holding that many bytes (header and vertices). */
#define IOCTL_RB2K_D3D7_DRAWS RB2K_DD_IOCTL(0x91e)
/* The same request with the payload left where it is: the input names the display driver's
 * queue. A buffered request copies its input once more, 20 MB a frame in 3DMark03's CPU Test 2.
 * The miniport reads the queue in the calling thread, at PASSIVE_LEVEL, before it returns. */
#define IOCTL_RB2K_D3D7_DRAWS_AT RB2K_DD_IOCTL(0x93f)
typedef struct { const void *queue; ULONG bytes; } RB2K_D7_DRAWS_AT;
#define RB2K_D7_DRAWS_BYTES (64UL * 1024)
#define RB2K_D7_LARGE_DRAWS_BYTES (256UL * 1024)
/* Direct3D 8 pixel shaders. PROGRAM takes an RB2K_D3D8_PROGRAM and returns
 * the program id; PROGRAM_FREE takes the id. A shader draw goes into the
 * same queue as an RB2K_D3D8_DRAW whose byte count has RB2K_D8_RECORD set. */
#define IOCTL_RB2K_D3D8_PROGRAM RB2K_DD_IOCTL(0x920)
#define IOCTL_RB2K_D3D8_PROGRAM_FREE RB2K_DD_IOCTL(0x921)
/* A cube map render target: its six faces are colour images, each drawn into like any target; the
 * faces in mask are copied into the host cube texture (made when texture is 0), whose id comes back. */
#define IOCTL_RB2K_D7_CUBE_SYNC RB2K_DD_IOCTL(0x924)
typedef struct { ULONG texture, side, mask, images[6]; } RB2K_D7_CUBE_SYNC;
/* A program id is a serial number above the program's slot plus one (12 bits), so a freed id is
 * never reused and its slot is read from it. */
#define RB2K_D8_PROGRAMS 1024
#define RB2K_D8_PROGRAM_SLOT_BITS 12
#define RB2K_D8_PROGRAM_SLOT(id) (((id) & ((1UL << RB2K_D8_PROGRAM_SLOT_BITS) - 1)) - 1)
typedef char rb2k_d8_program_slots_fit[RB2K_D8_PROGRAMS < (1UL << RB2K_D8_PROGRAM_SLOT_BITS) ? 1 : -1];
#define RB2K_D8_PROGRAM_BYTES 8192
#define RB2K_D8_STAGES 8            /* texture coordinate sets, and the stages of the fixed-function pipeline */
#define RB2K_D8_SAMPLERS 16         /* samplers of a pixel program (shader model 2 has s0..s15) */
#define RB2K_D8_VERTICES 48
#define RB2K_D8_RECORD 0x80000000UL
/* samplers: the texture stages the program samples; text: TGSI, zero-terminated. */
typedef struct { ULONG samplers; char text[RB2K_D8_PROGRAM_BYTES]; } RB2K_D3D8_PROGRAM;
/* A transformed or object-space position as for RB2K_D3D7_VERTEX, the packed
 * colours, the IEEE normal, and four IEEE components of each texture
 * coordinate set. A draw carries only its first coordSets sets, so its
 * vertices are RB2K_D8_VERTEX_WORDS(coordSets) words apart. */
typedef struct { ULONG x, y, z, rhw, diffuse, specular, nx, ny, nz, tc[RB2K_D8_STAGES][4]; } RB2K_D3D8_VERTEX;
#define RB2K_D8_VERTEX_WORDS(sets) (9UL + 4UL * (sets))
/* Draws with a vertex program (transform 2) carry the vertex shader's
 * constants c0..c(vertexConstants-1) and then each vertex's words as the
 * stream holds them, vertexWords apart (whole constants). The program reads
 * c0 at constant RB2K_D8_VS_CONST_BASE. */
#define RB2K_D8_VS_CONST_BASE 19
#define RB2K_D8_VS_CONSTANTS 256
#define RB2K_D8_VS_VERTEX_WORDS 64
#define RB2K_D8_RECORD_WORDS 4096
/* The first seven words match RB2K_D3D7_DRAW. Constants are c0..c7 (or
 * c0..c31) as IEEE words; samplers and borders are encoded as in
 * RB2K_D3D7_DRAW. */
typedef struct {
    ULONG target, depth, count;
    ULONG primitive;                /* RB2K_PRIM_*; count is a multiple of its vertices */
    ULONG pointSize, pointFlags;    /* points: IEEE size, RB2K_POINT_* */
    ULONG depthState, alphaTest, blend, cull;
    ULONG stencil, stencilRef;      /* RB2K_STENCIL_ON etc.; reference, masks */
    ULONG program;
    ULONG coordSets;                /* 0..RB2K_D8_STAGES */
    ULONG textures[RB2K_D8_SAMPLERS], samplers[RB2K_D8_SAMPLERS], borders[RB2K_D8_SAMPLERS];
    ULONG constantCount;            /* 8 for version 1 programs (16 with texbem), 32 for shader model 2 */
    ULONG constants[32][4];
    ULONG fog, fogColor, fogStart, fogEnd, fogDensity;   /* as in RB2K_D3D7_DRAW */
    ULONG transform;                /* 0 transformed, 1 object space, 2 vertex program, 3 vertex program on host buffers,
                                     * 4 object space on host buffers (RB2K_D8_FF_FIELDS) */
    ULONG matrices[3][16];
    ULONG viewport[6];
    /* The Direct3D 9 scissor test: when scissorOn, only pixels inside the rectangle (left, top,
     * right, bottom, at most 8192) are drawn, as well as inside the viewport. */
    ULONG scissorOn, scissor[4];
    ULONG vertexProgram, vertexConstants, vertexWords;   /* transform 2 */
    /* With RB_VS_FLOW programs: i0..i15 as floats (count, start, step) and b0..b15 as 1 or 0 in w,
     * sent as CONST[3..18]. */
    ULONG flowConstants[16][4];
    /* User clip planes (D3DRS_CLIPPLANEENABLE bits, IEEE planes): in clip space for vertex programs
     * (transform 2), in world space for object-space draws; pretransformed draws are not clipped. */
    ULONG clipMask, clipPlanes[6][4];
    /* RB2K_POINT_SIZED: the smallest and largest size; RB2K_POINT_SCALED: A, B and C (IEEE). */
    ULONG pointRange[2], pointScale[3];
    /* Lighting as in RB2K_D3D7_DRAW (object space only); specular adds
     * the lit specular colour. */
    ULONG lighting, lightCount, lightFlags, ambient, specular;
    ULONG material[17];
    ULONG lights[8][26];
    ULONG vertices[RB2K_D8_RECORD_WORDS];
} RB2K_D3D8_DRAW;
typedef char rb2k_d8_record_fits[RB2K_D8_VERTICES * RB2K_D8_VERTEX_WORDS(RB2K_D8_STAGES) <= RB2K_D8_RECORD_WORDS &&
    4 * RB2K_D8_VS_CONSTANTS + RB2K_D8_VERTICES * RB2K_D8_VS_VERTEX_WORDS <= RB2K_D8_RECORD_WORDS ? 1 : -1];

/* ---- Vertex and index buffers kept on the host ----
 * A program's vertex and index buffers as host buffers, so that a draw names its vertices
 * instead of carrying them. BUFFER_CREATE takes an RB2K_D8_BUFFER_CREATE and returns the
 * buffer's id (a serial number above its slot plus one); BUFFER_FREE takes the id.
 *
 * Bytes reach a buffer through upload records in the draw queue, in order with the draws: a
 * record whose count word has RB2K_D8_UPLOAD set holds an RB2K_D8_UPLOAD_HEADER and the bytes,
 * rounded up to whole words.
 *
 * A vertex program for such draws reads vertex attributes (RB_VS_ATTRIBUTES in d3d8_ps.h). It is
 * given with VPROGRAM as an RB2K_D3D8_VPROGRAM: the elements its inputs IN[0..] are fetched from
 * (RB_VS_ELEMENT words) before the text; the answer and PROGRAM_FREE are as for PROGRAM.
 *
 * A draw with transform 3 uses one: after the vertex shader's constants its record holds an
 * RB2K_D8_BUFFER_DRAW in place of vertices, and its count is that record's count. */
#define IOCTL_RB2K_D8_BUFFER_CREATE RB2K_DD_IOCTL(0x925)
#define IOCTL_RB2K_D8_BUFFER_FREE RB2K_DD_IOCTL(0x926)
#define IOCTL_RB2K_D3D8_VPROGRAM RB2K_DD_IOCTL(0x927)
/* BUFFER_DIRECT: the display driver writes a buffer's new bytes where the host reads them, with
 * no copy in between. It takes an RB2K_D8_BUFFER_DIRECT (buffer id and render target), attaches
 * the buffer to the target's context and answers with an RB2K_D8_BUFFER_DIRECT_REPLY: the
 * buffer's host resource and the miniport's open frame, which stays where it is for the
 * driver's life. While frame->target is that render target and frame->words is not NULL, the
 * display driver may put an inline write for that resource at frame->words + frame->count
 * (RB2K_D7_INLINE_WRITE_WORDS header words, then the bytes in whole words, see
 * rb_gpu_buffer_write) and add its words to frame->count, as long as the count stays within
 * `capacity`. Such a write runs on the host before draws still waiting in the draw queue, so it
 * is only for bytes no earlier draw reads: a stream arena's next free bytes. Both drivers run
 * under the display's lock; the miniport changes the frame only inside a request.
 * ERROR_NOT_SUPPORTED when it is switched off (RippleD3D7DirectUploads=0). */
#define IOCTL_RB2K_D8_BUFFER_DIRECT RB2K_DD_IOCTL(0x928)
typedef struct { ULONG buffer, target; } RB2K_D8_BUFFER_DIRECT;
typedef struct { ULONG target, count; ULONG *words; } RB2K_D7_OPEN_FRAME;   /* target: an image id, 0 for none */
typedef struct { ULONG resource, capacity; RB2K_D7_OPEN_FRAME *frame; } RB2K_D8_BUFFER_DIRECT_REPLY;
#define RB2K_D7_INLINE_WRITE_WORDS 12
#define RB2K_D8_BUFFERS 4096
#define RB2K_D8_BUFFER_SLOT_BITS 13
#define RB2K_D8_BUFFER_SLOT(id) (((id) & ((1UL << RB2K_D8_BUFFER_SLOT_BITS) - 1)) - 1)
typedef char rb2k_d8_buffer_slots_fit[RB2K_D8_BUFFERS < (1UL << RB2K_D8_BUFFER_SLOT_BITS) ? 1 : -1];
#define RB2K_D8_BUFFER_BYTES (64UL << 20)   /* the largest buffer */
enum { RB2K_D8_BUFFER_VERTEX, RB2K_D8_BUFFER_INDEX, RB2K_D8_BUFFER_KINDS };
typedef struct { ULONG bytes, kind; } RB2K_D8_BUFFER_CREATE;
/* With the kind: a stream arena, whose bytes are all written before they are read. The miniport
 * may hand out the host buffer of a freed one again instead of making a new one. */
#define RB2K_D8_BUFFER_STREAM 0x100UL
#define RB2K_D8_UPLOAD 0x40000000UL
typedef struct { ULONG target, buffer, offset, bytes; } RB2K_D8_UPLOAD_HEADER;
/* ---- Direct3D 9 occlusion queries ----
 * The miniport has RB2K_D9_QUERIES query slots, shared by all display driver contexts. A query
 * record in the draw queue (count word with both RB2K_D8_RECORD and RB2K_D8_UPLOAD set) holds an
 * RB2K_D9_QUERY_OP: BEGIN starts counting the samples that pass for the target's draws after it,
 * END stops it and asks the host for the count. The host writes the count into guest memory when
 * its GPU has it, before it answers the next fence; QUERIES (input: a ULONG, nonzero to send the
 * open frame's end with a fence when an ended query waits for one) answers an
 * RB2K_D9_QUERY_RESULTS: a bit for each slot whose count is known, and the counts. A slot's
 * count is known until its next BEGIN. */
#define RB2K_D9_QUERIES 64
#define RB2K_D9_QUERY_RECORD (RB2K_D8_RECORD | RB2K_D8_UPLOAD)
enum { RB2K_D9_QUERY_BEGIN = 1, RB2K_D9_QUERY_END = 2 };
typedef struct { ULONG target, op, slot; } RB2K_D9_QUERY_OP;
#define IOCTL_RB2K_D9_QUERIES RB2K_DD_IOCTL(0x929)
typedef struct { ULONG known[RB2K_D9_QUERIES / 32], counts[RB2K_D9_QUERIES]; } RB2K_D9_QUERY_RESULTS;
#define RB2K_D8_ELEMENTS 16
/* An element word: the declaration type (0..7: FLOAT1..FLOAT4, D3DCOLOR, UBYTE4, SHORT2, SHORT4),
 * the stream, and the byte offset in the stream's vertex (RB_VS_ELEMENT in d3d8_ps.h). */
#define RB2K_D8_ELEMENT_TYPE(e) ((e) & 0xff)
#define RB2K_D8_ELEMENT_STREAM(e) (((e) >> 8) & 0xff)
#define RB2K_D8_ELEMENT_OFFSET(e) ((e) >> 16)
#define RB2K_D8_STREAMS 8
typedef struct { ULONG elementCount, elements[RB2K_D8_ELEMENTS]; char text[RB2K_D8_PROGRAM_BYTES]; } RB2K_D3D8_VPROGRAM;
typedef struct {
    ULONG mode;                 /* Gallium's primitive: 0 points, 1 lines, 3 line strip, 4 triangles, 5 strip, 6 fan */
    ULONG start, count;         /* the first vertex (0 for an indexed draw), and how many vertices or indices */
    LONG bias;                  /* indexed: added to each index */
    ULONG minIndex, maxIndex;   /* indexed: the vertices the indices reach, before the bias */
    /* indexSize 0: not indexed; else 2 or 4 bytes an index, read from indexOffset bytes into
     * the index buffer on (the host has no first index apart from that). */
    ULONG indexBuffer, indexSize, indexOffset;
    ULONG streams;              /* a bit for each stream given */
    struct { ULONG buffer, stride, offset; } stream[RB2K_D8_STREAMS];
} RB2K_D8_BUFFER_DRAW;
#define RB2K_D8_BUFFER_DRAW_WORDS (sizeof(RB2K_D8_BUFFER_DRAW) / sizeof(ULONG))
/* A draw with transform 4 is an object-space fixed-function draw (as transform 1, lit or not)
 * whose vertices stay in host buffers: its record holds, in place of vertices, an
 * RB2K_D8_BUFFER_DRAW and then RB2K_D8_FF_FIELDS element words (RB2K_D8_ELEMENT_*), one for each
 * field of the vertex the fixed-function vertex shaders read, or RB2K_D8_FF_ABSENT for a field the
 * vertex lacks (the shader then uses Direct3D's default). Fields without lighting: position,
 * diffuse, specular, then coordinate sets 0..7 for the stages; with lighting: position, diffuse,
 * specular, set 0, the normal, sets 1..7. The position is FLOAT3, colours D3DCOLOR, the normal
 * FLOAT3. vertexConstants is 0 and count is the draw's count, as for transform 3. */
#define RB2K_D8_FF_FIELDS 12
#define RB2K_D8_FF_ABSENT 0xffffffffUL
/* In a set's field: the stage transforms it, so a set of one or two floats is padded as Direct3D
 * pads it, (u, 1, 0, 0) or (u, v, 1, 0), not as a vertex fetch does. The type is the rest. */
#define RB2K_D8_FF_PADDED 0x80UL
#define RB2K_D8_FF_TYPE(e) ((e) & 0x7f)
#define RB2K_D8_FF_WORDS (RB2K_D8_BUFFER_DRAW_WORDS + RB2K_D8_FF_FIELDS)
typedef struct { ULONG clears, triangles; } RB2K_D3D7_COMPLETED;
#define RB2K_D3D7_VERTICES 96
/* IEEE transformed position, packed Direct3D diffuse and specular colours,
 * the stage-zero texture coordinate and, for lit draws, the IEEE normal. The
 * last pair is stage one's texture coordinate. */
typedef struct { ULONG x, y, z, rhw, diffuse, specular, u, v, nx, ny, nz, u1, v1; } RB2K_D3D7_VERTEX;
#define RB2K_D7_LIGHTS 8
/* Lighting flags: normalize normals, local viewer, then the Direct3D material
 * source (D3DMCS_*, already resolved against the vertex format) of the
 * diffuse, specular, ambient and emissive colours, two bits each. */
#define RB2K_D7_NORMALIZE 1
#define RB2K_D7_LOCAL_VIEWER 2
#define RB2K_D7_SOURCE_SHIFT 4
/* Fog: the factor comes from the specular alpha, from the camera-space
 * depth of each vertex (T&L only), or from each pixel's depth (table fog,
 * the depth z or, when the projection is perspective, w); then the
 * D3DFOGMODE of the computed kinds, range fog and w-based table fog. */
#define RB2K_D7_FOG_ALPHA 1
#define RB2K_D7_FOG_VERTEX 2
#define RB2K_D7_FOG_TABLE 3
#define RB2K_D7_FOG_MODE_SHIFT 4
#define RB2K_D7_FOG_RANGE 0x100
#define RB2K_D7_FOG_W 0x200
/* The low three depth-state bits are D3DCMPFUNC minus one. Disabled depth
 * uses zero. The other words keep Direct3D's own values; the miniport
 * validates each one before it creates a host object for it. */
#define RB2K_Z_ENABLE 16
#define RB2K_Z_WRITE 8
#define RB2K_D7_ON 0x80000000UL
/* In a blend word: the render target keeps alpha, so destination alpha is
 * its own (without it, Direct3D reads it as one). */
#define RB2K_BLEND_DEST_ALPHA 0x10000UL
/* In a blend word: the colour channels not written (D3DRS_COLORWRITEENABLE inverted:
 * red, green, blue, alpha from bit 20), with or without RB2K_D7_ON. */
#define RB2K_BLEND_NO_WRITE_SHIFT 20
#define RB2K_BLEND_NO_WRITE (15UL << RB2K_BLEND_NO_WRITE_SHIFT)
typedef struct {
    ULONG target, depth, count;
    ULONG primitive;    /* RB2K_PRIM_*; count is a multiple of its vertices */
    ULONG pointSize, pointFlags;    /* points: IEEE size (at most RB2K_POINT_SIZE_MAX), RB2K_POINT_* */
    ULONG depthState;
    ULONG alphaTest;    /* RB2K_D7_ON | D3DCMPFUNC << 8 | reference */
    ULONG blend;        /* RB2K_D7_ON | source D3DBLEND << 8 | destination D3DBLEND; channel mask bits */
    ULONG cull;         /* D3DCULL */
    ULONG stencil, stencilRef;  /* see RB2K_STENCIL_ON */
    ULONG colorStage;   /* D3DTEXTUREOP | first argument << 8 | second argument << 16 */
    ULONG alphaStage;
    ULONG specular;     /* nonzero adds the interpolated specular colour */
    ULONG factor;       /* D3DRENDERSTATE_TEXTUREFACTOR */
    ULONG texture;      /* host texture, zero for none */
    ULONG sampler;      /* address U | V << 4 | MAG << 8 | MIN << 12, Direct3D values */
    ULONG border;
    /* Nonzero: positions are in object space, with w 1, and the host
     * applies the world, view and projection matrices (Direct3D row-major,
     * IEEE words) and the viewport (pixels; minimum and maximum z as IEEE). */
    ULONG transform;
    ULONG matrices[3][16];
    ULONG viewport[6];
    ULONG scissorOn, scissor[4];   /* the Direct3D 9 scissor test, as in RB2K_D3D8_DRAW */
    ULONG clipMask, clipPlanes[6][4];   /* user clip planes, as in RB2K_D3D8_DRAW */
    /* Nonzero with transform: light the vertices with the D3DMATERIAL7, the
     * D3DRENDERSTATE_AMBIENT colour and the first lightCount D3DLIGHT7s. */
    ULONG lighting, lightCount, lightFlags, ambient;
    ULONG material[17];
    ULONG lights[RB2K_D7_LIGHTS][26];
    /* Fog kind and flags as above, D3DRENDERSTATE_FOGCOLOR, and the IEEE
     * start, end and density render states. */
    ULONG fog, fogColor, fogStart, fogEnd, fogDensity;
    /* Texture stage one: colour and alpha words as for stage zero, where an
     * argument may also be the current colour; zero when the stage is off. */
    ULONG stage1Color, stage1Alpha, texture1, sampler1, border1;
    RB2K_D3D7_VERTEX vertices[RB2K_D3D7_VERTICES];
} RB2K_D3D7_DRAW;
/* Texels are tightly packed B8G8R8A8 rows of one mipmap level; width and
 * height are the top level's and y and rows count within the level. A zero
 * id creates a texture of the given size and levels from row zero of level
 * zero; the reply is the texture id. */
#define RB2K_D7_TEXTURES 1024
#define RB2K_D7_TEXTURE_SIDE 2048
/* The largest volume texture side (also its depth). */
#define RB2K_D7_VOLUME_SIDE 256
#define RB2K_D7_UPLOAD_BYTES (256UL * 1024)
#define RB2K_D7_LEVELS 12
/* format: 0 for ARGB texels, RB2K_D7_BLOCKS_DXT* for rows of 4x4 blocks as
 * the program wrote them (y a multiple of 4), or RB2K_D7_TEXELS_* for signed
 * texels as they are (bump maps); the miniport answers texture id zero when
 * the host cannot sample that format. */
/* faces: 1, or 6 for a cube map (square), face 0..5 in Direct3D's order.
 * depth: a volume's slices at level zero (each level has half as many, at
 * least one), with face the slice; 0 or 1 otherwise. */
typedef struct { ULONG id, target, width, height, y, rows, levels, level, format, face, faces, depth; } RB2K_D3D7_TEXTURE;
/* A texture id in a draw record with this bit names an image instead: a
 * render target texture, sampled as it is on the host. */
#define RB2K_TEXTURE_IMAGE 0x40000000UL
#define RB2K_D7_BLOCKS_DXT1 1
#define RB2K_D7_BLOCKS_DXT3 2
#define RB2K_D7_BLOCKS_DXT5 3
#define RB2K_D7_TEXELS_V8U8 4       /* two signed bytes, u then v */
#define RB2K_D7_TEXELS_Q8W8V8U8 5   /* four signed bytes, u v w q */
#define RB2K_D7_UPLOAD_FORMATS 6
/* An upload format's block: its side in texels, and its bytes. */
#define RB2K_D7_BLOCK_SIDE(f) ((f) >= RB2K_D7_BLOCKS_DXT1 && (f) <= RB2K_D7_BLOCKS_DXT5 ? 4 : 1)
#define RB2K_D7_BLOCK_BYTES(f) ((f) == RB2K_D7_BLOCKS_DXT1 ? 8 : (f) == RB2K_D7_BLOCKS_DXT3 || (f) == RB2K_D7_BLOCKS_DXT5 ? 16 : \
                                (f) == RB2K_D7_TEXELS_V8U8 ? 2 : 4)
typedef struct { ULONG target, depth, flags, color, depthBits, stencil; } RB2K_D3D7_ZCLEAR;
enum { RB2K_CLEAR_COLOR = 1, RB2K_CLEAR_DEPTH = 2, RB2K_CLEAR_STENCIL = 4 };
/* Stencil state of a draw (both faces): RB2K_STENCIL_ON, the comparison
 * (D3DCMP_* - 1) in bits 0-2 and the fail, depth-fail and pass operations
 * (Gallium's PIPE_STENCIL_OP_*) in bits 4-6, 8-10 and 12-14; and the
 * reference value, read mask and write mask in bytes 0, 1 and 2. */
#define RB2K_STENCIL_ON 0x80000000UL
typedef struct {
    ULONG maxBytes, slots;
    ULONG hostFills, readbacks, uploads, hostCopies;
    ULONG presents, presentReadbacks, presentBytes;
    ULONG gpuSurfaces;      /* host-surface and native D3D7 capability bits */
    ULONG textureBudget, textureBytes;   /* host textures: the most bytes (RippleTextureMB) and those in use */
} RB2K_DD_CAPS;
typedef struct { ULONG width, height; } RB2K_DD_CREATE;
typedef struct { ULONG id, color; } RB2K_DD_FILL;
typedef struct { ULONG source, destination; } RB2K_DD_COPY;
/* One visible rectangle, in source and primary pixel coordinates. */
typedef struct { ULONG source, srcX, srcY, dstX, dstY, width, height; } RB2K_DD_PRESENT;
typedef struct { ULONG left, top, right, bottom; } RB2K_RECT;
/* A scaled copy of a rectangle of one colour image into a rectangle of another, point-sampled or
 * linear (StretchRect of a Direct3D 9 runtime). Both rectangles lie inside their images. */
typedef struct { ULONG source, destination; RB2K_RECT from, to; ULONG linear; } RB2K_DD_STRETCH;
enum { RB2K_CPU_READ, RB2K_CPU_DRAW, RB2K_CPU_REPLACE };
#define RB2K_GL_MAX_RECTS 32
enum { RB2K_FRAME_BATCH, RB2K_FRAME_PER_RECT, RB2K_FRAME_INLINE_UPLOADS };
typedef struct {
    ULONG context, source, width, height;
    LONG originX, originY;
    ULONG count, mode;
    RB2K_RECT rects[RB2K_GL_MAX_RECTS];
} RB2K_GL_FRAME;
typedef struct {
    ULONG frames, readbacks, uploads, readbackPixels, fullFrameReads;
    ULONG lastReadWidth, lastReadHeight;
} RB2K_GL_STATS;
enum { RB2K_GL_READ_PART, RB2K_GL_READ_FRAME, RB2K_GL_UPLOAD, RB2K_GL_COPY,
       RB2K_GL_FLUSH, RB2K_GL_TIME_COUNT };
typedef struct { LONGLONG ticks; ULONG calls, failed; } RB2K_GL_TIME;
typedef struct {
    LONGLONG frequency;
    RB2K_GL_TIME operations[RB2K_GL_TIME_COUNT];
} RB2K_GL_TIMING;
enum { RB2K_PAINT_INITIAL, RB2K_PAINT_COPY_BITMAP, RB2K_PAINT_COPY_DESKTOP,
       RB2K_PAINT_BLT, RB2K_PAINT_MASKBLT, RB2K_PAINT_TEXT, RB2K_PAINT_STROKE,
       RB2K_PAINT_FILL, RB2K_PAINT_STROKE_FILL, RB2K_PAINT_COUNT };
#define RB2K_GL_WRITERS 24
typedef struct {
    ULONG tag, uploads, small, excluded, width, height;
    ULONGLONG pixels;
} RB2K_GL_WRITER;
typedef struct {
    LONGLONG frequency, attachTicks, fenceTicks, detachTicks;
    ULONG rectangles, fences, otherUploads;
    RB2K_GL_WRITER writers[RB2K_GL_WRITERS];
    ULONG inlineBatches, inlineRects;
} RB2K_GL_PROFILE;
/* Input is a surface ID. A known value supplies every byte of a writable lock. */
typedef struct { ULONG known, color; } RB2K_DD_UNIFORM;
#endif
