/* The NT5 fixed-function path takes transformed Direct3D 7 vertices with
 * one texture stage. Positions are IEEE words in the guest. The vertex
 * shader performs the 9x screen-to-clip transform on the host. Colours
 * interpolate in screen space and texture coordinates with perspective.
 * A batch fits a control packet and needs no separate guest vertex resource.
 * Each colour context keeps small tables of the state objects and fragment
 * shaders it has created, keyed by validated Direct3D values. */
#include <miniport.h>
#include <devioctl.h>
#include <winerror.h>
#include <ntddvdeo.h>
#include <video.h>
#include "gpu_transport.h"
#include <virgl_hw.h>
#include <virgl_protocol.h>

enum {
    Raster = 9, Elements = 5, VertexShader = 6, ObjectShader = 7, LitShader = 8, DsaBase = 16, BlendBase = 32,
    SamplerBase = 48, Sampler1Base = 56, ShaderBase = 64, TextureView = 80, TextureView1 = 81,
    PsVertexShader = 82, PsObjectShader = 83, PsSamplerBase = 96, PsLitShader = 112,
    ObjectClipShader = 113, LitClipShader = 114, PsObjectClipShader = 115, PsLitClipShader = 116,
    /* The same five shaders for points whose sizes they work out (RB2K_POINT_SIZED): transformed,
     * object space, object space with clip planes, lit, lit with clip planes. */
    PsPointShaderBase = 117, PsPointShaders = 5,
    PsViewBase = 128,       /* a view for each sampler of a pixel program: 128..143 */
    PointRaster = 160,
    /* Vertex and pixel programs: a host shader for each program slot, and boundVertex's value
     * for one (above the fixed vertex shaders' bits). */
    ProgramBase = 0x10000, ProgramBound = 0x10000,
    ElementsBase = 0x20000,     /* the vertex elements of a vertex program for host buffers, by its slot */
    /* Object-space draws on host buffers (transform 4): the vertex shader and elements of each
     * ffKeys entry; boundVertex holds FfShaderBase plus the entry, boundElements FfElementsBound
     * plus it. */
    FfShaderBase = 0x30000, FfElementsBase = 0x30100, FfElementsBound = 0x2000
};
enum { PointBound = 0x10000 };   /* boundRaster while the point rasterizer is bound */
/* SizedText: room for a vertex shader text with point_lines after it. */
enum { VertexStage = 0, FragmentStage = 1, PipePoints = 0, PipeLines = 1, PipeTriangles = 4, ShaderText = 2400, LitText = 8192,
       SizedText = LitText + 2048 };
/* Gallium's primitive for a packet's RB2K_PRIM_*, and its vertices each. */
#define PIPE_MODE(primitive) ((primitive) == RB2K_PRIM_POINTS ? PipePoints : (primitive) == RB2K_PRIM_LINES ? PipeLines : PipeTriangles)
#define PRIM_VERTICES(primitive) ((primitive) == RB2K_PRIM_POINTS ? 1u : (primitive) == RB2K_PRIM_LINES ? 2u : 3u)
/* One numbering for all the objects of a colour context (see RB2K_D7_COLOR_VIEW): the depth view
 * once had the lit vertex shader's number, and when the depth buffer went to another target the
 * shader went with its view. */
typedef char views_apart[RB2K_D7_COLOR_VIEW < Elements && RB2K_D7_DEPTH_VIEW < Elements &&
                         RB2K_D7_COLOR_VIEW != RB2K_D7_DEPTH_VIEW ? 1 : -1];
typedef char sampler_handles_fit[Sampler1Base + RB2K_D7_SAMPLER_KEYS <= ShaderBase &&
                                 SamplerBase + RB2K_D7_SAMPLER_KEYS <= Sampler1Base ? 1 : -1];

/* Direct3D 7 values used on the wire (d3dtypes.h). */
enum {
    TopDisable = 1, TopSelect1, TopSelect2, TopModulate, TopModulate2x, TopModulate4x, TopAdd,
    TopAddSigned, TopAddSigned2x, TopSubtract, TopAddSmooth, TopBlendDiffuse, TopBlendTexture,
    TopBlendFactor, TopBlendTexturePm, TopBlendCurrent, TopDot3 = 24
};
enum { ArgDiffuse = 0, ArgCurrent, ArgTexture, ArgFactor, ArgSpecular, ArgSelect = 15,
       ArgComplement = 0x10, ArgAlphaReplicate = 0x20 };
enum { CullNone = 1, CullCw, CullCcw };

/* The constant ranges below cover RB2K_D3D7_VERTICES (96) vertices of four
 * constants each: CONST[1..384] here, CONST[15..398] in object_lines. */
typedef char vertex_constants_match[RB2K_D3D7_VERTICES == 96 ? 1 : -1];
static const char vertex_shader[] =
    "VERT\nDCL SV[0], VERTEXID\nDCL CONST[0..384]\nDCL ADDR[0]\n"
    "DCL TEMP[0..2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
    "DCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\n"
    "IMM[0] FLT32 {0x3f000000, 0x3f800000, 0x40000000, 0x00000000}\n"
    "0: UADD TEMP[0].x, SV[0].xxxx, SV[0].xxxx\n"
    "1: UADD TEMP[0].x, TEMP[0].xxxx, TEMP[0].xxxx\n"
    "2: UARL ADDR[0].x, TEMP[0].xxxx\n"
    "3: MOV TEMP[1], CONST[ADDR[0].x+1]\n"
    "4: RCP TEMP[2].x, CONST[0].xxxx\n"
    "5: RCP TEMP[2].y, CONST[0].yyyy\n"
    "6: ADD TEMP[1].xy, TEMP[1], IMM[0].xxxx\n"
    "7: MUL TEMP[1].xy, TEMP[1], TEMP[2]\n"
    "8: MAD TEMP[1].xyz, TEMP[1], IMM[0].zzzz, -IMM[0].yyyy\n"
    "9: RCP TEMP[0].w, TEMP[1].wwww\n"
    "10: MUL OUT[0].xyz, TEMP[1], TEMP[0].wwww\n"
    "11: MOV OUT[0].w, TEMP[0].wwww\n"
    "12: MOV OUT[1], CONST[ADDR[0].x+2]\n"
    "13: MOV OUT[2], CONST[ADDR[0].x+3]\n"
    "14: MOV OUT[3], CONST[ADDR[0].x+4]\n15: END\n";

/* Object-space input: world, view and projection (CONST[1..12], each the
 * columns of a Direct3D row-major matrix), then the Direct3D viewport
 * (CONST[13] x, y, width, height; CONST[14] minimum and maximum z) mapped
 * into the full-target clip space the transformed path uses. The +1 is the
 * half-pixel shift of Direct3D's integer pixel centres. Vertices follow
 * from CONST[15], four constants each as in the transformed path. */
/* Also writes the fog depths GENERIC[3]: camera-space z and distance. */
static const char *const object_lines[] = {
    "UADD TEMP[0].x, SV[0].xxxx, SV[0].xxxx",
    "UADD TEMP[0].x, TEMP[0].xxxx, TEMP[0].xxxx",
    "UADD TEMP[0].x, TEMP[0].xxxx, IMM[1].xxxx",
    "UARL ADDR[0].x, TEMP[0].xxxx",
    "MOV TEMP[1], CONST[ADDR[0].x]",
    "DP4 TEMP[2].x, TEMP[1], CONST[1]",
    "DP4 TEMP[2].y, TEMP[1], CONST[2]",
    "DP4 TEMP[2].z, TEMP[1], CONST[3]",
    "DP4 TEMP[2].w, TEMP[1], CONST[4]",
    "DP4 TEMP[1].x, TEMP[2], CONST[5]",
    "DP4 TEMP[1].y, TEMP[2], CONST[6]",
    "DP4 TEMP[1].z, TEMP[2], CONST[7]",
    "DP4 TEMP[1].w, TEMP[2], CONST[8]",
    "DP4 TEMP[2].x, TEMP[1], CONST[9]",
    "DP4 TEMP[2].y, TEMP[1], CONST[10]",
    "DP4 TEMP[2].z, TEMP[1], CONST[11]",
    "DP4 TEMP[2].w, TEMP[1], CONST[12]",
    "MOV TEMP[5].x, TEMP[1].zzzz",
    "DP3 TEMP[5].y, TEMP[1], TEMP[1]",
    "RSQ TEMP[5].y, TEMP[5].yyyy",
    "RCP TEMP[5].y, TEMP[5].yyyy",
    "MOV TEMP[5].zw, IMM[0].zzzz",
    "MOV OUT[4], TEMP[5]",
    "RCP TEMP[3].x, CONST[0].xxxx",
    "RCP TEMP[3].y, CONST[0].yyyy",
    "MUL TEMP[4].xy, CONST[13].zwww, TEMP[3].xyyy",
    "MAD TEMP[3].zw, CONST[13].xxxy, IMM[0].yyyy, CONST[13].xxzw",
    "ADD TEMP[3].zw, TEMP[3], IMM[0].xxxx",
    "MAD TEMP[4].zw, TEMP[3], TEMP[3].xxxy, -IMM[0].xxxx",
    "MUL TEMP[1].x, TEMP[2].xxxx, TEMP[4].xxxx",
    "MAD OUT[0].x, TEMP[2].wwww, TEMP[4].zzzz, TEMP[1].xxxx",
    "MUL TEMP[1].y, TEMP[2].yyyy, -TEMP[4].yyyy",
    "MAD OUT[0].y, TEMP[2].wwww, TEMP[4].wwww, TEMP[1].yyyy",
    "ADD TEMP[3].x, CONST[14].yyyy, -CONST[14].xxxx",
    "MUL TEMP[3].x, TEMP[3].xxxx, IMM[0].yyyy",
    "MAD TEMP[3].y, CONST[14].xxxx, IMM[0].yyyy, -IMM[0].xxxx",
    "MUL TEMP[1].z, TEMP[2].zzzz, TEMP[3].xxxx",
    "MAD OUT[0].z, TEMP[2].wwww, TEMP[3].yyyy, TEMP[1].zzzz",
    "MOV OUT[0].w, TEMP[2].wwww",
    "MOV OUT[1], CONST[ADDR[0].x+1]",
    "MOV OUT[2], CONST[ADDR[0].x+2]",
    "MOV OUT[3], CONST[ADDR[0].x+3]",
    "END"
};

#define CREATE(kind,size) VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT,kind,size)
#define DESTROY(kind) VIRGL_CMD0(VIRGL_CCMD_DESTROY_OBJECT,kind,1)
#define BIND(kind) VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT,kind,1)
static const ULONG pipeline[] = {
    CREATE(VIRGL_OBJECT_VERTEX_ELEMENTS,VIRGL_OBJ_VERTEX_ELEMENTS_SIZE(0)),Elements,
    BIND(VIRGL_OBJECT_VERTEX_ELEMENTS),Elements
};

/* The constants a shader's text declares: N + 1 for "DCL CONST[0..N]" or "DCL CONST[N]", 0 for none. */
static ULONG declared_constants(const char *text, ULONG size)
{
    static const char key[] = "DCL CONST[";
    ULONG i, k, value;
    for (i = 0; i + sizeof(key) - 1 < size; ++i) {
        for (k = 0; k < sizeof(key) - 1 && text[i + k] == key[k]; ++k) ;
        if (k < sizeof(key) - 1) continue;
        i += k;
        for (;;) {
            value = 0;
            while (i < size && text[i] >= '0' && text[i] <= '9') value = value * 10 + (ULONG)(text[i++] - '0');
            if (i + 1 < size && text[i] == '.' && text[i + 1] == '.') { i += 2; continue; }
            return value + 1;
        }
    }
    return 0;
}

/* Issue 451: virglrenderer keeps a context's constants in a buffer as long as the longest
 * SET_CONSTANT_BUFFER it was sent, and on each draw gives the host GL the bound shader's whole
 * declared range (vrend_draw_bind_const_shader, glUniform4uiv). A draw sends only the constants it
 * uses (the vertex shaders declare room for 48 vertices), so a short buffer was read past its end;
 * on the RTX 3090 that once ran into an unmapped page and QEMU crashed in the NVIDIA driver. The
 * first shader of a context to declare more than the host holds room for therefore sends that many
 * zero constants once; the draw's own constants follow as before. */
static BOOLEAN const_room(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, ULONG stage,
                          const char *text, ULONG size)
{
    ULONG need = declared_constants(text, size), *words;
    RB2K_D7_STATE *s = &image->d7;
    if (stage > FragmentStage || need <= s->constRoom[stage]) return TRUE;
    words = rb_gpu_frame_reserve(gpu, r, image, 3 + 4 * need);
    if (!words) return FALSE;
    words[0] = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0, 2 + 4 * need);
    words[1] = stage; words[2] = 0;
    VideoPortZeroMemory(words + 3, 4 * need * sizeof(ULONG));
    s->constRoom[stage] = need;
    /* The pixel program constants kept as sent are gone: the next draw sends them again. */
    if (stage == FragmentStage) s->psConstantProgram = 0;
    return TRUE;
}

static BOOLEAN shader(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, ULONG handle,
                      ULONG stage, const char *text, ULONG size)
{
    ULONG n = (size+3)/4, *words;
    if (!size || size > SizedText) {
        r->status = ERROR_INVALID_DATA;
        r->stage = RB2K_STAGE_TRANSFER;
        return FALSE;
    }
    words = rb_gpu_frame_reserve(gpu, r, image, 6+n);
    if (!words) return FALSE;
    words[0] = CREATE(VIRGL_OBJECT_SHADER,5+n);
    ++gpu->d7Profile.shaders;
    gpu->d7Profile.shaderBytes += size;
    words[1] = handle;
    words[2] = stage;
    words[3] = size;
    words[4] = 300 + size; /* token storage: the 9x emitter's 300 plus room for longer text */
    words[5] = 0;
    words[5+n] = 0;
    VideoPortMoveMemory(words+6,(PVOID)text,size);
    return const_room(gpu, r, image, stage, text, size);
}

/* Encode a positive integer dimension as an IEEE single without enabling
 * floating point in the miniport. The largest supported dimension is 1024. */
static ULONG dimension_bits(ULONG value)
{
    ULONG shift = 0, v = value;
    while (v >>= 1) ++shift;
    return ((127+shift)<<23) | ((value ^ (1UL<<shift)) << (23-shift));
}

/* An unsigned integer below 2^23 as an IEEE single, zero included. */
static ULONG integer_bits(ULONG value)
{
    return value ? dimension_bits(value) : 0;
}

/* A viewport origin for the vertex shaders. For points it is a quarter of a pixel less. Direct3D
 * gives a point's square the pixels whose middles its left and top edges pass through; the host
 * gives a square of even size the right and bottom ones, one column and one row off. The host's
 * own viewport takes whole pixels only, so the shift is made in the constant the shaders place
 * the picture with; a quarter pixel keeps the edges of every whole size clear of the middles. */
static ULONG origin_bits(ULONG v, BOOLEAN points)
{
    if (!points) return integer_bits(v);
    return v ? integer_bits(4 * v - 1) - (2UL << 23) : 0xbe800000UL;
}

BOOLEAN rb_gpu_prepare_target(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image)
{
    ULONG fb[] = {
        CREATE(VIRGL_OBJECT_SURFACE,VIRGL_OBJ_SURFACE_SIZE),1,image->id,VIRGL_FORMAT_B8G8R8A8_UNORM,0,0,
        VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE,0,VIRGL_SET_FRAMEBUFFER_STATE_SIZE(1)),1,0,1
    };
    if (!image->defined) {
        /* Uncovered pixels of a fresh target are logically zero. */
        if (!rb_gpu_draw_image(gpu,r,image->id,0,!image->hasSurface,image,
                               image->depthBuffer ? RB2K_D7_DEPTH_VIEW : 0)) return FALSE;
        image->defined = image->uniform = image->hasSurface = TRUE;
        image->color = 0;
    } else if (!image->hasSurface) {
        if (!rb_gpu_frame_words(gpu,r,image,fb,sizeof(fb)/sizeof(*fb))) return FALSE;
        image->hasSurface = TRUE;
    }
    return TRUE;
}

/* ---- fragment shader text for Direct3D texture stage zero ---- */

typedef struct { char *p; ULONG n, line, size; BOOLEAN overflow; } TEXT;

static void put(TEXT *t, const char *s)
{
    while (*s) {
        if (t->n + 1 >= t->size) { t->overflow = TRUE; return; }
        t->p[t->n++] = *s++;
    }
    t->p[t->n] = 0;
}

