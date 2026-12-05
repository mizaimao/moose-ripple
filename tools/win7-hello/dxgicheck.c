/*
 * How a program finds out whether the display adapter has Direct3D 10: for each adapter DXGI lists,
 * IDXGIAdapter::CheckInterfaceSupport for ID3D10Device (what dxdiag and 3DMark Vantage go by; it
 * answers with the user-mode driver's version), then D3D10CreateDevice on that adapter.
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
