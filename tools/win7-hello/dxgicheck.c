/*
 * How a program finds out whether the display adapter has Direct3D 10: for each adapter DXGI lists,
 * IDXGIAdapter::CheckInterfaceSupport for ID3D10Device (what dxdiag and 3DMark Vantage go by; it
 * answers with the user-mode driver's version), then D3D10CreateDevice on that adapter, and the
 * display modes of its outputs in the formats full-screen programs ask for.
 * Writes dxgicheck.txt next to the program; its last line is "passed" when the first adapter
 * passes both, else "failed".
 *   dxgicheck.exe
 * MIT licence (LICENSE at the repository root).
 */
#define COBJMACROS
#include <windows.h>
#include <dxgi.h>
#include <d3d10.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char msg[4096];

static void add(const char *fmt, ...)
{
    va_list ap;
    size_t n = strlen(msg);
    va_start(ap, fmt);
    vsnprintf(msg + n, sizeof(msg) - n, fmt, ap);
    va_end(ap);
}

/* The display modes each output offers in the formats full-screen programs ask for (a program
 * that finds none in its format cannot go full screen: 3DMark Vantage stops with "No display
 * mode for requested format available"). */
static void list_outputs(IDXGIAdapter *adapter)
{
    static const struct { DXGI_FORMAT f; const char *name; } formats[] = {
        { DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM" },
        { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "R8G8B8A8_UNORM_SRGB" },
        { DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM" },
        { DXGI_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8_UNORM" },
        { DXGI_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM" },
    };
    IDXGIOutput *output;
    UINT o, k;

    for (o = 0; IDXGIAdapter_EnumOutputs(adapter, o, &output) == S_OK; o++) {
        DXGI_OUTPUT_DESC desc;
        char name[64];
        IDXGIOutput_GetDesc(output, &desc);
        WideCharToMultiByte(CP_ACP, 0, desc.DeviceName, -1, name, sizeof(name), NULL, NULL);
        add("  output %u: %s, desktop %ldx%ld\r\n", o, name,
            desc.DesktopCoordinates.right - desc.DesktopCoordinates.left,
            desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top);
        for (k = 0; k < sizeof(formats) / sizeof(formats[0]); k++) {
            UINT n = 0;
            HRESULT hr = IDXGIOutput_GetDisplayModeList(output, formats[k].f, 0, &n, NULL);
            add("    %-20s 0x%08lx, %u modes", formats[k].name, (unsigned long)hr, n);
            if (SUCCEEDED(hr) && n) {
                DXGI_MODE_DESC *modes = (DXGI_MODE_DESC *)calloc(n, sizeof(*modes));
                if (modes && SUCCEEDED(IDXGIOutput_GetDisplayModeList(output, formats[k].f, 0, &n, modes)))
                    add(", first %ux%u, last %ux%u", modes[0].Width, modes[0].Height,
                        modes[n - 1].Width, modes[n - 1].Height);
                free(modes);
            }
            add("\r\n");
        }
        IDXGIOutput_Release(output);
    }
    if (o == 0)
        add("  no outputs\r\n");
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    IDXGIFactory *factory = 0;
    IDXGIAdapter *adapter = 0;
    UINT i;
    int ok = 0;
    HRESULT hr;
    FILE *f;
    (void)inst; (void)prev; (void)cmd; (void)show;

    hr = CreateDXGIFactory(&IID_IDXGIFactory, (void **)&factory);
    if (FAILED(hr)) {
        add("CreateDXGIFactory failed: 0x%08lx\r\n", (unsigned long)hr);
    } else {
        for (i = 0; IDXGIFactory_EnumAdapters(factory, i, &adapter) == S_OK; i++) {
            DXGI_ADAPTER_DESC desc;
            LARGE_INTEGER version;
            ID3D10Device *dev = 0;
            HRESULT check, create;
            char name[128];

            IDXGIAdapter_GetDesc(adapter, &desc);
            WideCharToMultiByte(CP_ACP, 0, desc.Description, -1, name, sizeof(name), NULL, NULL);
            version.QuadPart = 0;
            check = IDXGIAdapter_CheckInterfaceSupport(adapter, &IID_ID3D10Device, &version);
            add("adapter %u: %s (vendor %04x device %04x)\r\n", i, name, desc.VendorId, desc.DeviceId);
            add("  CheckInterfaceSupport(ID3D10Device): 0x%08lx, driver version %u.%u.%u.%u\r\n",
                (unsigned long)check, HIWORD(version.HighPart), LOWORD(version.HighPart),
                HIWORD(version.LowPart), LOWORD(version.LowPart));
            create = D3D10CreateDevice(adapter, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &dev);
            add("  D3D10CreateDevice: 0x%08lx\r\n", (unsigned long)create);
            if (dev)
                list_outputs(adapter);
            if (dev)
                ID3D10Device_Release(dev);
            if (i == 0)
                ok = SUCCEEDED(check) && SUCCEEDED(create);
            IDXGIAdapter_Release(adapter);
        }
        IDXGIFactory_Release(factory);
    }
    add(ok ? "passed\r\n" : "failed\r\n");
    f = fopen("dxgicheck.txt", "wb");
    if (f) {
        fputs(msg, f);
        fclose(f);
    }
    return ok ? 0 : 1;
}
