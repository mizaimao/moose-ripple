/*
 * VirtioGPUDevice: QEMU's virtio-gpu (PCI 1af4:1050) over the modern virtio 1.0 PCI transport.
 * Owns the virtqueues and sends commands; no IOKit service of its own. The framebuffer (and,
 * from M3, the accelerator) use it. Commands are synchronous and polled for now.
 */
#ifndef RIPPLE_VIRTIO_GPU_DEVICE_H
#define RIPPLE_VIRTIO_GPU_DEVICE_H

#include <libkern/c++/OSObject.h>
#include <libkern/OSAtomic.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include "virtqueue.h"

class VirtioGPUDevice : public OSObject
{
    OSDeclareDefaultStructors(VirtioGPUDevice)

public:
    enum { kMaxScanouts = 16 };
    struct Rect { uint32_t x, y, width, height; };
    struct DisplayInfo { Rect r; uint32_t enabled; };

    static VirtioGPUDevice *withPCIDevice(IOPCIDevice *pci);

    uint32_t features() const { return fFeatures; }
    uint32_t numScanouts() const { return fNumScanouts; }
    uint32_t numCapsets() const { return fNumCapsets; }
    bool hasVirgl() const { return fVirgl; }

    // Capability sets (virgl: id 1 and 2). getCapset fills up to `size` bytes, returns the length.
    bool getCapsetInfo(uint32_t index, uint32_t *id, uint32_t *maxVersion, uint32_t *maxSize);
    uint32_t getCapset(uint32_t id, uint32_t version, void *buf, uint32_t size);

    // Slowest control command since the last call (for diagnostics), in microseconds.
    void ringWaitStats(uint32_t *slotWaits, uint64_t *slotWaitUs, uint32_t *releaseWaits,
                       uint64_t *releaseWaitUs);
    void takeSlowest(uint32_t *us, uint32_t *type, uint32_t *over100ms);
    // Completion counts: interrupts taken, commands completed from the interrupt, by polling.
    void interruptStats(uint32_t *ints, uint32_t *byInt, uint32_t *byPoll) const
        { *ints = fIntCount; *byInt = fIntDone; *byPoll = fPollDone; }

    void reset();                  // device reset: drops all host resources

    // Control queue commands. Each returns true on an OK response.
    bool getDisplayInfo(DisplayInfo *out, unsigned count);
    bool resourceCreate2D(uint32_t id, uint32_t format, uint32_t width, uint32_t height);
    bool resourceUnref(uint32_t id);
    bool attachBacking(uint32_t id, IOMemoryDescriptor *md, IOByteCount length, bool queued = false);
    bool detachBacking(uint32_t id);
    bool setScanout(uint32_t scanout, uint32_t id, const Rect &r);
    bool transferToHost2D(uint32_t id, const Rect &r, uint64_t offset);
    bool resourceFlush(uint32_t id, const Rect &r);
    bool resourceFlushAsync(uint32_t id, const Rect &r);   // queued, not waited for

    // Device-wide ids (resources are shared by the framebuffer and 3D clients).
    uint32_t allocResourceId() { return (uint32_t)OSIncrementAtomic(&fNextResource) + 1; }
    uint32_t allocContextId()  { return (uint32_t)OSIncrementAtomic(&fNextContext) + 1; }

    // 3D (virgl). Submits and transfers return once QEMU has processed them (decoded and
    // queued on the host GPU; transfers copied); *fence gets a number, in queue order, that
    // signalled() passes once the host GPU has finished it. sync() makes that happen: an
    // empty fenced submit whose reply QEMU holds until the GPU has done everything before it
    // (performance stage, 2026-11-11: fencing every submit made each flush wait for the GPU).
    bool ctxCreate(uint32_t ctx, const char *name);
    bool ctxDestroy(uint32_t ctx);
    // queued (here, in resourceCreate3D and in attachBacking): put in the queue and not waited
    // for, unless the boot flag ripple_create=0 is given. The queue keeps the order, so a later
    // command finds the resource; a refusal by the host shows in the kernel log only.
    bool ctxAttachResource(uint32_t ctx, uint32_t id, bool queued = false);
    bool ctxDetachResource(uint32_t ctx, uint32_t id);
    bool resourceCreate3D(uint32_t id, uint32_t target, uint32_t format, uint32_t bind,
                          uint32_t width, uint32_t height, uint32_t depth, uint32_t arraySize,
                          uint32_t lastLevel, uint32_t nrSamples, uint32_t flags,
                          bool queued = false);
    bool submit3D(uint32_t ctx, uint64_t pa, uint32_t size, uint64_t *fence);
    // The same without waiting for the host to run the commands: queued, and `*busy` stays 1
    // until the host has taken them (the memory at `pa` must not change before that; wait
    // with waitRelease()). Commands still run in queue order.
    bool submit3DAsync(uint32_t ctx, uint64_t pa, uint32_t size, uint64_t *fence,
                       volatile UInt32 *busy);
    bool waitRelease(volatile UInt32 *busy);     // false: gave up after 5 s, still busy
    void abandonRelease(volatile UInt32 *busy);  // the flag's memory is going away
    // Clients queue their submits and frame copies instead of waiting for the host to run
    // each one. The boot flag ripple_async=0 switches that off (kext README).
    bool asyncSubmits() const { return fAsync; }
    bool transfer3D(bool toHost, uint32_t ctx, uint32_t id, uint32_t level, const uint32_t box[6],
                    uint32_t stride, uint32_t layerStride, uint64_t offset, uint64_t *fence);
    bool sync(uint32_t ctx);              // ctx 0: the context of the last submit
    bool syncAsync(uint32_t ctx, uint64_t *fence = 0);  // the same, without waiting for the reply
    bool waitSignalled(uint64_t fence, uint32_t timeoutMs, uint32_t ctx);  // a syncAsync fence
    uint64_t signalled() const { return (uint64_t)fSignalled; }

