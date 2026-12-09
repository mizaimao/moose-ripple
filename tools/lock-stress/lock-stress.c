/*
 * lock-stress: drives the two kext paths that deadlocked in issue 455, side by side, without
 * WindowServer or a GL program:
 *   closers (-c N): each loops: open a GPU connection, make a context and B buffers, close it.
 *     Closing destroys every buffer, and each destroy runs RippleAccelerator::
 *     forgetSurfaceFrames, which visits every surface (0.6.3: with the surface list locked,
 *     taking each surface's lock).
 *   lockers (-s N): each keeps one accelerator surface client and loops: a new surface id, a
 *     new backing of its own, a write lock and unlock. The first lock of a surface with a new
 *     backing runs RippleSurfaceClient::fetchScreen with the surface's lock held, which asks for
 *     the kernel's context (0.6.3: under the surface list's lock).
 * The parent prints each second how many closes and locks were done. If neither count moves for
 * -t seconds (default 10), it prints DEADLOCK and exits 2: the stuck children can't be killed
 * then (they wait inside the kernel), and the guest needs a restart. Otherwise it runs for the
 * time given and exits 0 if every child did work and none failed.
 *   lock-stress [-c CLOSERS] [-s LOCKERS] [-b BUFFERS] [-t STALL_S] [SECONDS]
 * Defaults: 2 closers, 4 lockers, 64 buffers, 60 s. Needs Quartz Extreme on (ripple_qe=1) and a
 * GPU buffer on the display, as on any QE desktop; the surfaces lie in the screen's top left
 * corner and are never shown. Any user can run it.
 */
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOAccelSurfaceConnect.h>
#include <mach/mach.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "ripple_gpu_uapi.h"
#include "virgl_hw.h"

#define PIPE_BUFFER 0
enum { kMaxChildren = 32, kSurfW = 64, kSurfH = 32 };

struct counts {
    volatile uint64_t done[kMaxChildren];      /* iterations per child */
    volatile uint32_t failed[kMaxChildren];    /* calls that failed */
    volatile uint32_t fetched[kMaxChildren];   /* locks that took the fetchScreen path's setup */
};
static struct counts *shared;

static io_service_t accel(void)
{
    return IOServiceGetMatchingService(kIOMasterPortDefault, IOServiceMatching(RIPPLE_GPU_SERVICE_CLASS));
}

static void closer(int me, unsigned nbuf)
{
    io_service_t svc = accel();
    for (;;) {
        io_connect_t c;
        if (IOServiceOpen(svc, mach_task_self(), RIPPLE_GPU_CLIENT_TYPE, &c) != KERN_SUCCESS) {
            shared->failed[me]++;
            usleep(10000);
            continue;
        }
        uint64_t in[1] = { 0 }, out[2];
        uint32_t n = 1;
        if (IOConnectCallScalarMethod(c, RIPPLE_GPU_CONTEXT_CREATE, in, 1, out, &n) != KERN_SUCCESS)
            shared->failed[me]++;
        for (unsigned i = 0; i < nbuf; i++) {
            struct ripple_gpu_buffer_create bc;
            memset(&bc, 0, sizeof(bc));
            bc.size = 4096;
            bc.params_size = sizeof(struct ripple_virgl_buffer_params);
            struct ripple_virgl_buffer_params *p = (struct ripple_virgl_buffer_params *)bc.params;
            p->target = PIPE_BUFFER;
            p->format = VIRGL_FORMAT_R8_UNORM;
            p->bind = VIRGL_BIND_VERTEX_BUFFER;
            p->width = 4096;
            p->height = p->depth = p->array_size = 1;
            uint32_t on = 2;
            if (IOConnectCallMethod(c, RIPPLE_GPU_BUFFER_CREATE, NULL, 0, &bc, sizeof(bc), out, &on,
                                    NULL, NULL) != KERN_SUCCESS) {
                shared->failed[me]++;
                break;
            }
        }
        IOServiceClose(c);                      /* destroys every buffer: forgetSurfaceFrames */
        shared->done[me]++;
    }
}