static void number(TEXT *t, ULONG v)
{
    char digits[11];
    ULONG i = sizeof(digits);
    digits[--i] = 0;
    do { digits[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    put(t, digits + i);
}

/* One numbered instruction line. */
static void op(TEXT *t, const char *a, const char *b, const char *c, const char *d)
{
    number(t, t->line++);
    put(t, ": ");
    put(t, a);
    if (b) put(t, b);
    if (c) put(t, c);
    if (d) put(t, d);
    put(t, "\n");
}

/* Registers: TEMP[0] and TEMP[5] are the stage zero and one texels, TEMP[6]
 * stage zero's result for stage one's current colour. */
static const char *source(ULONG arg, ULONG stage)
{
    switch (arg & ArgSelect) {
    case ArgTexture: return stage ? "TEMP[5]" : "TEMP[0]";
    case ArgCurrent: return "TEMP[6]";
    case ArgFactor: return "CONST[0]";
    case ArgSpecular: return "IN[1]";
    }
    return "IN[0]";
}

/* Copy one argument, with its modifiers, into the given temporary. */
static void argument(TEXT *t, ULONG arg, const char *slot, ULONG stage)
{
    number(t, t->line++);
    put(t, (arg & ArgComplement) ? ": ADD " : ": MOV ");
    put(t, slot);
    put(t, (arg & ArgComplement) ? ", IMM[0].xxxx, -" : ", ");
    put(t, source(arg, stage));
    if (arg & ArgAlphaReplicate) put(t, ".wwww");
    put(t, "\n");
}

/* Combine TEMP[1] and TEMP[2] into the TEMP[3] channels named by mask. */
static void combine(TEXT *t, ULONG top, const char *mask, ULONG stage)
{
    char d[16] = "TEMP[3]";
    ULONG i = 7;
    while (*mask && i < sizeof(d)-1) d[i++] = *mask++;
    d[i] = 0;
    switch (top) {
    case TopSelect1: op(t, "MOV ", d, ", TEMP[1]", 0); break;
    case TopSelect2: op(t, "MOV ", d, ", TEMP[2]", 0); break;
    case TopModulate: op(t, "MUL ", d, ", TEMP[1], TEMP[2]", 0); break;
    case TopModulate2x:
        op(t, "MUL TEMP[4], TEMP[1], TEMP[2]", 0, 0, 0);
        op(t, "ADD_SAT ", d, ", TEMP[4], TEMP[4]", 0); break;
    case TopModulate4x:
        op(t, "MUL TEMP[4], TEMP[1], TEMP[2]", 0, 0, 0);
        op(t, "MUL_SAT ", d, ", TEMP[4], IMM[0].zzzz", 0); break;
    case TopAdd: op(t, "ADD_SAT ", d, ", TEMP[1], TEMP[2]", 0); break;
    case TopAddSigned:
        op(t, "ADD TEMP[4], TEMP[1], TEMP[2]", 0, 0, 0);
        op(t, "ADD_SAT ", d, ", TEMP[4], -IMM[0].wwww", 0); break;
    case TopAddSigned2x:
        op(t, "ADD TEMP[4], TEMP[1], TEMP[2]", 0, 0, 0);
        op(t, "ADD TEMP[4], TEMP[4], -IMM[0].wwww", 0, 0, 0);
        op(t, "ADD_SAT ", d, ", TEMP[4], TEMP[4]", 0); break;
    case TopSubtract: op(t, "ADD_SAT ", d, ", TEMP[1], -TEMP[2]", 0); break;
    case TopAddSmooth:
        op(t, "ADD TEMP[4], IMM[0].xxxx, -TEMP[1]", 0, 0, 0);
        op(t, "MAD_SAT ", d, ", TEMP[2], TEMP[4], TEMP[1]", 0); break;
    case TopBlendDiffuse: op(t, "LRP ", d, ", IN[0].wwww, TEMP[1], TEMP[2]", 0); break;
    case TopBlendCurrent:
        op(t, "LRP ", d, stage ? ", TEMP[6].wwww, TEMP[1], TEMP[2]" : ", IN[0].wwww, TEMP[1], TEMP[2]", 0); break;
    case TopBlendTexture:
        op(t, "LRP ", d, stage ? ", TEMP[5].wwww, TEMP[1], TEMP[2]" : ", TEMP[0].wwww, TEMP[1], TEMP[2]", 0); break;
    case TopBlendFactor: op(t, "LRP ", d, ", CONST[0].wwww, TEMP[1], TEMP[2]", 0); break;
    case TopBlendTexturePm:
        op(t, stage ? "ADD TEMP[4], IMM[0].xxxx, -TEMP[5].wwww" : "ADD TEMP[4], IMM[0].xxxx, -TEMP[0].wwww", 0, 0, 0);
        op(t, "MAD_SAT ", d, ", TEMP[2], TEMP[4], TEMP[1]", 0); break;
    case TopDot3:
        /* 4 ((a1 - 0.5) . (a2 - 0.5)) over red, green and blue, saturated, in every
         * channel written (the display driver gives the alpha the same operation). */
        op(t, "ADD TEMP[4], TEMP[1], -IMM[0].wwww", 0, 0, 0);
        op(t, "ADD TEMP[1], TEMP[2], -IMM[0].wwww", 0, 0, 0);
        op(t, "DP3 TEMP[4].x, TEMP[4], TEMP[1]", 0, 0, 0);
        op(t, "MUL_SAT ", d, ", TEMP[4].xxxx, IMM[0].zzzz", 0); break;
    }
}

static BOOLEAN first_used(ULONG stage) { return (stage & 255) != TopSelect2; }
static BOOLEAN second_used(ULONG stage) { return (stage & 255) != TopSelect1; }

static BOOLEAN uses(ULONG stage, ULONG arg)
{
    ULONG top = stage & 255;
    if ((top == TopBlendTexture || top == TopBlendTexturePm) && arg == ArgTexture) return TRUE;
    if (top == TopBlendFactor && arg == ArgFactor) return TRUE;
    return (first_used(stage) && ((stage >> 8) & ArgSelect) == arg) ||
           (second_used(stage) && ((stage >> 16) & ArgSelect) == arg);
}

BOOLEAN rb_gpu_d7_samples(const RB2K_D3D7_DRAW *d, ULONG stage)
{
    if (stage) return d->stage1Color && (uses(d->stage1Color, ArgTexture) || uses(d->stage1Alpha, ArgTexture));
    return uses(d->colorStage, ArgTexture) || uses(d->alphaStage, ArgTexture);
}

/* Stage one may also read the current colour. */
static BOOLEAN stage_valid(ULONG stage, BOOLEAN current)
{
    ULONG top = stage & 255, i;
    if (stage >> 24 || top < TopSelect1 || (top > TopBlendCurrent && top != TopDot3)) return FALSE;
    for (i = 8; i <= 16; i += 8) {
        ULONG arg = (stage >> i) & 255;
        if ((arg & ~(ArgSelect | ArgComplement | ArgAlphaReplicate)) ||
            ((arg & ArgSelect) != ArgDiffuse && (arg & ArgSelect) != ArgTexture &&
             (arg & ArgSelect) != ArgFactor && (arg & ArgSelect) != ArgSpecular &&
             (!current || (arg & ArgSelect) != ArgCurrent))) return FALSE;
    }
    return TRUE;
}

/* The fog factor goes to TEMP[4].x, then the colour moves toward the fog
 * colour (CONST[1]) by one minus it. CONST[2] holds start, end, density. */
static void fog_text(TEXT *t, ULONG fog)
{
    ULONG kind = fog & 3, mode = (fog >> RB2K_D7_FOG_MODE_SHIFT) & 3;
    if (kind == RB2K_D7_FOG_ALPHA) op(t, "MOV_SAT TEMP[4].x, IN[1].wwww", 0, 0, 0);
    else {
        if (kind == RB2K_D7_FOG_VERTEX)
            op(t, (fog & RB2K_D7_FOG_RANGE) ? "MOV TEMP[4].y, IN[3].yyyy" : "MOV TEMP[4].y, IN[3].xxxx", 0, 0, 0);
        else op(t, (fog & RB2K_D7_FOG_W) ? "RCP TEMP[4].y, IN[3].wwww" : "MOV TEMP[4].y, IN[3].zzzz", 0, 0, 0);
        if (mode == 3) {   /* linear: (end - d) / (end - start) */
            op(t, "ADD TEMP[4].x, CONST[2].yyyy, -TEMP[4].yyyy", 0, 0, 0);
            op(t, "ADD TEMP[4].z, CONST[2].yyyy, -CONST[2].xxxx", 0, 0, 0);
            op(t, "RCP TEMP[4].z, TEMP[4].zzzz", 0, 0, 0);
            op(t, "MUL_SAT TEMP[4].x, TEMP[4].xxxx, TEMP[4].zzzz", 0, 0, 0);
        } else {           /* exp(-(density d)) or exp(-(density d)^2) */
            op(t, "MUL TEMP[4].x, CONST[2].zzzz, TEMP[4].yyyy", 0, 0, 0);
            if (mode == 2) op(t, "MUL TEMP[4].x, TEMP[4].xxxx, TEMP[4].xxxx", 0, 0, 0);
            op(t, "MUL TEMP[4].x, TEMP[4].xxxx, -IMM[1].xxxx", 0, 0, 0);
            op(t, "EX2 TEMP[4].x, TEMP[4].xxxx", 0, 0, 0);
            op(t, "MOV_SAT TEMP[4].x, TEMP[4].xxxx", 0, 0, 0);
        }
    }
    op(t, "LRP TEMP[3].xyz, TEMP[4].xxxx, TEMP[3], CONST[1]", 0, 0, 0);
}

/* Stage one, when on, samples its texture with the second coordinate pair
 * (IN[2].zw) and combines over stage zero's result. */
static ULONG fragment_text(char *out, ULONG color, ULONG alpha, ULONG specular, ULONG fog,
                           ULONG color1, ULONG alpha1)
{
    TEXT t;
    BOOLEAN sampled = uses(color, ArgTexture) || uses(alpha, ArgTexture);
    BOOLEAN sampled1 = color1 && (uses(color1, ArgTexture) || uses(alpha1, ArgTexture));
    BOOLEAN factor = uses(color, ArgFactor) || uses(alpha, ArgFactor) ||
                     (color1 && (uses(color1, ArgFactor) || uses(alpha1, ArgFactor)));
    ULONG kind = fog & 3;
    t.p = out; t.n = 0; t.line = 0; t.size = ShaderText; t.overflow = FALSE;
    put(&t, "FRAG\nDCL IN[0], GENERIC[0], LINEAR\nDCL IN[1], GENERIC[1], LINEAR\n"
            "DCL IN[2], GENERIC[2], PERSPECTIVE\n");
    if (kind == RB2K_D7_FOG_VERTEX) put(&t, "DCL IN[3], GENERIC[3], PERSPECTIVE\n");
    if (kind == RB2K_D7_FOG_TABLE) put(&t, "DCL IN[3], POSITION, LINEAR\n");
    put(&t, "DCL OUT[0], COLOR\n");
    if (sampled) put(&t, "DCL SAMP[0]\n");
    if (sampled1) put(&t, "DCL SAMP[1]\n");
    if (kind) put(&t, "DCL CONST[0..2]\n");
    else if (factor) put(&t, "DCL CONST[0]\n");
    put(&t, "DCL TEMP[0..7]\nIMM[0] FLT32 {0x3f800000, 0x40000000, 0x40800000, 0x3f000000}\n");
    if (kind) put(&t, "IMM[1] FLT32 {0x3fb8aa3b, 0x00000000, 0x00000000, 0x00000000}\n");   /* log2(e) */
    if (sampled) op(&t, "TEX TEMP[0], IN[2], SAMP[0], 2D", 0, 0, 0);
    if (first_used(color)) argument(&t, (color >> 8) & 255, "TEMP[1]", 0);
    if (second_used(color)) argument(&t, (color >> 16) & 255, "TEMP[2]", 0);
    combine(&t, color & 255, ".xyz", 0);
    if (first_used(alpha)) argument(&t, (alpha >> 8) & 255, "TEMP[1]", 0);
    if (second_used(alpha)) argument(&t, (alpha >> 16) & 255, "TEMP[2]", 0);
    combine(&t, alpha & 255, ".w", 0);
    if (color1) {
        op(&t, "MOV TEMP[6], TEMP[3]", 0, 0, 0);
        if (sampled1) {
            op(&t, "MOV TEMP[7], IN[2].zwzw", 0, 0, 0);
            op(&t, "TEX TEMP[5], TEMP[7], SAMP[1], 2D", 0, 0, 0);
        }
        if (first_used(color1)) argument(&t, (color1 >> 8) & 255, "TEMP[1]", 1);
        if (second_used(color1)) argument(&t, (color1 >> 16) & 255, "TEMP[2]", 1);
        combine(&t, color1 & 255, ".xyz", 1);
        if (first_used(alpha1)) argument(&t, (alpha1 >> 8) & 255, "TEMP[1]", 1);
        if (second_used(alpha1)) argument(&t, (alpha1 >> 16) & 255, "TEMP[2]", 1);
        combine(&t, alpha1 & 255, ".w", 1);
    }
    if (specular) op(&t, "ADD_SAT TEMP[3].xyz, TEMP[3], IN[1]", 0, 0, 0);
    if (kind) fog_text(&t, fog);
    op(&t, "MOV OUT[0], TEMP[3]", 0, 0, 0);
    op(&t, "END", 0, 0, 0);
    return t.overflow ? 0 : t.n + 1;
}

/* ---- vertex shader for Direct3D 7 fixed-function lighting ---- */

/* Constants: 0 target size, 1..12 world, view and projection columns, 13
 * viewport, 14 depth range, 15 global ambient, 16..19 material diffuse,
 * ambient, specular and emissive, 20 (power, normalize, local viewer,
 * specular enabled), 21 and 22 the material sources as flags (diffuse from
 * colour 1 or 2, specular from 1 or 2; ambient, emissive), 23 the light
 * count and first light constant as integers. Vertices follow from 24, five
 * constants each (position, colours 1 and 2, texture coordinate, normal),
 * then each light: diffuse, specular, ambient, position, direction,
 * (range, attenuation 0..2), (theta, phi, falloff), (directional, spot).
 * Lighting is done in camera space, as Direct3D does. Every choice between
 * light types is a CMP, so values a type leaves undefined never mix in. */
enum { LitVertexBase = 24, LitVertexConstants = 5, LitLightConstants = 8,
       LitConstants = LitVertexBase + LitVertexConstants*RB2K_D3D7_VERTICES +
                      LitLightConstants*RB2K_D7_LIGHTS };
static const char *const lit_lines[] = {
    "UMAD TEMP[0].x, SV[0].xxxx, IMM[1].xxxx, IMM[1].yyyy",
    "UARL ADDR[0].x, TEMP[0].xxxx",
    "MOV TEMP[1], CONST[ADDR[0].x]",
    "DP4 TEMP[2].x, TEMP[1], CONST[1]", "DP4 TEMP[2].y, TEMP[1], CONST[2]",
    "DP4 TEMP[2].z, TEMP[1], CONST[3]", "DP4 TEMP[2].w, TEMP[1], CONST[4]",
    "DP4 TEMP[3].x, TEMP[2], CONST[5]", "DP4 TEMP[3].y, TEMP[2], CONST[6]",
    "DP4 TEMP[3].z, TEMP[2], CONST[7]", "DP4 TEMP[3].w, TEMP[2], CONST[8]",
    "DP4 TEMP[4].x, TEMP[3], CONST[9]", "DP4 TEMP[4].y, TEMP[3], CONST[10]",
    "DP4 TEMP[4].z, TEMP[3], CONST[11]", "DP4 TEMP[4].w, TEMP[3], CONST[12]",
    /* The normal in camera space, normalized when asked. */
    "MOV TEMP[5], CONST[ADDR[0].x+4]",
    "DP3 TEMP[6].x, TEMP[5], CONST[1]", "DP3 TEMP[6].y, TEMP[5], CONST[2]",
    "DP3 TEMP[6].z, TEMP[5], CONST[3]",
    "DP3 TEMP[7].x, TEMP[6], CONST[5]", "DP3 TEMP[7].y, TEMP[6], CONST[6]",
    "DP3 TEMP[7].z, TEMP[6], CONST[7]", "MOV TEMP[7].w, IMM[0].zzzz",
    "DP3 TEMP[14].x, TEMP[7], TEMP[7]", "MAX TEMP[14].x, TEMP[14].xxxx, IMM[2].wwww",
    "RSQ TEMP[14].x, TEMP[14].xxxx", "MUL TEMP[14].xyz, TEMP[7], TEMP[14].xxxx",
    "CMP TEMP[7].xyz, -CONST[20].yyyy, TEMP[14], TEMP[7]",
    /* Vertex colours, texture coordinate and the four material colours. */
    "MOV TEMP[8], CONST[ADDR[0].x+1]", "MOV TEMP[9], CONST[ADDR[0].x+2]",
    "MOV TEMP[26], CONST[ADDR[0].x+3]",
    "ADD TEMP[14], TEMP[8], -CONST[16]", "MAD TEMP[10], CONST[21].xxxx, TEMP[14], CONST[16]",
    "ADD TEMP[14], TEMP[9], -CONST[16]", "MAD TEMP[10], CONST[21].yyyy, TEMP[14], TEMP[10]",
    "ADD TEMP[14], TEMP[8], -CONST[18]", "MAD TEMP[11], CONST[21].zzzz, TEMP[14], CONST[18]",
    "ADD TEMP[14], TEMP[9], -CONST[18]", "MAD TEMP[11], CONST[21].wwww, TEMP[14], TEMP[11]",
    "ADD TEMP[14], TEMP[8], -CONST[17]", "MAD TEMP[12], CONST[22].xxxx, TEMP[14], CONST[17]",
    "ADD TEMP[14], TEMP[9], -CONST[17]", "MAD TEMP[12], CONST[22].yyyy, TEMP[14], TEMP[12]",
    "ADD TEMP[14], TEMP[8], -CONST[19]", "MAD TEMP[13], CONST[22].zzzz, TEMP[14], CONST[19]",
    "ADD TEMP[14], TEMP[9], -CONST[19]", "MAD TEMP[13], CONST[22].wwww, TEMP[14], TEMP[13]",
    /* Ambient, diffuse and specular sums; the direction to the viewer. */
    "MOV TEMP[15], CONST[15]", "MOV TEMP[16], IMM[0].zzzz", "MOV TEMP[17], IMM[0].zzzz",
    "DP3 TEMP[14].x, TEMP[3], TEMP[3]", "MAX TEMP[14].x, TEMP[14].xxxx, IMM[2].wwww",
    "RSQ TEMP[14].x, TEMP[14].xxxx", "MUL TEMP[18].xyz, -TEMP[3], TEMP[14].xxxx",
    "CMP TEMP[18].xyz, -CONST[20].zzzz, TEMP[18], IMM[2]", "MOV TEMP[18].w, IMM[0].zzzz",
    "MOV TEMP[0].y, IMM[3].xxxx",
    "BGNLOOP",
    "USGE TEMP[0].z, TEMP[0].yyyy, CONST[23].xxxx",
    "UIF TEMP[0].zzzz", "BRK", "ENDIF",
    "UMAD TEMP[0].w, TEMP[0].yyyy, IMM[1].zzzz, CONST[23].yyyy",
    "UARL ADDR[0].x, TEMP[0].wwww",
    /* Light position and direction in camera space. */
    "DP4 TEMP[19].x, CONST[ADDR[0].x+3], CONST[5]", "DP4 TEMP[19].y, CONST[ADDR[0].x+3], CONST[6]",
    "DP4 TEMP[19].z, CONST[ADDR[0].x+3], CONST[7]",
    "DP3 TEMP[20].x, CONST[ADDR[0].x+4], CONST[5]", "DP3 TEMP[20].y, CONST[ADDR[0].x+4], CONST[6]",
    "DP3 TEMP[20].z, CONST[ADDR[0].x+4], CONST[7]", "MOV TEMP[20].w, IMM[0].zzzz",
    "DP3 TEMP[22].x, TEMP[20], TEMP[20]", "MAX TEMP[22].x, TEMP[22].xxxx, IMM[2].wwww",
    "RSQ TEMP[22].x, TEMP[22].xxxx", "MUL TEMP[20].xyz, TEMP[20], TEMP[22].xxxx",
    /* Point and spot: direction to the light, distance, attenuation, range. */
    "ADD TEMP[21].xyz, TEMP[19], -TEMP[3]", "MOV TEMP[21].w, IMM[0].zzzz",
    "DP3 TEMP[22].x, TEMP[21], TEMP[21]", "MAX TEMP[22].x, TEMP[22].xxxx, IMM[2].wwww",
    "RSQ TEMP[22].y, TEMP[22].xxxx", "MUL TEMP[22].z, TEMP[22].xxxx, TEMP[22].yyyy",
    "MUL TEMP[21].xyz, TEMP[21], TEMP[22].yyyy",
    "MAD TEMP[22].w, CONST[ADDR[0].x+5].zzzz, TEMP[22].zzzz, CONST[ADDR[0].x+5].yyyy",
    "MAD TEMP[22].w, CONST[ADDR[0].x+5].wwww, TEMP[22].xxxx, TEMP[22].wwww",
    "RCP TEMP[22].w, TEMP[22].wwww",
    "SGE TEMP[23].x, CONST[ADDR[0].x+5].xxxx, TEMP[22].zzzz",
    "MUL TEMP[22].w, TEMP[22].wwww, TEMP[23].xxxx",
    /* Spot: ((rho - cos(phi/2)) / (cos(theta/2) - cos(phi/2)))^falloff inside the outer cone. */
    "DP3 TEMP[23].x, -TEMP[21], TEMP[20]",
    "MUL TEMP[23].yz, CONST[ADDR[0].x+6].xxyy, IMM[0].wwww",
    "COS TEMP[23].y, TEMP[23].yyyy", "COS TEMP[23].z, TEMP[23].zzzz",
    "ADD TEMP[23].w, TEMP[23].xxxx, -TEMP[23].zzzz",
    "ADD TEMP[24].x, TEMP[23].yyyy, -TEMP[23].zzzz", "MAX TEMP[24].x, TEMP[24].xxxx, IMM[2].wwww",
    "RCP TEMP[24].x, TEMP[24].xxxx", "MUL_SAT TEMP[23].w, TEMP[23].wwww, TEMP[24].xxxx",
    "MAX TEMP[23].w, TEMP[23].wwww, IMM[2].wwww",
    "POW TEMP[23].w, TEMP[23].wwww, CONST[ADDR[0].x+6].zzzz",
    "SLT TEMP[24].y, TEMP[23].zzzz, TEMP[23].xxxx", "MUL TEMP[23].w, TEMP[23].wwww, TEMP[24].yyyy",
    "CMP TEMP[23].w, -CONST[ADDR[0].x+7].yyyy, TEMP[23].wwww, IMM[0].xxxx",
    "MUL TEMP[22].w, TEMP[22].wwww, TEMP[23].wwww",
    /* Directional: toward the light is minus its direction, no attenuation. */
    "CMP TEMP[21].xyz, -CONST[ADDR[0].x+7].xxxx, -TEMP[20], TEMP[21]",
    "CMP TEMP[22].w, -CONST[ADDR[0].x+7].xxxx, IMM[0].xxxx, TEMP[22].wwww",
    /* Ambient, diffuse, and specular with the halfway vector where N.L > 0. */
    "MAD TEMP[15], CONST[ADDR[0].x+2], TEMP[22].wwww, TEMP[15]",
    "DP3 TEMP[24].x, TEMP[7], TEMP[21]", "MAX TEMP[24].x, TEMP[24].xxxx, IMM[0].zzzz",
    "MUL TEMP[24].y, TEMP[24].xxxx, TEMP[22].wwww",
    "MAD TEMP[16], CONST[ADDR[0].x], TEMP[24].yyyy, TEMP[16]",
    "ADD TEMP[25].xyz, TEMP[21], TEMP[18]", "MOV TEMP[25].w, IMM[0].zzzz",
    "DP3 TEMP[24].z, TEMP[25], TEMP[25]", "MAX TEMP[24].z, TEMP[24].zzzz, IMM[2].wwww",
    "RSQ TEMP[24].z, TEMP[24].zzzz", "MUL TEMP[25].xyz, TEMP[25], TEMP[24].zzzz",
    "DP3 TEMP[24].z, TEMP[7], TEMP[25]", "MAX TEMP[24].z, TEMP[24].zzzz, IMM[2].wwww",
    "POW TEMP[24].z, TEMP[24].zzzz, CONST[20].xxxx",
    "SLT TEMP[24].w, IMM[0].zzzz, TEMP[24].xxxx", "MUL TEMP[24].z, TEMP[24].zzzz, TEMP[24].wwww",
    "MUL TEMP[24].z, TEMP[24].zzzz, TEMP[22].wwww",
    "MAD TEMP[17], CONST[ADDR[0].x+1], TEMP[24].zzzz, TEMP[17]",
    "UADD TEMP[0].y, TEMP[0].yyyy, IMM[1].wwww",
    "ENDLOOP",
    /* Diffuse: Ca*ambient + Cd*diffuse + Ce with the alpha of Cd; specular:
     * Cs*specular when enabled, with the vertex specular alpha (fog). */
    "MUL TEMP[14], TEMP[12], TEMP[15]", "MAD TEMP[14], TEMP[10], TEMP[16], TEMP[14]",
    "ADD TEMP[14], TEMP[14], TEMP[13]", "MOV TEMP[14].w, TEMP[10].wwww", "MOV_SAT OUT[1], TEMP[14]",
    "MUL TEMP[14], TEMP[11], TEMP[17]", "MUL TEMP[14].xyz, TEMP[14], CONST[20].wwww",
    "MOV TEMP[14].w, TEMP[9].wwww", "MOV_SAT OUT[2], TEMP[14]",
    "MOV OUT[3], TEMP[26]",
    /* Fog depths as in object_lines, then its viewport mapping from the clip position. */
    "MOV TEMP[14].x, TEMP[3].zzzz", "DP3 TEMP[14].y, TEMP[3], TEMP[3]", "RSQ TEMP[14].y, TEMP[14].yyyy",
    "RCP TEMP[14].y, TEMP[14].yyyy", "MOV TEMP[14].zw, IMM[0].zzzz", "MOV OUT[4], TEMP[14]",
    "RCP TEMP[27].x, CONST[0].xxxx", "RCP TEMP[27].y, CONST[0].yyyy",
    "MUL TEMP[28].xy, CONST[13].zwww, TEMP[27].xyyy",
    "MAD TEMP[27].zw, CONST[13].xxxy, IMM[0].yyyy, CONST[13].xxzw",
    "ADD TEMP[27].zw, TEMP[27], IMM[0].xxxx",
    "MAD TEMP[28].zw, TEMP[27], TEMP[27].xxxy, -IMM[0].xxxx",
    "MUL TEMP[29].x, TEMP[4].xxxx, TEMP[28].xxxx",
    "MAD OUT[0].x, TEMP[4].wwww, TEMP[28].zzzz, TEMP[29].xxxx",
    "MUL TEMP[29].y, TEMP[4].yyyy, -TEMP[28].yyyy",
    "MAD OUT[0].y, TEMP[4].wwww, TEMP[28].wwww, TEMP[29].yyyy",
    "ADD TEMP[27].x, CONST[14].yyyy, -CONST[14].xxxx", "MUL TEMP[27].x, TEMP[27].xxxx, IMM[0].yyyy",
    "MAD TEMP[27].y, CONST[14].xxxx, IMM[0].yyyy, -IMM[0].xxxx",
    "MUL TEMP[29].z, TEMP[4].zzzz, TEMP[27].xxxx",
    "MAD OUT[0].z, TEMP[4].wwww, TEMP[27].yyyy, TEMP[29].zzzz",
    "MOV OUT[0].w, TEMP[4].wwww",
    "END"
};

/* User clip planes in world space, for the object-space shaders: the six planes follow their fixed
 * constants at planes and the vertices start six constants later. The world position is TEMP[2]
 * once its fourth DP4 is done; the distances wait in TEMP[dist] and TEMP[dist + 1] and go out as
 * CLIPDIST[0] and [1] (OUT[out] and OUT[out + 1]) before END. */
static BOOLEAN text_is(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static void clip_op(TEXT *t, const char *line, ULONG planes, ULONG dist, ULONG out)
{
    static const char *const comp[6] = { "].x", "].y", "].z", "].w", "].x", "].y" };
    ULONG k;
    if (text_is(line, "END"))
        for (k = 0; k < 2; ++k) {
            number(t, t->line++); put(t, ": MOV OUT["); number(t, out + k); put(t, "], TEMP["); number(t, dist + k);
            put(t, "]\n");
        }
    op(t, line, 0, 0, 0);
    if (text_is(line, "DP4 TEMP[2].w, TEMP[1], CONST[4]")) {
        for (k = 0; k < 6; ++k) {
            number(t, t->line++); put(t, ": DP4 TEMP["); number(t, dist + k / 4); put(t, comp[k]);
            put(t, ", TEMP[2], CONST["); number(t, planes + k); put(t, "]\n");
        }
        number(t, t->line++); put(t, ": MOV TEMP["); number(t, dist + 1); put(t, "].zw, IMM[0].zzzz\n");
    }
}

static ULONG lit_text(char *out, BOOLEAN clip)
{
    TEXT t;
    ULONG i;
    t.p = out; t.n = 0; t.line = 0; t.size = LitText; t.overflow = FALSE;
    put(&t, "VERT\nDCL SV[0], VERTEXID\nDCL CONST[0..");
    number(&t, LitConstants - 1 + (clip ? 6 : 0));
    put(&t, clip ? "]\nDCL ADDR[0]\nDCL TEMP[0..31]\n" : "]\nDCL ADDR[0]\nDCL TEMP[0..29]\n");
    put(&t, "DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
            "DCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\nDCL OUT[4], GENERIC[3]\n");
    if (clip) put(&t, "DCL OUT[5], CLIPDIST[0]\nDCL OUT[6], CLIPDIST[1]\n");
    put(&t, "IMM[0] FLT32 {0x3f800000, 0x40000000, 0x00000000, 0x3f000000}\n");
    put(&t, clip ? "IMM[1] UINT32 {5, 30, 8, 1}\n" : "IMM[1] UINT32 {5, 24, 8, 1}\n");
    put(&t, ""
            "IMM[2] FLT32 {0x00000000, 0x00000000, 0xbf800000, 0x0d800000}\n"
            "IMM[3] UINT32 {0, 0, 0, 0}\n");
    for (i = 0; i < sizeof(lit_lines)/sizeof(*lit_lines); ++i) 
        if (clip) clip_op(&t, lit_lines[i], LitVertexBase, 30, 5); else op(&t, lit_lines[i], 0, 0, 0);
    return t.overflow ? 0 : t.n + 1;
}
typedef char lit_layout[LitVertexBase == 24 && LitVertexConstants == 5 && LitLightConstants == 8 ? 1 : -1];

static ULONG object_text(char *out, BOOLEAN clip)
{
    TEXT t;
    ULONG i;
    t.p = out; t.n = 0; t.line = 0; t.size = LitText; t.overflow = FALSE;
    put(&t, clip ? "VERT\nDCL SV[0], VERTEXID\nDCL CONST[0..404]\nDCL ADDR[0]\nDCL TEMP[0..7]\n"
                 : "VERT\nDCL SV[0], VERTEXID\nDCL CONST[0..398]\nDCL ADDR[0]\nDCL TEMP[0..5]\n");
    put(&t, "DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
            "DCL OUT[2], GENERIC[1]\nDCL OUT[3], GENERIC[2]\nDCL OUT[4], GENERIC[3]\n");
    if (clip) put(&t, "DCL OUT[5], CLIPDIST[0]\nDCL OUT[6], CLIPDIST[1]\n");
    put(&t, "IMM[0] FLT32 {0x3f800000, 0x40000000, 0x00000000, 0x00000000}\n");
    put(&t, clip ? "IMM[1] UINT32 {21, 0, 0, 0}\n" : "IMM[1] UINT32 {15, 0, 0, 0}\n");
    for (i = 0; i < sizeof(object_lines)/sizeof(*object_lines); ++i)
        if (clip) clip_op(&t, object_lines[i], 15, 6, 5); else op(&t, object_lines[i], 0, 0, 0);
    return t.overflow ? 0 : t.n + 1;
}

/* ---- validation and state objects ---- */

static BOOLEAN blend_valid(ULONG factor) { return factor >= 1 && factor <= 13; }

BOOLEAN rb_gpu_d7_valid(const RB2K_D3D7_DRAW *d)
{
    ULONG addressU = d->sampler & 15, addressV = (d->sampler >> 4) & 15;
    ULONG mag = (d->sampler >> 8) & 15, min = (d->sampler >> 12) & 15;
    if (d->stencil && (d->stencil & ~(RB2K_STENCIL_ON | 0x7777) || !(d->stencil & RB2K_STENCIL_ON) ||
        d->stencilRef >> 24)) return FALSE;
    if (d->depthState && (!(d->depthState & RB2K_Z_ENABLE) ||
        d->depthState > (RB2K_Z_ENABLE | RB2K_Z_WRITE | 7))) return FALSE;
    if (d->alphaTest && ((d->alphaTest & ~(RB2K_D7_ON | 0xfff)) ||
        ((d->alphaTest >> 8) & 15) < 1 || ((d->alphaTest >> 8) & 15) > 8)) return FALSE;
    if ((d->blend & ~(RB2K_D7_ON | RB2K_BLEND_DEST_ALPHA | RB2K_BLEND_NO_WRITE | 0xffff)) ||
        ((d->blend & RB2K_D7_ON) && (!blend_valid((d->blend >> 8) & 255) || !blend_valid(d->blend & 255)))) return FALSE;
    if (d->cull < CullNone || d->cull > CullCcw || d->specular > 1) return FALSE;
    if (d->primitive > RB2K_PRIM_POINTS || (d->transform != 3 && d->count % PRIM_VERTICES(d->primitive)) ||
        d->pointFlags > (RB2K_POINT_SPRITE | RB2K_POINT_PER_VERTEX) || d->pointSize > RB2K_POINT_SIZE_MAX ||
        d->clipMask > 63 || d->scissorOn > 1 || (d->scissorOn && (d->scissor[0] > 8192 || d->scissor[1] > 8192 || d->scissor[2] > 8192 ||
        d->scissor[3] > 8192)) ||
        d->transform > 1 || (d->transform && (!d->viewport[2] || !d->viewport[3] ||
        d->viewport[0] > 8192 || d->viewport[1] > 8192 || d->viewport[2] > 8192 || d->viewport[3] > 8192)))
        return FALSE;
    if (d->fog) {
        ULONG kind = d->fog & 3, mode = (d->fog >> RB2K_D7_FOG_MODE_SHIFT) & 3;
        if ((d->fog & ~(3UL | 3UL << RB2K_D7_FOG_MODE_SHIFT | RB2K_D7_FOG_RANGE | RB2K_D7_FOG_W)) || !kind ||
            (kind == RB2K_D7_FOG_ALPHA ? d->fog != kind : !mode) ||
            (kind == RB2K_D7_FOG_VERTEX && d->transform != 1) ||
            ((d->fog & RB2K_D7_FOG_RANGE) && kind != RB2K_D7_FOG_VERTEX) ||
            ((d->fog & RB2K_D7_FOG_W) && kind != RB2K_D7_FOG_TABLE)) return FALSE;
    }
    if (d->lighting) {
        ULONG k;
        if (d->lighting != 1 || !d->transform || d->lightCount > RB2K_D7_LIGHTS ||
            (d->lightFlags & ~((0xffUL << RB2K_D7_SOURCE_SHIFT) | RB2K_D7_NORMALIZE | RB2K_D7_LOCAL_VIEWER)))
            return FALSE;
        for (k = 0; k < 4; ++k)
            if (((d->lightFlags >> (RB2K_D7_SOURCE_SHIFT + 2*k)) & 3) > 2) return FALSE;
        for (k = 0; k < d->lightCount; ++k)
            if (d->lights[k][0] < 1 || d->lights[k][0] > 3) return FALSE;   /* point, spot, directional */
    }
    if (!stage_valid(d->colorStage, FALSE) || !stage_valid(d->alphaStage, FALSE)) return FALSE;
    if (d->stage1Color ? !stage_valid(d->stage1Color, TRUE) || !stage_valid(d->stage1Alpha, TRUE)
                       : d->stage1Alpha != 0) return FALSE;
    {
        ULONG addressU = d->sampler1 & 15, addressV = (d->sampler1 >> 4) & 15;
        ULONG mag = (d->sampler1 >> 8) & 15, min = (d->sampler1 >> 12) & 15;
        if (d->sampler1 >> 20 || ((d->sampler1 >> 16) & 15) > 3 || addressU < 1 || addressU > 4 || addressV < 1 || addressV > 4 ||
            mag < 1 || mag > 5 || min < 1 || min > 3) return FALSE;
    }
    if (d->sampler >> 20 || ((d->sampler >> 16) & 15) > 3 || addressU < 1 || addressU > 4 || addressV < 1 || addressV > 4 ||
        mag < 1 || mag > 5 || min < 1 || min > 3) return FALSE;
    return TRUE;
}

/* Find or make room for a key. The state is Hit, Fresh (an unused handle)
 * or Replaced (the caller destroys that handle's old object first). A slot whose bit is set in
 * busy is not replaced (the objects one draw has already chosen); a draw needs no more slots
 * than the cache has. */
enum { Hit, Fresh, Replaced };
static ULONG cache_slot_busy(RB2K_GPU *gpu, ULONG kind, RB2K_D7_CACHE *c, ULONG limit, const ULONG *key, ULONG words,
                             ULONG *state, ULONG busy)
{
    ULONG i, j;
    for (i = 0; i < c->used; ++i) {
        for (j = 0; j < words && c->keys[i][j] == key[j]; ++j) {}
        if (j == words) { *state = Hit; ++gpu->d7Profile.caches[kind][Hit]; return i; }
    }
    if (c->used < limit) { i = c->used++; *state = Fresh; }
    else {
        for (j = 0; j < limit && ((busy >> c->next) & 1); ++j) c->next = (c->next + 1) % limit;
        i = c->next;
        c->next = (c->next + 1) % limit;
        *state = Replaced;
        if (c->bound == i + 1) c->bound = 0;
    }
    ++gpu->d7Profile.caches[kind][*state];
    for (j = 0; j < words; ++j) c->keys[i][j] = key[j];
    return i;
}

static ULONG cache_slot(RB2K_GPU *gpu, ULONG kind, RB2K_D7_CACHE *c, ULONG limit, const ULONG *key, ULONG words,
                        ULONG *state)
{
    return cache_slot_busy(gpu, kind, c, limit, key, words, state, 0);
}

static ULONG pipe_blend(ULONG factor, BOOLEAN alpha)
{
    /* Without alpha in the render target Direct3D reads destination alpha
     * as one, and the saturated source factor is therefore zero. */
    static const UCHAR map[] = {
        0, 0x11, 0x01, 0x02, 0x12, 0x03, 0x13, 0x01, 0x11, 0x05, 0x15, 0x11, 0x03, 0x13
    };
    if (alpha && factor == 7) return 0x04;      /* DESTALPHA */
    if (alpha && factor == 8) return 0x14;      /* INVDESTALPHA */
    if (alpha && factor == 11) return 0x06;     /* SRCALPHASAT */
    return map[factor];
}

static ULONG pipe_wrap(ULONG address)
{
    static const UCHAR map[] = { 0, 0, 4, 2, 3 }; /* wrap, mirror, clamp, border */
    return map[address];
}

/* Create (or replace) one sampler object. Bits 20 to 23 of the sampler word hold the address
 * mode of the third coordinate (a volume texture's w); the Direct3D 7 draws leave them zero
 * and get the clamp they always had. The Direct3D mip filter (point 2,
 * linear 3) becomes Gallium's nearest (0) or linear (1); anything else
 * samples the top level only (2). */
static ULONG sampler_words(ULONG *words, ULONG handle, ULONG state, ULONG sampler, ULONG border)
{
    ULONG n = 0, mag = (sampler >> 8) & 15, min = (sampler >> 12) & 15, mip = (sampler >> 16) & 15;
    if (state == Replaced) { words[n++] = DESTROY(VIRGL_OBJECT_SAMPLER_STATE); words[n++] = handle; }
    words[n++] = CREATE(VIRGL_OBJECT_SAMPLER_STATE, VIRGL_OBJ_SAMPLER_STATE_SIZE);
    words[n++] = handle;
    words[n++] = VIRGL_OBJ_SAMPLE_STATE_S0_WRAP_S(pipe_wrap(sampler & 15)) |
                 VIRGL_OBJ_SAMPLE_STATE_S0_WRAP_T(pipe_wrap((sampler >> 4) & 15)) |
                 VIRGL_OBJ_SAMPLE_STATE_S0_WRAP_R((sampler >> 20) & 15 ? pipe_wrap((sampler >> 20) & 15) : 2) |
                 VIRGL_OBJ_SAMPLE_STATE_S0_MIN_IMG_FILTER(min != 1) |
                 VIRGL_OBJ_SAMPLE_STATE_S0_MIN_MIP_FILTER(mip == 2 ? 0 : mip == 3 ? 1 : 2) |
                 VIRGL_OBJ_SAMPLE_STATE_S0_MAG_IMG_FILTER(mag != 1);
    /* No level-of-detail bias, and every level reachable (minimum 0, maximum
     * 1000.0); a maximum of zero would clamp sampling to the top level. */
    words[n++] = 0; words[n++] = 0; words[n++] = 0x447a0000;
    words[n++] = rb_gpu_channel((border >> 16) & 255);
    words[n++] = rb_gpu_channel((border >> 8) & 255);
    words[n++] = rb_gpu_channel(border & 255);
    words[n++] = rb_gpu_channel(border >> 24);
    return n;
}

/* Depth and alpha test, blend and rasterizer objects, shared by the
 * fixed-function and the pixel shader draws. */
static BOOLEAN fixed_states(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, ULONG depthState,
                            ULONG alphaTest, ULONG blend, ULONG cull, ULONG transform, ULONG stencil, ULONG stencilRef, ULONG clipMask,
                            ULONG primitive, ULONG pointSize, ULONG pointFlags, ULONG spriteInputs)
{
    RB2K_D7_STATE *s = &image->d7;
    ULONG words[64], n = 0, slot, key[3], state, i;
    /* Depth, alpha and stencil tests share one object; the stencil
     * reference value is set apart. */
    key[0] = depthState | (alphaTest << 8);
    key[1] = stencil;
    key[2] = stencil ? stencilRef & 0xffff00 : 0;
    slot = cache_slot(gpu, RB2K_CACHE_DSA, &s->dsa, RB2K_D7_DSA_KEYS, key, 3, &state);
    if (state != Hit) {
        ULONG z = depthState, face = 0;
        if (stencil)
            face = VIRGL_OBJ_DSA_S1_STENCIL_ENABLED(1) | VIRGL_OBJ_DSA_S1_STENCIL_FUNC(stencil & 7) |
                   VIRGL_OBJ_DSA_S1_STENCIL_FAIL_OP((stencil >> 4) & 7) |
                   VIRGL_OBJ_DSA_S1_STENCIL_ZFAIL_OP((stencil >> 8) & 7) |
                   VIRGL_OBJ_DSA_S1_STENCIL_ZPASS_OP((stencil >> 12) & 7) |
                   VIRGL_OBJ_DSA_S1_STENCIL_VALUEMASK((stencilRef >> 8) & 255) |
                   VIRGL_OBJ_DSA_S1_STENCIL_WRITEMASK((stencilRef >> 16) & 255);
        if (state == Replaced) { words[n++] = DESTROY(VIRGL_OBJECT_DSA); words[n++] = DsaBase + slot; }
        words[n++] = CREATE(VIRGL_OBJECT_DSA, VIRGL_OBJ_DSA_SIZE);
        words[n++] = DsaBase + slot;
        words[n++] = (z & RB2K_Z_ENABLE ? VIRGL_OBJ_DSA_S0_DEPTH_ENABLE(1) |
                      VIRGL_OBJ_DSA_S0_DEPTH_WRITEMASK(!!(z & RB2K_Z_WRITE)) |
                      VIRGL_OBJ_DSA_S0_DEPTH_FUNC(z & 7) : 0) |
                     (alphaTest ? VIRGL_OBJ_DSA_S0_ALPHA_ENABLED(1) |
                      VIRGL_OBJ_DSA_S0_ALPHA_FUNC(((alphaTest >> 8) & 15) - 1) : 0);
        words[n++] = face;      /* front */
        words[n++] = face;      /* back: Direct3D's one-sided stencil covers both */
        words[n++] = rb_gpu_channel(alphaTest & 255);
    }
    if (s->dsa.bound != slot + 1) {
        words[n++] = BIND(VIRGL_OBJECT_DSA); words[n++] = DsaBase + slot;
        s->dsa.bound = slot + 1;
    }
    if (stencil && s->stencilRef != (0x100 | (stencilRef & 255))) {
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0, VIRGL_SET_STENCIL_REF_SIZE);
        words[n++] = VIRGL_STENCIL_REF_VAL(stencilRef & 255, stencilRef & 255);
        s->stencilRef = 0x100 | (stencilRef & 255);
    }
    key[0] = blend;
    slot = cache_slot(gpu, RB2K_CACHE_BLEND, &s->blend, RB2K_D7_BLEND_KEYS, key, 1, &state);
    if (state != Hit) {
        ULONG src = (blend >> 8) & 255, dst = blend & 255;
        ULONG rt = VIRGL_OBJ_BLEND_S2_RT_COLORMASK(15 & ~(blend >> RB2K_BLEND_NO_WRITE_SHIFT));
        BOOLEAN alpha = (blend & RB2K_BLEND_DEST_ALPHA) != 0;
        if (src == 12) { src = 5; dst = 6; }        /* both source alpha */
        else if (src == 13) { src = 6; dst = 5; }   /* both inverse source alpha */
        if (blend & RB2K_D7_ON) rt |= VIRGL_OBJ_BLEND_S2_RT_BLEND_ENABLE(1) |
            VIRGL_OBJ_BLEND_S2_RT_RGB_SRC_FACTOR(pipe_blend(src, alpha)) |
            VIRGL_OBJ_BLEND_S2_RT_RGB_DST_FACTOR(pipe_blend(dst, alpha)) |
            VIRGL_OBJ_BLEND_S2_RT_ALPHA_SRC_FACTOR(pipe_blend(src, alpha)) |
            VIRGL_OBJ_BLEND_S2_RT_ALPHA_DST_FACTOR(pipe_blend(dst, alpha));
        if (state == Replaced) { words[n++] = DESTROY(VIRGL_OBJECT_BLEND); words[n++] = BlendBase + slot; }
        words[n++] = CREATE(VIRGL_OBJECT_BLEND, VIRGL_OBJ_BLEND_SIZE);
        words[n++] = BlendBase + slot;
        words[n++] = 0; words[n++] = 0; words[n++] = rt;
        for (i = 1; i < VIRGL_MAX_COLOR_BUFS; ++i) words[n++] = 0;
    }
    if (s->blend.bound != slot + 1) {
        words[n++] = BIND(VIRGL_OBJECT_BLEND); words[n++] = BlendBase + slot;
        s->blend.bound = slot + 1;
    }
    /* Without user clip planes one rasterizer per culling and scissor (Raster + key, made once);
     * with them a seventh, Raster + 6, made again when its planes or key change. */
    if (primitive == RB2K_PRIM_POINTS) {
        /* One point rasterizer, made again when its size or flags change.
         * Points are drawn as quads, as Direct3D draws them (Gallium Nine does
         * the same); sprites replace the texture coordinate inputs. */
        ULONG flags = pointFlags | transform << 8;
        if (!s->pointMade || s->pointSize != pointSize || s->pointFlags != flags) {
            if (s->pointMade) { words[n++] = DESTROY(VIRGL_OBJECT_RASTERIZER); words[n++] = PointRaster; }
            words[n++] = CREATE(VIRGL_OBJECT_RASTERIZER, VIRGL_OBJ_RS_SIZE);
            words[n++] = PointRaster;
            words[n++] = VIRGL_OBJ_RS_S0_DEPTH_CLIP(1) | VIRGL_OBJ_RS_S0_HALF_PIXEL_CENTER(1) |
                         VIRGL_OBJ_RS_S0_SCISSOR(transform) | VIRGL_OBJ_RS_S0_BOTTOM_EDGE_RULE(1) |
                         VIRGL_OBJ_RS_S0_POINT_QUAD_RASTERIZATION(1) |
                         VIRGL_OBJ_RS_S0_POINT_SIZE_PER_VERTEX((pointFlags & RB2K_POINT_PER_VERTEX) != 0);
            words[n++] = pointSize;
            words[n++] = pointFlags & RB2K_POINT_SPRITE ? spriteInputs : 0;
            words[n++] = 0;
            words[n++] = 0x3f800000; words[n++] = 0; words[n++] = 0; words[n++] = 0;
            s->pointMade = TRUE;
            s->pointSize = pointSize;
            s->pointFlags = flags;
            s->boundRaster = ~0UL;
        }
        if (s->boundRaster != PointBound) {
            words[n++] = BIND(VIRGL_OBJECT_RASTERIZER); words[n++] = PointRaster;
            s->boundRaster = PointBound;
        }
    } else if (s->boundRaster != (clipMask ? 0x100 | clipMask << 3 | (cull + 3 * transform) : cull + 3 * transform)) {
        ULONG key = cull + 3 * transform, bit = 1UL << key, want = clipMask ? 0x100 | clipMask << 3 | key : key;
        ULONG handle = clipMask ? Raster + 6 : Raster + key;
        if (clipMask ? s->clipRaster != want : !(s->rasters & bit)) {
            if (clipMask && s->clipRaster) { words[n++] = DESTROY(VIRGL_OBJECT_RASTERIZER); words[n++] = handle; }
            /* Window coordinates follow the Direct3D screen (y down), so a
             * clockwise triangle faces the front, as in Gallium Nine.
             * Transformed draws are clipped to the Direct3D viewport. */
            words[n++] = CREATE(VIRGL_OBJECT_RASTERIZER, VIRGL_OBJ_RS_SIZE);
            words[n++] = handle;
            words[n++] = VIRGL_OBJ_RS_S0_DEPTH_CLIP(1) | VIRGL_OBJ_RS_S0_HALF_PIXEL_CENTER(1) |
                         VIRGL_OBJ_RS_S0_SCISSOR(transform) |
                         VIRGL_OBJ_RS_S0_BOTTOM_EDGE_RULE(1) |
                         VIRGL_OBJ_RS_S0_CULL_FACE(cull == CullCw ? 1 : cull == CullCcw ? 2 : 0);
            words[n++] = 0x3f800000; words[n++] = 0;
            words[n++] = VIRGL_OBJ_RS_S3_CLIP_PLANE_ENABLE(clipMask);
            words[n++] = 0x3f800000; words[n++] = 0; words[n++] = 0; words[n++] = 0;
            if (clipMask) s->clipRaster = want; else s->rasters |= bit;
        }
        words[n++] = BIND(VIRGL_OBJECT_RASTERIZER); words[n++] = handle;
        s->boundRaster = want;
    }
    return !n || rb_gpu_frame_words(gpu, r, image, words, n);
}

static BOOLEAN plain_elements(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image);

/* Emit the state changes of one draw: depth and alpha test, blend, cull,
 * fragment shader, texture factor, sampler and texture view. */
static BOOLEAN states(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image,
                      const RB2K_D3D7_DRAW *d, const RB2K_TEXTURE *texture, const RB2K_TEXTURE *texture1)
{
    RB2K_D7_STATE *s = &image->d7;
    ULONG words[96], n = 0, slot, key[6], state, i;
    char text[ShaderText];
    if (!s->pipeline) {
        if (!rb_gpu_frame_words(gpu,r,image,pipeline,sizeof(pipeline)/sizeof(*pipeline))) return FALSE;
        s->pipeline = TRUE;
        s->boundElements = 0;
    }
    if (!plain_elements(gpu, r, image)) return FALSE;
    {
        /* Index 1: the clip variants, which write the distances of user clip planes. */
        static char litText[2][LitText], objectText[2][LitText];
        static ULONG litSize[2], objectSize[2];
        ULONG clip = d->transform && d->clipMask ? 1 : 0;
        ULONG want = d->lighting ? (clip ? 128 : 4) : d->transform ? (clip ? 64 : 2) : 1;
        ULONG handle = d->lighting ? (clip ? LitClipShader : LitShader) :
                       d->transform ? (clip ? ObjectClipShader : ObjectShader) : VertexShader;
        if (!(s->vertexShaders & want)) {
            BOOLEAN ok;
            if (d->lighting) {
                if (!litSize[clip]) litSize[clip] = lit_text(litText[clip], clip != 0);
                ok = litSize[clip] && shader(gpu,r,image,handle,VertexStage,litText[clip],litSize[clip]);
                if (!litSize[clip]) { r->status = ERROR_INVALID_DATA; r->stage = RB2K_STAGE_TRANSFER; }
            } else if (d->transform) {
                if (!objectSize[clip]) objectSize[clip] = object_text(objectText[clip], clip != 0);
                ok = objectSize[clip] && shader(gpu,r,image,handle,VertexStage,objectText[clip],objectSize[clip]);
                if (!objectSize[clip]) { r->status = ERROR_INVALID_DATA; r->stage = RB2K_STAGE_TRANSFER; }
            } else ok = shader(gpu,r,image,handle,VertexStage,vertex_shader,sizeof(vertex_shader));
            if (!ok) return FALSE;
            s->vertexShaders |= want;
        }
        if (s->boundVertex != want) {
            ULONG bind[] = { VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER,0,VIRGL_BIND_SHADER_SIZE), handle, VertexStage };
            if (!rb_gpu_frame_words(gpu,r,image,bind,3)) return FALSE;
            s->boundVertex = want;
        }
    }
    if (!fixed_states(gpu, r, image, d->depthState, d->alphaTest, d->blend, d->cull, d->transform || d->scissorOn, d->stencil,
                      d->stencilRef, d->transform ? d->clipMask : 0,
                      d->primitive, d->pointSize, d->pointFlags, 1u << 2)) return FALSE;

    key[0] = d->colorStage; key[1] = d->alphaStage; key[2] = d->specular; key[3] = d->fog;
    key[4] = d->stage1Color; key[5] = d->stage1Alpha;
    slot = cache_slot(gpu, RB2K_CACHE_SHADER, &s->shader, RB2K_D7_SHADER_KEYS, key, 6, &state);
    if (state != Hit) {
        ULONG size = fragment_text(text, d->colorStage, d->alphaStage, d->specular, d->fog,
                                   d->stage1Color, d->stage1Alpha);
        if (!size) { r->status = ERROR_INVALID_DATA; r->stage = RB2K_STAGE_TRANSFER; return FALSE; }
        if (state == Replaced) {
            words[0] = DESTROY(VIRGL_OBJECT_SHADER); words[1] = ShaderBase + slot;
            if (!rb_gpu_frame_words(gpu, r, image, words, 2)) return FALSE;
        }
        if (!shader(gpu, r, image, ShaderBase + slot, FragmentStage, text, size)) return FALSE;
    }
    if (s->shader.bound != slot + 1) {
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER,0,VIRGL_BIND_SHADER_SIZE);
        words[n++] = ShaderBase + slot; words[n++] = FragmentStage;
        s->shader.bound = slot + 1;
        s->boundProgram = 0;
    }
    if (d->fog || uses(d->colorStage, ArgFactor) || uses(d->alphaStage, ArgFactor) ||
        (d->stage1Color && (uses(d->stage1Color, ArgFactor) || uses(d->stage1Alpha, ArgFactor)))) {
        /* The texture factor, then for fog its colour and start, end, density. */
        s->psConstantProgram = 0;
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER,0,d->fog ? 14 : 6);
        words[n++] = FragmentStage; words[n++] = 0;
        words[n++] = rb_gpu_channel((d->factor >> 16) & 255);
        words[n++] = rb_gpu_channel((d->factor >> 8) & 255);
        words[n++] = rb_gpu_channel(d->factor & 255);
        words[n++] = rb_gpu_channel(d->factor >> 24);
        if (d->fog) {
            words[n++] = rb_gpu_channel((d->fogColor >> 16) & 255);
            words[n++] = rb_gpu_channel((d->fogColor >> 8) & 255);
            words[n++] = rb_gpu_channel(d->fogColor & 255);
            words[n++] = 0x3f800000;
            words[n++] = d->fogStart; words[n++] = d->fogEnd; words[n++] = d->fogDensity; words[n++] = 0;
        }
    }
    {
        /* Stage zero uses sampler and view slot zero, stage one slot one. The
         * renderer keeps only the slots up to the last one set, so a draw with
         * stage one sets both slots at once; slot zero then repeats stage
         * one's objects when stage zero has no texture. */
        ULONG views = texture1 ? 2 : texture ? 1 : 0, h[2] = { 0, 0 }, view0;
        BOOLEAN changed = FALSE;
        if (texture) {
            key[0] = d->sampler; key[1] = d->border;
            slot = cache_slot(gpu, RB2K_CACHE_SAMPLER, &s->sampler, RB2K_D7_SAMPLER_KEYS, key, 2, &state);
            if (state != Hit) { n += sampler_words(words + n, SamplerBase + slot, state, d->sampler, d->border); changed = TRUE; }
            h[0] = SamplerBase + slot;
            if (s->viewTexture != texture->id) {
                if (s->viewTexture) { words[n++] = DESTROY(VIRGL_OBJECT_SAMPLER_VIEW); words[n++] = TextureView; }
                words[n++] = CREATE(VIRGL_OBJECT_SAMPLER_VIEW, VIRGL_OBJ_SAMPLER_VIEW_SIZE);
                words[n++] = TextureView; words[n++] = texture->id;
            words[n++] = texture->format ? texture->format : VIRGL_FORMAT_B8G8R8A8_UNORM;
                words[n++] = texture->faces == 6 ? 5UL << 16 : 0;   /* the six faces of a cube map */
            words[n++] = (texture->levels - 1) << 8;   /* all mipmap levels */
                words[n++] = 0x688; /* identity swizzle */
                s->viewTexture = texture->id;
                changed = TRUE;
            }
        }
        if (texture1) {
            key[0] = d->sampler1; key[1] = d->border1;
            slot = cache_slot(gpu, RB2K_CACHE_SAMPLER1, &s->sampler1, RB2K_D7_SAMPLER_KEYS, key, 2, &state);
            if (state != Hit) { n += sampler_words(words + n, Sampler1Base + slot, state, d->sampler1, d->border1); changed = TRUE; }
            h[1] = Sampler1Base + slot;
            if (!texture) h[0] = h[1];
            if (s->viewTexture1 != texture1->id) {
                if (s->viewTexture1) { words[n++] = DESTROY(VIRGL_OBJECT_SAMPLER_VIEW); words[n++] = TextureView1; }
                words[n++] = CREATE(VIRGL_OBJECT_SAMPLER_VIEW, VIRGL_OBJ_SAMPLER_VIEW_SIZE);
                words[n++] = TextureView1; words[n++] = texture1->id;
            words[n++] = texture1->format ? texture1->format : VIRGL_FORMAT_B8G8R8A8_UNORM;
                words[n++] = texture1->faces == 6 ? 5UL << 16 : 0;   /* the six faces of a cube map */
            words[n++] = (texture1->levels - 1) << 8;   /* all mipmap levels */
                words[n++] = 0x688; /* identity swizzle */
                s->viewTexture1 = texture1->id;
                changed = TRUE;
            }
        }
        view0 = texture ? TextureView : TextureView1;
        if (views && (changed || s->boundSamplers != views || s->boundSampler[0] != h[0] ||
                      (views == 2 && s->boundSampler[1] != h[1]))) {
            words[n++] = VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES,0,VIRGL_BIND_SAMPLER_STATES(views));
            words[n++] = FragmentStage; words[n++] = 0;
            for (i = 0; i < views; ++i) words[n++] = h[i];
            s->boundSamplers = views; s->boundSampler[0] = h[0]; s->boundSampler[1] = h[1];
        }
        if (views && (changed || s->boundViews != views || s->boundView0 != view0)) {
            words[n++] = VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS,0,VIRGL_SET_SAMPLER_VIEWS_SIZE(views));
            words[n++] = FragmentStage; words[n++] = 0; words[n++] = view0;
            if (views == 2) words[n++] = TextureView1;
            s->boundViews = views; s->boundView0 = view0;
        }
    }
    return !n || rb_gpu_frame_words(gpu, r, image, words, n);
}