    // Cursor queue: no response; the request buffer is reclaimed later.
    bool updateCursor(uint32_t scanout, uint32_t id, int32_t x, int32_t y,
                      uint32_t hotX, uint32_t hotY);
    bool moveCursor(uint32_t scanout, uint32_t id, int32_t x, int32_t y);

protected:
    virtual bool init(IOPCIDevice *pci);
    virtual void free();

private:
    enum { kNumBars = 6, kCtrlQueueSize = 64, kCursorSlots = 16,
           kSlots = 16, kSlotReq = 4096, kSlotResp = 4096,   // in-flight control commands
           kRingWaitUs = 500,     // first notify interval while waiting for ring room
           kRingWaitMaxUs = 8000 }; // it doubles up to this (KI-22: fewer exits while QEMU is busy)

    struct Queue {
        ripple_vq                 vq;
        IOBufferMemoryDescriptor *mem;
        volatile uint16_t        *notify;
        uint16_t                  index;
    };
    // Tell the device about new buffers in q, unless it has said it doesn't need to be told.
    void kick(Queue &q);

    IOPCIDevice *fPCI;
    IOMemoryMap *fBarMap[kNumBars];
    volatile uint8_t *fCommon, *fNotify, *fISR, *fDevCfg;
    uint32_t fNotifyMult;
    uint32_t fFeatures, fNumScanouts, fNumCapsets;
    bool     fVirgl;                      // VIRTIO_GPU_F_VIRGL negotiated
    volatile SInt32 fNextResource, fNextContext;
    volatile SInt64 fNextFence;           // last number handed out (under fCmdLock)
    volatile SInt64 fSignalled;           // every number up to this one is done on the GPU
    volatile UInt32 fLastCtx;             // context of the last submit (for sync(0))
    uint64_t fSlowestAbs;               // slowest command (absolute time) and its type
    uint32_t fSlowestType, fOver100ms, fAsyncFailed;
    uint32_t fSlotWaits, fReleaseWaits;    // ring waits since load (ringWaitStats)
    uint64_t fSlotWaitAbs, fReleaseWaitAbs;
    bool     fAsync;
    bool     fQueueCreates;
    void    *fKickCall;                  // thread_call_t; 0: queued commands kick inline
    volatile UInt32 fKickPending;
    static void kickAction(void *self, void *);
    Queue fQueue[2];               // 0 control, 1 cursor

    IOLock *fCmdLock, *fCursorLock;        // fCmdLock: control ring and slots
    IOBufferMemoryDescriptor *fSlotMem;    // kSlots x (request | response)
    uint64_t fSlotPA;
    // async: nobody waits for the reply; the drain frees the slot, passes `fence` if set and
    // clears `*release` (the sender's "my buffer is still with the device" flag).
    struct Slot { bool busy; bool done; bool lost; bool async; uint64_t fence;
                  volatile UInt32 *release; } fSlot[kSlots];
    int8_t   fHeadSlot[kCtrlQueueSize];   // descriptor chain head -> slot

    // Interrupts: a filter on the PCI interrupt reads the ISR; completions are drained on our
    // own work loop (not the framebuffer's, whose timer waits for commands). Waiters also
    // poll, so a missing interrupt only costs latency.
    IOWorkLoop                    *fWorkLoop;
    IOFilterInterruptEventSource  *fIntSrc;
    bool                           fIntEnabled;
    uint32_t                       fIntCount, fIntDone, fPollDone;
    IOBufferMemoryDescriptor *fCursorBuf;  // kCursorSlots cursor requests
    uint64_t fCursorBufPA;
    unsigned fCursorNext;

    bool mapCapabilities();
    bool setupQueue(unsigned index);
    bool negotiate();
    uint8_t status();
    void setStatus(uint8_t s);
    bool queue(const void *req, uint32_t reqLen);   // sent, not waited for
    bool simple(const void *req, uint32_t reqLen,
                uint64_t extraPA = 0, uint32_t extraLen = 0, uint64_t *fence = 0);
    // fence: give the request the next fence number as it is queued (queue order = number order)
    uint32_t command(const void *req, uint32_t reqLen, void *resp, uint32_t respLen,
                     uint64_t extraPA, uint32_t extraLen, uint64_t *fence = 0,
                     unsigned async = kWait, volatile UInt32 *release = 0);
    enum { kWait = 0,          // wait for the reply
           kAsyncFence = 1,    // queue and return; its reply passes its fence (syncAsync)
           kAsync = 2,         // queue and return; the reply only frees what it used
           kWaitFence = 3 };   // wait for a fenced command's reply, prodding the host (sync)
    void prodLocked(uint32_t ctx);
    bool cursorCommand(const void *req, uint32_t len);
    void drainControlLocked(bool fromInterrupt);
    bool setupInterrupts();
    static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *src);
    static void interruptAction(OSObject *owner, IOInterruptEventSource *src, int count);
};

#endif
