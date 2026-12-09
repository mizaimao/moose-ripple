/* Check full-screen Direct3D 9: a device on the whole screen in its current
 * mode (one back buffer, flipped), cleared and drawn for a few frames, then
 * the front buffer read back. Tries X8R8G8B8 and A8R8G8B8 back buffers with
 * a D24S8 depth buffer; with "hold" each keeps its last frame on the screen
 * for ten seconds (for a picture from outside). With "buffers" a hardware vertex
 * device draws the red half from offset vertex and index locks after two presents.
 * With "readback", check eight whole front buffers and read a smaller render
 * target between flips. Each mode also checks the back buffer's alpha:
 * white blended by the destination alpha after a clear with alpha 0x40, read from the back buffer.
 * Prints D9FS lines and D9FS end ... result=PASS or FAIL. */
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>

typedef struct { float x, y, z, rhw; DWORD color; } V;
static int passes, failures;

static BOOL near_rgb(DWORD got, DWORD want)
{
    int k;
    for (k = 0; k < 24; k += 8) {
        int a = (got >> k) & 255, b = (want >> k) & 255;
        if (a - b > 2 || b - a > 2) return FALSE;
    }
    return TRUE;
}

/* A bad full-screen mapping should appear in the report even when the
 * program cannot write through the pointer its lock returned. */
static HRESULT fill_lock(void *to, const void *from, SIZE_T bytes)
{
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(to, &m, sizeof(m)) || m.State != MEM_COMMIT ||
        (m.Protect & PAGE_GUARD) || !(m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY |
                                                   PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ||
        bytes > m.RegionSize - ((const BYTE *)to - (const BYTE *)m.BaseAddress)) return E_FAIL;
    memcpy(to, from, bytes);
    return D3D_OK;
}