BOOLEAN rb_gpu_d7_draw(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image,
                       const RB2K_D3D7_DRAW *d, const RB2K_TEXTURE *texture, const RB2K_TEXTURE *texture1)
{
    /* Viewport 8, scissor 4, constants 7 + 56 (+ 36 lit) + 16 (20 lit) per vertex
     * (+ 32 per light), draw 13. */
    ULONG lit = d->lighting != 0, lights = lit ? d->lightCount : 0, perVertex = lit ? 20 : 16;
    ULONG clip = d->transform && d->clipMask ? 6 : 0;   /* user clip planes before the vertices */
    ULONG extra = (d->transform ? 56 : 0) + (lit ? 36 + 32*lights : 0) + 4*clip;
    ULONG i, count = d->count, total = 28 + (d->transform || d->scissorOn ? 4 : 0) + extra + perVertex*count, *p;
    ULONG width = dimension_bits(image->width), height = dimension_bits(image->height);
    if (!rb_gpu_prepare_target(gpu, r, image) || !states(gpu, r, image, d, texture, texture1)) return FALSE;
    p = rb_gpu_frame_reserve(gpu, r, image, total);
    if (!p) return FALSE;
    *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE,0,VIRGL_SET_VIEWPORT_STATE_SIZE(1));
    *p++ = 0;
    /* The viewport scale and translation each use half the dimensions. */
    *p++ = width - (1UL << 23);
    *p++ = height - (1UL << 23);
    *p++ = 0x3f000000;
    *p++ = width - (1UL << 23);
    *p++ = height - (1UL << 23);
    *p++ = 0x3f000000;
    if (d->transform || d->scissorOn) {
        /* Transformed draws are clipped to the viewport, and with the scissor test to its rectangle too. */
        ULONG x0 = 0, y0 = 0, x1 = image->width, y1 = image->height;
        if (d->transform) {
            x0 = d->viewport[0]; y0 = d->viewport[1];
            if (x1 > d->viewport[0] + d->viewport[2]) x1 = d->viewport[0] + d->viewport[2];
            if (y1 > d->viewport[1] + d->viewport[3]) y1 = d->viewport[1] + d->viewport[3];
        }
        if (d->scissorOn) {
            if (x0 < d->scissor[0]) x0 = d->scissor[0];
            if (y0 < d->scissor[1]) y0 = d->scissor[1];
            if (x1 > d->scissor[2]) x1 = d->scissor[2];
            if (y1 > d->scissor[3]) y1 = d->scissor[3];
        }
        if (x0 > x1) x0 = x1;
        if (y0 > y1) y0 = y1;
        *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE,0,VIRGL_SET_SCISSOR_STATE_SIZE(1));
        *p++ = 0; *p++ = x0 | y0 << 16; *p++ = x1 | y1 << 16;
    }
    *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER,0,6+extra+perVertex*count);
    *p++ = VertexStage; *p++ = 0;
    /* Constant zero supplies the shader with its viewport dimensions. */
    *p++ = width; *p++ = height; *p++ = 0; *p++ = 0;
    if (d->transform) {
        ULONG m, row, col;
        /* Each matrix as its four columns, so DP4 gives a row vector times it. */
        for (m = 0; m < 3; ++m)
            for (col = 0; col < 4; ++col)
                for (row = 0; row < 4; ++row) *p++ = d->matrices[m][row * 4 + col];
        for (i = 0; i < 4; ++i)
            *p++ = i < 2 ? origin_bits(d->viewport[i], d->primitive == RB2K_PRIM_POINTS) : integer_bits(d->viewport[i]);
        *p++ = d->viewport[4]; *p++ = d->viewport[5]; *p++ = 0; *p++ = 0;
    }
    if (lit) {
        /* Constants 15..23 of lit_lines; Direct3D material sources 1 and 2 are
         * the vertex colours. */
        const ULONG one = 0x3f800000, sources = d->lightFlags >> RB2K_D7_SOURCE_SHIFT;
        ULONG k;
        *p++ = rb_gpu_channel((d->ambient >> 16) & 255);
        *p++ = rb_gpu_channel((d->ambient >> 8) & 255);
        *p++ = rb_gpu_channel(d->ambient & 255);
        *p++ = rb_gpu_channel(d->ambient >> 24);
        for (k = 0; k < 16; ++k) *p++ = d->material[k];
        *p++ = d->material[16];
        *p++ = d->lightFlags & RB2K_D7_NORMALIZE ? one : 0;
        *p++ = d->lightFlags & RB2K_D7_LOCAL_VIEWER ? one : 0;
        *p++ = d->specular ? one : 0;
        for (k = 0; k < 4; ++k) {
            *p++ = ((sources >> 2*k) & 3) == 1 ? one : 0;
            *p++ = ((sources >> 2*k) & 3) == 2 ? one : 0;
        }
        *p++ = lights; *p++ = LitVertexBase + clip + LitVertexConstants*count; *p++ = 0; *p++ = 0;
    }
    for (i = 0; i < 4*clip; ++i) *p++ = d->clipPlanes[i / 4][i % 4];
    for (i = 0; i < count; ++i) {
        const RB2K_D3D7_VERTEX *v = d->vertices + i;
        *p++ = v->x; *p++ = v->y; *p++ = v->z; *p++ = v->rhw;
        *p++ = rb_gpu_channel((v->diffuse >> 16) & 255);
        *p++ = rb_gpu_channel((v->diffuse >> 8) & 255);
        *p++ = rb_gpu_channel(v->diffuse & 255);
        *p++ = rb_gpu_channel(v->diffuse >> 24);
        *p++ = rb_gpu_channel((v->specular >> 16) & 255);
        *p++ = rb_gpu_channel((v->specular >> 8) & 255);
        *p++ = rb_gpu_channel(v->specular & 255);
        *p++ = rb_gpu_channel(v->specular >> 24);
        *p++ = v->u; *p++ = v->v; *p++ = v->u1; *p++ = v->v1;
        if (lit) { *p++ = v->nx; *p++ = v->ny; *p++ = v->nz; *p++ = 0; }
    }
    for (i = 0; i < lights; ++i) {
        /* D3DLIGHT7: type, diffuse, specular, ambient, position, direction,
         * range, falloff, attenuation 0..2, theta, phi. */
        const ULONG *l = d->lights[i];
        ULONG k;
        for (k = 1; k <= 12; ++k) *p++ = l[k];
        *p++ = l[13]; *p++ = l[14]; *p++ = l[15]; *p++ = 0x3f800000;
        *p++ = l[16]; *p++ = l[17]; *p++ = l[18]; *p++ = 0;
        *p++ = l[19]; *p++ = l[21]; *p++ = l[22]; *p++ = l[23];
        *p++ = l[24]; *p++ = l[25]; *p++ = l[20]; *p++ = 0;
        *p++ = l[0] == 3 ? 0x3f800000 : 0; *p++ = l[0] == 2 ? 0x3f800000 : 0; *p++ = 0; *p++ = 0;
    }
    *p++ = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO,0,VIRGL_DRAW_VBO_SIZE);
    *p++ = 0;                  /* first vertex */
    *p++ = count;
    *p++ = PIPE_MODE(d->primitive);
    *p++ = 0;                  /* unindexed */
    *p++ = 1;                  /* one instance */
    *p++ = 0;                  /* index bias */
    *p++ = 0;                  /* first instance */
    *p++ = 0;                  /* primitive restart */
    *p++ = 0;                  /* restart index */
    *p++ = 0;                  /* minimum index */
    *p++ = count - 1;          /* maximum index */
    *p++ = 0;                  /* stream-output count */
    image->uniform = FALSE;
    return TRUE;
}

