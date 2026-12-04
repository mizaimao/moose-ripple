/*
 * Clip and cull distances in Direct3D 10 on the display adapter's own driver: a vertex shader
 * writes one SV_ClipDistance and one SV_CullDistance from per-vertex data, a red triangle that
 * covers the whole 64x64 render target is drawn over green, and two pixels are read back
 * (left half and right half of the middle row).
 *   clip:      the clip distance is the x coordinate, so the left half is cut away
 *   cull all:  all three cull distances negative, the triangle is not drawn
 *   cull one:  one cull distance negative, the whole triangle is drawn (nothing is cut)
 *   cull two:  two cull distances negative, the whole triangle is drawn
 *   both:      clip as in the first case and one cull distance negative, the right half only
 * The shaders are compiled in the guest with D3D10CompileShader.
 * Writes d3d10cull.txt next to the program; its last line is "passed" or "failed: N".
 *   d3d10cull.exe [quiet]      quiet: no message box, the text file only
 * MIT licence (LICENSE at the repository root).
 */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>

static const char source[] =
    "struct VSOut { float4 pos : SV_Position; float clip : SV_ClipDistance0;\n"
    "               float cull : SV_CullDistance0; };\n"
    "VSOut vs(float4 pos : POSITION, float2 dist : DIST)\n"
    "{ VSOut o; o.pos = pos; o.clip = dist.x; o.cull = dist.y; return o; }\n"
    "float4 ps(VSOut i) : SV_Target { return float4(1.0, 0.0, 0.0, 1.0); }\n";

static char msg[4096];
static int quiet;

static void report(void)
{
    FILE *f = fopen("d3d10cull.txt", "wb");
    if (f) { fputs(msg, f); fclose(f); }
    if (!quiet)
        MessageBoxA(0, msg, "moose-ripple D3D10 clip and cull distances", MB_OK);
}

static void add(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(msg);
    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof(msg) - n, fmt, ap);
    va_end(ap);
}

struct vertex { float pos[4]; float dist[2]; };

/* A triangle that covers the whole target: clockwise, the front side in Direct3D */
#define TRI(c0, u0, c1, u1, c2, u2) { \
    { { -1.0f, -1.0f, 0.0f, 1.0f }, { c0, u0 } }, \
    { { -1.0f,  3.0f, 0.0f, 1.0f }, { c1, u1 } }, \
    { {  3.0f, -1.0f, 0.0f, 1.0f }, { c2, u2 } } }

