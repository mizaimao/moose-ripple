/*
 * A Direct3D 10 draw with no render target view and no depth-stencil view bound, as in a
 * stream-output pass or a pass an occlusion query counts (3DMark Vantage draws such passes while
 * loading graphics test 1): a triangle covering the whole 64x64 viewport is drawn inside an
 * occlusion query, with and without a pixel shader. Both should count 4096 samples. A red
 * triangle is then drawn over a green render target and the middle pixel read back.
 * Writes d3d10noview.txt next to the program after each step (a host that drops the context
 * leaves the program waiting: the file then says how far it got); its last line is "passed"
 * or "failed: N".
 *   d3d10noview.exe [quiet]      quiet: no message box, the text file only
 * MIT licence (LICENSE at the repository root).
 */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>

static const char source[] =
    "float4 vs(float4 pos : POSITION) : SV_Position { return pos; }\n"
    "float4 ps(float4 pos : SV_Position) : SV_Target { return float4(1.0, 0.0, 0.0, 1.0); }\n";

static char msg[4096];
static int quiet;

static void save(void)
{
    FILE *f = fopen("d3d10noview.txt", "wb");
    if (f) { fputs(msg, f); fclose(f); }
}

static void report(void)
{
    save();
    if (!quiet)
        MessageBoxA(0, msg, "moose-ripple D3D10 draw without views", MB_OK);
}

static void add(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(msg);
    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof(msg) - n, fmt, ap);
    va_end(ap);
    save();
}

/* A triangle that covers the whole target */
static const float tri[3][4] = {
    { -1.0f, -1.0f, 0.0f, 1.0f }, { -1.0f, 3.0f, 0.0f, 1.0f }, { 3.0f, -1.0f, 0.0f, 1.0f },
};

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    D3D10_TEXTURE2D_DESC td;
    D3D10_MAPPED_TEXTURE2D map;
    D3D10_BUFFER_DESC bd;
    D3D10_SUBRESOURCE_DATA init = { tri, 0, 0 };
    D3D10_QUERY_DESC qd = { D3D10_QUERY_OCCLUSION, 0 };
    D3D10_RASTERIZER_DESC rd;
    ID3D10Device *dev = 0;
    ID3D10Texture2D *rt = 0, *staging = 0;
    ID3D10RenderTargetView *rtv = 0;
    ID3D10VertexShader *vs = 0;
    ID3D10PixelShader *ps = 0;
    ID3D10InputLayout *layout = 0;
    ID3D10RasterizerState *rs = 0;
    ID3D10Query *query = 0;
    ID3D10Buffer *vb = 0;
    ID3D10Blob *vsc = 0, *psc = 0, *err = 0;
    const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    static const D3D10_INPUT_ELEMENT_DESC elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    };
    D3D10_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
    UINT stride = sizeof(tri[0]), offset = 0;
    UINT64 samples = 0;
    DWORD t0;
    unsigned failed = 0;
    HRESULT hr;
    (void)inst; (void)prev; (void)show;

    quiet = cmd && strstr(cmd, "quiet") != NULL;
    hr = D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &dev);
    if (FAILED(hr)) {
        add("D3D10CreateDevice failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
        report();
        return 1;
    }
    hr = D3D10CompileShader(source, sizeof(source) - 1, "d3d10noview", NULL, NULL, "vs", "vs_4_0", 0, &vsc, &err);
    if (SUCCEEDED(hr))
        hr = D3D10CompileShader(source, sizeof(source) - 1, "d3d10noview", NULL, NULL, "ps", "ps_4_0", 0, &psc, &err);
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
        hr = ID3D10Device_CreateInputLayout(dev, elements, 1, ID3D10Blob_GetBufferPointer(vsc),
                                            ID3D10Blob_GetBufferSize(vsc), &layout);
    ZeroMemory(&bd, sizeof(bd));
    bd.ByteWidth = sizeof(tri); bd.Usage = D3D10_USAGE_DEFAULT; bd.BindFlags = D3D10_BIND_VERTEX_BUFFER;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateBuffer(dev, &bd, &init, &vb);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateQuery(dev, &qd, &query);
    /* Both sides drawn: the triangle's winding then does not matter */
    ZeroMemory(&rd, sizeof(rd));
    rd.FillMode = D3D10_FILL_SOLID; rd.CullMode = D3D10_CULL_NONE; rd.DepthClipEnable = TRUE;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateRasterizerState(dev, &rd, &rs);
    if (FAILED(hr)) {
        add("creating textures, shaders, buffers or the query failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
        report();
        return 1;
    }
    ID3D10Device_IASetInputLayout(dev, layout);
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    ID3D10Device_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D10Device_RSSetState(dev, rs);
    ID3D10Device_RSSetViewports(dev, 1, &vp);
    ID3D10Device_VSSetShader(dev, vs);
    ID3D10Device_OMSetRenderTargets(dev, 0, NULL, NULL);
    for (unsigned pass = 0; pass < 2; ++pass) {
        ID3D10Device_PSSetShader(dev, pass ? NULL : ps);
        add("no views: drawing %s a pixel shader\r\n", pass ? "without" : "with");
        /* Exercise the transition from an unobserved draw to one that counts samples. */
        ID3D10Device_Draw(dev, 3, 0);
        ID3D10Asynchronous_Begin((ID3D10Asynchronous *)query);
        ID3D10Device_Draw(dev, 3, 0);
        ID3D10Asynchronous_End((ID3D10Asynchronous *)query);
        t0 = GetTickCount();
        while ((hr = ID3D10Asynchronous_GetData((ID3D10Asynchronous *)query, &samples, sizeof(samples), 0)) == S_FALSE &&
               GetTickCount() - t0 < 10000)
            Sleep(1);
        if (hr != S_OK) {
            add("no views: no answer from the occlusion query after 10 s (0x%08lx): WRONG\r\n", (unsigned long)hr);
            failed++;
        } else {
            add("no views: %lu samples (expected 4096): %s\r\n", (unsigned long)samples,
                samples == 4096 ? "ok" : "WRONG");
            failed += samples != 4096;
        }
    }
    ID3D10Device_PSSetShader(dev, ps);

    /* 2: the device still draws: red over green, middle pixel read back */
    ID3D10Device_OMSetRenderTargets(dev, 1, &rtv, NULL);
    ID3D10Device_ClearRenderTargetView(dev, rtv, green);
    ID3D10Device_Draw(dev, 3, 0);
    ID3D10Device_CopyResource(dev, (ID3D10Resource *)staging, (ID3D10Resource *)rt);
    add("afterwards: reading back\r\n");
    hr = ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map);
    if (SUCCEEDED(hr)) {
        const unsigned char *p = (const unsigned char *)map.pData + 32 * map.RowPitch + 32 * 4;
        int ok = p[0] == 255 && p[1] == 0 && p[2] == 0;
        add("afterwards: middle pixel %u %u %u %u (expected red): %s\r\n", p[0], p[1], p[2], p[3],
            ok ? "ok" : "WRONG");
        failed += !ok;
        ID3D10Texture2D_Unmap(staging, 0);
    } else {
        add("afterwards: Map of the staging texture failed: 0x%08lx\r\n", (unsigned long)hr);
        failed++;
    }
    if (failed)
        add("failed: %u\r\n", failed);
    else
        add("passed\r\n");
    report();
    ID3D10Query_Release(query);
    ID3D10RasterizerState_Release(rs);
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
