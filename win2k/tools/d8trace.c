/* d9trace for Direct3D 8: a logging stand-in for d3d8.dll. Copy it into the
 * program's folder as d3d8.dll, with the system's d3d8.dll beside it as
 * d3d8real.dll; every other export is forwarded there. It writes d8trace.log
 * in the current folder: format checks for volume and cube textures and all
 * failed ones, every volume texture created, and every texture or cube
 * texture that could not be. Frame times at each Present go to presents.log
 * (presenttime.h). */
#include <windows.h>
#include <d3d8.h>
#include "presenttime.h"

static HMODULE self;
static HANDLE logFile = INVALID_HANDLE_VALUE;
static HRESULT (WINAPI *realCheckFormat)(IDirect3D8 *, UINT, D3DDEVTYPE, D3DFORMAT, DWORD, D3DRESOURCETYPE, D3DFORMAT);
static HRESULT (WINAPI *realCreateDevice)(IDirect3D8 *, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS *,
                                         IDirect3DDevice8 **);
static HRESULT (WINAPI *realCreateTexture)(IDirect3DDevice8 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                          IDirect3DTexture8 **);
static HRESULT (WINAPI *realCreateVolume)(IDirect3DDevice8 *, UINT, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                         IDirect3DVolumeTexture8 **);
static HRESULT (WINAPI *realCreateCube)(IDirect3DDevice8 *, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                       IDirect3DCubeTexture8 **);

