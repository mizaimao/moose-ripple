/* Exercise the D3D10 stream-output count that DrawAuto takes from its input
 * buffer. Run on the guest with stdout redirected to a text file. With
 * --viewless the device draws without ever having a framebuffer bound.
 * MIT licence (LICENSE at the repository root). */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>

typedef float Vertex[4];
static const Vertex points[] = {
    {-0.75f, 0, 0, 1}, {-0.25f, 0, 0, 1}, {0.25f, 0, 0, 1}, {0.75f, 0, 0, 1}
};
static const Vertex empty[8];
static const char shader[] =
    "struct Output { float4 pos : SV_POSITION; float4 copy : TEXCOORD0; };"
    "Output vs(float4 p : POSITION) { Output o; o.pos = p; o.copy = p; return o; }";

static HRESULT buffer(ID3D10Device *dev, UINT size, UINT bind, const void *initial, ID3D10Buffer **out)
{
    D3D10_BUFFER_DESC desc = {0};
    D3D10_SUBRESOURCE_DATA data = {initial, 0, 0};
    desc.ByteWidth = size;
    desc.Usage = bind ? D3D10_USAGE_DEFAULT : D3D10_USAGE_STAGING;
    desc.BindFlags = bind;
    desc.CPUAccessFlags = bind ? 0 : D3D10_CPU_ACCESS_READ;
    return ID3D10Device_CreateBuffer(dev, &desc, initial ? &data : NULL, out);
}

/* Stream DrawAuto's output into a zero-filled buffer. The untouched tail
 * distinguishes too many vertices from the expected number. */
static int check(ID3D10Device *dev, ID3D10Buffer *input, ID3D10Buffer *readback,
                 unsigned first, unsigned count, const char *label)
{
    ID3D10Buffer *output = NULL;
    Vertex expected[8] = {0};
    UINT stride = sizeof(Vertex), offset = 0;
    void *data = NULL;
    HRESULT hr = buffer(dev, sizeof expected, D3D10_BIND_STREAM_OUTPUT, empty, &output);
    if (FAILED(hr)) {
        printf("%s: CreateBuffer failed %08lx\n", label, (unsigned long)hr);
        return 1;
    }
    ID3D10Device_SOSetTargets(dev, 0, NULL, NULL);
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &input, &stride, &offset);
    ID3D10Device_SOSetTargets(dev, 1, &output, &offset);
    ID3D10Device_DrawAuto(dev);
    ID3D10Device_SOSetTargets(dev, 0, NULL, NULL);
    ID3D10Device_CopyResource(dev, (ID3D10Resource *)readback, (ID3D10Resource *)output);
    hr = ID3D10Buffer_Map(readback, D3D10_MAP_READ, 0, &data);
    int failed = FAILED(hr);
    if (!failed) {
        memcpy(expected, points + first, count * sizeof(Vertex));
        failed = memcmp(data, expected, sizeof expected) != 0;
        ID3D10Buffer_Unmap(readback);
    }
    printf("%s: %s (expected %u vertices)\n", label, failed ? "FAILED" : "passed", count);
    ID3D10Buffer_Release(output);
    return failed;
}