/* ---- Direct3D 8 pixel shader draws ---- */

/* Vertices are constants from CONST[1] (transformed) or CONST[15] (object
 * space, after the matrices and viewport of object_lines): position, diffuse,
 * specular and the coordinate sets the draw carries, CONST[0].z (an integer)
 * apart. The outputs are GENERIC[0..9], the colours and the eight sets, the
 * inputs of the translated pixel shader; a set the draw does not carry reads
 * words of the next vertex, which the program does not use. */
enum { PsVertexConstants = 3 + RB2K_D8_STAGES, PsOutputs = 2 + RB2K_D8_STAGES };
typedef char ps_handles[PsViewBase + RB2K_D8_SAMPLERS <= PointRaster && PsViewBase >= PsPointShaderBase + PsPointShaders &&
                        PsPointShaderBase > PsLitClipShader &&
                        PsSamplerBase + RB2K_D8_SAMPLER_KEYS <= PsLitShader && PsOutputs < 11 ? 1 : -1];
static const char *const ps_transformed_lines[] = {
    "UMAD TEMP[0].x, SV[0].xxxx, CONST[0].zzzz, IMM[1].xxxx",
    "UARL ADDR[0].x, TEMP[0].xxxx",
    "MOV TEMP[1], CONST[ADDR[0].x]",
    "RCP TEMP[2].x, CONST[0].xxxx",
    "RCP TEMP[2].y, CONST[0].yyyy",
    "ADD TEMP[1].xy, TEMP[1], IMM[0].xxxx",
    "MUL TEMP[1].xy, TEMP[1], TEMP[2]",
    "MAD TEMP[1].xyz, TEMP[1], IMM[0].zzzz, -IMM[0].yyyy",
    "RCP TEMP[0].w, TEMP[1].wwww",
    "MUL OUT[0].xyz, TEMP[1], TEMP[0].wwww",
    "MOV OUT[0].w, TEMP[0].wwww"
};