static HRESULT buffered_quad(IDirect3DDevice9 *device, const V *v, DWORD usage)
{
    static const WORD indices[] = { 0, 1, 2, 3 };
    IDirect3DVertexBuffer9 *vb = NULL;
    IDirect3DIndexBuffer9 *ib = NULL;
    void *data;
    HRESULT hr = IDirect3DDevice9_CreateVertexBuffer(device, 5 * sizeof(*v), usage,
        D3DFVF_XYZRHW | D3DFVF_DIFFUSE, D3DPOOL_DEFAULT, &vb, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateIndexBuffer(device, 5 * sizeof(WORD), usage,
        D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DVertexBuffer9_Lock(vb, sizeof(*v), 4 * sizeof(*v), &data, 0);
    if (SUCCEEDED(hr)) {
        hr = fill_lock(data, v, 4 * sizeof(*v));
        IDirect3DVertexBuffer9_Unlock(vb);
    }
    if (SUCCEEDED(hr)) hr = IDirect3DIndexBuffer9_Lock(ib, sizeof(WORD), sizeof(indices), &data, 0);
    if (SUCCEEDED(hr)) {
        hr = fill_lock(data, indices, sizeof(indices));
        IDirect3DIndexBuffer9_Unlock(ib);
    }
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetStreamSource(device, 0, vb, 0, sizeof(*v));
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetIndices(device, ib);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_DrawIndexedPrimitive(device, D3DPT_TRIANGLESTRIP, 1, 0, 4, 1, 2);
    IDirect3DDevice9_SetIndices(device, NULL);
    IDirect3DDevice9_SetStreamSource(device, 0, NULL, 0, 0);
    if (ib) IDirect3DIndexBuffer9_Release(ib);
    if (vb) IDirect3DVertexBuffer9_Release(vb);
    return hr;
}

static HRESULT paint_rect(IDirect3DDevice9 *device, const D3DRECT *rect, DWORD background, DWORD fill)
{
    HRESULT hr = IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET, background, 1.0f, 0);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_Clear(device, 1, rect, D3DCLEAR_TARGET, fill, 1.0f, 0);
    return hr;
}

static BOOL rect_pixels(IDirect3DSurface9 *surface, int width, int height, const D3DRECT *rect,
                        DWORD background, DWORD fill)
{
    D3DLOCKED_RECT lock;
    int x, y, missed = 0, left = width, top = height, right = 0, bottom = 0;
    if (FAILED(IDirect3DSurface9_LockRect(surface, &lock, NULL, D3DLOCK_READONLY))) return FALSE;
    for (y = 0; y < height; ++y) {
        const DWORD *row = (const DWORD *)((const BYTE *)lock.pBits + y * lock.Pitch);
        for (x = 0; x < width; ++x) {
            DWORD expected = x >= rect->x1 && x < rect->x2 && y >= rect->y1 && y < rect->y2 ? fill : background;
            if (((row[x] ^ expected) & 0xffffff) != 0) {
                if (!missed++) printf("D9FS pixel %d,%d got=%06lx expected=%06lx\n", x, y, row[x] & 0xffffff, expected & 0xffffff);
                if (x < left) left = x;
                if (x > right) right = x;
                if (y < top) top = y;
                bottom = y;
            }
        }
    }
    IDirect3DSurface9_UnlockRect(surface);
    if (missed) printf("D9FS differences=%d bounds=%d,%d..%d,%d\n", missed, left, top, right, bottom);
    return !missed;
}

static BOOL small_readback(IDirect3DDevice9 *device)
{
    IDirect3DSurface9 *saved = NULL, *small = NULL, *copy = NULL;
    D3DRECT rect = { 3, 5, 29, 16 };
    DWORD background = 0xff245768, fill = 0xff3891bc;
    BOOL match;
    HRESULT hr = IDirect3DDevice9_GetRenderTarget(device, 0, &saved);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateRenderTarget(device, 37, 19, D3DFMT_X8R8G8B8,
        D3DMULTISAMPLE_NONE, 0, FALSE, &small, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateOffscreenPlainSurface(device, 37, 19, D3DFMT_X8R8G8B8,
        D3DPOOL_SYSTEMMEM, &copy, NULL);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_SetRenderTarget(device, 0, small);
    if (SUCCEEDED(hr)) hr = paint_rect(device, &rect, background, fill);
    if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(device, small, copy);
    match = SUCCEEDED(hr) && rect_pixels(copy, 37, 19, &rect, background, fill);
    if (saved && FAILED(IDirect3DDevice9_SetRenderTarget(device, 0, saved))) match = FALSE;
    if (copy) IDirect3DSurface9_Release(copy);
    if (small) IDirect3DSurface9_Release(small);
    if (saved) IDirect3DSurface9_Release(saved);
    return match;
}

static void check_readbacks(IDirect3DDevice9 *device, IDirect3DSurface9 *front, const D3DDISPLAYMODE *mode,
                            const char *name)
{
    int frame, cursorCalls = 1;
    /* GetFrontBufferData includes the software cursor on a visible VGA page. */
    while (ShowCursor(FALSE) >= 0) ++cursorCalls;
    for (frame = 0; frame < 8; ++frame) {
        DWORD background = 0xff162b40 + (DWORD)frame * 0x070403;
        DWORD fill = 0xffbe9236 - (DWORD)frame * 0x050309;
        D3DRECT rect;
        HRESULT hr;
        BOOL match;
        rect.x1 = 7 + frame * 3; rect.y1 = 3 + frame * 7;
        rect.x2 = (LONG)mode->Width - 17 - frame * 2; rect.y2 = (LONG)mode->Height - 11 - frame;
        hr = paint_rect(device, &rect, background, fill);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_Present(device, NULL, NULL, NULL, NULL);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetFrontBufferData(device, 0, front);
        match = SUCCEEDED(hr) && rect_pixels(front, mode->Width, mode->Height, &rect, background, fill);
        printf("D9FS case=%s readback_frame=%d hr=%08lx %s\n", name, frame, (unsigned long)hr, match ? "ok" : "WRONG");
        if (match) ++passes; else ++failures;
        if (frame == 3) {
            match = small_readback(device);
            printf("D9FS case=%s interleaved_readback %s\n", name, match ? "ok" : "WRONG");
            if (match) ++passes; else ++failures;
        }
    }
    while (cursorCalls--) ShowCursor(TRUE);
}

/* Four frames, each cleared to its own colour and read from the back buffer before it is
 * presented: the read must give that frame's colour (issue 327). */
static void back_buffer_frames(IDirect3DDevice9 *device, const D3DDISPLAYMODE *mode, D3DFORMAT back, const char *name)
{
    static const DWORD colors[4] = { 0xff208040, 0xff803060, 0xff40a0c0, 0xffc0c020 };
    int frame;
    /* The pointer's tip on the screen centre, where the reads look (it must not be in the frame;
     * issue 272). */
    SetCursorPos(mode->Width / 2, mode->Height / 2);
    Sleep(100);
    for (frame = 0; frame < 4; ++frame) {
        IDirect3DSurface9 *target = NULL, *copy = NULL;
        D3DLOCKED_RECT r;
        DWORD got = 0, centre = 0;
        HRESULT hr = IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET, colors[frame], 1.0f, 0);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &target);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateOffscreenPlainSurface(device, mode->Width, mode->Height,
                                                                             back, D3DPOOL_SYSTEMMEM, &copy, NULL);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(device, target, copy);
        if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(copy, &r, NULL, D3DLOCK_READONLY);
        if (SUCCEEDED(hr)) {
            /* The centre (the pointer's tip), and a pixel inside the arrow (centre=). */
            got = ((const DWORD *)((const BYTE *)r.pBits + (mode->Height / 2) * r.Pitch))[mode->Width / 2] & 0xffffff;
            centre = ((const DWORD *)((const BYTE *)r.pBits + (mode->Height / 2 + 6) * r.Pitch))[mode->Width / 2 + 2] &
                     0xffffff;
            IDirect3DSurface9_UnlockRect(copy);
        }
        printf("D9FS case=%s back_buffer_frame=%d hr=%08lx got=%06lx centre=%06lx want=%06lx %s\n", name, frame,
               (unsigned long)hr, (unsigned long)got, (unsigned long)centre, (unsigned long)(colors[frame] & 0xffffff),
               SUCCEEDED(hr) && near_rgb(got, colors[frame] & 0xffffff) && near_rgb(centre, colors[frame] & 0xffffff) ?
               "ok" : "WRONG");
        if (SUCCEEDED(hr) && near_rgb(got, colors[frame] & 0xffffff) && near_rgb(centre, colors[frame] & 0xffffff))
            ++passes;
        else ++failures;
        if (copy) IDirect3DSurface9_Release(copy);
        if (target) IDirect3DSurface9_Release(target);
        IDirect3DDevice9_Present(device, NULL, NULL, NULL, NULL);
    }
}

