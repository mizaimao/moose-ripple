/* glprof: the display driver's count of GDI calls that touched the desktop while OpenGL
 * frames went onto it, by paint tag (RB2K_PAINT_*; 0xffff: outside a GDI drawing call).
 * Run it before and after a program and subtract. With the desktop in guest memory a
 * line is a call that made the driver read frames back; "last" is that call's area.
 * Lines start with GLPROF. Development only. */
#include <windows.h>
#include <stdio.h>
#include "../rb2krvd.h"

int main(void)
{
    RB2K_GL_PROFILE p;
    RB2K_GL_STATS s;
    HDC dc = GetDC(NULL);
    int n;
    if (!dc || ExtEscape(dc, RB2K_GL_PROFILE_ESCAPE, 0, NULL, sizeof(p), (LPSTR)&p) <= 0 ||
        ExtEscape(dc, RB2K_GL_STATS_ESCAPE, 0, NULL, sizeof(s), (LPSTR)&s) <= 0) {
        printf("GLPROF no answer from the display driver\n");
        return 1;
    }
    printf("GLPROF frames=%lu rects=%lu fences=%lu other=%lu\n", s.frames, p.rectangles, p.fences, p.otherUploads);
    for (n = 0; n < RB2K_GL_WRITERS; ++n) {
        const RB2K_GL_WRITER *w = &p.writers[n];
        if (w->uploads)
            printf("GLPROF tag=%lu rop=%04lx calls=%lu pixels=%I64u small=%lu last=%lux%lu\n", w->tag & 0xffff,
                   w->tag >> 16, w->uploads, w->pixels, w->small, w->width, w->height);
    }
    ReleaseDC(NULL, dc);
    return 0;
}