/* line: a, the number m, b, the number n and "]". */
static void move_line(char *line, const char *a, ULONG m, const char *b, ULONG n)
{
    while (*a) *line++ = *a++;
    if (m >= 10) *line++ = (char)('0' + m / 10);
    *line++ = (char)('0' + m % 10);
    while (*b) *line++ = *b++;
    if (n >= 10) *line++ = (char)('0' + n / 10);
    *line++ = (char)('0' + n % 10);
    *line++ = ']';
    *line = 0;
}

/* ---- point sizes worked out by the fixed-function vertex shaders (RB2K_POINT_SIZED) ----
 * The size a vertex brings is the x of its last constant. Two constants after the draw's vertices
 * (and lights), found through the integer CONST[0].w, hold (viewport height or 1, smallest size,
 * largest size) and the scale factors A, B and C (1, 0, 0 without scaling). distance: the
 * register component with the vertex's distance from the eye, or NULL for transformed vertices,
 * which are not scaled. one, below: integer immediates holding 1 and the first vertex constant
 * less 1. first: the first of four free temporaries; out: the PSIZE output. */
enum { PointConstants = 2 };
static void temp(TEXT *t, const char *before, ULONG n, const char *after)
{
    put(t, before); put(t, "TEMP["); number(t, n); put(t, after);
}

