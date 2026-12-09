/* A logging stand-in for d3d9.dll, for finding out what a Direct3D 9 program
 * asks for that the runtime refuses. Copy it into the program's folder as
 * d3d9.dll, with the system's d3d9.dll beside it as d3d9real.dll; every other
 * export is forwarded there. It writes d9trace.log in the current folder:
 * format checks for volume and cube textures and all failed ones, every volume
 * texture created, every texture or cube texture that could not be, and the
 * first few device caps the program reads (the ones programs test for shader
 * model 2), and every pixel shader the program creates, as its tokens in
 * hexadecimal without the comments ("PS n: ...", 16 tokens to a line).
 * Frame times at each Present go to presents.log (presenttime.h). */
#include <windows.h>
#include <d3d9.h>
#include "presenttime.h"

static HMODULE self;
static void say_failed(const char *what, HRESULT hr);
static HANDLE logFile = INVALID_HANDLE_VALUE;
static HRESULT (WINAPI *realCheckFormat)(IDirect3D9 *, UINT, D3DDEVTYPE, D3DFORMAT, DWORD, D3DRESOURCETYPE, D3DFORMAT);
static HRESULT (WINAPI *realGetCaps)(IDirect3D9 *, UINT, D3DDEVTYPE, D3DCAPS9 *);
static HRESULT (WINAPI *realCreateDevice)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *,
                                         IDirect3DDevice9 **);
static HRESULT (WINAPI *realCreateTexture)(IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                          IDirect3DTexture9 **, HANDLE *);
static HRESULT (WINAPI *realCreateVolume)(IDirect3DDevice9 *, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                         IDirect3DVolumeTexture9 **, HANDLE *);
static HRESULT (WINAPI *realCreateCube)(IDirect3DDevice9 *, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                       IDirect3DCubeTexture9 **, HANDLE *);

static HRESULT (WINAPI *realCreatePixelShader)(IDirect3DDevice9 *, const DWORD *, IDirect3DPixelShader9 **);

static void say(const char *text)
{
    DWORD written;
    if (logFile == INVALID_HANDLE_VALUE) {
        logFile = CreateFileA("d9trace.log", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
        if (logFile == INVALID_HANDLE_VALUE) return;
    }
    WriteFile(logFile, text, lstrlenA(text), &written, NULL);
    FlushFileBuffers(logFile);
}

/* A format code as text: four characters for FOURCC codes, else the number. */
static void format_name(char *out, D3DFORMAT f)
{
    DWORD v = (DWORD)f;
    if (v > 255 && ((v & 0xff) >= ' ' && (v >> 24) >= ' '))
        wsprintfA(out, "'%c%c%c%c'", (int)(v & 0xff), (int)((v >> 8) & 0xff), (int)((v >> 16) & 0xff), (int)(v >> 24));
    else wsprintfA(out, "%lu", v);
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) { self = module; pt_attach(); }
    if (reason == DLL_PROCESS_DETACH) pt_detach();
    return TRUE;
}

/* The hooks stay in the runtime's vtables: a program that frees this DLL after
 * probing it must not unload them (one reference more, never released). */
static void pin(void)
{
    static int pinned;
    char path[MAX_PATH];
    if (!pinned && self && GetModuleFileNameA(self, path, sizeof(path))) pinned = LoadLibraryA(path) != NULL;
}

static void patch(void **slot, void *hook, void **real)
{
    DWORD old;
    if (*slot == hook) return;
    if (!*real) *real = *slot;
    if (VirtualProtect(slot, sizeof(*slot), PAGE_EXECUTE_READWRITE, &old)) {
        *slot = hook;
        VirtualProtect(slot, sizeof(*slot), old, &old);
    }
}

