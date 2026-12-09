/*
 * RippleAccelerator: the GPU service user space talks to (docs/kext-uapi.md). An IOAccelerator
 * attached to RippleFramebuffer, sharing its VirtioGPUDevice; it starts only when the device
 * has 3D (VIRGL). From M5 it also carries the IOAccelerator side WindowServer needs.
 */
#ifndef RIPPLE_ACCELERATOR_H
#define RIPPLE_ACCELERATOR_H

#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/graphics/IOAccelTypes.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "VirtioGPUDevice.h"
#include "ripple_gpu_uapi.h"

class RippleFramebuffer;
class RippleSurfaceClient;

// A GPU buffer that several GPU connections hold (BUFFER_SHARE, BUFFER_OPEN; docs/kext-uapi.md).
// Only key and holders change after it is made, under the accelerator's shares lock.
struct RippleShare {
    RippleShare *next;
    uint64_t key;                       // 0 once a newer buffer has taken the key over
    uint32_t handle;
    uint32_t uid;                       // only connections of this user may open it
    uint32_t holders;                   // connections that hold it
    IOBufferMemoryDescriptor *mem;      // its backing, released by the last holder
    uint64_t size;
    struct ripple_virgl_buffer_params params;
};

class RippleAccelerator : public IOAccelerator
{
    OSDeclareDefaultStructors(RippleAccelerator)

    RippleFramebuffer *fFB;
    VirtioGPUDevice   *fDev;
    struct ripple_gpu_info fInfo;
    bool               fGL;          // GL bundle published (RippleGLBundle / ripple_gl)
    bool               fQE;          // surface clients for WindowServer (ripple_qe, M5)
    bool               fQEDebug;     // ripple_qe=2: log every surface call
    // Lock order in the kext (issue 455): a thread that holds one of these takes only locks
    // further down the list, never one above it.
    //   1. RippleGPUClient::fLock       one GPU connection's calls
    //   2. RippleSurfaceClient::fLock   one surface's state; never two surfaces' at once
    //   3. fKernelContextLock           the kernel's own context: made at first use, and held
    //                                   through each copy in it (lockKernelContext)
    //   4. RippleFramebuffer's work loop gate and fCursorImageLock
    //   5. VirtioGPUDevice::fCmdLock, fCursorLock (they call nothing above them)
    // fSurfacesLock and fSharesLock guard their lists and nothing else. Nothing is called
    // while one of them is held, not even a release that may be the last one: callers copy
    // what they need (copySurfaces, retainSurface) and let go of the lock first. 0.6.3
    // took fSurfacesLock both above and below a surface's fLock, and WindowServer, locking a
    // new surface, deadlocked with a program that was closing its GPU connection.
    IOLock            *fSurfacesLock;
    IOLock            *fKernelContextLock;
    uint32_t           fKernelContext;   // made at first use (kernelContext())
    OSArray           *fSurfaces;    // RippleSurfaceClients, for lookups by surface id
    RippleSurfaceClient *retainSurface(uint32_t id);    // retained, or 0
    OSArray           *copySurfaces();  // a copy of fSurfaces (each retained by it), or 0
    IOLock            *fSharesLock;
    RippleShare       *fShares;
    uint32_t           fShareCount;

public:
    VirtioGPUDevice *device() const { return fDev; }
    const struct ripple_gpu_info &info() const { return fInfo; }
    RippleFramebuffer *framebuffer() const { return fFB; }
    bool qeDebug() const { return fQEDebug; }
    // A context on the host for copies the kernel makes on its own account (none of a
    // program's contexts is involved: a screen capture); 0 if it could not be made. Returns
    // with fKernelContextLock held, whatever it returns: the caller does its whole copy
    // (attach, blit, read back, detach) and then calls unlockKernelContext. Two copies at
    // once shared the context: one detached the screen's buffer while the other's blit still
    // named it, and the host refused that context for good (every later screenshot black).
    uint32_t lockKernelContext();
    void unlockKernelContext();
    // Waits until no copy in the kernel's context is under way. A buffer that is going
    // away calls it after leaving the display and before it is destroyed.
    void waitKernelCopies();
    void addSurface(OSObject *s);
    void removeSurface(OSObject *s);
    // Describe surface `id` for task `asker` (backing address only for its owner).
    bool describeSurface(uint32_t id, task_t asker, struct ripple_gpu_surface_info *out);
    // A GPU client's finished frame for surface `id` (RippleSurfaceClient::presentFrame): true
    // if it went on the screen. And a buffer or context of a GPU client going away: no surface
    // may keep using it.
    bool presentSurfaceFrame(uint32_t id, uint32_t handle, uint32_t context, uint32_t format,
                             uint32_t width, uint32_t height, bool topFirst,
                             const uint32_t *rect = 0);
    void forgetSurfaceFrames(uint32_t handle, uint32_t context);
    // A compositor's buffer that surface `id` keeps filled with its frames, or fills once
    // (RippleSurfaceClient::setTexture); false if there is no such surface.
    bool setSurfaceTexture(uint32_t id, uint32_t handle, uint32_t format, uint32_t width,
                           uint32_t height, bool once, bool *filled);

    // Buffers shared between connections. addShare: a new share with one holder (a share
    // already under `key` loses it); 0 when there are too many. openShare: one more holder of
    // the share under `key` made by `uid`, or 0. releaseShare: one holder fewer; true when that
    // was the last, and the share is freed (the caller destroys the buffer).
    RippleShare *addShare(uint64_t key, uint32_t handle, uint32_t uid, IOBufferMemoryDescriptor *mem,
                          uint64_t size, const struct ripple_virgl_buffer_params &params);
    void rekeyShare(RippleShare *s, uint64_t key);
    RippleShare *openShare(uint64_t key, uint32_t uid);
    bool releaseShare(RippleShare *s);

    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                   OSDictionary *properties, IOUserClient **handler);
    virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                   IOUserClient **handler);
};

#endif