static void point_lines(TEXT *t, const char *distance, const char *one, const char *below, ULONG first, ULONG out)
{
    ULONG a = first, b = first + 1, c = first + 2, d = first + 3;
    /* The last constant of this vertex: (vertex + 1) x stride + the first vertex constant - 1. */
    number(t, t->line++); temp(t, ": UADD ", a, "].x, SV[0].xxxx, "); put(t, one); put(t, "\n");
    number(t, t->line++); temp(t, ": UMAD ", a, "].x, "); temp(t, "", a, "].xxxx, CONST[0].zzzz, "); put(t, below); put(t, "\n");
    number(t, t->line++); temp(t, ": UARL ADDR[1].x, ", a, "].xxxx\n");
    number(t, t->line++); temp(t, ": MOV ", b, "], CONST[ADDR[1].x]\n");
    number(t, t->line++); put(t, ": UARL ADDR[1].x, CONST[0].wwww\n");
    number(t, t->line++); temp(t, ": MOV ", c, "], CONST[ADDR[1].x]\n");
    number(t, t->line++); temp(t, ": MOV ", d, "], CONST[ADDR[1].x+1]\n");
    if (distance) {
        number(t, t->line++); temp(t, ": MAD ", b, "].y, "); temp(t, "", d, "].zzzz, "); put(t, distance); temp(t, ", ", d, "].yyyy\n");
        number(t, t->line++); temp(t, ": MAD ", b, "].y, "); temp(t, "", b, "].yyyy, "); put(t, distance); temp(t, ", ", d, "].xxxx\n");
        number(t, t->line++); temp(t, ": RSQ ", b, "].y, "); temp(t, "", b, "].yyyy\n");
        number(t, t->line++); temp(t, ": MUL ", b, "].x, "); temp(t, "", b, "].xxxx, "); temp(t, "", b, "].yyyy\n");
        number(t, t->line++); temp(t, ": MUL ", b, "].x, "); temp(t, "", b, "].xxxx, "); temp(t, "", c, "].xxxx\n");
    }
    number(t, t->line++); temp(t, ": MAX ", b, "].x, "); temp(t, "", b, "].xxxx, "); temp(t, "", c, "].yyyy\n");
    number(t, t->line++); put(t, ": MIN OUT["); number(t, out); temp(t, "].x, ", b, "].xxxx, "); temp(t, "", c, "].zzzz\n");
}

static ULONG ps_vertex_text(char *out, BOOLEAN object, BOOLEAN clip, BOOLEAN sized)
{
    TEXT t;
    ULONG i, base = object ? (clip ? 21 : 15) : 1;
    ULONG psize = PsOutputs + 1 + (object ? 1 : 0) + (clip ? 2 : 0);   /* the output after the others */
    t.p = out; t.n = 0; t.line = 0; t.size = sized ? SizedText : LitText; t.overflow = FALSE;
    put(&t, "VERT\nDCL SV[0], VERTEXID\nDCL CONST[0..");
    number(&t, base + PsVertexConstants * RB2K_D8_VERTICES - 1 + (sized ? PointConstants : 0));
    put(&t, sized ? "]\nDCL ADDR[0..1]\nDCL TEMP[0..11]\nDCL OUT[0], POSITION\n" :
            clip ? "]\nDCL ADDR[0]\nDCL TEMP[0..7]\nDCL OUT[0], POSITION\n" : "]\nDCL ADDR[0]\nDCL TEMP[0..5]\nDCL OUT[0], POSITION\n");
    for (i = 0; i < PsOutputs + (object ? 1 : 0); ++i) {
        put(&t, "DCL OUT["); number(&t, i + 1); put(&t, "], GENERIC["); number(&t, i); put(&t, "]\n");
    }
    if (clip) put(&t, "DCL OUT[12], CLIPDIST[0]\nDCL OUT[13], CLIPDIST[1]\n");
    if (sized) { put(&t, "DCL OUT["); number(&t, psize); put(&t, "], PSIZE\n"); }
    put(&t, object ? "IMM[0] FLT32 {0x3f800000, 0x40000000, 0x00000000, 0x00000000}\n"
                   /* x: the half pixel of Direct3D's pixel middles; a quarter for points (origin_bits). */
                   : sized ? "IMM[0] FLT32 {0x3e800000, 0x3f800000, 0x40000000, 0x00000000}\n"
                   : "IMM[0] FLT32 {0x3f000000, 0x3f800000, 0x40000000, 0x00000000}\n");
    put(&t, "IMM[1] UINT32 {");
    number(&t, base);
    if (sized) { put(&t, ", 1, "); number(&t, base - 1); put(&t, ", 0}\n"); }
    else put(&t, ", 0, 0, 0}\n");
    if (object) {
        /* object_lines without its addressing (0..3) and outputs (39..); its
         * fog depths (17..21) go to GENERIC[10]. */
        op(&t, ps_transformed_lines[0], 0, 0, 0);
        op(&t, ps_transformed_lines[1], 0, 0, 0);
        for (i = 4; i <= 21; ++i)
            if (clip) clip_op(&t, object_lines[i], 15, 6, 12); else op(&t, object_lines[i], 0, 0, 0);
        op(&t, "MOV OUT[11], TEMP[5]", 0, 0, 0);
        for (i = 23; i <= 38; ++i) op(&t, object_lines[i], 0, 0, 0);
    } else {
        for (i = 0; i < sizeof(ps_transformed_lines) / sizeof(*ps_transformed_lines); ++i)
            op(&t, ps_transformed_lines[i], 0, 0, 0);
    }
    for (i = 1; i <= PsOutputs; ++i) {
        char line[48];
        move_line(line, "MOV OUT[", i, "], CONST[ADDR[0].x+", i);
        op(&t, line, 0, 0, 0);
    }
    if (sized) point_lines(&t, object ? "TEMP[5].yyyy" : NULL, "IMM[1].yyyy", "IMM[1].zzzz", 8, psize);
    if (clip) clip_op(&t, "END", 15, 6, 12); else op(&t, "END", 0, 0, 0);
    return t.overflow ? 0 : t.n + 1;
}
typedef char object_lines_layout[sizeof(object_lines) / sizeof(*object_lines) == 43 ? 1 : -1];

/* The lighting shader (lit_lines) for pixel shader draws: per vertex the
 * position, diffuse, specular, set 0, the normal and sets 1 to 7 as far as
 * the draw carries them (at least set 0), CONST[0].z apart; the sets out
 * as GENERIC[2..9] and the fog depths as GENERIC[10]. */
enum { PsLitVertexConstants = 4 + RB2K_D8_STAGES };
static BOOLEAN same(const char *a, const char *b)
{
    while (*a && *a == *b) ++a, ++b;
    return !*a && !*b;
}

static ULONG ps_lit_text(char *out, BOOLEAN clip, BOOLEAN sized)
{
    TEXT t;
    ULONG i, found = 0, psize = clip ? 14 : 12;     /* the output after the others */
    t.p = out; t.n = 0; t.line = 0; t.size = sized ? SizedText : LitText; t.overflow = FALSE;
    put(&t, "VERT\nDCL SV[0], VERTEXID\nDCL CONST[0..");
    number(&t, LitVertexBase + (clip ? 6 : 0) + PsLitVertexConstants * RB2K_D8_VERTICES + LitLightConstants * RB2K_D7_LIGHTS - 1 +
               (sized ? PointConstants : 0));
    put(&t, sized ? "]\nDCL ADDR[0..1]\nDCL TEMP[0..42]\nDCL OUT[0], POSITION\n" :
            clip ? "]\nDCL ADDR[0]\nDCL TEMP[0..38]\nDCL OUT[0], POSITION\n" : "]\nDCL ADDR[0]\nDCL TEMP[0..36]\nDCL OUT[0], POSITION\n");
    for (i = 0; i <= PsOutputs; ++i) {
        put(&t, "DCL OUT["); number(&t, i + 1); put(&t, "], GENERIC["); number(&t, i); put(&t, "]\n");
    }
    if (clip) put(&t, "DCL OUT[12], CLIPDIST[0]\nDCL OUT[13], CLIPDIST[1]\n");
    if (sized) { put(&t, "DCL OUT["); number(&t, psize); put(&t, "], PSIZE\n"); }
    put(&t, "IMM[0] FLT32 {0x3f800000, 0x40000000, 0x00000000, 0x3f000000}\n");
    put(&t, clip ? "IMM[1] UINT32 {8, 30, 8, 1}\n" : "IMM[1] UINT32 {8, 24, 8, 1}\n");
    put(&t, "IMM[2] FLT32 {0x00000000, 0x00000000, 0xbf800000, 0x0d800000}\n");
    /* y: the first vertex constant less 1, for point_lines. */
    put(&t, !sized ? "IMM[3] UINT32 {0, 0, 0, 0}\n" : clip ? "IMM[3] UINT32 {0, 29, 0, 0}\n" : "IMM[3] UINT32 {0, 23, 0, 0}\n");
    for (i = 0; i < sizeof(lit_lines)/sizeof(*lit_lines); ++i) {
        const char *l = lit_lines[i], *fogOut = "MOV OUT[4], TEMP[14]", *coordIn = "MOV TEMP[26], CONST[ADDR[0].x+3]";
        const char *address = "UMAD TEMP[0].x, SV[0].xxxx, IMM[1].xxxx, IMM[1].yyyy";
        char line[48];
        ULONG k;
        if (same(l, address)) {
            op(&t, "UMAD TEMP[0].x, SV[0].xxxx, CONST[0].zzzz, IMM[1].yyyy", 0, 0, 0);
            found |= 4;
            continue;
        }
        if (same(l, fogOut)) {
            op(&t, "MOV OUT[11], TEMP[14]", 0, 0, 0);
            for (k = 1; k < RB2K_D8_STAGES; ++k) {
                move_line(line, "MOV OUT[", 3 + k, "], TEMP[", 29 + k);
                op(&t, line, 0, 0, 0);
            }
            found |= 1;
            continue;
        }
        /* The distance from the eye is still in TEMP[14].y (the fog depths). */
        if (sized && same(l, "END")) point_lines(&t, "TEMP[14].yyyy", "IMM[1].wwww", "IMM[3].yyyy", 39, psize);
        if (clip) clip_op(&t, l, LitVertexBase, 37, 12); else op(&t, l, 0, 0, 0);
        if (same(l, coordIn)) {
            for (k = 1; k < RB2K_D8_STAGES; ++k) {
                move_line(line, "MOV TEMP[", 29 + k, "], CONST[ADDR[0].x+", 4 + k);
                op(&t, line, 0, 0, 0);
            }
            found |= 2;
        }
    }
    return t.overflow || found != 7 ? 0 : t.n + 1;
}

static BOOLEAN sampler_valid(ULONG sampler)
{
    ULONG addressU = sampler & 15, addressV = (sampler >> 4) & 15;
    ULONG mag = (sampler >> 8) & 15, min = (sampler >> 12) & 15;
    /* bits 20 to 23: the address mode of the third coordinate, 0 (not said: clamp) to 4 */
    return !(sampler >> 24) && ((sampler >> 20) & 15) <= 4 && ((sampler >> 16) & 15) <= 3 && addressU >= 1 && addressU <= 4 &&
           addressV >= 1 && addressV <= 4 && mag >= 1 && mag <= 5 && min >= 1 && min <= 3;
}

BOOLEAN rb_gpu_d8_valid(const RB2K_D3D8_DRAW *d)
{
    ULONG k;
    if (d->stencil && (d->stencil & ~(RB2K_STENCIL_ON | 0x7777) || !(d->stencil & RB2K_STENCIL_ON) ||
        d->stencilRef >> 24)) return FALSE;
    if (d->depthState && (!(d->depthState & RB2K_Z_ENABLE) ||
        d->depthState > (RB2K_Z_ENABLE | RB2K_Z_WRITE | 7))) return FALSE;
    if (d->alphaTest && ((d->alphaTest & ~(RB2K_D7_ON | 0xfff)) ||
        ((d->alphaTest >> 8) & 15) < 1 || ((d->alphaTest >> 8) & 15) > 8)) return FALSE;
    if ((d->blend & ~(RB2K_D7_ON | RB2K_BLEND_DEST_ALPHA | RB2K_BLEND_NO_WRITE | 0xffff)) ||
        ((d->blend & RB2K_D7_ON) && (!blend_valid((d->blend >> 8) & 255) || !blend_valid(d->blend & 255)))) return FALSE;
    if (d->cull < CullNone || d->cull > CullCcw || (d->constantCount != 8 && d->constantCount != 16 && d->constantCount != 32)) return FALSE;
    if (d->transform == 3 && (d->lighting || !d->vertexProgram || d->vertexConstants > RB2K_D8_VS_CONSTANTS)) return FALSE;
    /* Object space on host buffers: triangles, the point sizes of the fixed-function shaders not among them. */
    if (d->transform == 4 && (d->vertexConstants || (d->primitive != RB2K_PRIM_TRIANGLES && d->primitive != RB2K_PRIM_POINTS) ||
                              (d->pointFlags & RB2K_POINT_SIZED)))
        return FALSE;
    if (d->transform == 2 && (d->lighting || !d->vertexProgram || d->vertexConstants > RB2K_D8_VS_CONSTANTS ||
        !d->vertexWords || d->vertexWords % 4 || d->vertexWords > RB2K_D8_VS_VERTEX_WORDS)) return FALSE;
    if (d->primitive > RB2K_PRIM_POINTS || (d->transform < 3 && d->count % PRIM_VERTICES(d->primitive)) ||
        d->pointFlags > (RB2K_POINT_SPRITE | RB2K_POINT_PER_VERTEX | RB2K_POINT_SIZED | RB2K_POINT_SCALED) ||
        d->pointSize > RB2K_POINT_SIZE_MAX ||
        /* Sizes worked out by the fixed-function vertex shaders: points, with the size in the last of at
         * least two coordinate sets; scaled by distance only in object space. */
        ((d->pointFlags & RB2K_POINT_SIZED) && (d->primitive != RB2K_PRIM_POINTS || d->transform > 1 || d->coordSets < 2 ||
                                                d->coordSets > RB2K_D8_STAGES || !(d->pointFlags & RB2K_POINT_PER_VERTEX))) ||
        ((d->pointFlags & RB2K_POINT_SCALED) && (!(d->pointFlags & RB2K_POINT_SIZED) || d->transform != 1)) ||
        d->clipMask > 63 || d->scissorOn > 1 || (d->scissorOn && (d->scissor[0] > 8192 || d->scissor[1] > 8192 || d->scissor[2] > 8192 ||
        d->scissor[3] > 8192)) ||
        d->transform > 4 || (d->transform && (!d->viewport[2] || !d->viewport[3] ||
        d->viewport[0] > 8192 || d->viewport[1] > 8192 || d->viewport[2] > 8192 || d->viewport[3] > 8192)))
        return FALSE;
    for (k = 0; k < RB2K_D8_STAGES; ++k)
        if (d->textures[k] && !sampler_valid(d->samplers[k])) return FALSE;
    if (d->fog) {
        ULONG kind = d->fog & 3, mode = (d->fog >> RB2K_D7_FOG_MODE_SHIFT) & 3;
        if ((d->fog & ~(3UL | 3UL << RB2K_D7_FOG_MODE_SHIFT | RB2K_D7_FOG_RANGE | RB2K_D7_FOG_W)) || !kind ||
            (kind == RB2K_D7_FOG_ALPHA ? d->fog != kind : !mode) ||
            (kind == RB2K_D7_FOG_VERTEX && !d->transform) ||
            ((d->fog & RB2K_D7_FOG_RANGE) && kind != RB2K_D7_FOG_VERTEX) ||
            ((d->fog & RB2K_D7_FOG_W) && kind != RB2K_D7_FOG_TABLE)) return FALSE;
    }
    if (d->lighting) {
        if (d->lighting != 1 || !d->transform || d->lightCount > RB2K_D7_LIGHTS || d->specular > 1 ||
            (d->lightFlags & ~((0xffUL << RB2K_D7_SOURCE_SHIFT) | RB2K_D7_NORMALIZE | RB2K_D7_LOCAL_VIEWER)))
            return FALSE;
        for (k = 0; k < 4; ++k)
            if (((d->lightFlags >> (RB2K_D7_SOURCE_SHIFT + 2*k)) & 3) > 2) return FALSE;
        for (k = 0; k < d->lightCount; ++k)
            if (d->lights[k][0] < 1 || d->lights[k][0] > 3) return FALSE;
    }
    return TRUE;
}

/* The host shader of a vertex or pixel program in this colour context, at ProgramBase plus the
 * program's slot: made at the program's first draw here, after the shader of a program that had
 * the slot before is destroyed. Every program a run uses keeps its shader; with a table of 16
 * for each kind, 3DMark05 built host shaders 18,051 times in a run. */