static HRESULT WINAPI check_format(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, D3DFORMAT adapterFormat,
                                   DWORD usage, D3DRESOURCETYPE resource, D3DFORMAT format)
{
    HRESULT hr = realCheckFormat(d3d, adapter, type, adapterFormat, usage, resource, format);
    if (FAILED(hr) || resource == D3DRTYPE_VOLUMETEXTURE || resource == D3DRTYPE_CUBETEXTURE) {
        char line[160], name[16];
        format_name(name, format);
        wsprintfA(line, "CheckDeviceFormat resource=%d usage=0x%lx format=%s -> 0x%08lx\r\n", (int)resource,
                  usage, name, (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI get_caps(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, D3DCAPS9 *caps)
{
    static int logged;
    HRESULT hr = realGetCaps(d3d, adapter, type, caps);
    if (logged < 4 && SUCCEEDED(hr) && caps) {
        char line[480];
        ++logged;
        wsprintfA(line, "GetDeviceCaps type=%d ps=%08lx vs=%08lx ps20=%lx,%d,%d,%d,%d vs20=%lx,%d,%d,%d "
                  "textures=%lu rts=%lu stages=%lu decltypes=%lx caps2=%lx devcaps=%lx devcaps2=%lx texcaps=%lx "
                  "maxtex=%lux%lu vsconst=%lu psmax=%lu\r\n", (int)type, caps->PixelShaderVersion,
                  caps->VertexShaderVersion, caps->PS20Caps.Caps, caps->PS20Caps.DynamicFlowControlDepth,
                  caps->PS20Caps.NumTemps, caps->PS20Caps.StaticFlowControlDepth, caps->PS20Caps.NumInstructionSlots,
                  caps->VS20Caps.Caps, caps->VS20Caps.DynamicFlowControlDepth, caps->VS20Caps.NumTemps,
                  caps->VS20Caps.StaticFlowControlDepth, caps->MaxSimultaneousTextures, caps->NumSimultaneousRTs,
                  caps->MaxTextureBlendStages, caps->DeclTypes, caps->Caps2, caps->DevCaps, caps->DevCaps2,
                  caps->TextureCaps, caps->MaxTextureWidth, caps->MaxTextureHeight, caps->MaxVertexShaderConst,
                  caps->MaxPixelShader30InstructionSlots);
        say(line);
        {   /* the whole record, 16 words a line, for checks of fields not named above */
            const DWORD *w = (const DWORD *)caps;
            int k, j;
            for (k = 0; k < (int)(sizeof(*caps) / 4); k += 16) {
                int at = wsprintfA(line, "GetDeviceCaps type=%d words %03x:", (int)type, k * 4);
                for (j = k; j < k + 16 && j < (int)(sizeof(*caps) / 4); ++j) at += wsprintfA(line + at, " %08lx", w[j]);
                lstrcpyA(line + at, "\r\n");
                say(line);
            }
        }
    }
    return hr;
}

static HRESULT WINAPI create_texture(IDirect3DDevice9 *device, UINT width, UINT height, UINT levels, DWORD usage,
                                     D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9 **texture, HANDLE *shared)
{
    HRESULT hr = realCreateTexture(device, width, height, levels, usage, format, pool, texture, shared);
    {
        /* The first sixty of a device: what was asked for and how many levels came of it (a program
         * that asks for D3DUSAGE_AUTOGENMIPMAP, 0x400, gets one level where the driver cannot). */
        static int made;
        if (SUCCEEDED(hr) && made < 60 && texture && *texture) {
            char line[200], name[16];
            ++made;
            format_name(name, format);
            wsprintfA(line, "CreateTexture %ux%u levels=%u usage=0x%lx format=%s pool=%d -> levels %lu\r\n", width, height,
                      levels, usage, name, (int)pool, (DWORD)IDirect3DTexture9_GetLevelCount(*texture));
            say(line);
        }
    }
    if (FAILED(hr)) {
        char line[160], name[16];
        format_name(name, format);
        wsprintfA(line, "CreateTexture %ux%u levels=%u usage=0x%lx format=%s pool=%d -> 0x%08lx\r\n", width, height,
                  levels, usage, name, (int)pool, (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI create_volume(IDirect3DDevice9 *device, UINT width, UINT height, UINT depth, UINT levels,
                                    DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture9 **volume,
                                    HANDLE *shared)
{
    HRESULT hr = realCreateVolume(device, width, height, depth, levels, usage, format, pool, volume, shared);
    char line[160], name[16];
    format_name(name, format);
    wsprintfA(line, "CreateVolumeTexture %ux%ux%u levels=%u usage=0x%lx format=%s pool=%d -> 0x%08lx\r\n", width,
              height, depth, levels, usage, name, (int)pool, (DWORD)hr);
    say(line);
    return hr;
}

static HRESULT WINAPI create_cube(IDirect3DDevice9 *device, UINT edge, UINT levels, DWORD usage, D3DFORMAT format,
                                  D3DPOOL pool, IDirect3DCubeTexture9 **cube, HANDLE *shared)
{
    HRESULT hr = realCreateCube(device, edge, levels, usage, format, pool, cube, shared);
    if (FAILED(hr)) {
        char line[160], name[16];
        format_name(name, format);
        wsprintfA(line, "CreateCubeTexture %u levels=%u usage=0x%lx format=%s pool=%d -> 0x%08lx\r\n", edge, levels,
                  usage, name, (int)pool, (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI create_pixel_shader(IDirect3DDevice9 *device, const DWORD *tokens, IDirect3DPixelShader9 **shader)
{
    static int number;
    HRESULT hr = realCreatePixelShader(device, tokens, shader);
    char line[240];
    UINT i = 0, on = 0;
    int at;
    ++number;
    wsprintfA(line, "CreatePixelShader %d version=%08lx -> 0x%08lx\r\n", number, tokens ? tokens[0] : 0UL, (DWORD)hr);
    say(line);
    if (!tokens) return hr;
    at = wsprintfA(line, "PS %d:", number);
    while (i < 4096) {
        DWORD t = tokens[i];
        if ((t & 0xffff) == 0xfffe && i) { i += 1 + ((t >> 16) & 0x7fff); continue; }   /* a comment */
        at += wsprintfA(line + at, " %lx", t);
        if (++on == 16 || t == 0x0000ffff) {
            lstrcatA(line, "\r\n");
            say(line);
            at = wsprintfA(line, "PS %d:", number);
            on = 0;
        }
        if (t == 0x0000ffff) break;
        ++i;
    }
    return hr;
}

static HRESULT (WINAPI *realCheckType)(IDirect3D9 *, UINT, D3DDEVTYPE, D3DFORMAT, D3DFORMAT, BOOL);
static HRESULT (WINAPI *realSetRenderState)(IDirect3DDevice9 *, D3DRENDERSTATETYPE, DWORD);

static HRESULT WINAPI check_type(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, D3DFORMAT display,
                                 D3DFORMAT backBuffer, BOOL windowed)
{
    HRESULT hr = realCheckType(d3d, adapter, type, display, backBuffer, windowed);
    char line[128];
    wsprintfA(line, "CheckDeviceType type=%d display=%lu back=%lu windowed=%d -> 0x%08lx\r\n", (int)type,
              (DWORD)display, (DWORD)backBuffer, (int)windowed, (DWORD)hr);
    say(line);
    return hr;
}

/* The blend factors, the colour write mask and the blend switch a device sets, each value once:
 * they show a program that lights through the destination alpha. */
static DWORD statesSeen[96][2];
static int statesSeenCount;

static HRESULT WINAPI set_render_state(IDirect3DDevice9 *device, D3DRENDERSTATETYPE state, DWORD value)
{
    if (state == D3DRS_SRCBLEND || state == D3DRS_DESTBLEND || state == D3DRS_COLORWRITEENABLE ||
        state == D3DRS_SEPARATEALPHABLENDENABLE || state == D3DRS_FOGENABLE) {
        int i;
        for (i = 0; i < statesSeenCount; ++i) if (statesSeen[i][0] == (DWORD)state && statesSeen[i][1] == value) break;
        if (i == statesSeenCount && statesSeenCount < 96) {
            char line[64];
            statesSeen[statesSeenCount][0] = (DWORD)state; statesSeen[statesSeenCount++][1] = value;
            wsprintfA(line, "SetRenderState %lu = 0x%lx\r\n", (DWORD)state, value);
            say(line);
        }
    }
    return realSetRenderState(device, state, value);
}

static void say_present(const char *when, const D3DPRESENT_PARAMETERS *p)
{
    char line[256];
    if (!p) return;
    wsprintfA(line, "  present %s: %ux%u back=%lu count=%u multisample=%d swap=%d windowed=%d depth=%d/%lu flags=0x%lx hz=%u interval=0x%x\r\n",
              when, p->BackBufferWidth, p->BackBufferHeight, (DWORD)p->BackBufferFormat, p->BackBufferCount,
              (int)p->MultiSampleType, (int)p->SwapEffect, (int)p->Windowed, (int)p->EnableAutoDepthStencil,
              (DWORD)p->AutoDepthStencilFormat, p->Flags, p->FullScreen_RefreshRateInHz, p->PresentationInterval);
    say(line);
}

/* Frame times: each Present, and the draw calls of a frame (to tell scene frames from light ones). */
static HRESULT (WINAPI *realPresent)(IDirect3DDevice9 *, const RECT *, const RECT *, HWND, const RGNDATA *);
static HRESULT (WINAPI *realDraw)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT);
static HRESULT (WINAPI *realDrawIndexed)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
static HRESULT (WINAPI *realDrawUP)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
static HRESULT (WINAPI *realDrawIndexedUP)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *, D3DFORMAT,
                                           const void *, UINT);

static HRESULT WINAPI present(IDirect3DDevice9 *device, const RECT *from, const RECT *to, HWND window, const RGNDATA *dirty)
{
    HRESULT hr = realPresent(device, from, to, window, dirty);
    say_failed("Present", hr);
    pt_present();
    return hr;
}

static HRESULT WINAPI draw(IDirect3DDevice9 *device, D3DPRIMITIVETYPE type, UINT start, UINT count)
{
    ++pt.frameDraws;
    return realDraw(device, type, start, count);
}

static HRESULT WINAPI draw_indexed(IDirect3DDevice9 *device, D3DPRIMITIVETYPE type, INT base, UINT least, UINT vertices,
                                   UINT start, UINT count)
{
    ++pt.frameDraws;
    return realDrawIndexed(device, type, base, least, vertices, start, count);
}

static HRESULT WINAPI draw_up(IDirect3DDevice9 *device, D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride)
{
    ++pt.frameDraws;
    return realDrawUP(device, type, count, data, stride);
}

static HRESULT WINAPI draw_indexed_up(IDirect3DDevice9 *device, D3DPRIMITIVETYPE type, UINT least, UINT vertices,
                                      UINT count, const void *indices, D3DFORMAT format, const void *data, UINT stride)
{
    ++pt.frameDraws;
    return realDrawIndexedUP(device, type, least, vertices, count, indices, format, data, stride);
}

/* D9TRACE_HOOKS=none: forward only (no hooks); =presents: only the frame-time hooks; unset: all. */
static int hooks(void)
{
    static int mode = -1;
    if (mode < 0) {
        char value[16];
        DWORD n = GetEnvironmentVariableA("D9TRACE_HOOKS", value, sizeof(value));
        mode = n && n < sizeof(value) ? (!lstrcmpiA(value, "none") ? 0 : !lstrcmpiA(value, "presents") ? 1 : 2) : 2;
    }
    return mode;
}

/* Device life (#453): each Release with the count left, Reset, the cooperative level when it is not
 * D3D_OK, the texture memory left after creation, and every failed surface or buffer creation. */
static ULONG (WINAPI *realRelease)(IDirect3DDevice9 *);
static HRESULT (WINAPI *realReset)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
static HRESULT (WINAPI *realTestCoop)(IDirect3DDevice9 *);
static HRESULT (WINAPI *realCreateRT)(IDirect3DDevice9 *, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL,
                                     IDirect3DSurface9 **, HANDLE *);
static HRESULT (WINAPI *realCreateDS)(IDirect3DDevice9 *, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL,
                                     IDirect3DSurface9 **, HANDLE *);
static HRESULT (WINAPI *realCreateVB)(IDirect3DDevice9 *, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9 **, HANDLE *);
static HRESULT (WINAPI *realCreateIB)(IDirect3DDevice9 *, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9 **, HANDLE *);

static ULONG WINAPI device_release(IDirect3DDevice9 *device)
{
    char line[64];
    ULONG n = realRelease(device);
    if (n < 4) { wsprintfA(line, "Device Release -> %lu\r\n", n); say(line); }
    return n;
}

static HRESULT WINAPI device_reset(IDirect3DDevice9 *device, D3DPRESENT_PARAMETERS *params)
{
    char line[64];
    HRESULT hr;
    say_present("reset", params);
    hr = realReset(device, params);
    wsprintfA(line, "Reset -> 0x%08lx\r\n", (DWORD)hr);
    say(line);
    return hr;
}

static HRESULT WINAPI device_test_coop(IDirect3DDevice9 *device)
{
    static HRESULT last;
    HRESULT hr = realTestCoop(device);
    if (hr != last) {
        char line[64];
        wsprintfA(line, "TestCooperativeLevel -> 0x%08lx\r\n", (DWORD)hr);
        say(line);
        last = hr;
    }
    return hr;
}

static HRESULT WINAPI create_rt(IDirect3DDevice9 *device, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q,
                                BOOL lockable, IDirect3DSurface9 **s, HANDLE *share)
{
    HRESULT hr = realCreateRT(device, w, h, f, ms, q, lockable, s, share);
    if (FAILED(hr)) {
        char line[128];
        wsprintfA(line, "CreateRenderTarget %ux%u format=%lu ms=%d -> 0x%08lx\r\n", w, h, (DWORD)f, (int)ms, (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI create_ds(IDirect3DDevice9 *device, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q,
                                BOOL discard, IDirect3DSurface9 **s, HANDLE *share)
{
    HRESULT hr = realCreateDS(device, w, h, f, ms, q, discard, s, share);
    if (FAILED(hr)) {
        char line[128];
        wsprintfA(line, "CreateDepthStencilSurface %ux%u format=%lu ms=%d -> 0x%08lx\r\n", w, h, (DWORD)f, (int)ms,
                  (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI create_vb(IDirect3DDevice9 *device, UINT len, DWORD usage, DWORD fvf, D3DPOOL pool,
                                IDirect3DVertexBuffer9 **b, HANDLE *share)
{
    HRESULT hr = realCreateVB(device, len, usage, fvf, pool, b, share);
    if (FAILED(hr)) {
        char line[128];
        wsprintfA(line, "CreateVertexBuffer %u usage=0x%lx pool=%d -> 0x%08lx\r\n", len, usage, (int)pool, (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI create_ib(IDirect3DDevice9 *device, UINT len, DWORD usage, D3DFORMAT f, D3DPOOL pool,
                                IDirect3DIndexBuffer9 **b, HANDLE *share)
{
    HRESULT hr = realCreateIB(device, len, usage, f, pool, b, share);
    if (FAILED(hr)) {
        char line[128];
        wsprintfA(line, "CreateIndexBuffer %u usage=0x%lx pool=%d -> 0x%08lx\r\n", len, usage, (int)pool, (DWORD)hr);
        say(line);
    }
    return hr;
}

static void say_failed(const char *what, HRESULT hr)
{
    char line[96];
    if (SUCCEEDED(hr)) return;
    wsprintfA(line, "%s -> 0x%08lx\r\n", what, (DWORD)hr);
    say(line);
}

/* D9TRACE_FAKEQUERY=1 (#453 test only): an event query the driver cannot create is answered by a stand-in
 * whose GetData always reports the GPU done, to see whether a program gets past it. */
typedef struct { IDirect3DQuery9Vtbl *lpVtbl; LONG refs; IDirect3DDevice9 *device; } FAKEQUERY;
static HRESULT WINAPI fq_qi(IDirect3DQuery9 *q, REFIID id, void **out) { (void)id; *out = NULL; return E_NOINTERFACE; }
static ULONG WINAPI fq_addref(IDirect3DQuery9 *q) { return (ULONG)InterlockedIncrement(&((FAKEQUERY *)q)->refs); }
static ULONG WINAPI fq_release(IDirect3DQuery9 *q)
{
    LONG n = InterlockedDecrement(&((FAKEQUERY *)q)->refs);
    if (!n) HeapFree(GetProcessHeap(), 0, q);
    return (ULONG)n;
}
static HRESULT WINAPI fq_device(IDirect3DQuery9 *q, IDirect3DDevice9 **d)
{
    *d = ((FAKEQUERY *)q)->device;
    (*d)->lpVtbl->AddRef(*d);
    return D3D_OK;
}
static D3DQUERYTYPE WINAPI fq_type(IDirect3DQuery9 *q) { (void)q; return D3DQUERYTYPE_EVENT; }
static DWORD WINAPI fq_size(IDirect3DQuery9 *q) { (void)q; return sizeof(BOOL); }
static HRESULT WINAPI fq_issue(IDirect3DQuery9 *q, DWORD flags) { (void)q; (void)flags; return D3D_OK; }
static HRESULT WINAPI fq_data(IDirect3DQuery9 *q, void *data, DWORD size, DWORD flags)
{
    (void)q; (void)flags;
    if (data && size >= sizeof(BOOL)) *(BOOL *)data = TRUE;
    return S_OK;
}
static IDirect3DQuery9Vtbl fakeQueryVtbl = { fq_qi, fq_addref, fq_release, fq_device, fq_type, fq_size, fq_issue, fq_data };

static int fake_queries(void)
{
    char value[4];
    DWORD n = GetEnvironmentVariableA("D9TRACE_FAKEQUERY", value, sizeof(value));
    return n == 1 && value[0] == '1';
}

static HRESULT (WINAPI *realCreateQuery)(IDirect3DDevice9 *, D3DQUERYTYPE, IDirect3DQuery9 **);
static HRESULT WINAPI create_query(IDirect3DDevice9 *d, D3DQUERYTYPE type, IDirect3DQuery9 **q)
{
    char line[64];
    HRESULT hr = realCreateQuery(d, type, q);
    if (FAILED(hr) && type == D3DQUERYTYPE_EVENT && fake_queries()) {
        FAKEQUERY *f;
        if (!q) { say("CreateQuery type=8 (probe) answered by the stand-in\r\n"); return D3D_OK; }
        f = (FAKEQUERY *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*f));
        if (f) {
            f->lpVtbl = &fakeQueryVtbl; f->refs = 1; f->device = d;
            *q = (IDirect3DQuery9 *)f;
            say("CreateQuery type=8 answered by the stand-in\r\n");
            return D3D_OK;
        }
    }
    wsprintfA(line, "CreateQuery type=%d%s", (int)type, q ? "" : " (probe)");
    if (FAILED(hr) || !q) { wsprintfA(line + lstrlenA(line), " -> 0x%08lx\r\n", (DWORD)hr); say(line); }
    return hr;
}
static HRESULT (WINAPI *realCreateOPS)(IDirect3DDevice9 *, UINT, UINT, D3DFORMAT, D3DPOOL, IDirect3DSurface9 **, HANDLE *);
static HRESULT WINAPI create_ops(IDirect3DDevice9 *d, UINT w, UINT h, D3DFORMAT f, D3DPOOL pool, IDirect3DSurface9 **s, HANDLE *sh)
{
    char what[80];
    HRESULT hr = realCreateOPS(d, w, h, f, pool, s, sh);
    wsprintfA(what, "CreateOffscreenPlainSurface %ux%u format=%lu pool=%d", w, h, (DWORD)f, (int)pool);
    say_failed(what, hr);
    return hr;
}
static HRESULT (WINAPI *realCreateDecl)(IDirect3DDevice9 *, const D3DVERTEXELEMENT9 *, IDirect3DVertexDeclaration9 **);
static HRESULT WINAPI create_decl(IDirect3DDevice9 *d, const D3DVERTEXELEMENT9 *e, IDirect3DVertexDeclaration9 **o)
{ HRESULT hr = realCreateDecl(d, e, o); say_failed("CreateVertexDeclaration", hr); return hr; }
static HRESULT (WINAPI *realCreateVS)(IDirect3DDevice9 *, const DWORD *, IDirect3DVertexShader9 **);
static HRESULT WINAPI create_vs(IDirect3DDevice9 *d, const DWORD *t, IDirect3DVertexShader9 **o)
{
    char what[64];
    HRESULT hr = realCreateVS(d, t, o);
    wsprintfA(what, "CreateVertexShader version=%08lx", t ? t[0] : 0UL);
    say_failed(what, hr);
    return hr;
}
static HRESULT (WINAPI *realCreateSB)(IDirect3DDevice9 *, D3DSTATEBLOCKTYPE, IDirect3DStateBlock9 **);
static HRESULT WINAPI create_sb(IDirect3DDevice9 *d, D3DSTATEBLOCKTYPE t, IDirect3DStateBlock9 **o)
{ HRESULT hr = realCreateSB(d, t, o); say_failed("CreateStateBlock", hr); return hr; }
static HRESULT (WINAPI *realSetRT)(IDirect3DDevice9 *, DWORD, IDirect3DSurface9 *);
static HRESULT WINAPI set_rt(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s)
{ HRESULT hr = realSetRT(d, i, s); say_failed("SetRenderTarget", hr); return hr; }
static HRESULT (WINAPI *realSetDS)(IDirect3DDevice9 *, IDirect3DSurface9 *);
static HRESULT WINAPI set_ds(IDirect3DDevice9 *d, IDirect3DSurface9 *s)
{ HRESULT hr = realSetDS(d, s); say_failed("SetDepthStencilSurface", hr); return hr; }
static HRESULT (WINAPI *realGetBB)(IDirect3DDevice9 *, UINT, UINT, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **);
static HRESULT WINAPI get_bb(IDirect3DDevice9 *d, UINT c, UINT i, D3DBACKBUFFER_TYPE t, IDirect3DSurface9 **s)
{ HRESULT hr = realGetBB(d, c, i, t, s); say_failed("GetBackBuffer", hr); return hr; }
static HRESULT (WINAPI *realGetRTD)(IDirect3DDevice9 *, IDirect3DSurface9 *, IDirect3DSurface9 *);
static HRESULT WINAPI get_rtd(IDirect3DDevice9 *d, IDirect3DSurface9 *a, IDirect3DSurface9 *b)
{ HRESULT hr = realGetRTD(d, a, b); say_failed("GetRenderTargetData", hr); return hr; }
static HRESULT (WINAPI *realStretch)(IDirect3DDevice9 *, IDirect3DSurface9 *, const RECT *, IDirect3DSurface9 *, const RECT *, D3DTEXTUREFILTERTYPE);
static HRESULT WINAPI stretch(IDirect3DDevice9 *d, IDirect3DSurface9 *a, const RECT *ra, IDirect3DSurface9 *b, const RECT *rb, D3DTEXTUREFILTERTYPE f)
{ HRESULT hr = realStretch(d, a, ra, b, rb, f); say_failed("StretchRect", hr); return hr; }
static HRESULT (WINAPI *realColorFill)(IDirect3DDevice9 *, IDirect3DSurface9 *, const RECT *, D3DCOLOR);
static HRESULT WINAPI color_fill(IDirect3DDevice9 *d, IDirect3DSurface9 *s, const RECT *r, D3DCOLOR c)
{ HRESULT hr = realColorFill(d, s, r, c); say_failed("ColorFill", hr); return hr; }
static HRESULT (WINAPI *realBegin)(IDirect3DDevice9 *);
static HRESULT WINAPI begin_scene(IDirect3DDevice9 *d)
{ HRESULT hr = realBegin(d); say_failed("BeginScene", hr); return hr; }
static HRESULT (WINAPI *realClear)(IDirect3DDevice9 *, DWORD, const D3DRECT *, DWORD, D3DCOLOR, float, DWORD);
static HRESULT WINAPI clear(IDirect3DDevice9 *d, DWORD n, const D3DRECT *r, DWORD f, D3DCOLOR c, float z, DWORD st)
{ HRESULT hr = realClear(d, n, r, f, c, z, st); say_failed("Clear", hr); return hr; }

static HRESULT WINAPI create_device(IDirect3D9 *d3d, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags,
                                    D3DPRESENT_PARAMETERS *params, IDirect3DDevice9 **device)
{
    HRESULT hr;
    char line[96];
    say_present("asked", params);
    hr = realCreateDevice(d3d, adapter, type, window, flags, params, device);
    wsprintfA(line, "CreateDevice type=%d flags=0x%lx -> 0x%08lx\r\n", (int)type, flags, (DWORD)hr);
    say(line);
    say_present("given", params);
    statesSeenCount = 0;
    if (SUCCEEDED(hr) && *device && hooks() == 0) return hr;
    if (SUCCEEDED(hr) && *device && hooks() == 1) {
        IDirect3DDevice9Vtbl *v = (*device)->lpVtbl;
        patch((void **)&v->Present, (void *)present, (void **)&realPresent);
        patch((void **)&v->DrawPrimitive, (void *)draw, (void **)&realDraw);
        patch((void **)&v->DrawIndexedPrimitive, (void *)draw_indexed, (void **)&realDrawIndexed);
        patch((void **)&v->DrawPrimitiveUP, (void *)draw_up, (void **)&realDrawUP);
        patch((void **)&v->DrawIndexedPrimitiveUP, (void *)draw_indexed_up, (void **)&realDrawIndexedUP);
        pt_device();
        return hr;
    }
    if (SUCCEEDED(hr) && *device) {
        IDirect3DDevice9Vtbl *v = (*device)->lpVtbl;
        wsprintfA(line, "  texture memory left %u\r\n", v->GetAvailableTextureMem(*device));
        say(line);
        patch((void **)&v->Release, (void *)device_release, (void **)&realRelease);
        patch((void **)&v->Reset, (void *)device_reset, (void **)&realReset);
        patch((void **)&v->TestCooperativeLevel, (void *)device_test_coop, (void **)&realTestCoop);
        patch((void **)&v->CreateRenderTarget, (void *)create_rt, (void **)&realCreateRT);
        patch((void **)&v->CreateDepthStencilSurface, (void *)create_ds, (void **)&realCreateDS);
        patch((void **)&v->CreateVertexBuffer, (void *)create_vb, (void **)&realCreateVB);
        patch((void **)&v->CreateIndexBuffer, (void *)create_ib, (void **)&realCreateIB);
        patch((void **)&v->CreateQuery, (void *)create_query, (void **)&realCreateQuery);
        patch((void **)&v->CreateOffscreenPlainSurface, (void *)create_ops, (void **)&realCreateOPS);
        patch((void **)&v->CreateVertexDeclaration, (void *)create_decl, (void **)&realCreateDecl);
        patch((void **)&v->CreateVertexShader, (void *)create_vs, (void **)&realCreateVS);
        patch((void **)&v->CreateStateBlock, (void *)create_sb, (void **)&realCreateSB);
        patch((void **)&v->SetRenderTarget, (void *)set_rt, (void **)&realSetRT);
        patch((void **)&v->SetDepthStencilSurface, (void *)set_ds, (void **)&realSetDS);
        patch((void **)&v->GetBackBuffer, (void *)get_bb, (void **)&realGetBB);
        patch((void **)&v->GetRenderTargetData, (void *)get_rtd, (void **)&realGetRTD);
        patch((void **)&v->StretchRect, (void *)stretch, (void **)&realStretch);
        patch((void **)&v->ColorFill, (void *)color_fill, (void **)&realColorFill);
        patch((void **)&v->BeginScene, (void *)begin_scene, (void **)&realBegin);
        patch((void **)&v->Clear, (void *)clear, (void **)&realClear);
        patch((void **)&v->CreateTexture, (void *)create_texture, (void **)&realCreateTexture);
        patch((void **)&v->CreateVolumeTexture, (void *)create_volume, (void **)&realCreateVolume);
        patch((void **)&v->CreateCubeTexture, (void *)create_cube, (void **)&realCreateCube);
        patch((void **)&v->CreatePixelShader, (void *)create_pixel_shader, (void **)&realCreatePixelShader);
        patch((void **)&v->SetRenderState, (void *)set_render_state, (void **)&realSetRenderState);
        patch((void **)&v->Present, (void *)present, (void **)&realPresent);
        patch((void **)&v->DrawPrimitive, (void *)draw, (void **)&realDraw);
        patch((void **)&v->DrawIndexedPrimitive, (void *)draw_indexed, (void **)&realDrawIndexed);
        patch((void **)&v->DrawPrimitiveUP, (void *)draw_up, (void **)&realDrawUP);
        patch((void **)&v->DrawIndexedPrimitiveUP, (void *)draw_indexed_up, (void **)&realDrawIndexedUP);
        pt_device();
    }
    return hr;
}

IDirect3D9 *WINAPI Direct3DCreate9(UINT version)
{
    static IDirect3D9 *(WINAPI *real)(UINT);
    IDirect3D9 *d3d;
    char line[64];
    pin();
    if (!real) {
        HMODULE m = LoadLibraryA("d3d9real.dll");
        real = m ? (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(m, "Direct3DCreate9") : NULL;
        if (!real) { say("d3d9real.dll missing\r\n"); return NULL; }
    }
    d3d = real(version);
    wsprintfA(line, "Direct3DCreate9 %u -> %p\r\n", version, (void *)d3d);
    say(line);
    if (d3d && hooks() == 0) return d3d;
    if (d3d && hooks() == 1) {
        patch((void **)&d3d->lpVtbl->CreateDevice, (void *)create_device, (void **)&realCreateDevice);
        return d3d;
    }
    if (d3d) {
        IDirect3D9Vtbl *v = d3d->lpVtbl;
        patch((void **)&v->CheckDeviceFormat, (void *)check_format, (void **)&realCheckFormat);
        patch((void **)&v->GetDeviceCaps, (void *)get_caps, (void **)&realGetCaps);
        patch((void **)&v->CreateDevice, (void *)create_device, (void **)&realCreateDevice);
        patch((void **)&v->CheckDeviceType, (void *)check_type, (void **)&realCheckType);
    }
    return d3d;
}
