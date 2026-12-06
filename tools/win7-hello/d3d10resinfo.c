/*
 * GetDimensions in a Direct3D 10 pixel shader (the resinfo instruction): a 320x256 texture's size
 * asked for as float and as uint, each written to a 4x4 R32G32B32A32_FLOAT render target and
 * read back; 320 and 256 expected both times. (Before d3d10umd patch 0077 the float form gave
 * the integers' bits on virgl: 3DMark Vantage graphics test 2's fog divided by it and the
 * picture went flat and dark.)
 * Writes d3d10resinfo.txt next to the program after each step; its last line is "passed" or
 * "failed: N".
 *   d3d10resinfo.exe [quiet]      quiet: no message box, the text file only
 * MIT licence (LICENSE at the repository root).
 */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>

static const char source[] =
    "Texture2D t;\n"
    "float4 vs(float4 pos : POSITION) : SV_Position { return pos; }\n"
    "float4 ps_float(float4 pos : SV_Position) : SV_Target\n"
    "{ float w, h; t.GetDimensions(w, h); return float4(w, h, 1.0, 1.0); }\n"
    "float4 ps_uint(float4 pos : SV_Position) : SV_Target\n"
    "{ uint w, h; t.GetDimensions(w, h); return float4(w, h, 1.0, 1.0); }\n";

static char msg[4096];
static int quiet;

static void save(void)
{
    FILE *f = fopen("d3d10resinfo.txt", "wb");
    if (f) { fputs(msg, f); fclose(f); }
}

static void report(void)
{
    save();
    if (!quiet)
        MessageBoxA(0, msg, "moose-ripple D3D10 GetDimensions", MB_OK);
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
static const char *const entries[2] = { "ps_float", "ps_uint" };

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    D3D10_TEXTURE2D_DESC td;
    D3D10_MAPPED_TEXTURE2D map;
    D3D10_BUFFER_DESC bd;
    D3D10_SUBRESOURCE_DATA init = { tri, 0, 0 };
    D3D10_RASTERIZER_DESC rd;
    ID3D10Device *dev = 0;
    ID3D10Texture2D *rt = 0, *staging = 0, *tex = 0;
    ID3D10RenderTargetView *rtv = 0;
    ID3D10ShaderResourceView *srv = 0;
    ID3D10VertexShader *vs = 0;
    ID3D10PixelShader *ps[2] = { 0, 0 };
    ID3D10InputLayout *layout = 0;
    ID3D10RasterizerState *rs = 0;
    ID3D10Buffer *vb = 0;
    ID3D10Blob *vsc = 0, *psc[2] = { 0, 0 }, *err = 0;
    const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    static const D3D10_INPUT_ELEMENT_DESC elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    };
    D3D10_VIEWPORT vp = { 0, 0, 4, 4, 0.0f, 1.0f };
    UINT stride = sizeof(tri[0]), offset = 0;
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
    hr = D3D10CompileShader(source, sizeof(source) - 1, "d3d10resinfo", NULL, NULL, "vs", "vs_4_0", 0, &vsc, &err);
    for (i = 0; i < 2 && SUCCEEDED(hr); i++)
        hr = D3D10CompileShader(source, sizeof(source) - 1, "d3d10resinfo", NULL, NULL, entries[i], "ps_4_0", 0,
                                &psc[i], &err);
    if (FAILED(hr)) {
        add("D3D10CompileShader failed: 0x%08lx %s\r\nfailed: 1\r\n", (unsigned long)hr,
            err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        report();
        return 1;
    }
    ZeroMemory(&td, sizeof(td));
    td.Width = 4; td.Height = 4; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; td.SampleDesc.Count = 1;
    td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_RENDER_TARGET;
    hr = ID3D10Device_CreateTexture2D(dev, &td, NULL, &rt);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateRenderTargetView(dev, (ID3D10Resource *)rt, NULL, &rtv);
    td.Usage = D3D10_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateTexture2D(dev, &td, NULL, &staging);
    /* the texture whose size is asked for: 320x256, as the low-resolution fog of Vantage */
    td.Width = 320; td.Height = 256; td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_SHADER_RESOURCE; td.CPUAccessFlags = 0;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateTexture2D(dev, &td, NULL, &tex);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateShaderResourceView(dev, (ID3D10Resource *)tex, NULL, &srv);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsc),
                                             ID3D10Blob_GetBufferSize(vsc), &vs);
    for (i = 0; i < 2 && SUCCEEDED(hr); i++)
        hr = ID3D10Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psc[i]),
                                            ID3D10Blob_GetBufferSize(psc[i]), &ps[i]);
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateInputLayout(dev, elements, 1, ID3D10Blob_GetBufferPointer(vsc),
                                            ID3D10Blob_GetBufferSize(vsc), &layout);
    ZeroMemory(&bd, sizeof(bd));
    bd.ByteWidth = sizeof(tri); bd.Usage = D3D10_USAGE_DEFAULT; bd.BindFlags = D3D10_BIND_VERTEX_BUFFER;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateBuffer(dev, &bd, &init, &vb);
    ZeroMemory(&rd, sizeof(rd));
    rd.FillMode = D3D10_FILL_SOLID; rd.CullMode = D3D10_CULL_NONE; rd.DepthClipEnable = TRUE;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateRasterizerState(dev, &rd, &rs);
    if (FAILED(hr)) {
        add("creating textures, shaders or buffers failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
        report();
        return 1;
    }
    ID3D10Device_IASetInputLayout(dev, layout);
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    ID3D10Device_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D10Device_RSSetState(dev, rs);
    ID3D10Device_RSSetViewports(dev, 1, &vp);
    ID3D10Device_OMSetRenderTargets(dev, 1, &rtv, NULL);
    ID3D10Device_VSSetShader(dev, vs);
    ID3D10Device_PSSetShaderResources(dev, 0, 1, &srv);

    for (i = 0; i < 2; i++) {
        add("%s: drawing\r\n", entries[i]);
        ID3D10Device_PSSetShader(dev, ps[i]);
        ID3D10Device_ClearRenderTargetView(dev, rtv, black);
        ID3D10Device_Draw(dev, 3, 0);
        ID3D10Device_CopyResource(dev, (ID3D10Resource *)staging, (ID3D10Resource *)rt);
        hr = ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map);
        if (SUCCEEDED(hr)) {
            const float *p = (const float *)((const unsigned char *)map.pData + 2 * map.RowPitch) + 2 * 4;
            int ok = p[0] == 320.0f && p[1] == 256.0f;
            add("%s: size %g x %g (expected 320 x 256): %s\r\n", entries[i], p[0], p[1], ok ? "ok" : "WRONG");
            failed += !ok;
            ID3D10Texture2D_Unmap(staging, 0);
        } else {
            add("%s: Map of the staging texture failed: 0x%08lx\r\n", entries[i], (unsigned long)hr);
            failed++;
        }
    }
    if (failed)
        add("failed: %u\r\n", failed);
    else
        add("passed\r\n");
    report();
    ID3D10RasterizerState_Release(rs);
    ID3D10Buffer_Release(vb);
    ID3D10InputLayout_Release(layout);
    ID3D10VertexShader_Release(vs);
    ID3D10PixelShader_Release(ps[0]);
    ID3D10PixelShader_Release(ps[1]);
    ID3D10ShaderResourceView_Release(srv);
    ID3D10Texture2D_Release(tex);
    ID3D10Texture2D_Release(staging);
    ID3D10RenderTargetView_Release(rtv);
    ID3D10Texture2D_Release(rt);
    ID3D10Device_Release(dev);
    return failed ? 1 : 0;
}
