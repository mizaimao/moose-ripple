/*
 * A Direct3D 10 pixel shader that needs more texture units than 16: sixteen textures (t1 a
 * volume texture, the rest 2D, each 1x1 with red = its number + 1) sampled through sampler 0,
 * and t0 sampled once more through sampler 1. Each (texture, sampler) pair takes a host texture
 * unit, so this shader needs 17. Red at the middle pixel should be the sum, 1 + 2 + ... + 16 + 1
 * = 137 (of 255). Before d3d10umd patch 0074 pixel shaders were given 16 units: the last pair
 * fell back to sampler 1's own unit, where the volume texture was, and the host refused the
 * shader (3DMark Vantage graphics test 1).
 * Writes d3d10units.txt next to the program after each step; its last line is "passed" or
 * "failed: N".
 *   d3d10units.exe [quiet]      quiet: no message box, the text file only
 * MIT licence (LICENSE at the repository root).
 */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>

#define NTEX 16

static char msg[4096];
static char source[4096];
static int quiet;

static void save(void)
{
    FILE *f = fopen("d3d10units.txt", "wb");
    if (f) { fputs(msg, f); fclose(f); }
}

static void report(void)
{
    save();
    if (!quiet)
        MessageBoxA(0, msg, "moose-ripple D3D10 texture units", MB_OK);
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

static void src(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(source);
    va_start(ap, fmt);
    vsnprintf(source + n, sizeof(source) - n, fmt, ap);
    va_end(ap);
}

/* A triangle that covers the whole target */
static const float tri[3][4] = {
    { -1.0f, -1.0f, 0.0f, 1.0f }, { -1.0f, 3.0f, 0.0f, 1.0f }, { 3.0f, -1.0f, 0.0f, 1.0f },
};

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    D3D10_TEXTURE2D_DESC td;
    D3D10_TEXTURE3D_DESC vd;
    D3D10_MAPPED_TEXTURE2D map;
    D3D10_BUFFER_DESC bd;
    D3D10_SUBRESOURCE_DATA init = { tri, 0, 0 };
    D3D10_SAMPLER_DESC sd;
    D3D10_RASTERIZER_DESC rd;
    ID3D10Device *dev = 0;
    ID3D10Texture2D *rt = 0, *staging = 0;
    ID3D10Resource *tex[NTEX] = { 0 };
    ID3D10ShaderResourceView *srv[NTEX] = { 0 };
    ID3D10SamplerState *samp[2] = { 0, 0 };
    ID3D10RenderTargetView *rtv = 0;
    ID3D10VertexShader *vs = 0;
    ID3D10PixelShader *ps = 0;
    ID3D10InputLayout *layout = 0;
    ID3D10RasterizerState *rs = 0;
    ID3D10Buffer *vb = 0;
    ID3D10Blob *vsc = 0, *psc = 0, *err = 0;
    const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    static const D3D10_INPUT_ELEMENT_DESC elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    };
    D3D10_VIEWPORT vp = { 0, 0, 64, 64, 0.0f, 1.0f };
    UINT stride = sizeof(tri[0]), offset = 0;
    unsigned i, failed = 0;
    HRESULT hr;
    (void)inst; (void)prev; (void)show;

    quiet = cmd && strstr(cmd, "quiet") != NULL;

    /* The shader: t1 a volume texture, the others 2D; t0 also through s1 */
    src("float4 vs(float4 pos : POSITION) : SV_Position { return pos; }\n");
    for (i = 0; i < NTEX; i++)
        src("%s t%u : register(t%u);\n", i == 1 ? "Texture3D" : "Texture2D", i, i);
    src("SamplerState s0 : register(s0);\nSamplerState s1 : register(s1);\n");
    src("float4 ps(float4 pos : SV_Position) : SV_Target\n{\n    float r = 0.0;\n");
    for (i = 0; i < NTEX; i++)
        src("    r += t%u.SampleLevel(s0, %s, 0).r;\n", i, i == 1 ? "float3(0.5, 0.5, 0.5)" : "float2(0.5, 0.5)");
    src("    r += t0.SampleLevel(s1, float2(0.5, 0.5), 0).r;\n");
    src("    return float4(r, 0.0, 0.0, 1.0);\n}\n");

    hr = D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &dev);
    if (FAILED(hr)) {
        add("D3D10CreateDevice failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
        report();
        return 1;
    }
    hr = D3D10CompileShader(source, strlen(source), "d3d10units", NULL, NULL, "vs", "vs_4_0", 0, &vsc, &err);
    if (SUCCEEDED(hr))
        hr = D3D10CompileShader(source, strlen(source), "d3d10units", NULL, NULL, "ps", "ps_4_0", 0, &psc, &err);
    if (FAILED(hr)) {
        add("D3D10CompileShader failed: 0x%08lx %s\r\nfailed: 1\r\n", (unsigned long)hr,
            err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "");
        report();
        return 1;
    }

    /* The textures: 1x1 (1x1x1 for t1), red = number + 1 */
    for (i = 0; SUCCEEDED(hr) && i < NTEX; i++) {
        unsigned char texel[4] = { (unsigned char)(i + 1), 0, 0, 255 };
        D3D10_SUBRESOURCE_DATA tinit = { texel, 4, 4 };
        if (i == 1) {
            ZeroMemory(&vd, sizeof(vd));
            vd.Width = 1; vd.Height = 1; vd.Depth = 1; vd.MipLevels = 1;
            vd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; vd.Usage = D3D10_USAGE_DEFAULT;
            vd.BindFlags = D3D10_BIND_SHADER_RESOURCE;
            hr = ID3D10Device_CreateTexture3D(dev, &vd, &tinit, (ID3D10Texture3D **)&tex[i]);
        } else {
            ZeroMemory(&td, sizeof(td));
            td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
            td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_SHADER_RESOURCE;
            hr = ID3D10Device_CreateTexture2D(dev, &td, &tinit, (ID3D10Texture2D **)&tex[i]);
        }
        if (SUCCEEDED(hr))
            hr = ID3D10Device_CreateShaderResourceView(dev, tex[i], NULL, &srv[i]);
    }
    /* Two samplers that differ (point, wrap and clamp), so they stay two state objects */
    ZeroMemory(&sd, sizeof(sd));
    sd.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT; sd.MaxLOD = D3D10_FLOAT32_MAX;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D10_TEXTURE_ADDRESS_WRAP;
    sd.ComparisonFunc = D3D10_COMPARISON_NEVER;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateSamplerState(dev, &sd, &samp[0]);
    sd.AddressU = sd.AddressV = sd.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateSamplerState(dev, &sd, &samp[1]);

    ZeroMemory(&td, sizeof(td));
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D10_USAGE_DEFAULT; td.BindFlags = D3D10_BIND_RENDER_TARGET;
    if (SUCCEEDED(hr))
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
    ZeroMemory(&rd, sizeof(rd));
    rd.FillMode = D3D10_FILL_SOLID; rd.CullMode = D3D10_CULL_NONE; rd.DepthClipEnable = TRUE;
    if (SUCCEEDED(hr))
        hr = ID3D10Device_CreateRasterizerState(dev, &rd, &rs);
    if (FAILED(hr)) {
        add("creating textures, samplers, shaders or buffers failed: 0x%08lx\r\nfailed: 1\r\n", (unsigned long)hr);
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
    ID3D10Device_PSSetShader(dev, ps);
    ID3D10Device_PSSetShaderResources(dev, 0, NTEX, srv);
    ID3D10Device_PSSetSamplers(dev, 0, 2, samp);

    add("17 pairs on 16 textures: drawing\r\n");
    ID3D10Device_ClearRenderTargetView(dev, rtv, black);
    ID3D10Device_Draw(dev, 3, 0);
    ID3D10Device_CopyResource(dev, (ID3D10Resource *)staging, (ID3D10Resource *)rt);
    hr = ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map);
    if (SUCCEEDED(hr)) {
        const unsigned char *p = (const unsigned char *)map.pData + 32 * map.RowPitch + 32 * 4;
        int ok = p[0] >= 136 && p[0] <= 138 && p[1] == 0 && p[2] == 0;
        add("17 pairs on 16 textures: middle pixel %u %u %u %u (expected 137 0 0 255): %s\r\n",
            p[0], p[1], p[2], p[3], ok ? "ok" : "WRONG");
        failed += !ok;
        ID3D10Texture2D_Unmap(staging, 0);
    } else {
        add("Map of the staging texture failed: 0x%08lx\r\n", (unsigned long)hr);
        failed++;
    }
    if (failed)
        add("failed: %u\r\n", failed);
    else
        add("passed\r\n");
    report();
    for (i = 0; i < NTEX; i++) {
        ID3D10ShaderResourceView_Release(srv[i]);
        ID3D10Resource_Release(tex[i]);
    }
    ID3D10SamplerState_Release(samp[0]);
    ID3D10SamplerState_Release(samp[1]);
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