static void locker(int me)
{
    io_service_t svc = accel();
    io_connect_t s;
    if (IOServiceOpen(svc, mach_task_self(), kIOAccelSurfaceClientType, &s) != KERN_SUCCESS) {
        fprintf(stderr, "locker %d: no surface client (is Quartz Extreme on?)\n", me);
        shared->failed[me]++;
        _exit(1);
    }
    /* Two backings, used in turn: each change of backing makes the next lock fetch the screen. */
    size_t bytes = (size_t)kSurfW * 4 * kSurfH;
    void *back[2];
    for (int k = 0; k < 2; k++) {
        back[k] = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        memset(back[k], 0, bytes);
    }
    struct {
        IOAccelDeviceRegion r;
        IOAccelBounds rect[1];
    } rgn;
    memset(&rgn, 0, sizeof(rgn));
    rgn.r.num_rects = 1;
    rgn.r.bounds.x = (int16_t)(me * 8);
    rgn.r.bounds.y = (int16_t)(me * 8);
    rgn.r.bounds.w = kSurfW;
    rgn.r.bounds.h = kSurfH;
    rgn.rect[0] = rgn.r.bounds;
    uint32_t id = 0x4550000 + (uint32_t)me * 0x10000;
    for (uint64_t i = 0;; i++) {
        uint64_t mode[2] = { ++id, kIOAccelSurfaceModeWindowedBit | kIOAccelSurfaceModeColorDepth8888 };
        uint64_t shape[4] = { 0, 0, (uint64_t)(uintptr_t)back[i & 1], kSurfW * 4 };
        IOAccelSurfaceInformation info;
        size_t isz = sizeof(info);
        uint64_t opt = 0;
        if (IOConnectCallScalarMethod(s, kIOAccelSurfaceSetIDMode, mode, 2, NULL, NULL) ||
            IOConnectCallMethod(s, kIOAccelSurfaceSetShapeBacking, shape, 4, &rgn,
                                IOACCEL_SIZEOF_DEVICE_REGION(&rgn.r), NULL, NULL, NULL, NULL) ||
            IOConnectCallMethod(s, kIOAccelSurfaceWriteLockOptions, &opt, 1, NULL, 0, NULL, NULL,
                                &info, &isz)) {
            shared->failed[me]++;
            usleep(10000);
        } else {
            shared->fetched[me]++;
            IOConnectCallScalarMethod(s, kIOAccelSurfaceWriteUnlockOptions, &opt, 1, NULL, NULL);
        }
        shared->done[me]++;
    }
}

int main(int argc, char **argv)
{
    int nc = 2, ns = 4, stall = 10, ch;
    unsigned nbuf = 64;
    while ((ch = getopt(argc, argv, "c:s:b:t:")) != -1) {
        switch (ch) {
        case 'c': nc = atoi(optarg); break;
        case 's': ns = atoi(optarg); break;
        case 'b': nbuf = (unsigned)atoi(optarg); break;
        case 't': stall = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: lock-stress [-c CLOSERS] [-s LOCKERS] [-b BUFFERS] [-t STALL_S] [SECONDS]\n");
            return 64;
        }
    }
    int secs = optind < argc ? atoi(argv[optind]) : 60;
    if (nc < 0 || ns < 0 || nc + ns < 1 || nc + ns > kMaxChildren) {
        fprintf(stderr, "lock-stress: 1 to %d children\n", kMaxChildren);
        return 64;
    }
    io_service_t svc = accel();
    if (!svc) {
        fprintf(stderr, "lock-stress: no %s service\n", RIPPLE_GPU_SERVICE_CLASS);
        return 1;
    }
    IOObjectRelease(svc);
    shared = mmap(NULL, sizeof(*shared), PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    memset((void *)shared, 0, sizeof(*shared));

    pid_t kids[kMaxChildren];
    int n = nc + ns;
    for (int k = 0; k < n; k++) {
        kids[k] = fork();
        if (kids[k] == 0) {
            if (k < nc)
                closer(k, nbuf);
            else
                locker(k);
            _exit(0);
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("lock-stress: %d closers (%u buffers each), %d lockers, %d s\n", nc, nbuf, ns, secs);
    uint64_t last = 0;
    int still = 0, rc = 0;
    for (int t = 1; t <= secs; t++) {
        sleep(1);
        uint64_t closes = 0, locks = 0, all = 0;
        uint32_t fails = 0;
        for (int k = 0; k < n; k++) {
            all += shared->done[k];
            fails += shared->failed[k];
            if (k < nc)
                closes += shared->done[k];
            else
                locks += shared->fetched[k];
        }
        printf("%3d s: %llu closes, %llu locks, %u failed calls\n", t, (unsigned long long)closes,
               (unsigned long long)locks, fails);
        still = all == last ? still + 1 : 0;
        last = all;
        if (still >= stall) {
            printf("DEADLOCK: no progress for %d s (children stuck in the kernel; restart the guest)\n", stall);
            return 2;
        }
    }
    for (int k = 0; k < n; k++)
        kill(kids[k], SIGKILL);
    for (int k = 0; k < n; k++)
        waitpid(kids[k], NULL, 0);
    for (int k = 0; k < n; k++) {
        if (!shared->done[k]) {
            printf("FAIL: child %d did no work\n", k);
            rc = 1;
        }
        if (shared->failed[k]) {
            printf("FAIL: child %d: %u failed calls\n", k, shared->failed[k]);
            rc = 1;
        }
    }
    printf("%s\n", rc ? "FAIL" : "PASS: no deadlock");
    return rc;
}