#define TRY(expr) do { hr = (expr); if (FAILED(hr)) { \
    printf("%s failed %08lx\n", #expr, (unsigned long)hr); goto done; } } while (0)

int main(int argc, char **argv)
{
    ID3D10Device *dev = NULL;
    ID3D10Blob *code = NULL;
    ID3D10VertexShader *vs = NULL;
    ID3D10GeometryShader *so = NULL, *so_pair = NULL;
    ID3D10InputLayout *layout = NULL;
    ID3D10Texture2D *color = NULL;
    ID3D10RenderTargetView *view = NULL;
    D3D10_TEXTURE2D_DESC color_desc = {0};
    D3D10_VIEWPORT viewport = {0, 0, 8, 8, 0, 1};
    ID3D10Buffer *source = NULL, *target = NULL, *second = NULL, *readback = NULL;
    D3D10_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                        0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0};
    D3D10_SO_DECLARATION_ENTRY outputs[] = {
        {"SV_POSITION", 0, 0, 4, 0}, {"TEXCOORD", 0, 0, 4, 1}
    };
    UINT stride = sizeof(Vertex), zero = 0, append = (UINT)-1;
    HRESULT hr;
    int failed = 1;
    int viewless = argc == 2 && strcmp(argv[1], "--viewless") == 0;
    if (argc > 1 && !viewless) {
        fputs("usage: d3d10drawauto [--viewless]\n", stderr);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);

    TRY(D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &dev));
    TRY(D3D10CompileShader(shader, sizeof shader - 1, "drawauto", NULL, NULL, "vs",
                           "vs_4_0", 0, &code, NULL));
    void *bytes = ID3D10Blob_GetBufferPointer(code);
    SIZE_T size = ID3D10Blob_GetBufferSize(code);
    TRY(ID3D10Device_CreateVertexShader(dev, bytes, size, &vs));
    TRY(ID3D10Device_CreateGeometryShaderWithStreamOutput(dev, bytes, size, outputs, 1, stride, &so));
    TRY(ID3D10Device_CreateGeometryShaderWithStreamOutput(dev, bytes, size, outputs, 2, 0, &so_pair));
    TRY(ID3D10Device_CreateInputLayout(dev, &element, 1, bytes, size, &layout));
    TRY(buffer(dev, sizeof points, D3D10_BIND_VERTEX_BUFFER, points, &source));
    TRY(buffer(dev, sizeof empty, D3D10_BIND_STREAM_OUTPUT | D3D10_BIND_VERTEX_BUFFER, empty, &target));
    TRY(buffer(dev, sizeof empty, D3D10_BIND_STREAM_OUTPUT | D3D10_BIND_VERTEX_BUFFER, empty, &second));
    TRY(buffer(dev, sizeof empty, 0, NULL, &readback));
    color_desc.Width = color_desc.Height = 8;
    color_desc.MipLevels = color_desc.ArraySize = 1;
    color_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    color_desc.SampleDesc.Count = 1;
    color_desc.BindFlags = D3D10_BIND_RENDER_TARGET;
    TRY(ID3D10Device_CreateTexture2D(dev, &color_desc, NULL, &color));
    TRY(ID3D10Device_CreateRenderTargetView(dev, (ID3D10Resource *)color, NULL, &view));
    if (!viewless)
        ID3D10Device_OMSetRenderTargets(dev, 1, &view, NULL);
    ID3D10Device_RSSetViewports(dev, 1, &viewport);
    ID3D10Device_VSSetShader(dev, vs);
    ID3D10Device_GSSetShader(dev, so);
    ID3D10Device_IASetInputLayout(dev, layout);
    ID3D10Device_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &source, &stride, &zero);
    ID3D10Device_SOSetTargets(dev, 1, &target, &zero);
    ID3D10Device_Draw(dev, 1, 0);
    ID3D10Device_Draw(dev, 1, 1);
    ID3D10Device_SOSetTargets(dev, 0, NULL, NULL);
    ID3D10Device_SOSetTargets(dev, 1, &target, &append);
    ID3D10Device_Draw(dev, 1, 2);
    failed = check(dev, target, readback, 0, 3, "multiple draws and append");
    failed += check(dev, target, readback, 0, 3, "repeated DrawAuto");

    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &source, &stride, &zero);
    ID3D10Device_SOSetTargets(dev, 1, &target, &zero);
    ID3D10Device_Draw(dev, 2, 0);
    ID3D10Device_SOSetTargets(dev, 1, &target, &zero);
    ID3D10Device_Draw(dev, 1, 3);
    failed += check(dev, target, readback, 3, 1, "restart before reading the count");

    ID3D10Buffer *pair[] = {target, second};
    UINT offsets[] = {0, 0};
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &source, &stride, &zero);
    ID3D10Device_GSSetShader(dev, so_pair);
    ID3D10Device_SOSetTargets(dev, 2, pair, offsets);
    ID3D10Device_Draw(dev, 2, 1);
    ID3D10Device_SOSetTargets(dev, 0, NULL, NULL);
    ID3D10Device_GSSetShader(dev, so);
    failed += check(dev, second, readback, 1, 2, "second output buffer");
    failed += check(dev, target, readback, 1, 2, "first output buffer after the second");

done:
    if (dev) ID3D10Device_ClearState(dev);
    if (source) ID3D10Buffer_Release(source);
    if (target) ID3D10Buffer_Release(target);
    if (second) ID3D10Buffer_Release(second);
    if (readback) ID3D10Buffer_Release(readback);
    if (layout) ID3D10InputLayout_Release(layout);
    if (view) ID3D10RenderTargetView_Release(view);
    if (color) ID3D10Texture2D_Release(color);
    if (so) ID3D10GeometryShader_Release(so);
    if (so_pair) ID3D10GeometryShader_Release(so_pair);
    if (vs) ID3D10VertexShader_Release(vs);
    if (code) ID3D10Blob_Release(code);
    if (dev) ID3D10Device_Release(dev);
    return failed != 0;
}