static void run(IDirect3D9 *d3d, HWND window, D3DFORMAT back, const char *name, BOOL hold, BOOL buffers, BOOL readback)
{
    D3DDISPLAYMODE mode;
    D3DPRESENT_PARAMETERS pp;
    IDirect3DDevice9 *device = NULL;
    IDirect3DSurface9 *front = NULL;
    D3DLOCKED_RECT r;
    HRESULT hr;
    int frame;
    IDirect3D9_GetAdapterDisplayMode(d3d, D3DADAPTER_DEFAULT, &mode);
    if (readback) {
        MSG message;
        /* A full front-buffer read includes any desktop window covering ours. */
        SetWindowPos(window, HWND_TOPMOST, 0, 0, mode.Width, mode.Height, SWP_SHOWWINDOW);
        SetForegroundWindow(window);
        SetFocus(window);
        while (PeekMessage(&message, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
    }
    memset(&pp, 0, sizeof(pp));
    pp.Windowed = FALSE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = back;
    pp.BackBufferWidth = mode.Width;
    pp.BackBufferHeight = mode.Height;
    pp.BackBufferCount = 1;
    pp.FullScreen_RefreshRateInHz = mode.RefreshRate;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_DEFAULT;
    pp.hDeviceWindow = window;
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    hr = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                 buffers ? D3DCREATE_HARDWARE_VERTEXPROCESSING : D3DCREATE_SOFTWARE_VERTEXPROCESSING,
                                 &pp, &device);
    printf("D9FS case=%s device hr=%08lx mode=%ux%u\n", name, (unsigned long)hr, mode.Width, mode.Height);
    if (FAILED(hr)) { ++failures; return; }
    IDirect3DDevice9_SetFVF(device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    IDirect3DDevice9_SetRenderState(device, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(device, D3DRS_CULLMODE, D3DCULL_NONE);
    /* Three frames: blue, then green, then green with a red left half. */
    for (frame = 0; frame < 3; ++frame) {
        float w = (float)mode.Width / 2, h = (float)mode.Height;
        V v[4] = { { 0, 0, 0.5f, 1, 0xffff0000 }, { w, 0, 0.5f, 1, 0xffff0000 },
                   { 0, h, 0.5f, 1, 0xffff0000 }, { w, h, 0.5f, 1, 0xffff0000 } };
        IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
                               frame ? 0xff00ff00 : 0xff0000ff, 1.0f, 0);
        IDirect3DDevice9_BeginScene(device);
        if (frame == 2) {
            if (buffers) {
                DWORD usage = D3DUSAGE_WRITEONLY | (back == D3DFMT_A8R8G8B8 ? D3DUSAGE_DYNAMIC : 0);
                hr = buffered_quad(device, v, usage);
                printf("D9FS case=%s %s_buffers hr=%08lx\n", name,
                       usage & D3DUSAGE_DYNAMIC ? "dynamic" : "static", (unsigned long)hr);
                if (FAILED(hr)) ++failures;
            } else IDirect3DDevice9_DrawPrimitiveUP(device, D3DPT_TRIANGLESTRIP, 2, v, sizeof(v[0]));
        }
        IDirect3DDevice9_EndScene(device);
        hr = IDirect3DDevice9_Present(device, NULL, NULL, NULL, NULL);
        if (FAILED(hr)) printf("D9FS case=%s frame=%d present hr=%08lx\n", name, frame, (unsigned long)hr);
    }
    hr = IDirect3DDevice9_CreateOffscreenPlainSurface(device, mode.Width, mode.Height, D3DFMT_A8R8G8B8,
                                                      D3DPOOL_SYSTEMMEM, &front, NULL);
    if (FAILED(hr)) printf("D9FS case=%s plain surface hr=%08lx\n", name, (unsigned long)hr);
    if (SUCCEEDED(hr)) {
        hr = IDirect3DDevice9_GetFrontBufferData(device, 0, front);
        if (FAILED(hr)) printf("D9FS case=%s GetFrontBufferData hr=%08lx\n", name, (unsigned long)hr);
    }
    if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(front, &r, NULL, D3DLOCK_READONLY);
    if (FAILED(hr)) {
        printf("D9FS case=%s front buffer read hr=%08lx\n", name, (unsigned long)hr);
        ++failures;
    } else {
        const DWORD *row = (const DWORD *)((const BYTE *)r.pBits + (mode.Height / 2) * r.Pitch);
        DWORD left = row[mode.Width / 4] & 0xffffff, right = row[mode.Width * 3 / 4] & 0xffffff;
        BOOL ok = near_rgb(left, 0xff0000) && near_rgb(right, 0x00ff00);
        printf("D9FS case=%s front left=%06lx right=%06lx %s\n", name, (unsigned long)left, (unsigned long)right,
               ok ? "ok" : "WRONG");
        IDirect3DSurface9_UnlockRect(front);
        if (ok) ++passes; else ++failures;
    }
    {   /* a plain surface in video memory (the default pool), filled and released */
        IDirect3DSurface9 *plain = NULL;
        HRESULT ph = IDirect3DDevice9_CreateOffscreenPlainSurface(device, 64, 64, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                                                                  &plain, NULL);
        HRESULT fh = plain ? IDirect3DDevice9_ColorFill(device, plain, NULL, 0xff102030) : E_FAIL;
        printf("D9FS case=%s default_pool_plain create=%08lx fill=%08lx %s\n", name, (unsigned long)ph,
               (unsigned long)fh, SUCCEEDED(ph) && SUCCEEDED(fh) ? "ok" : "WRONG");
        if (SUCCEEDED(ph) && SUCCEEDED(fh)) ++passes; else ++failures;
        if (plain) IDirect3DSurface9_Release(plain);
    }
    /* The back buffer's own alpha: a clear to blue with alpha 0x40, then white scaled by the
     * destination alpha on the right half, read from the back buffer before it is presented.
     * A back buffer without alpha reads its alpha as one. */
    {
        float w = (float)mode.Width, h = (float)mode.Height;
        V v[4] = { { w / 2, 0, 0.5f, 1, 0xffffffff }, { w, 0, 0.5f, 1, 0xffffffff },
                   { w / 2, h, 0.5f, 1, 0xffffffff }, { w, h, 0.5f, 1, 0xffffffff } };
        DWORD want = back == D3DFMT_A8R8G8B8 ? 0x404040 : 0xffffff;
        IDirect3DSurface9 *target = NULL, *copy = NULL;
        IDirect3DDevice9_Clear(device, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0x400000ff, 1.0f, 0);
        IDirect3DDevice9_BeginScene(device);
        IDirect3DDevice9_SetRenderState(device, D3DRS_ALPHABLENDENABLE, TRUE);
        IDirect3DDevice9_SetRenderState(device, D3DRS_SRCBLEND, D3DBLEND_DESTALPHA);
        IDirect3DDevice9_SetRenderState(device, D3DRS_DESTBLEND, D3DBLEND_ZERO);
        IDirect3DDevice9_DrawPrimitiveUP(device, D3DPT_TRIANGLESTRIP, 2, v, sizeof(v[0]));
        IDirect3DDevice9_SetRenderState(device, D3DRS_ALPHABLENDENABLE, FALSE);
        IDirect3DDevice9_EndScene(device);
        hr = IDirect3DDevice9_GetBackBuffer(device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &target);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_CreateOffscreenPlainSurface(device, mode.Width, mode.Height, back,
                                                                             D3DPOOL_SYSTEMMEM, &copy, NULL);
        if (SUCCEEDED(hr)) hr = IDirect3DDevice9_GetRenderTargetData(device, target, copy);
        if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(copy, &r, NULL, D3DLOCK_READONLY);
        if (FAILED(hr)) {
            printf("D9FS case=%s back_buffer_read hr=%08lx WRONG\n", name, (unsigned long)hr);
            ++failures;
        } else {
            const DWORD *row = (const DWORD *)((const BYTE *)r.pBits + (mode.Height / 2) * r.Pitch);
            DWORD left = row[mode.Width / 4] & 0xffffff, right = row[mode.Width * 3 / 4] & 0xffffff;
            BOOL ok = near_rgb(left, 0x0000ff) && near_rgb(right, want);
            /* Issue 327: what Direct3D drew, before it is shown. */
            printf("D9FS case=%s back_buffer_read left=%06lx right=%06lx want=%06lx %s\n", name, (unsigned long)left,
                   (unsigned long)right, (unsigned long)want, ok ? "ok" : "WRONG");
            if (ok) ++passes; else ++failures;
            IDirect3DSurface9_UnlockRect(copy);
        }
        if (copy) IDirect3DSurface9_Release(copy);
        if (target) IDirect3DSurface9_Release(target);
        IDirect3DDevice9_Present(device, NULL, NULL, NULL, NULL);
        /* and the same picture once it is shown */
        hr = front ? IDirect3DDevice9_GetFrontBufferData(device, 0, front) : E_FAIL;
        if (SUCCEEDED(hr)) hr = IDirect3DSurface9_LockRect(front, &r, NULL, D3DLOCK_READONLY);
        if (FAILED(hr)) {
            printf("D9FS case=%s dest_alpha front buffer read hr=%08lx\n", name, (unsigned long)hr);
            ++failures;
        } else {
            const DWORD *row = (const DWORD *)((const BYTE *)r.pBits + (mode.Height / 2) * r.Pitch);
            DWORD left = row[mode.Width / 4] & 0xffffff, right = row[mode.Width * 3 / 4] & 0xffffff;
            BOOL ok = near_rgb(left, 0x0000ff) && near_rgb(right, want);
            printf("D9FS case=%s dest_alpha left=%06lx right=%06lx want=%06lx %s\n", name, (unsigned long)left,
                   (unsigned long)right, (unsigned long)want, ok ? "ok" : "WRONG");
            IDirect3DSurface9_UnlockRect(front);
            if (ok) ++passes; else ++failures;
        }
    }
    if (readback && front) check_readbacks(device, front, &mode, name);
    back_buffer_frames(device, &mode, back, name);
    if (front) IDirect3DSurface9_Release(front);
    if (hold) { printf("D9FS case=%s holding\n", name); Sleep(10000); }
    IDirect3DDevice9_Release(device);
}

int main(int argc, char **argv)
{
    IDirect3D9 *(WINAPI *create)(UINT);
    HMODULE lib = LoadLibraryA("d3d9.dll");
    IDirect3D9 *d3d;
    HWND window;
    BOOL hold = argc > 1 && !lstrcmpiA(argv[1], "hold");
    BOOL buffers = argc > 1 && !lstrcmpiA(argv[1], "buffers");
    BOOL readback = argc > 1 && !lstrcmpiA(argv[1], "readback");
    setvbuf(stdout, NULL, _IONBF, 0);
    create = lib ? (IDirect3D9 *(WINAPI *)(UINT))GetProcAddress(lib, "Direct3DCreate9") : NULL;
    d3d = create ? create(D3D_SDK_VERSION) : NULL;
    if (!d3d) { printf("D9FS no Direct3D 9\nD9FS end result=FAIL\n"); return 1; }
    window = CreateWindowExA(readback ? WS_EX_APPWINDOW | WS_EX_TOPMOST : 0, "STATIC", "d9full",
                             WS_POPUP | WS_VISIBLE, 0, 0, readback ? GetSystemMetrics(SM_CXSCREEN) : 64,
                             readback ? GetSystemMetrics(SM_CYSCREEN) : 64, NULL, NULL, NULL, NULL);
    run(d3d, window, D3DFMT_X8R8G8B8, "x8r8g8b8", hold, buffers, readback);
    run(d3d, window, D3DFMT_A8R8G8B8, "a8r8g8b8", hold, buffers, readback);
    IDirect3D9_Release(d3d);
    DestroyWindow(window);
    printf("D9FS end pass=%d fail=%d result=%s\n", passes, failures, failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