static void say(const char *text)
{
    DWORD written;
    if (logFile == INVALID_HANDLE_VALUE) {
        logFile = CreateFileA("d8trace.log", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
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

static HRESULT WINAPI check_format(IDirect3D8 *d3d, UINT adapter, D3DDEVTYPE type, D3DFORMAT adapterFormat,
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

static HRESULT WINAPI create_texture(IDirect3DDevice8 *device, UINT width, UINT height, UINT levels, DWORD usage,
                                     D3DFORMAT format, D3DPOOL pool, IDirect3DTexture8 **texture)
{
    HRESULT hr = realCreateTexture(device, width, height, levels, usage, format, pool, texture);
    if (FAILED(hr)) {
        char line[160], name[16];
        format_name(name, format);
        wsprintfA(line, "CreateTexture %ux%u levels=%u usage=0x%lx format=%s pool=%d -> 0x%08lx\r\n", width, height,
                  levels, usage, name, (int)pool, (DWORD)hr);
        say(line);
    }
    return hr;
}

static HRESULT WINAPI create_volume(IDirect3DDevice8 *device, UINT width, UINT height, UINT depth, UINT levels,
                                    DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DVolumeTexture8 **volume)
{
    HRESULT hr = realCreateVolume(device, width, height, depth, levels, usage, format, pool, volume);
    char line[160], name[16];
    format_name(name, format);
    wsprintfA(line, "CreateVolumeTexture %ux%ux%u levels=%u usage=0x%lx format=%s pool=%d -> 0x%08lx\r\n", width,
              height, depth, levels, usage, name, (int)pool, (DWORD)hr);
    say(line);
    return hr;
}

static HRESULT WINAPI create_cube(IDirect3DDevice8 *device, UINT edge, UINT levels, DWORD usage, D3DFORMAT format,
                                  D3DPOOL pool, IDirect3DCubeTexture8 **cube)
{
    HRESULT hr = realCreateCube(device, edge, levels, usage, format, pool, cube);
    if (FAILED(hr)) {
        char line[160], name[16];
        format_name(name, format);
        wsprintfA(line, "CreateCubeTexture %u levels=%u usage=0x%lx format=%s pool=%d -> 0x%08lx\r\n", edge, levels,
                  usage, name, (int)pool, (DWORD)hr);
        say(line);
    }
    return hr;
}

/* Frame times: each Present, and the draw calls of a frame (to tell scene frames from light ones). */
static HRESULT (WINAPI *realPresent)(IDirect3DDevice8 *, const RECT *, const RECT *, HWND, const RGNDATA *);
static HRESULT (WINAPI *realDraw)(IDirect3DDevice8 *, D3DPRIMITIVETYPE, UINT, UINT);
static HRESULT (WINAPI *realDrawIndexed)(IDirect3DDevice8 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, UINT);
static HRESULT (WINAPI *realDrawUP)(IDirect3DDevice8 *, D3DPRIMITIVETYPE, UINT, const void *, UINT);
static HRESULT (WINAPI *realDrawIndexedUP)(IDirect3DDevice8 *, D3DPRIMITIVETYPE, UINT, UINT, UINT, const void *, D3DFORMAT,
                                           const void *, UINT);

static HRESULT WINAPI present(IDirect3DDevice8 *device, const RECT *from, const RECT *to, HWND window, const RGNDATA *dirty)
{
    HRESULT hr = realPresent(device, from, to, window, dirty);
    pt_present();
    return hr;
}

static HRESULT WINAPI draw(IDirect3DDevice8 *device, D3DPRIMITIVETYPE type, UINT start, UINT count)
{
    ++pt.frameDraws;
    return realDraw(device, type, start, count);
}

static HRESULT WINAPI draw_indexed(IDirect3DDevice8 *device, D3DPRIMITIVETYPE type, UINT least, UINT vertices, UINT start,
                                   UINT count)
{
    ++pt.frameDraws;
    return realDrawIndexed(device, type, least, vertices, start, count);
}

static HRESULT WINAPI draw_up(IDirect3DDevice8 *device, D3DPRIMITIVETYPE type, UINT count, const void *data, UINT stride)
{
    ++pt.frameDraws;
    return realDrawUP(device, type, count, data, stride);
}

static HRESULT WINAPI draw_indexed_up(IDirect3DDevice8 *device, D3DPRIMITIVETYPE type, UINT least, UINT vertices,
                                      UINT count, const void *indices, D3DFORMAT format, const void *data, UINT stride)
{
    ++pt.frameDraws;
    return realDrawIndexedUP(device, type, least, vertices, count, indices, format, data, stride);
}

static HRESULT WINAPI create_device(IDirect3D8 *d3d, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags,
                                    D3DPRESENT_PARAMETERS *params, IDirect3DDevice8 **device)
{
    HRESULT hr = realCreateDevice(d3d, adapter, type, window, flags, params, device);
    char line[96];
    wsprintfA(line, "CreateDevice type=%d flags=0x%lx -> 0x%08lx\r\n", (int)type, flags, (DWORD)hr);
    say(line);
    if (SUCCEEDED(hr) && *device) {
        IDirect3DDevice8Vtbl *v = (IDirect3DDevice8Vtbl *)(*device)->lpVtbl;
        patch((void **)&v->CreateTexture, (void *)create_texture, (void **)&realCreateTexture);
        patch((void **)&v->CreateVolumeTexture, (void *)create_volume, (void **)&realCreateVolume);
        patch((void **)&v->CreateCubeTexture, (void *)create_cube, (void **)&realCreateCube);
        patch((void **)&v->Present, (void *)present, (void **)&realPresent);
        patch((void **)&v->DrawPrimitive, (void *)draw, (void **)&realDraw);
        patch((void **)&v->DrawIndexedPrimitive, (void *)draw_indexed, (void **)&realDrawIndexed);
        patch((void **)&v->DrawPrimitiveUP, (void *)draw_up, (void **)&realDrawUP);
        patch((void **)&v->DrawIndexedPrimitiveUP, (void *)draw_indexed_up, (void **)&realDrawIndexedUP);
        pt_device();
    }
    return hr;
}

IDirect3D8 *WINAPI Direct3DCreate8(UINT version)
{
    static IDirect3D8 *(WINAPI *real)(UINT);
    IDirect3D8 *d3d;
    char line[64];
    pin();
    if (!real) {
        HMODULE m = LoadLibraryA("d3d8real.dll");
        real = m ? (IDirect3D8 *(WINAPI *)(UINT))GetProcAddress(m, "Direct3DCreate8") : NULL;
        if (!real) { say("d3d8real.dll missing\r\n"); return NULL; }
    }
    d3d = real(version);
    wsprintfA(line, "Direct3DCreate8 %u -> %p\r\n", version, (void *)d3d);
    say(line);
    if (d3d) {
        IDirect3D8Vtbl *v = (IDirect3D8Vtbl *)d3d->lpVtbl;
        patch((void **)&v->CheckDeviceFormat, (void *)check_format, (void **)&realCheckFormat);
        patch((void **)&v->CreateDevice, (void *)create_device, (void **)&realCreateDevice);
    }
    return d3d;
}
