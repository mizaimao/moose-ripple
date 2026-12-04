/* scrshot: the screen as GDI reads it, for a host that cannot dump the guest's screen
 * (QEMU with a GL window answers "no surface").
 *   scrshot [seconds [divisor]]
 * waits, copies the screen (reduced by the divisor, default 2) and prints it as hex: a line
 * "SCRSHOT begin <width> <height>", one line of BGR bytes per row from the top, "SCRSHOT end".
 * Send the output to COM1 and turn it into a picture on the host. Development only. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    static const char hex[] = "0123456789abcdef";
    int wait = argc > 1 ? atoi(argv[1]) : 0, div = argc > 2 ? atoi(argv[2]) : 2;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN), w, h, x, y, stride;
    BITMAPINFO bi;
    HDC screen, mem;
    HBITMAP bitmap;
    BYTE *bits;
    char *line;
    if (div < 1) div = 1;
    w = sw / div; h = sh / div; stride = (w * 3 + 3) & ~3;
    Sleep(wait * 1000);
    screen = GetDC(NULL);
    mem = CreateCompatibleDC(screen);
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24;
    bitmap = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    line = malloc(w * 6 + 2);
    if (!screen || !mem || !bitmap || !line) { printf("SCRSHOT failed\n"); return 1; }
    SelectObject(mem, bitmap);
    SetStretchBltMode(mem, COLORONCOLOR);
    if (!StretchBlt(mem, 0, 0, w, h, screen, 0, 0, sw, sh, SRCCOPY)) { printf("SCRSHOT failed\n"); return 1; }
    GdiFlush();
    printf("SCRSHOT begin %d %d\n", w, h);
    for (y = 0; y < h; ++y) {
        const BYTE *row = bits + y * stride;
        for (x = 0; x < w * 3; ++x) { line[2*x] = hex[row[x] >> 4]; line[2*x + 1] = hex[row[x] & 15]; }
        line[w * 6] = 0;
        puts(line);
    }
    printf("SCRSHOT end\n");
    return 0;
}