static BOOLEAN program_shader(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, ULONG kind, ULONG id,
                              ULONG stage, const char *text, ULONG size)
{
    RB2K_D7_STATE *s = &image->d7;
    ULONG slot = RB2K_D8_PROGRAM_SLOT(id), state = Hit;
    if (s->programMade[slot] != id) {
        state = Fresh;
        if (s->programMade[slot]) {
            ULONG words[4], n = 0;
            words[n++] = DESTROY(VIRGL_OBJECT_SHADER); words[n++] = ProgramBase + slot;
            state = Replaced;
            s->programMade[slot] = 0;
            if (s->boundVertex == ProgramBound + slot) s->boundVertex = 0;
            if (s->boundProgram == slot + 1) s->boundProgram = 0;
            if (s->elementsMade[slot / 32] & (1UL << (slot & 31))) {
                /* Its vertex elements go with it; the next draw of either kind binds its own. */
                words[n++] = DESTROY(VIRGL_OBJECT_VERTEX_ELEMENTS); words[n++] = ElementsBase + slot;
                s->elementsMade[slot / 32] &= ~(1UL << (slot & 31));
                if (s->boundElements == slot + 1) s->boundElements = ~0UL;
            }
            if (!rb_gpu_frame_words(gpu, r, image, words, n)) return FALSE;
        }
        if (!shader(gpu, r, image, ProgramBase + slot, stage, text, size)) return FALSE;
        s->programMade[slot] = id;
    }
    ++gpu->d7Profile.caches[kind][state];
    return TRUE;
}

/* FLOAT1..FLOAT4, then D3DCOLOR as its four bytes (the program orders them), UBYTE4 and the
 * SHORTs as numbers. */
static const UCHAR elementFormats[8] = {
    VIRGL_FORMAT_R32_FLOAT, VIRGL_FORMAT_R32G32_FLOAT, VIRGL_FORMAT_R32G32B32_FLOAT, VIRGL_FORMAT_R32G32B32A32_FLOAT,
    VIRGL_FORMAT_R8G8B8A8_UNORM, VIRGL_FORMAT_R8G8B8A8_USCALED, VIRGL_FORMAT_R16G16_SSCALED,
    VIRGL_FORMAT_R16G16B16A16_SSCALED
};

/* The vertex elements of a draw from host buffers: an object for each vertex program, made from
 * the program's element list at ElementsBase plus its slot, and bound when another is. */
static BOOLEAN program_elements(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, ULONG slot)
{
    RB2K_D7_STATE *s = &image->d7;
    ULONG words[4 + 4 * RB2K_D8_ELEMENTS], n = 0, k, count = gpu->programs[slot].elementCount;
    if (!(s->elementsMade[slot / 32] & (1UL << (slot & 31)))) {
        words[n++] = CREATE(VIRGL_OBJECT_VERTEX_ELEMENTS, VIRGL_OBJ_VERTEX_ELEMENTS_SIZE(count));
        words[n++] = ElementsBase + slot;
        for (k = 0; k < count; ++k) {
            ULONG e = gpu->programs[slot].elements[k];
            words[n++] = RB2K_D8_ELEMENT_OFFSET(e);
            words[n++] = 0;                             /* per vertex */
            words[n++] = RB2K_D8_ELEMENT_STREAM(e);
            words[n++] = elementFormats[RB2K_D8_ELEMENT_TYPE(e)];
        }
        s->elementsMade[slot / 32] |= 1UL << (slot & 31);
    }
    if (s->boundElements != slot + 1) {
        words[n++] = BIND(VIRGL_OBJECT_VERTEX_ELEMENTS); words[n++] = ElementsBase + slot;
        s->boundElements = slot + 1;
    }
    return !n || rb_gpu_frame_words(gpu, r, image, words, n);
}

/* The empty elements of the draws that carry their vertices as constants, when a draw from
 * host buffers has bound its own. */
static BOOLEAN plain_elements(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image)
{
    static const ULONG bind[] = { BIND(VIRGL_OBJECT_VERTEX_ELEMENTS), Elements };
    if (!image->d7.boundElements) return TRUE;
    if (!rb_gpu_frame_words(gpu, r, image, bind, 2)) return FALSE;
    image->d7.boundElements = 0;
    return TRUE;
}

/* The renderer keeps fragment constants on the colour image's context. A
 * fixed-function draw that writes the same slot invalidates this copy above. */
static BOOLEAN same_ps_constants(const RB2K_D7_STATE *s, const RB2K_D3D8_DRAW *d)
{
    ULONG i, k;
    if (s->psConstantProgram != d->program || s->psConstantCount != d->constantCount || s->psFog != d->fog)
        return FALSE;
    if (d->fog && (s->psFogColor != d->fogColor || s->psFogStart != d->fogStart ||
                   s->psFogEnd != d->fogEnd || s->psFogDensity != d->fogDensity)) return FALSE;
    for (i = 0; i < d->constantCount; ++i)
        for (k = 0; k < 4; ++k)
            if (s->psConstants[i][k] != d->constants[i][k]) return FALSE;
    return TRUE;
}

/* program: the TGSI text of the pixel shader; textures: the texture of each
 * stage it samples, NULL for the others. */
/* ---- object-space fixed-function draws on host buffers (transform 4) ---- */

static void put_span(TEXT *t, const char *a, const char *end)
{
    while (a < end) {
        if (t->n + 1 >= t->size) { t->overflow = TRUE; return; }
        t->p[t->n++] = *a++;
    }
    t->p[t->n] = 0;
}

static BOOLEAN text_is_prefix(const char *a, const char *prefix)
{
    while (*prefix && *a == *prefix) ++a, ++prefix;
    return !*prefix;
}

static const char *find_span(const char *a, const char *end, const char *what)
{
    for (; a < end; ++a) {
        const char *x = a, *w = what;
        while (*w && x < end && *x == *w) ++x, ++w;
        if (!*w) return a;
    }
    return NULL;
}

/* The object-space shader text base (ps_vertex_text or ps_lit_text, which fetch each vertex field
 * from the constants with a MOV from CONST[ADDR[0].x+field]) with those fetches reading the
 * vertex attributes instead: IN[n] for the n-th field present (colours as D3DCOLOR's bytes, put
 * in order), or Direct3D's default for a field the vertex lacks. Both bases have IMM[0].x one and
 * IMM[0].z zero. 0 when the base has a fetch of another shape. */
static ULONG ff_text(char *out, ULONG size, const char *base, BOOLEAN lit, BOOLEAN transformed, const ULONG *fields)
{
    static const char addr[] = "CONST[ADDR[0].x";
    TEXT t;
    ULONG in[RB2K_D8_FF_FIELDS], inputs = 0, k;
    const char *p = base;
    t.p = out; t.n = 0; t.line = 0; t.size = size; t.overflow = FALSE;
    for (k = 0; k < RB2K_D8_FF_FIELDS; ++k) in[k] = fields[k] == RB2K_D8_FF_ABSENT ? ~0UL : inputs++;
    if (!text_is_prefix(base, "VERT\n")) return 0;
    put(&t, "VERT\n");
    for (k = 0; k < inputs; ++k) { put(&t, "DCL IN["); number(&t, k); put(&t, "]\n"); }
    p += 5;
    while (*p) {
        const char *e = p, *m, *mov;
        while (*e && *e != '\n') ++e;
        m = find_span(p, e, addr);
        mov = find_span(p, e, ": MOV ");
        if (m && mov && mov < m) {
            const char *q = m + sizeof(addr) - 1;
            ULONG f = 0;
            if (*q == '+') for (++q; *q >= '0' && *q <= '9'; ++q) f = 10 * f + (ULONG)(*q - '0');
            if (*q != ']' || q[1] == '.' || f >= RB2K_D8_FF_FIELDS) return 0;
            put_span(&t, p, m);
            if (in[f] != ~0UL) {
                ULONG type = RB2K_D8_FF_TYPE(fields[f]);
                BOOLEAN padded = f > 2 && (fields[f] & RB2K_D8_FF_PADDED) != 0;
                put(&t, "IN["); number(&t, in[f]);
                /* A fetch gives (u, 0, 0, 1) or (u, v, 0, 1); a transformed set wants a one after its last float. */
                put(&t, f == 1 || f == 2 ? "].zyxw" : padded && type == 0 ? "].xwyy" : padded && type == 1 ? "].xywz" : "]");
            } else if (!f) return 0;
            /* Absent: diffuse white, specular and normal zero, a set (0, 0, 0, 1); the transformed
             * shader's IMM[0] is {0.5, 1, 2, 0}, the object-space one's {1, 2, 0, 0}. */
            else if (transformed) put(&t, f == 1 ? "IMM[0].yyyy" : f == 2 ? "IMM[0].wwww" : "IMM[0].wwwy");
            else put(&t, f == 1 ? "IMM[0].xxxx" : f == 2 || (lit && f == 4) ? "IMM[0].zzzz" : "IMM[0].zzzx");
            put_span(&t, q + 1, e);
        } else put_span(&t, p, e);
        put(&t, "\n");
        p = *e ? e + 1 : e;
    }
    return t.overflow ? 0 : t.n + 1;
}

/* The vertex shader and elements of a transform 4 draw, made at the first draw of their key in
 * this colour context (or in place of the oldest), and bound. */
static BOOLEAN ff_shader(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, const RB2K_D3D8_DRAW *d)
{
    static char base[LitText], text[SizedText];
    RB2K_D7_STATE *s = &image->d7;
    const ULONG *fields = d->vertices + RB2K_D8_BUFFER_DRAW_WORDS;
    ULONG key[1 + RB2K_D8_FF_FIELDS], words[4 + 4 * RB2K_D8_FF_FIELDS], n = 0, i, k;
    /* transformed: the position is FLOAT4, as the program gave it (ps_vertex_text's transformed shader). */
    BOOLEAN transformed = RB2K_D8_ELEMENT_TYPE(fields[0]) == 3;
    BOOLEAN clip = !transformed && d->clipMask != 0, lit = !transformed && d->lighting != 0;
    key[0] = (lit ? 1 : 0) | (clip ? 2 : 0) | (transformed ? 4 : 0);
    for (k = 0; k < RB2K_D8_FF_FIELDS; ++k) key[1 + k] = fields[k];
    for (i = 0; i < s->ffUsed; ++i) {
        for (k = 0; k <= RB2K_D8_FF_FIELDS && s->ffKeys[i][k] == key[k]; ++k) {}
        if (k > RB2K_D8_FF_FIELDS) break;
    }
    if (i == s->ffUsed) {
        ULONG size, count = 0;
        if (s->ffUsed < RB2K_D7_FF_KEYS) i = s->ffUsed++;
        else {
            i = s->ffNext;
            s->ffNext = (s->ffNext + 1) % RB2K_D7_FF_KEYS;
            words[n++] = DESTROY(VIRGL_OBJECT_SHADER); words[n++] = FfShaderBase + i;
            words[n++] = DESTROY(VIRGL_OBJECT_VERTEX_ELEMENTS); words[n++] = FfElementsBase + i;
            if (s->boundVertex == FfShaderBase + i) s->boundVertex = 0;
            if (s->boundElements == FfElementsBound + i) s->boundElements = ~0UL;
            s->ffKeys[i][0] = ~0UL;     /* no key until it is made again */
            if (!rb_gpu_frame_words(gpu, r, image, words, n)) return FALSE;
            n = 0;
        }
        size = lit ? ps_lit_text(base, clip, FALSE) : ps_vertex_text(base, !transformed, clip, FALSE);
        size = size ? ff_text(text, sizeof(text), base, lit, transformed, fields) : 0;
        if (!size) { r->status = ERROR_INVALID_DATA; r->stage = RB2K_STAGE_TRANSFER; return FALSE; }
        if (!shader(gpu, r, image, FfShaderBase + i, VertexStage, text, size)) return FALSE;
        for (k = 0; k < RB2K_D8_FF_FIELDS; ++k) count += fields[k] != RB2K_D8_FF_ABSENT;
        words[n++] = CREATE(VIRGL_OBJECT_VERTEX_ELEMENTS, VIRGL_OBJ_VERTEX_ELEMENTS_SIZE(count));
        words[n++] = FfElementsBase + i;
        for (k = 0; k < RB2K_D8_FF_FIELDS; ++k) {
            ULONG e = fields[k];
            if (e == RB2K_D8_FF_ABSENT) continue;
            words[n++] = RB2K_D8_ELEMENT_OFFSET(e);
            words[n++] = 0;                             /* per vertex */
            words[n++] = RB2K_D8_ELEMENT_STREAM(e);
            words[n++] = elementFormats[RB2K_D8_FF_TYPE(e)];
        }
        for (k = 0; k <= RB2K_D8_FF_FIELDS; ++k) s->ffKeys[i][k] = key[k];
        ++gpu->d7Profile.caches[RB2K_CACHE_VS_PROGRAM][Fresh];
    } else ++gpu->d7Profile.caches[RB2K_CACHE_VS_PROGRAM][Hit];
    if (s->boundVertex != FfShaderBase + i) {
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER,0,VIRGL_BIND_SHADER_SIZE); words[n++] = FfShaderBase + i;
        words[n++] = VertexStage;
        s->boundVertex = FfShaderBase + i;
    }
    if (s->boundElements != FfElementsBound + i) {
        words[n++] = BIND(VIRGL_OBJECT_VERTEX_ELEMENTS); words[n++] = FfElementsBase + i;
        s->boundElements = FfElementsBound + i;
    }
    return !n || rb_gpu_frame_words(gpu, r, image, words, n);
}

