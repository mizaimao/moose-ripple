/* Log when a Linux QEMU with an SDL window really hands a picture to the host's screen
 * (issue 353): the time before and after every SDL_GL_SwapWindow, host clock, one line each.
 *
 *   cc -O2 -shared -fPIC -o swaplog.so swaplog.c -ldl
 *   RB_SWAPLOG=run.swaps LD_PRELOAD=$PWD/swaplog.so qemu-system-i386 ... -display sdl,gl=on
 *
 * The first number of a line is what pacing.py --swaps reads; the second shows how long the
 * host kept QEMU waiting in the swap (a swap that waits for the display's refresh).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static void (*real_swap)(void *);
static FILE *out;
static unsigned count;

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

void SDL_GL_SwapWindow(void *window)
{
    double before, after;
    if (!real_swap) {
        const char *path = getenv("RB_SWAPLOG");
        real_swap = (void (*)(void *))dlsym(RTLD_NEXT, "SDL_GL_SwapWindow");
        if (!real_swap) {
            /* QEMU loads its SDL display as a module: the library is not in the global list. */
            void *sdl = dlopen("libSDL2-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
            if (sdl)
                real_swap = (void (*)(void *))dlsym(sdl, "SDL_GL_SwapWindow");
        }
        if (path)
            out = fopen(path, "w");
        if (!real_swap)
            abort();
    }
    before = now();
    real_swap(window);
    after = now();
    if (out) {
        fprintf(out, "%.6f %.6f\n", before, after);
        if ((++count & 15) == 0)
            fflush(out);
    }
}