static const struct {
    const char *name;
    struct vertex v[3];
    int left_red, right_red;
} cases[] = {
    { "clip",     TRI(-1.0f,  1.0f, -1.0f,  1.0f, 3.0f,  1.0f), 0, 1 },
    { "cull all", TRI( 1.0f, -1.0f,  1.0f, -1.0f, 1.0f, -1.0f), 0, 0 },
    { "cull one", TRI( 1.0f, -1.0f,  1.0f,  1.0f, 1.0f,  1.0f), 1, 1 },
    { "cull two", TRI( 1.0f, -1.0f,  1.0f, -1.0f, 1.0f,  1.0f), 1, 1 },
    { "both",     TRI(-1.0f, -1.0f, -1.0f,  1.0f, 3.0f,  1.0f), 0, 1 },
};

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    D3D10_TEXTURE2D_DESC td;
    D3D10_MAPPED_TEXTURE2D map;
    D3D10_BUFFER_DESC bd;
    ID3D10Device *dev = 0;
    ID3D10Texture2D *rt = 0, *staging = 0;
    ID3D10RenderTargetView *rtv = 0;
    ID3D10VertexShader *vs = 0;
    ID3D10PixelShader *ps = 0;
    ID3D10InputLayout *layout = 0;
    ID3D10Buffer *vb = 0;
    ID3D10Blob *vsc = 0, *psc = 0, *err = 0;
    const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    static const D3D10_INPUT_ELEMENT_DESC elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
        { "DIST", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    };
    D3D10_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
    UINT stride = sizeof(struct vertex), offset = 0;
    unsigned i, failed = 0;
    HRESULT hr;
    (void)inst; (void)prev; (void)show;

    quiet = cmd && strstr(cmd, "quiet") != NULL;
    hr = D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &dev);
    if (FAILED(hr)) {
        add("D3D10CreateDevice failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
        report();
        return 1;
    }
    hr = D3D10CompileShader(source, sizeof(source) - 1, "d3d10cull", NULL, NULL, "vs", "vs_4_0", 0, &vsc, &err);
    if (SUCCEEDED(hr))
        hr = D3D10CompileShader(source, sizeof(source) - 1, "d3d10cull", NULL, NULL, "ps", "ps_4_0", 0, &psc, &err);
    if (FAILED(hr)) {
        add("D3D10CompileShader failed: 0x%08lx %s\r\nfailed: 1\r\n", (unsigned long)hr,
            err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        report();
        return 1;
    }
    ZeroMemory(&td, sizeof(td));
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_RENDER_TARGET;
    hr = ID3D10Device_CreateTexture2D(dev, &td, NULL, &rt);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateRenderTargetView(dev, (ID3D10Resource *)rt, NULL, &rtv);
    td.Usage = D3D10_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateTexture2D(dev, &td, NULL, &staging);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsc),
                                             ID3D10Blob_GetBufferSize(vsc), &vs);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psc),
                                            ID3D10Blob_GetBufferSize(psc), &ps);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateInputLayout(dev, elements, 2, ID3D10Blob_GetBufferPointer(vsc),
                                            ID3D10Blob_GetBufferSize(vsc), &layout);
    ZeroMemory(&bd, sizeof(bd));
    bd.ByteWidth = sizeof(cases[0].v); bd.Usage = D3D10_USAGE_DEFAULT; bd.BindFlags = D3D10_BIND_VERTEX_BUFFER;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateBuffer(dev, &bd, NULL, &vb);
    if (FAILED(hr)) {
        add("creating textures, shaders or buffers failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
        report();
        return 1;
    }
    ID3D10Device_IASetInputLayout(dev, layout);
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    ID3D10Device_OMSetRenderTargets(dev, 1, &rtv, NULL);
    ID3D10Device_RSSetViewports(dev, 1, &vp);
    ID3D10Device_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D10Device_VSSetShader(dev, vs);
    ID3D10Device_PSSetShader(dev, ps);

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        ID3D10Device_UpdateSubresource(dev, (ID3D10Resource *)vb, 0, NULL, cases[i].v, 0, 0);
        ID3D10Device_ClearRenderTargetView(dev, rtv, green);
        ID3D10Device_Draw(dev, 3, 0);
        ID3D10Device_CopyResource(dev, (ID3D10Resource *)staging, (ID3D10Resource *)rt);
        hr = ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map);
        if (SUCCEEDED(hr)) {
            const unsigned char *l = (const unsigned char *)map.pData + 32 * map.RowPitch + 16 * 4;
            const unsigned char *r = (const unsigned char *)map.pData + 32 * map.RowPitch + 48 * 4;
            int lr = l[0] == 255 && l[1] == 0, rr = r[0] == 255 && r[1] == 0;
            int lg = l[0] == 0 && l[1] == 255, rg = r[0] == 0 && r[1] == 255;
            int ok = (cases[i].left_red ? lr : lg) && (cases[i].right_red ? rr : rg);
            add("%s: left %u %u %u %u (expected %s), right %u %u %u %u (expected %s): %s\r\n",
                cases[i].name, l[0], l[1], l[2], l[3], cases[i].left_red ? "red" : "green",
                r[0], r[1], r[2], r[3], cases[i].right_red ? "red" : "green", ok ? "ok" : "WRONG");
            failed += !ok;
            ID3D10Texture2D_Unmap(staging, 0);
        } else {
            add("%s: Map of the staging texture failed: 0x%08lx\r\n", cases[i].name, (unsigned long)hr);
            failed++;
        }
    }
    if (failed)
        add("failed: %u\r\n", failed);
    else
        add("passed\r\n");
    report();
    ID3D10Buffer_Release(vb);
    ID3D10InputLayout_Release(layout);
    ID3D10VertexShader_Release(vs);
    ID3D10PixelShader_Release(ps);
    ID3D10Texture2D_Release(staging);
    ID3D10RenderTargetView_Release(rtv);
    ID3D10Texture2D_Release(rt);
    ID3D10Device_Release(dev);
    return failed ? 1 : 0;
}