BOOLEAN rb_gpu_d8_draw(RB2K_GPU *gpu, RB2K_GPU_RESULT *r, RB2K_IMAGE *image, const RB2K_D3D8_DRAW *d,
                       const char *program, ULONG programBytes, const char *vertexProgram, ULONG vertexBytes,
                       RB2K_TEXTURE *const *textures)
{
    RB2K_D7_STATE *s = &image->d7;
    ULONG words[192], n = 0, slot, key[6], state, i, k, h[RB2K_D8_SAMPLERS], views[RB2K_D8_SAMPLERS], busy = 0;
    /* buffered: the vertices are in host buffers named by the RB2K_D8_BUFFER_DRAW after the constants. */
    BOOLEAN shaded = d->transform == 2 || d->transform == 3, buffered = d->transform >= 3, sameConstants;
    /* sized: the fixed-function vertex shader works out each point's size (point_lines). */
    BOOLEAN sized = d->transform < 2 && (d->pointFlags & RB2K_POINT_SIZED) != 0;
    /* object: object-space vertices (transform 1, or 4 with a FLOAT3 position); a transformed
     * transform-4 draw is not clipped to the viewport or by user planes, as transform 0. */
    BOOLEAN object = d->transform == 1 ||
                     (d->transform == 4 && RB2K_D8_ELEMENT_TYPE(d->vertices[RB2K_D8_BUFFER_DRAW_WORDS]) != 3);
    BOOLEAN clipped = d->transform && (shaded || object);   /* to the viewport, and by user planes */
    const RB2K_D8_BUFFER_DRAW *bd = (const RB2K_D8_BUFFER_DRAW *)(d->vertices + 4 * d->vertexConstants);
    ULONG lit = !shaded && d->lighting != 0, lights = lit ? d->lightCount : 0;
    ULONG stages = 0, fill = 0, count = buffered ? 0 : d->count, streams = 0;
    /* User clip planes: after the shader's constants (planes), or before the vertices of object-space
     * draws (ffPlanes). */
    ULONG planes = shaded && d->clipMask ? 6 : 0, ffPlanes = !shaded && d->transform && d->clipMask ? 6 : 0;
    ULONG extra = shaded ? 4 * (RB2K_D8_VS_CONST_BASE - 1) + 4 * d->vertexConstants + 4 * planes :
                  (d->transform ? 56 : 0) + (lit ? 36 + 32 * lights : 0) + 4 * ffPlanes + (sized ? 4 * PointConstants : 0);
    ULONG sets = d->coordSets, words8 = RB2K_D8_VERTEX_WORDS(sets);
    ULONG stride = shaded ? d->vertexWords / 4 : lit ? 4 + (sets ? sets : 1) : 3 + sets, perVertex = 4 * stride;
    ULONG total = 28 + (clipped || d->scissorOn ? 4 : 0) + extra + perVertex * count, *p;
    ULONG width = dimension_bits(image->width), height = dimension_bits(image->height);
    gpu->d8Step = 1;
    if (!rb_gpu_prepare_target(gpu, r, image)) return FALSE;
    if (buffered) {
        /* The buffers the draw reads are attached to this colour context before its commands;
         * then the streams up to the last one given, and the index buffer, join the draw. */
        for (k = 0; k < RB2K_D8_STREAMS; ++k) {
            if (!(bd->streams & (1UL << k))) continue;
            if (!rb_gpu_buffer_attach(gpu, r, rb_gpu_buffer(gpu, bd->stream[k].buffer), image)) return FALSE;
            streams = k + 1;
        }
        if (bd->indexSize && !rb_gpu_buffer_attach(gpu, r, rb_gpu_buffer(gpu, bd->indexBuffer), image)) return FALSE;
        total += 1 + 3 * streams + (bd->indexSize ? 4 : 0);
    }
    if (!s->pipeline) {
        if (!rb_gpu_frame_words(gpu,r,image,pipeline,sizeof(pipeline)/sizeof(*pipeline))) return FALSE;
        s->pipeline = TRUE;
        s->boundElements = 0;
    }
    gpu->d8Step = 2;
    if (shaded) {
        /* The vertex program: this colour context's host shader of it, made at its first draw here. */
        slot = RB2K_D8_PROGRAM_SLOT(d->vertexProgram);
        if (!program_shader(gpu, r, image, RB2K_CACHE_VS_PROGRAM, d->vertexProgram, VertexStage, vertexProgram, vertexBytes))
            return FALSE;
        if (s->boundVertex != ProgramBound + slot) {
            ULONG bind[] = { VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER,0,VIRGL_BIND_SHADER_SIZE), ProgramBase + slot, VertexStage };
            if (!rb_gpu_frame_words(gpu,r,image,bind,3)) return FALSE;
            s->boundVertex = ProgramBound + slot;
        }
        if (buffered && !program_elements(gpu, r, image, slot)) return FALSE;
    }
    if (!buffered && !plain_elements(gpu, r, image)) return FALSE;
    if (d->transform == 4) {
        if (!ff_shader(gpu, r, image, d)) return FALSE;
    } else if (!shaded) {
        /* Index 1: the clip variants of the object-space shaders (user clip planes). */
        static char transformedText[LitText], objectText[2][LitText], litText[2][LitText], sizedText[SizedText];
        static ULONG transformedSize, objectSize[2], litSize[2];
        ULONG clip = d->transform && d->clipMask ? 1 : 0;
        ULONG want = d->lighting ? (clip ? 512 : 32) : d->transform ? (clip ? 256 : 16) : 8;
        ULONG handle = d->lighting ? (clip ? PsLitClipShader : PsLitShader) :
                       d->transform ? (clip ? PsObjectClipShader : PsObjectShader) : PsVertexShader;
        if (sized) {    /* the same five shaders with point_lines; their bits lie above the others' */
            ULONG which = d->lighting ? 3 + clip : d->transform ? 1 + clip : 0;
            want = 1024UL << which;
            handle = PsPointShaderBase + which;
        }
        if (!(s->vertexShaders & want)) {
            ULONG made = 0;     /* the sized texts are made each time: a colour context needs each once */
            ULONG *size = sized ? &made : d->lighting ? &litSize[clip] : d->transform ? &objectSize[clip] : &transformedSize;
            char *text = sized ? sizedText : d->lighting ? litText[clip] : d->transform ? objectText[clip] : transformedText;
            if (!*size) *size = d->lighting ? ps_lit_text(text, clip != 0, sized) : ps_vertex_text(text, d->transform != 0, clip != 0, sized);
            if (!*size) { r->status = ERROR_INVALID_DATA; r->stage = RB2K_STAGE_TRANSFER; return FALSE; }
            if (!shader(gpu, r, image, handle, VertexStage, text, *size)) return FALSE;
            s->vertexShaders |= want;
        }
        if (s->boundVertex != want) {
            ULONG bind[] = { VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER,0,VIRGL_BIND_SHADER_SIZE), handle, VertexStage };
            if (!rb_gpu_frame_words(gpu,r,image,bind,3)) return FALSE;
            s->boundVertex = want;
        }
    }
    gpu->d8Step = 3;
    if (!fixed_states(gpu, r, image, d->depthState, d->alphaTest, d->blend, d->cull,
                      clipped || d->scissorOn, d->stencil, d->stencilRef, clipped ? d->clipMask : 0,
                      d->primitive, d->pointSize, d->pointFlags, 0xffu << 2)) return FALSE;
    /* The pixel program's host shader, like the vertex program's. The fixed-function draws
     * bind their fragment shaders through s->shader, which this leaves with none bound. */
    gpu->d8Step = 4;
    slot = RB2K_D8_PROGRAM_SLOT(d->program);
    if (!program_shader(gpu, r, image, RB2K_CACHE_PS_SHADER, d->program, FragmentStage, program, programBytes)) return FALSE;
    if (s->boundProgram != slot + 1 || s->shader.bound) {
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER,0,VIRGL_BIND_SHADER_SIZE);
        words[n++] = ProgramBase + slot; words[n++] = FragmentStage;
        s->boundProgram = slot + 1;
        s->shader.bound = 0;
    }
    gpu->d8Step = 5;
    /* The program's constants, then for fog its colour and start, end, density. */
    sameConstants = same_ps_constants(s, d);
    if (!sameConstants) {
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER,0,2 + 4 * d->constantCount + (d->fog ? 8 : 0));
        words[n++] = FragmentStage; words[n++] = 0;
        VideoPortMoveMemory(words + n, (PVOID)d->constants, d->constantCount * 16);
        n += 4 * d->constantCount;
        if (d->fog) {
            words[n++] = rb_gpu_channel((d->fogColor >> 16) & 255);
            words[n++] = rb_gpu_channel((d->fogColor >> 8) & 255);
            words[n++] = rb_gpu_channel(d->fogColor & 255);
            words[n++] = 0x3f800000;
            words[n++] = d->fogStart; words[n++] = d->fogEnd; words[n++] = d->fogDensity; words[n++] = 0;
        }
    }
    if (n && !rb_gpu_frame_words(gpu, r, image, words, n)) return FALSE;
    if (sameConstants) {
        ++gpu->psConstantStats.reused;
        gpu->psConstantStats.bytesAvoided += 12 + 16 * d->constantCount + (d->fog ? 32 : 0);
    } else {
        ++gpu->psConstantStats.writes;
        s->psConstantProgram = d->program;
        s->psConstantCount = d->constantCount;
        s->psFog = d->fog; s->psFogColor = d->fogColor; s->psFogStart = d->fogStart;
        s->psFogEnd = d->fogEnd; s->psFogDensity = d->fogDensity;
        VideoPortMoveMemory(s->psConstants, (PVOID)d->constants, d->constantCount * 16);
    }
    n = 0;
    /* Each sampled stage gets its sampler and view in its own slot; slots
     * below the last sampled one that the program does not sample repeat a
     * sampled stage's objects. */
    gpu->d8Step = 6;
    for (k = 0; k < RB2K_D8_SAMPLERS; ++k) {
        if (!textures[k]) continue;
        stages = k + 1;
        fill = k;
        key[0] = d->samplers[k]; key[1] = d->borders[k];
        slot = cache_slot_busy(gpu, RB2K_CACHE_PS_SAMPLER, &s->psSampler, RB2K_D8_SAMPLER_KEYS, key, 2, &state, busy);
        busy |= 1UL << slot;
        if (state != Hit) n += sampler_words(words + n, PsSamplerBase + slot, state, d->samplers[k], d->borders[k]);
        h[k] = PsSamplerBase + slot;
        views[k] = PsViewBase + k;
        if (s->psViews[k] != textures[k]->id) {
            if (s->psViews[k]) { words[n++] = DESTROY(VIRGL_OBJECT_SAMPLER_VIEW); words[n++] = PsViewBase + k; }
            words[n++] = CREATE(VIRGL_OBJECT_SAMPLER_VIEW, VIRGL_OBJ_SAMPLER_VIEW_SIZE);
            words[n++] = PsViewBase + k; words[n++] = textures[k]->id;
            words[n++] = textures[k]->format ? textures[k]->format : VIRGL_FORMAT_B8G8R8A8_UNORM;
            words[n++] = textures[k]->faces == 6 ? 5UL << 16 : 0;   /* the six faces of a cube map */
            words[n++] = (textures[k]->levels - 1) << 8;   /* all mipmap levels */
            words[n++] = 0x688; /* identity swizzle */
            s->psViews[k] = textures[k]->id;
        }
        /* Nothing to send when the sampler and view are already current. */
        if (n && !rb_gpu_frame_words(gpu, r, image, words, n)) return FALSE;
        n = 0;
    }
    gpu->d8Step = 7;
    if (stages) {
        for (k = 0; k < stages; ++k) if (!textures[k]) { h[k] = h[fill]; views[k] = views[fill]; }
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES,0,VIRGL_BIND_SAMPLER_STATES(stages));
        words[n++] = FragmentStage; words[n++] = 0;
        for (k = 0; k < stages; ++k) words[n++] = h[k];
        words[n++] = VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS,0,VIRGL_SET_SAMPLER_VIEWS_SIZE(stages));
        words[n++] = FragmentStage; words[n++] = 0;
        for (k = 0; k < stages; ++k) words[n++] = views[k];
        if (!rb_gpu_frame_words(gpu, r, image, words, n)) return FALSE;
        n = 0;
        /* The fixed-function draws bind their own slots again next time. */
        s->boundSamplers = s->boundViews = 0;
    }
    gpu->d8Step = 8;
    p = rb_gpu_frame_reserve(gpu, r, image, total);
    if (!p) return FALSE;
    *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE,0,VIRGL_SET_VIEWPORT_STATE_SIZE(1));
    *p++ = 0;
    *p++ = width - (1UL << 23);
    *p++ = height - (1UL << 23);
    *p++ = 0x3f000000;
    *p++ = width - (1UL << 23);
    *p++ = height - (1UL << 23);
    *p++ = 0x3f000000;
    if (clipped || d->scissorOn) {
        /* Transformed draws are clipped to the viewport, and with the scissor test to its rectangle too. */
        ULONG x0 = 0, y0 = 0, x1 = image->width, y1 = image->height;
        if (clipped) {
            x0 = d->viewport[0]; y0 = d->viewport[1];
            if (x1 > d->viewport[0] + d->viewport[2]) x1 = d->viewport[0] + d->viewport[2];
            if (y1 > d->viewport[1] + d->viewport[3]) y1 = d->viewport[1] + d->viewport[3];
        }
        if (d->scissorOn) {
            if (x0 < d->scissor[0]) x0 = d->scissor[0];
            if (y0 < d->scissor[1]) y0 = d->scissor[1];
            if (x1 > d->scissor[2]) x1 = d->scissor[2];
            if (y1 > d->scissor[3]) y1 = d->scissor[3];
        }
        if (x0 > x1) x0 = x1;
        if (y0 > y1) y0 = y1;
        *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE,0,VIRGL_SET_SCISSOR_STATE_SIZE(1));
        *p++ = 0; *p++ = x0 | y0 << 16; *p++ = x1 | y1 << 16;
    }
    *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER,0,6+extra+perVertex*count);
    *p++ = VertexStage; *p++ = 0;
    /* w: where a vertex program's vertices start, or the point constants after the vertices and lights. */
    *p++ = width; *p++ = height; *p++ = stride;
    *p++ = shaded ? RB2K_D8_VS_CONST_BASE + d->vertexConstants + planes :
           sized ? (lit ? LitVertexBase : d->transform ? 15 : 1) + ffPlanes + stride * count + LitLightConstants * lights : 0;
    if (shaded) {
        /* The viewport, its depth range, the integer and boolean constants of static flow control
         * (CONST[3..18]), then the shader's constants and the vertices as they came. */
        for (i = 0; i < 4; ++i)
            *p++ = i < 2 ? origin_bits(d->viewport[i], d->primitive == RB2K_PRIM_POINTS) : integer_bits(d->viewport[i]);
        *p++ = d->viewport[4]; *p++ = d->viewport[5]; *p++ = 0; *p++ = 0;
        for (i = 0; i < 4 * (RB2K_D8_VS_CONST_BASE - 3); ++i) *p++ = d->flowConstants[i / 4][i % 4];
        for (i = 0; i < 4 * d->vertexConstants; ++i) *p++ = d->vertices[i];
        for (i = 0; i < 4 * planes; ++i) *p++ = d->clipPlanes[i / 4][i % 4];
        /* count is zero for a draw from host buffers. */
        for (i = 4 * d->vertexConstants; i < 4 * d->vertexConstants + count * d->vertexWords; ++i) *p++ = d->vertices[i];
    } else if (d->transform) {
        ULONG m, row, col;
        for (m = 0; m < 3; ++m)
            for (col = 0; col < 4; ++col)
                for (row = 0; row < 4; ++row) *p++ = d->matrices[m][row * 4 + col];
        for (i = 0; i < 4; ++i)
            *p++ = i < 2 ? origin_bits(d->viewport[i], d->primitive == RB2K_PRIM_POINTS) : integer_bits(d->viewport[i]);
        *p++ = d->viewport[4]; *p++ = d->viewport[5]; *p++ = 0; *p++ = 0;
    }
    if (lit) {
        /* Constants 15..23 of lit_lines, as in rb_gpu_d7_draw. */
        const ULONG one = 0x3f800000, sources = d->lightFlags >> RB2K_D7_SOURCE_SHIFT;
        *p++ = rb_gpu_channel((d->ambient >> 16) & 255);
        *p++ = rb_gpu_channel((d->ambient >> 8) & 255);
        *p++ = rb_gpu_channel(d->ambient & 255);
        *p++ = rb_gpu_channel(d->ambient >> 24);
        for (k = 0; k < 16; ++k) *p++ = d->material[k];
        *p++ = d->material[16];
        *p++ = d->lightFlags & RB2K_D7_NORMALIZE ? one : 0;
        *p++ = d->lightFlags & RB2K_D7_LOCAL_VIEWER ? one : 0;
        *p++ = d->specular ? one : 0;
        for (k = 0; k < 4; ++k) {
            *p++ = ((sources >> 2*k) & 3) == 1 ? one : 0;
            *p++ = ((sources >> 2*k) & 3) == 2 ? one : 0;
        }
        *p++ = lights; *p++ = LitVertexBase + ffPlanes + stride * count; *p++ = 0; *p++ = 0;
    }
    for (i = 0; i < 4 * ffPlanes; ++i) *p++ = d->clipPlanes[i / 4][i % 4];
    for (i = 0; !shaded && i < count; ++i) {
        const RB2K_D3D8_VERTEX *v = (const RB2K_D3D8_VERTEX *)(d->vertices + i * words8);
        *p++ = v->x; *p++ = v->y; *p++ = v->z; *p++ = v->rhw;
        *p++ = rb_gpu_channel((v->diffuse >> 16) & 255);
        *p++ = rb_gpu_channel((v->diffuse >> 8) & 255);
        *p++ = rb_gpu_channel(v->diffuse & 255);
        *p++ = rb_gpu_channel(v->diffuse >> 24);
        *p++ = rb_gpu_channel((v->specular >> 16) & 255);
        *p++ = rb_gpu_channel((v->specular >> 8) & 255);
        *p++ = rb_gpu_channel(v->specular & 255);
        *p++ = rb_gpu_channel(v->specular >> 24);
        if (lit) {
            /* set 0, normal, sets 1.. */
            if (sets) { *p++ = v->tc[0][0]; *p++ = v->tc[0][1]; *p++ = v->tc[0][2]; *p++ = v->tc[0][3]; }
            else { *p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0x3f800000; }
            *p++ = v->nx; *p++ = v->ny; *p++ = v->nz; *p++ = 0;
            for (k = 1; k < sets; ++k) {
                *p++ = v->tc[k][0]; *p++ = v->tc[k][1]; *p++ = v->tc[k][2]; *p++ = v->tc[k][3];
            }
        } else for (k = 0; k < sets; ++k) {
            *p++ = v->tc[k][0]; *p++ = v->tc[k][1]; *p++ = v->tc[k][2]; *p++ = v->tc[k][3];
        }
    }
    for (i = 0; i < lights; ++i) {
        /* As in rb_gpu_d7_draw. */
        const ULONG *l = d->lights[i];
        for (k = 1; k <= 12; ++k) *p++ = l[k];
        *p++ = l[13]; *p++ = l[14]; *p++ = l[15]; *p++ = 0x3f800000;
        *p++ = l[16]; *p++ = l[17]; *p++ = l[18]; *p++ = 0;
        *p++ = l[19]; *p++ = l[21]; *p++ = l[22]; *p++ = l[23];
        *p++ = l[24]; *p++ = l[25]; *p++ = l[20]; *p++ = 0;
        *p++ = l[0] == 3 ? 0x3f800000 : 0; *p++ = l[0] == 2 ? 0x3f800000 : 0; *p++ = 0; *p++ = 0;
    }
    if (sized) {
        /* point_lines: the viewport height (or 1), the smallest and largest size; then A, B and C. */
        BOOLEAN scaled = (d->pointFlags & RB2K_POINT_SCALED) != 0;
        *p++ = scaled ? integer_bits(d->viewport[3]) : 0x3f800000; *p++ = d->pointRange[0]; *p++ = d->pointRange[1]; *p++ = 0;
        *p++ = scaled ? d->pointScale[0] : 0x3f800000; *p++ = scaled ? d->pointScale[1] : 0;
        *p++ = scaled ? d->pointScale[2] : 0; *p++ = 0;
    }
    if (buffered) {
        /* Each stream's buffer with its stride and the offset of vertex zero (a stream not given
         * has no buffer), the index buffer, and the draw as Direct3D named it. */
        *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS,0,VIRGL_SET_VERTEX_BUFFERS_SIZE(streams));
        for (k = 0; k < streams; ++k) {
            BOOLEAN given = (bd->streams & (1UL << k)) != 0;
            *p++ = given ? bd->stream[k].stride : 0;
            *p++ = given ? bd->stream[k].offset : 0;
            *p++ = given ? rb_gpu_buffer(gpu, bd->stream[k].buffer)->id : 0;
        }
        if (bd->indexSize) {
            *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_INDEX_BUFFER,0,VIRGL_SET_INDEX_BUFFER_SIZE(1));
            *p++ = rb_gpu_buffer(gpu, bd->indexBuffer)->id; *p++ = bd->indexSize; *p++ = bd->indexOffset;
        }
        *p++ = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO,0,VIRGL_DRAW_VBO_SIZE);
        *p++ = bd->start; *p++ = bd->count; *p++ = bd->mode; *p++ = bd->indexSize ? 1 : 0; *p++ = 1;
        *p++ = bd->indexSize ? (ULONG)bd->bias : 0; *p++ = 0;
        *p++ = 0; *p++ = 0;
        *p++ = bd->indexSize ? bd->minIndex : bd->start;
        *p++ = bd->indexSize ? bd->maxIndex : bd->start + bd->count - 1;
        *p++ = 0;
        ++gpu->d7Profile.bufferDraws;
        image->uniform = FALSE;
        return TRUE;
    }
    *p++ = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO,0,VIRGL_DRAW_VBO_SIZE);
    *p++ = 0; *p++ = count; *p++ = PIPE_MODE(d->primitive); *p++ = 0; *p++ = 1; *p++ = 0; *p++ = 0;
    *p++ = 0; *p++ = 0; *p++ = 0; *p++ = count - 1; *p++ = 0;
    image->uniform = FALSE;
    return TRUE;
}
