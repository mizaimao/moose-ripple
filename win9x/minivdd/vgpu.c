/*
 * moose-ripple mini-VDD: the virtio-gpu side (step 3 of docs/win9x/plan.md).
 *
 * 32-bit flat C inside the VxD: no C run-time, no Windows headers. What it needs from VMM comes
 * through small assembly helpers in ripplevd.asm.
 *
 * It finds the card on the PCI bus, brings up the virtio transport (virtio 1.0 over PCI, two
 * queues, answers polled) and gives user-mode drivers what they need to draw with the host's
 * GPU: contexts, buffers (a host GPU object with guest memory behind it), command submission
 * and transfers (rvd.h, docs/win9x/vxd-interface.md). It keeps track of who made what, and
 * removes a program's contexts and buffers when the program closes the device or ends.
 */

/* Everything stays in the VxD's locked code and data: the trap and the interrupt path run at
   any time. (An initialised object lands in data_seg; nothing here is left uninitialised.) */
#pragma code_seg("_LTEXT", "LCODE")
#pragma data_seg("_LDATA", "LCODE")
#pragma const_seg("_LDATA", "LCODE")
#pragma bss_seg("_LDATA", "LCODE")

#include "rvd.h"

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned long  u32;

/* ---- Ring 0 basics: port I/O and QEMU's debug port ------------------------------------------- */
static u32 inl(u16 port)
{
    u32 v;
    __asm {
        mov dx, port
        in  eax, dx
        mov v, eax
    }
    return v;
}

static void outl(u16 port, u32 v)
{
    __asm {
        mov dx, port
        mov eax, v
        out dx, eax
    }
}

static void dbg_putc(char c)
{
    __asm {
        mov al, c
        out 0E9h, al
    }
}

/* Frame marks for pacing measurements (issue 353): one byte per event on port 0EAh, which the
   host timestamps. They exist only when the host has a second debug console there (QEMU:
   -device isa-debugcon,iobase=0xea,chardev=...; it reads back as 0E9h), so an ordinary guest
   pays nothing. 'F': a program's flip or present arrived. 'U': a display update is sent to
   the host (RESOURCE_FLUSH). 'D': the host answered it. */
#define MARK_PORT 0EAh
static int marks = -1;

static void mark(char c)
{
    if (marks < 0) {
        u8 v;
        __asm {
            in al, MARK_PORT
            mov v, al
        }
        marks = v == 0xE9;
    }
    if (marks)
        __asm {
            mov al, c
            out MARK_PORT, al
        }
}

static void dbg(const char *s)
{
    while (*s)
        dbg_putc(*s++);
}

static void dbg_hex(u32 v)
{
    int i;
    for (i = 28; i >= 0; i -= 4)
        dbg_putc("0123456789abcdef"[(v >> i) & 15]);
}

/* ---- PCI configuration space, mechanism 1 ---------------------------------------------------- */
/* The address and the data port are two steps: interrupts off in between, so that a handler
   reaching configuration space meanwhile can't move the address. */
static u32 pci_read32(u32 bdf, u32 reg)
{
    u32 v;

    __asm pushfd
    __asm cli
    outl(0xCF8, 0x80000000UL | (bdf << 8) | (reg & 0xFC));
    v = inl(0xCFC);
    __asm popfd
    return v;
}

static u8 pci_read8(u32 bdf, u32 reg)
{
    return (u8)(pci_read32(bdf, reg) >> ((reg & 3) * 8));
}

static void pci_write32(u32 bdf, u32 reg, u32 v)
{
    __asm pushfd
    __asm cli
    outl(0xCF8, 0x80000000UL | (bdf << 8) | (reg & 0xFC));
    outl(0xCFC, v);
    __asm popfd
}

/* ---- virtio over PCI (virtio 1.0, 4.1.4): vendor capabilities name the structures ---------- */
#define VIRTIO_PCI_CAP_COMMON  1
#define VIRTIO_PCI_CAP_NOTIFY  2
#define VIRTIO_PCI_CAP_ISR     3
#define VIRTIO_PCI_CAP_DEVICE  4
#define VIRTIO_PCI_CAP_PCI_CFG 5

struct vgpu {
    u32 bdf;                    /* bus, device, function: 0 when no card was found */
    u32 bar[6];
    struct { u32 bar, offset, length; } cap[5];
    u32 notify_multiplier;
};

static struct vgpu gpu = { 0 };

/* ---- From ripplevd.asm ---------------------------------------------------------------------- */
extern void *__cdecl vmm_map_phys(u32 phys, u32 bytes);
extern void *__cdecl vmm_alloc_contig(u32 pages, u32 *phys);
extern void *__cdecl vmm_alloc_pages(u32 pages, u32 *handle);
extern void  __cdecl vmm_free_pages(u32 handle);
extern void *__cdecl vmm_alloc_pageable(u32 pages);
extern int   __cdecl vmm_page_table(void *addr, u32 pages, u32 *entries);
extern u32   __cdecl vmm_time_ms(void);
extern u32   __cdecl vmm_mutex_create(void);
extern void  __cdecl vmm_mutex_enter(u32 mutex);
extern void  __cdecl vmm_mutex_leave(u32 mutex);
extern u32   __cdecl vmm_mutex_owner(u32 mutex);
extern u32   __cdecl vmm_queue_refresh(u32 delay_ms);
extern int   __cdecl vmm_rearm_dac(u32 vm);

/* ---- The virtio structures in the card's memory (virtio 1.0, 4.1.4.3) ------------------------ */
/* common configuration, offsets */
#define CC_DEVICE_FEATURE_SELECT 0x00
#define CC_DEVICE_FEATURE        0x04
#define CC_DRIVER_FEATURE_SELECT 0x08
#define CC_DRIVER_FEATURE        0x0C
#define CC_NUM_QUEUES            0x12
#define CC_DEVICE_STATUS         0x14
#define CC_QUEUE_SELECT          0x16
#define CC_QUEUE_SIZE            0x18
#define CC_QUEUE_ENABLE          0x1C
#define CC_QUEUE_NOTIFY_OFF      0x1E
#define CC_QUEUE_DESC            0x20
#define CC_QUEUE_DRIVER          0x28
#define CC_QUEUE_DEVICE          0x30

#define STATUS_ACKNOWLEDGE 1
#define STATUS_DRIVER      2
#define STATUS_DRIVER_OK   4
#define STATUS_FEATURES_OK 8

#define VIRTIO_F_VERSION_1_HI   1UL             /* feature bit 32 */
#define VIRTIO_GPU_F_VIRGL      1UL             /* feature bit 0: the host renders 3D (virgl) */

/* The card's virtio structures are reached in one of two ways. Normally through their memory
   range (BAR), mapped: the structure pointers below are addresses. When the firmware put that
   range above 4 GB, out of reach of a 32-bit Windows (QEMU does with a large host memory range,
   as UTM sets up), through the PCI configuration access capability (virtio 1.0, 4.1.4.7): a
   window in the card's configuration space that reads or writes one register of the range at
   a time. The structure pointers are then their offsets in the range, tagged with WIN_TAG so
   that none is 0. Slower, but only a few registers are touched per request. */
#define WIN_TAG 0x80000000UL
static u32 win_cap = 0;                         /* the capability's offset in configuration
                                                   space, when the window is in use */
static u32 win_ptr = 0;                         /* where the card has that capability (0: none) */

static void win_set(u32 off, u32 len)
{
    pci_write32(gpu.bdf, win_cap + 8, off & ~WIN_TAG);  /* offset in the range */
    pci_write32(gpu.bdf, win_cap + 12, len);            /* 1, 2 or 4 bytes */
}

static u32 reg_read(void *p, u32 o, u32 len)
{
    u8 *a = (u8 *)p + o;
    u32 v;

    if (!win_cap)
        return len == 1 ? *(volatile u8 *)a : len == 2 ? *(volatile u16 *)a : *(volatile u32 *)a;
    win_set((u32)a, len);
    v = pci_read32(gpu.bdf, win_cap + 16);              /* the read happens here */
    return len == 4 ? v : v & ((1UL << (len * 8)) - 1);
}

static void reg_write(void *p, u32 o, u32 len, u32 v)
{
    u8 *a = (u8 *)p + o;

    if (!win_cap) {
        if (len == 1)
            *(volatile u8 *)a = (u8)v;
        else if (len == 2)
            *(volatile u16 *)a = (u16)v;
        else
            *(volatile u32 *)a = v;
        return;
    }
    win_set((u32)a, len);
    pci_write32(gpu.bdf, win_cap + 16, v);              /* and the write here */
}

#define rd8(p, o)      ((u8)reg_read((p), (o), 1))
#define rd16(p, o)     ((u16)reg_read((p), (o), 2))
#define rd32(p, o)     reg_read((p), (o), 4)
#define wr8(p, o, v)   reg_write((p), (o), 1, (u32)(v))
#define wr16(p, o, v)  reg_write((p), (o), 2, (u32)(v))
#define wr32(p, o, v)  reg_write((p), (o), 4, (u32)(v))

/* ---- A virtqueue (virtio 1.0, 2.4): one page each for the three parts ---------------------- */
#define QUEUE_SIZE 64

struct vq_desc { u32 addr_lo, addr_hi, len; u16 flags, next; };
#define VQ_DESC_NEXT  1
#define VQ_DESC_WRITE 2                         /* the device writes this buffer */

struct vq_avail { u16 flags, idx, ring[QUEUE_SIZE]; };
#define VQ_AVAIL_NO_INTERRUPT 1
struct vq_used_elem { u32 id, len; };
struct vq_used  { u16 flags, idx; struct vq_used_elem ring[QUEUE_SIZE]; };

struct vq {
    u32 phys;
    struct vq_desc  *desc;
    struct vq_avail *avail;
    volatile struct vq_used *used;
    u8 *notify;                     /* the queue's notify register (see reg_write) */
    u16 index, last_used, size;
};

/* ---- virtio-gpu (virtio 1.1, 5.7) -------------------------------------------------------------- */
struct gpu_ctrl_hdr { u32 type, flags, fence_lo, fence_hi, ctx_id, padding; };
#define GPU_CMD_GET_DISPLAY_INFO        0x0100
#define GPU_CMD_RESOURCE_CREATE_2D      0x0101
#define GPU_CMD_RESOURCE_UNREF          0x0102
#define GPU_CMD_SET_SCANOUT             0x0103
#define GPU_CMD_RESOURCE_FLUSH          0x0104
#define GPU_CMD_TRANSFER_TO_HOST_2D     0x0105
#define GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106
#define GPU_CMD_GET_CAPSET_INFO         0x0108
#define GPU_CMD_GET_CAPSET              0x0109
#define GPU_CMD_CTX_CREATE              0x0200
#define GPU_CMD_CTX_DESTROY             0x0201
#define GPU_CMD_CTX_ATTACH_RESOURCE     0x0202
#define GPU_CMD_CTX_DETACH_RESOURCE     0x0203
#define GPU_CMD_RESOURCE_CREATE_3D      0x0204
#define GPU_CMD_TRANSFER_TO_HOST_3D     0x0205
#define GPU_CMD_TRANSFER_FROM_HOST_3D   0x0206
#define GPU_CMD_SUBMIT_3D               0x0207
#define GPU_RESP_OK_NODATA              0x1100
#define GPU_RESP_OK_DISPLAY_INFO        0x1101
#define GPU_RESP_OK_CAPSET_INFO         0x1102
#define GPU_RESP_OK_CAPSET              0x1103
#define GPU_RESP_ERR_INVALID_RESOURCE   0x1203
struct gpu_display_one { u32 x, y, width, height, enabled, flags; };
struct gpu_create_2d { struct gpu_ctrl_hdr hdr; u32 id, format, w, h; };
struct gpu_rect { u32 x, y, w, h; };
struct gpu_set_scanout { struct gpu_ctrl_hdr hdr; struct gpu_rect rect; u32 scanout, id; };
struct gpu_flush { struct gpu_ctrl_hdr hdr; struct gpu_rect rect; u32 id, padding; };
struct gpu_upload_2d { struct gpu_ctrl_hdr hdr; struct gpu_rect rect; u32 off_lo, off_hi, id, pad; };
/* One u32 after the header, then padding: UNREF, CTX_ATTACH/DETACH_RESOURCE, GET_CAPSET_INFO */
struct gpu_one_id { struct gpu_ctrl_hdr hdr; u32 id, padding; };
struct gpu_ctx_create { struct gpu_ctrl_hdr hdr; u32 name_len, context_init; char name[64]; };
struct gpu_resource_create_3d {
    struct gpu_ctrl_hdr hdr;
    u32 id, target, format, bind, width, height, depth, array_size, last_level, nr_samples,
        flags, padding;
};
struct gpu_attach_backing { struct gpu_ctrl_hdr hdr; u32 id, entries; };
struct gpu_mem_entry { u32 addr_lo, addr_hi, length, padding; };
struct gpu_submit { struct gpu_ctrl_hdr hdr; u32 size, padding; };
struct gpu_transfer_3d {
    struct gpu_ctrl_hdr hdr;
    u32 x, y, z, w, h, d;
    u32 offset_lo, offset_hi, id, level, stride, layer_stride;
};
struct gpu_get_capset { struct gpu_ctrl_hdr hdr; u32 id, version; };
struct gpu_capset_info { struct gpu_ctrl_hdr hdr; u32 id, max_version, max_size, padding; };

/* Head 0 always belongs to the regular request. Additional pairs carry independent
   fenced submissions and at most one desktop upload. */
#define FENCE_SLOTS (QUEUE_SIZE / 2 - 1)
#define SUBMIT_HEAD (QUEUE_SIZE - 2)            /* the last pair: RVD_SUBMIT's own (the fences' slot there stays unused) */
union fence_request_data {
    struct gpu_ctrl_hdr hdr;
    struct gpu_submit submit;
    struct gpu_upload_2d upload;
    struct gpu_flush flush;
};
struct fence_slot { union fence_request_data cmd; struct gpu_ctrl_hdr reply; };
static struct fence_slot *fences;
static u32 fences_phys, fences_busy, async_failed;
static u32 regular_done, regular_bytes, last_isr_read;
/* Requests that go out together (late_work): each in a fence slot's descriptor pair that is
   free, with memory of its own, told to the host by one notification and waited for once. */
#define TRAIN_BYTES 8192UL                      /* (a request that names 500 pieces of a buffer's memory) */
static u8  *train_buf;
static u32  train_phys, train_mask, train_on, train_failed;
/* Active until retirement, even after the used head was consumed by another command. */
static struct {
    u32 head, fence, slot, serial, generation, owner, start;
    int result, expired;
} upload;
static u32 cpu_generation, async_uploads, async_shown, upload_test_owner, upload_test_start;
static int upload_test_held, upload_disabled;
static u32 unref_pending, unref_fence;
static void finish_late_unref(void);

static void *common = 0, *isr = 0, *devcfg = 0, *notify_base = 0;
static struct vq ctrlq = { 0 }, cursorq = { 0 };
/* Memory the device reads and writes, physically contiguous, allocated once: one buffer for
   requests (a command submission is the largest) and one for answers. */
#define REQ_PAGES   128
#define RESP_PAGES  4
#define REQ_BYTES   (REQ_PAGES * 4096UL)
#define RESP_BYTES  (RESP_PAGES * 4096UL)
static u8  *req_buf = 0, *resp_buf = 0;
static u32  req_phys = 0, resp_phys = 0;
/* RVD_SUBMIT's commands go out from a buffer and a descriptor pair of their own and the caller
   is not kept until the host has done them: the program builds its next commands while the host
   draws these. One submission is out at a time. Everything else that goes to the device waits
   for it first (command(), the next RVD_SUBMIT), so the order of requests is what it was. The
   reply's header lies in the page after the commands. */
static u8  *sub_buf = 0;
static u32  sub_phys = 0, submit_flying = 0, submit_failed = 0;
#define SUB_REPLY   REQ_BYTES
static u32  features = 0;
/* A request that got no answer in time is still the device's: its late answer must not be taken
   for the next request's, and the request buffer must not be written until it comes. Until
   then the interface refuses work (ERROR_TIMEOUT) and keeps what it can't undo yet (zombies,
   below); device_ready() notices the answer and puts things right. */
static u32  stalled = 0;
#define DEFAULT_TIMEOUT_MS 10000
static u32  timeout_ms = DEFAULT_TIMEOUT_MS;    /* RVD_SET_TIMEOUT changes it, for tests */
static u32  timeout_owner = 0;                  /* ...from this process, until it ends */
static u32  info_incomplete = 0;                /* read_host_info() was cut short by a stall */
static struct rvd_info info = { 0 };

/* Who owns what. A context belongs to the process that made it (DeviceIoControl's
   device handle value is the same in every process, so it can't tell them apart); a buffer belongs to
   a context. Context IDs are 1 to MAX_CONTEXTS-1; a buffer's handle (its virgl resource ID) is
   its index in the table plus one. */
#define MAX_CONTEXTS     64
#define MAX_BUFFERS      4096
#define MAX_BUFFER_PAGES 8192                   /* 32 MB behind one buffer */
/* A buffer or context let go while the device was stalled, or whose making timed out: the
   host may still have it (and may still write into the buffer's memory). Its ID and memory
   stay taken until device_ready() has the host forget it. */
#define ZOMBIE           0xFFFFFFFFUL
struct buffer {
    u32 context, mem_handle, pages; u8 *mem;    /* context: 0 free, or ZOMBIE */
    u32 width, height, scanout;
    u32 dying;                                  /* released while a submission was out (late_work) */
    u32 unborn;                                 /* made while one was out: the host has not heard of it */
    struct rvd_buffer_create make;              /* ...and what to tell it */
};
static u32 ctx_owner[MAX_CONTEXTS] = { 0 };
static u32 fence_done[MAX_CONTEXTS];            /* newest renderer fence the host answered, by context */
static u32 last_fence;                          /* the one render_fence made last */
static u32 win_attached[MAX_CONTEXTS];       /* the desktop image a context may copy into (RVD_PRESENT_WINDOW) */
static struct buffer *buffers = 0;
static u32 *page_table = 0;                     /* scratch: one entry per page of a new buffer */
static u32 next_buffer = 0;
static u32 lock = 0;
static u32 gpu_page = 0;                        /* currently requested application image */
static u32 presenter = 0;                       /* process whose final handle returns the display to GDI */
static u32 pending_gpu = 0;                     /* latest GPU image awaiting a display update */
static u32 last_gpu_update = 0;
/* How often a program's image goes to the screen. The update is a request the guest waits
   for, and what it costs is the host's business: a host that shows the picture in a window
   answers in about 0.2 ms, one that reads every picture back (QEMU's egl-headless behind a VNC
   console) took 1 to 6 ms in 3DMark03's game tests and 40 to 100 ms with the GPU behind. Where
   the answer comes at once the image goes on the program's flip, at most every GPU_FAST_MS:
   twice in a 60 Hz refresh, so each refresh finds a new picture while the program draws that
   fast (one update per 17 ms gave 58 a second: on a 59.74 Hz screen the same picture twice,
   about twice a second). Where it does not, every update takes that time from the program and
   the period stays DISPLAY_PERIOD_MS. gpu_cost is the answer time's running mean in 1/256 ms.
   The update is queued and its answer collected later (publish_gpu): one is out at a time, and
   a flip that comes meanwhile leaves its image pending until the answer is in, so a host that
   is slow to show pictures still sets the pace. gpu_cost is then measured from the request to
   the answer found. (The first queued form, 1 December, lost on the reference host: the guest
   stood inside the host at its next notification while QEMU's main thread was busy. With
   ioeventfd on the card a notification no longer waits for that thread.) */
#define GPU_FAST_MS 8
static u32 flush_start;                         /* an update is out since then (flush_flying) */
static u32 display_serial, gpu_flips, gpu_updates, timer_updates;
static u32 cpu_owner, last_cpu_sample, cpu_flips, cpu_samples, cpu_uploads;
#define DISPLAY_PERIOD_MS 17
static u32 gpu_period = DISPLAY_PERIOD_MS, gpu_cost = 256;
#define DOS13_PERIOD_MS 14
static u32 visible = 0;                         /* last SET_SCANOUT acknowledged */
/* GDI can access the display at interrupt time. Allocate fixed system pages only
   when the first oversized desktop is selected and keep their address for the DIB
   selector's lifetime. The physical VGA aperture remains the source for DOS. */
#define WIDE_BYTES 0x01000000UL
static u8 *wide_pixels;
static int wide_mode;
static u32 takeover = 0;                        /* virtio has taken the display from VGA */
static u32 refresh_pending = 0;
static u32 dos_active;                          /* foreground DOS VM */
static int dos_reported;
u32 vgpu_dac_vm;                                /* VM observed by the mini-VDD DAC callbacks */
static u32 dos_palette[256];                    /* set bit 24 when the RGB value is known */
static u32 dac_rgb, dac_known;
static volatile u32 dac_generation;
static u8 dac_index, dac_component, dac_writing;
static struct {
    u32 vm, generation;
    u8 window_stream, prefix[2];
} dac_resume;
static int is_vga_mode13(void);
static u32 dac_return_vm, dac_return_token, dac_return_time;
static u32 dac_focus_serial;
static u32 display_w, display_h, display_bpp, vram_bytes, display_offset;
static int display_heap;                        /* display_offset counts from the DirectDraw heap's
                                                   start, not the card's memory (RVD_DESKTOP_HEAP) */
static u32 palette[256];
/* The gamma ramp the display driver was given (GDI's SetDeviceGammaRamp, DirectDraw's gamma
   control), 8 bits a value: red, green, blue. gamma_next collects a new one entry by entry
   (vgpu_display_gamma); gamma is the one in force, gamma_on says it is not the identity, and
   gamma_serial counts its changes for the OpenGL driver (RVD_GAMMA). QEMU puts no lookup table
   on a true-colour picture, so the ramp is applied here, where the desktop's pixels are copied
   (mirror_row), and by the OpenGL driver where it presents a picture from the GPU. */
static u8 gamma[3][256], gamma_next[3][256];
static u32 gamma_on, gamma_serial;
static u8 *vram;
/* The DirectDraw heap (RVD_HEAP): made at the first call, kept until Windows ends. */
static struct rvd_heap heap = { 0 };

int vgpu_has_virgl(void)
{
    return (features & VIRTIO_GPU_F_VIRGL) != 0;
}

static void copy(void *dst, const void *src, u32 n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    if ((((u32)d | (u32)s | n) & 3) == 0) {
        u32 *d4 = (u32 *)d;
        const u32 *s4 = (const u32 *)s;
        for (n >>= 2; n; n--)
            *d4++ = *s4++;
        return;
    }
    while (n--)
        *d++ = *s++;
}

static void zero(void *dst, u32 n)
{
    u8 *d = (u8 *)dst;
    while (n--)
        *d++ = 0;
}

static int setup_queue(struct vq *q, u16 index)
{
    u32 phys;
    u8 *mem;

    wr16(common, CC_QUEUE_SELECT, index);
    q->size = rd16(common, CC_QUEUE_SIZE);      /* the device's largest; ours is the smaller */
    if (q->size > QUEUE_SIZE)
        q->size = QUEUE_SIZE;
    if (q->size < 2) {
        dbg("rvd: queue "); dbg_hex(index); dbg(" has no room\r\n");
        return 0;
    }
    mem = (u8 *)q->desc;
    if (mem) {
        phys = q->phys;
        zero(mem, 3 * 4096);
    } else
        mem = (u8 *)vmm_alloc_contig(3, &phys);
    if (!mem) {
        dbg("rvd: no memory for queue "); dbg_hex(index); dbg("\r\n");
        return 0;
    }
    q->index = index;
    q->phys = phys;
    q->last_used = 0;
    q->desc  = (struct vq_desc *)mem;
    q->avail = (struct vq_avail *)(mem + 4096);
    q->used  = (volatile struct vq_used *)(mem + 8192);
    q->avail->flags = VQ_AVAIL_NO_INTERRUPT;    /* answers are polled for now */
    wr16(common, CC_QUEUE_SIZE, q->size);
    wr32(common, CC_QUEUE_DESC, phys);          wr32(common, CC_QUEUE_DESC + 4, 0);
    wr32(common, CC_QUEUE_DRIVER, phys + 4096); wr32(common, CC_QUEUE_DRIVER + 4, 0);
    wr32(common, CC_QUEUE_DEVICE, phys + 8192); wr32(common, CC_QUEUE_DEVICE + 4, 0);
    q->notify = (u8 *)notify_base + rd16(common, CC_QUEUE_NOTIFY_OFF) * gpu.notify_multiplier;
    wr16(common, CC_QUEUE_ENABLE, 1);
    return 1;
}

/* Put a request in the queue; the host is told by kick(), which may follow more than one. */
static void enqueue_quiet(u16 head, u32 req_pa, u32 req_len, u32 resp_pa, u32 resp_len)
{
    struct vq *q = &ctrlq;
    struct vq_desc *d = &q->desc[head];
    d[0].addr_lo = req_pa;  d[0].addr_hi = 0; d[0].len = req_len;
    d[0].flags = VQ_DESC_NEXT; d[0].next = (u16)(head + 1);
    d[1].addr_lo = resp_pa; d[1].addr_hi = 0; d[1].len = resp_len;
    d[1].flags = VQ_DESC_WRITE; d[1].next = 0;
    q->avail->ring[q->avail->idx % q->size] = head;
    q->avail->idx++;
}

/* The processor's time-stamp counter, low half (a cycle count that runs on while the guest
   stands inside the host, unlike Windows' own clock). */
static u32 tsc_lo(void)
{
    u32 v;
    __asm {
        _emit 0Fh
        _emit 31h
        mov v, eax
    }
    return v;
}

/* Queued display updates (flush_gpu) need a notification that returns at once while QEMU's
   main thread is busy, as ioeventfd=on on the card gives. Without it a notification stands
   inside the host until QEMU is done, and Windows 98 loses the ticks of that time (the guest
   clock ran at 0.41 to 0.46 of the host's in 3DMark03's game tests 2 to 4 on the reference
   host). The guest cannot ask for ioeventfd, so it watches: a notification that takes a
   millisecond or more of counter cycles while an update is out is one that stood; after a
   few within seconds of each other (one alone may be the host taking the processor away),
   updates are waited for again until the next start. tsc_per_ms is measured against
   Windows' clock at the desktop (vgpu_desktop_tick), before any of that can happen. */
static u32 tsc_per_ms, tsc_cal_tsc, tsc_cal_ms, tsc_cal_on;
extern u32 clock_skip_cycles, clock_skips;      /* ripplevd.asm, RippleVD_ClockHook */
static u32 slow_kicks, last_slow_ms, flush_waited;
static u32 flush_flying;
#define SLOW_KICKS 3

static void kick(void)
{
    u32 t;
    if (!flush_flying || flush_waited || !tsc_per_ms) {
        wr16(ctrlq.notify, 0, ctrlq.index);
        return;
    }
    t = tsc_lo();
    wr16(ctrlq.notify, 0, ctrlq.index);
    if (tsc_lo() - t < tsc_per_ms)
        return;
    t = vmm_time_ms();
    slow_kicks = t - last_slow_ms < 5000 ? slow_kicks + 1 : 1;
    last_slow_ms = t;
    if (slow_kicks >= SLOW_KICKS) {
        flush_waited = 1;
        dbg("rvd: notifications stand while the host works (no ioeventfd?): "
            "display updates are waited for\r\n");
    }
}

static void tsc_calibrate(void)
{
    static u32 skips_said, skips_when;
    u32 now = vmm_time_ms(), t = tsc_lo();
    if (tsc_per_ms) {
        if (clock_skips != skips_said && now - skips_when >= 30000) {
            skips_said = clock_skips;
            skips_when = now;
            dbg("rvd: clock calls answered without the timer chip "); dbg_hex(skips_said);
            dbg("\r\n");
        }
        return;
    }
    if (!tsc_cal_on || now - tsc_cal_ms > 900) {  /* (the low half wraps after about a second) */
        tsc_cal_on = 1;
        tsc_cal_ms = now;
        tsc_cal_tsc = t;
    } else if (now - tsc_cal_ms >= 250) {
        tsc_per_ms = (t - tsc_cal_tsc) / (now - tsc_cal_ms);
        dbg("rvd: counter cycles a millisecond "); dbg_hex(tsc_per_ms); dbg("\r\n");
        clock_skip_cycles = tsc_per_ms / 8;      /* RippleVD_ClockHook: an eighth of a ms */
    }
}

static void enqueue_pair(u16 head, u32 req_pa, u32 req_len, u32 resp_pa, u32 resp_len)
{
    enqueue_quiet(head, req_pa, req_len, resp_pa, resp_len);
    kick();
}

/* Fenced work may complete after the flush queued behind it. Only the head ID identifies a
   response, including a late response to a timed-out regular request. */
static void drain_control(void)
{
    struct vq *q = &ctrlq;
    if (q->used->idx == q->last_used)
        return;
    while (q->used->idx != q->last_used) {
        volatile struct vq_used_elem *e = &q->used->ring[q->last_used % q->size];
        u32 id = e->id;
        if (!id) {
            regular_bytes = e->len;
            regular_done = 1;
        } else if (id == SUBMIT_HEAD && submit_flying) {
            const struct gpu_ctrl_hdr *r = (const struct gpu_ctrl_hdr *)(sub_buf + SUB_REPLY);
            if (e->len != sizeof(*r) || r->type != GPU_RESP_OK_NODATA) {
                dbg("rvd: a submission was answered "); dbg_hex(r->type); dbg("\r\n");
                submit_failed = 1;
            }
            submit_flying = 0;
        } else if (!(id & 1) && id + 1 < q->size && id < QUEUE_SIZE) {
            u32 slot = id / 2 - 1;
            if (train_mask & (1UL << slot)) {
                const struct gpu_ctrl_hdr *r = (const struct gpu_ctrl_hdr *)
                    (train_buf + (slot + 1) * TRAIN_BYTES - sizeof(*r));
                if (e->len != sizeof(*r) || r->type != GPU_RESP_OK_NODATA) {
                    dbg("rvd: request "); dbg_hex(*(u32 *)(train_buf + slot * TRAIN_BYTES));
                    dbg(" answered "); dbg_hex(r->type); dbg("\r\n");
                    train_failed = 1;
                }
                train_mask &= ~(1UL << slot);
                fences_busy &= ~(1UL << slot);
            } else if (fences_busy & (1UL << slot)) {
                struct fence_slot *s = &fences[slot];
                int ok = e->len == sizeof(s->reply) && s->reply.type == GPU_RESP_OK_NODATA &&
                         (s->reply.flags & 1) && s->reply.fence_lo == s->cmd.hdr.fence_lo &&
                         !s->reply.fence_hi;
                if (s->cmd.hdr.type == GPU_CMD_RESOURCE_FLUSH) {    /* publish_gpu's, no fence */
                    if (e->len != sizeof(s->reply) || s->reply.type != GPU_RESP_OK_NODATA) {
                        dbg("rvd: a display update was answered "); dbg_hex(s->reply.type);
                        dbg("\r\n");
                    }
                    if (flush_flying) {
                        gpu_cost = gpu_cost - gpu_cost / 8 + (vmm_time_ms() - flush_start) * 32;
                        if (gpu_cost < 96)
                            gpu_period = GPU_FAST_MS;
                        else if (gpu_cost > 176)
                            gpu_period = DISPLAY_PERIOD_MS;
                    }
                    flush_flying = 0;
                    mark('D');
                } else if (id == upload.head && !upload.result) {
                    upload.result = ok && s->cmd.hdr.type == GPU_CMD_TRANSFER_TO_HOST_2D &&
                                    s->reply.fence_lo == upload.fence ? 1 : -1;
                } else if (!ok) {
                    if (!async_failed)
                        dbg("rvd: queued render fence failed, switching to waited fences\r\n");
                    async_failed = 1;
                }
                /* Answered, well or badly: nobody may wait for it any longer. */
                if (s->cmd.hdr.type == GPU_CMD_SUBMIT_3D && s->cmd.hdr.ctx_id < MAX_CONTEXTS &&
                    (long)(s->cmd.hdr.fence_lo - fence_done[s->cmd.hdr.ctx_id]) > 0)
                    fence_done[s->cmd.hdr.ctx_id] = s->cmd.hdr.fence_lo;
                fences_busy &= ~(1UL << slot);
            }
        }
        q->last_used++;
    }
    /* The card's interrupt state is read to take back whatever it has latched; its line is
       switched off (quiet_interrupt), so nothing waits for that, and every read is a trip out
       of the guest that stands until QEMU's main thread is free: after each answer it was a
       quarter of the samples in 3DMark03's second CPU test on the reference host. A few times
       a second is enough. Never while a submission is out (the read would stand until the host
       has done it, and the caller may only be asking whether a fence is back). */
    if (!submit_flying) {
        u32 now = vmm_time_ms();
        if (now - last_isr_read >= 250) {
            last_isr_read = now;
            (void)rd8(isr, 0);
        }
    }
}

/* Before anything else goes to the device: the submission that is out has to be answered. */
static void late_work(void);

static int wait_submit(void)
{
    u32 start = vmm_time_ms(), spins = 0;
    while (submit_flying) {
        drain_control();
        if (submit_flying && (++spins & 0xFFF) == 0 && vmm_time_ms() - start > timeout_ms) {
            dbg("rvd: no answer yet to a submission: nothing goes to the device until it comes\r\n");
            stalled = 1;
            return 0;
        }
    }
    return 1;
}

/* The requests of a train that are out: the host is told, then all are waited for. */
static int train_flush(void)
{
    u32 start = vmm_time_ms(), spins = 0;
    if (!train_mask)
        return 1;
    kick();
    while (train_mask) {
        drain_control();
        if (train_mask && (++spins & 0xFFF) == 0 && vmm_time_ms() - start > timeout_ms) {
            dbg("rvd: no answer yet to buffer requests: nothing goes to the device until it comes\r\n");
            stalled = 1;
            return 0;
        }
    }
    return 1;
}

/* While a train is made up (train_on): the request in req_buf goes into a free slot instead
   of out, and counts as answered "ok"; what the host really said is read when the train comes
   back (drain_control), and a refusal is only logged. 0 when the request has to go the usual
   way (no slot even after sending what is out, or too long). */
static int train_add(u32 req_len)
{
    u32 slot, slots = FENCE_SLOTS - 1, pass;      /* (not SUBMIT_HEAD's pair) */
    struct gpu_ctrl_hdr *r;

    if (!train_buf || ctrlq.size != QUEUE_SIZE || req_len > TRAIN_BYTES - sizeof(*r))
        return 0;
    for (pass = 0; pass < 2; pass++) {
        for (slot = slots; slot-- > 0; )          /* from the top: fences take theirs from below */
            if (!(fences_busy & (1UL << slot))) {
                u8 *m = train_buf + slot * TRAIN_BYTES;
                r = (struct gpu_ctrl_hdr *)(m + TRAIN_BYTES - sizeof(*r));
                copy(m, req_buf, (req_len + 3) & ~3UL);
                zero(r, sizeof(*r));
                fences_busy |= 1UL << slot;
                train_mask |= 1UL << slot;
                enqueue_quiet((u16)((slot + 1) * 2), train_phys + slot * TRAIN_BYTES, req_len,
                              train_phys + (slot + 1) * TRAIN_BYTES - sizeof(*r), sizeof(*r));
                ((struct gpu_ctrl_hdr *)resp_buf)->type = GPU_RESP_OK_NODATA;
                return 1;
            }
        if (!train_flush())
            return 0;
        drain_control();
    }
    return 0;
}

/* The main request remains synchronous. Its dedicated descriptors and pages can be reused
   only once its own used-ring entry has arrived, even if a queued fence completes first. */
static u32 command(u32 req_len, u32 resp_len)
{
    struct vq *q = &ctrlq;
    u32 start, spins = 0;
    if (stalled || !wait_submit())
        return 0;
    if (train_on && resp_len == sizeof(struct gpu_ctrl_hdr) && train_add(req_len))
        return resp_len;
    if (train_mask && !train_flush())           /* (one too long for a slot: after the others) */
        return 0;
    regular_done = 0;
    enqueue_pair(0, req_phys, req_len, resp_phys, resp_len);

    start = vmm_time_ms();
    while (!regular_done) {
        if (q->used->idx != q->last_used && timeout_ms != RVD_TIMEOUT_AT_ONCE) {
            drain_control();
            if (regular_done)
                break;
        }
        if (timeout_ms == RVD_TIMEOUT_AT_ONCE ||
            ((++spins & 0xFFF) == 0 && vmm_time_ms() - start > timeout_ms)) {
            dbg("rvd: no answer yet to request "); dbg_hex(*(u32 *)req_buf);
            dbg(": nothing goes to the device until it comes\r\n");
            stalled = 1;
            return 0;
        }
    }
    return regular_bytes;
}

/* Start a request in req_buf: `bytes` zeroed, type and context set. Never while stalled: the
   request that is still out lives there (every caller checks `stalled` first, or runs only
   after device_ready() said yes and no request since has timed out). */
static void *request(u32 type, u32 ctx, u32 bytes)
{
    struct gpu_ctrl_hdr *h = (struct gpu_ctrl_hdr *)req_buf;
    zero(req_buf, bytes);
    h->type = type;
    h->ctx_id = ctx;
    return req_buf;
}

/* Send a request whose answer is just "ok". */
static int simple(u32 req_len)
{
    struct gpu_ctrl_hdr *resp = (struct gpu_ctrl_hdr *)resp_buf;
    u32 type = *(u32 *)req_buf;

    if (!command(req_len, sizeof(*resp)))
        return 0;
    if (resp->type != GPU_RESP_OK_NODATA) {
        dbg("rvd: request "); dbg_hex(type); dbg(" answered "); dbg_hex(resp->type); dbg("\r\n");
        return 0;
    }
    return 1;
}

static int one_id(u32 type, u32 ctx, u32 id)
{
    struct gpu_one_id *r;

    if (stalled)
        return 0;
    r = (struct gpu_one_id *)request(type, ctx, sizeof(*r));
    r->id = id;
    return simple(sizeof(*r));
}

/* virtio 1.0, 3.1.1: reset, announce ourselves, agree on features, set up the queues, go. */
static int map_transport(void)
{
    u32 bar_phys, bar_len, hi, i, raw;
    u8 *bar;

    i = gpu.cap[VIRTIO_PCI_CAP_COMMON].bar;
    for (bar_len = 0, hi = 1; hi <= 4; hi++) {       /* all four are in one memory range here */
        u32 end;
        if (gpu.cap[hi].bar != i)
            return 0;
        end = gpu.cap[hi].offset + gpu.cap[hi].length;
        if (end > bar_len)
            bar_len = end;
    }
    if (i > 5)
        return 0;
    raw = pci_read32(gpu.bdf, 0x10 + i * 4);
    bar_phys = raw & 0xFFFFFFF0UL;
    /* A 64-bit range with an upper half, or none assigned: mapping the lower half would hit
       ordinary memory (address 0 is the real-mode interrupt table). The window instead. */
    if ((raw & 1) || !bar_phys ||
        ((raw & 6) == 4 && (i == 5 || pci_read32(gpu.bdf, 0x14 + i * 4) != 0))) {
        if (!win_ptr) {
            dbg("rvd: the card's registers are out of reach\r\n");
            return 0;
        }
        win_cap = win_ptr;
        pci_write32(gpu.bdf, win_cap + 4, i);           /* which range; the rest is read-only */
        bar = (u8 *)WIN_TAG;
        dbg("rvd: the card's registers through its configuration window\r\n");
    } else {
        bar = (u8 *)vmm_map_phys(bar_phys, bar_len);
        if (!bar)
            return 0;
    }
    common      = bar + gpu.cap[VIRTIO_PCI_CAP_COMMON].offset;
    notify_base = bar + gpu.cap[VIRTIO_PCI_CAP_NOTIFY].offset;
    isr         = bar + gpu.cap[VIRTIO_PCI_CAP_ISR].offset;
    devcfg      = bar + gpu.cap[VIRTIO_PCI_CAP_DEVICE].offset;
    return 1;
}

static int start_transport(void)
{
    u32 i, hi, handle;
    wr8(common, CC_DEVICE_STATUS, 0);
    for (i = 0; i < 100000 && rd8(common, CC_DEVICE_STATUS) != 0; i++)
        ;
    if (rd8(common, CC_DEVICE_STATUS) != 0)
        return 0;
    fences_busy = regular_done = async_failed = flush_flying = 0;
    train_mask = train_on = train_failed = 0;
    submit_flying = submit_failed = 0;
    wr8(common, CC_DEVICE_STATUS, STATUS_ACKNOWLEDGE);
    wr8(common, CC_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER);
    wr32(common, CC_DEVICE_FEATURE_SELECT, 0);
    features = rd32(common, CC_DEVICE_FEATURE);
    wr32(common, CC_DEVICE_FEATURE_SELECT, 1);
    hi = rd32(common, CC_DEVICE_FEATURE);
    if (!(hi & VIRTIO_F_VERSION_1_HI)) {
        dbg("rvd: the card is not a virtio 1.0 device\r\n");
        wr8(common, CC_DEVICE_STATUS, 0);
        common = 0;                     /* nothing may use the card now */
        return 0;
    }
    features &= VIRTIO_GPU_F_VIRGL;
    wr32(common, CC_DRIVER_FEATURE_SELECT, 0);
    wr32(common, CC_DRIVER_FEATURE, features);
    wr32(common, CC_DRIVER_FEATURE_SELECT, 1);
    wr32(common, CC_DRIVER_FEATURE, VIRTIO_F_VERSION_1_HI);
    wr8(common, CC_DEVICE_STATUS, STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK);
    if (!(rd8(common, CC_DEVICE_STATUS) & STATUS_FEATURES_OK)) {
        dbg("rvd: the card refused our features\r\n");
        wr8(common, CC_DEVICE_STATUS, 0);
        common = 0;
        return 0;
    }
    if (!req_buf)
        req_buf = (u8 *)vmm_alloc_contig(REQ_PAGES, &req_phys);
    if (!train_buf)                             /* without it each request is waited for, as before */
        train_buf = (u8 *)vmm_alloc_contig((FENCE_SLOTS * TRAIN_BYTES + 4095) >> 12, &train_phys);
    if (!sub_buf)                               /* without it submissions are waited for, as before */
        sub_buf = (u8 *)vmm_alloc_contig(REQ_PAGES + 1, &sub_phys);
    if (!resp_buf)
        resp_buf = (u8 *)vmm_alloc_contig(RESP_PAGES, &resp_phys);
    if (!buffers)
        buffers = (struct buffer *)vmm_alloc_pages((MAX_BUFFERS * sizeof(struct buffer) + 4095) >> 12, &handle);
    if (!page_table)
        page_table = (u32 *)vmm_alloc_pages((MAX_BUFFER_PAGES * 4 + 4095) >> 12, &handle);
    if (!req_buf || !resp_buf || !buffers || !page_table)
        dbg("rvd: no memory for the buffers\r\n");
    if (!req_buf || !resp_buf || !buffers || !page_table ||
        !setup_queue(&ctrlq, 0) || !setup_queue(&cursorq, 1)) {
        wr8(common, CC_DEVICE_STATUS, 0);
        common = 0;
        return 0;
    }
    wr8(common, CC_DEVICE_STATUS,
        STATUS_ACKNOWLEDGE | STATUS_DRIVER | STATUS_FEATURES_OK | STATUS_DRIVER_OK);
    (void)rd8(isr, 0);
    dbg("rvd: virtio-gpu ready, 3D "); dbg(vgpu_has_virgl() ? "yes" : "no");
    dbg(", scanouts "); dbg_hex(rd32(devcfg, 8));
    dbg(", capability sets "); dbg_hex(rd32(devcfg, 12)); dbg("\r\n");
    return 1;
}

/* What the host offers: its display size and its capability sets. */
static void read_host_info(void)
{
    struct gpu_ctrl_hdr *resp = (struct gpu_ctrl_hdr *)resp_buf;
    struct gpu_display_one *d = (struct gpu_display_one *)(resp + 1);
    struct gpu_capset_info *ci = (struct gpu_capset_info *)resp_buf;
    u32 i, n, sets;

    info.version = RVD_INTERFACE_VERSION;
    info.virgl = vgpu_has_virgl();
    info.max_submit = REQ_BYTES - sizeof(struct gpu_submit);
    info.max_buffer = MAX_BUFFER_PAGES * 4096UL;

    info_incomplete = 1;
    request(GPU_CMD_GET_DISPLAY_INFO, 0, sizeof(*resp));
    n = command(sizeof(*resp), sizeof(*resp) + 16 * sizeof(*d));
    if (n && resp->type == GPU_RESP_OK_DISPLAY_INFO) {
        info.display_w = d->width;
        info.display_h = d->height;
    }
    dbg("rvd: host display "); dbg_hex(info.display_w); dbg(" x "); dbg_hex(info.display_h); dbg("\r\n");

    sets = rd32(devcfg, 12);
    info.num_caps = 0;
    /* After a time-out the request buffer is the host's until its answer comes; device_ready()
       reads the rest then. */
    for (i = 0; i < sets && info.num_caps < RVD_MAX_CAPS && !stalled; i++) {
        struct gpu_one_id *r = (struct gpu_one_id *)request(GPU_CMD_GET_CAPSET_INFO, 0, sizeof(*r));
        r->id = i;
        if (!command(sizeof(*r), sizeof(*ci)) || ci->hdr.type != GPU_RESP_OK_CAPSET_INFO)
            continue;
        info.caps_ids[info.num_caps] = ci->id;
        info.caps_versions[info.num_caps] = ci->max_version;
        info.caps_sizes[info.num_caps] = ci->max_size;
        info.num_caps++;
        dbg("rvd: capability set "); dbg_hex(ci->id); dbg(", version "); dbg_hex(ci->max_version);
        dbg(", bytes "); dbg_hex(ci->max_size); dbg("\r\n");
    }
    info_incomplete = stalled;
}

/* Called once from MiniVDD_Dynamic_Init. Returns 0 if there is no virtio-gpu card (the mini-VDD
   still loads: QEMU's standard VGA has the same mode-setting ports and no virtio). */
/* This driver polls and never takes the card's interrupt, and nobody else answers it either: an
   interrupt the card raises outside a request (a configuration change, say) would hold the line
   until the next request, and on a line shared with another device that device's handler would
   run again and again. So the card is told not to raise it at all (PCI command register,
   interrupt disable). Checked again at every new context, in case Windows' PCI code rewrote the
   register after start-up. The status half of the register is written as zeroes, which clears
   nothing. */
static void quiet_interrupt(void)
{
    u32 cmd = pci_read32(gpu.bdf, 0x04);

    if (cmd & 0x400UL)
        return;
    pci_write32(gpu.bdf, 0x04, (cmd & 0xFFFFUL) | 0x400UL);
    dbg("rvd: the card's interrupt switched off\r\n");
}

int __cdecl vgpu_init(void)
{
    u32 bdf, id, ptr, i;
    static int started = 0;

    if (started)
        return 1;
    for (bdf = 0; bdf < 0x100; bdf++) {
        id = pci_read32(bdf, 0x00);
        if (id == 0x10501AF4UL)
            break;
    }
    if (bdf == 0x100) {
        dbg("rvd: no virtio-gpu card\r\n");
        return 0;
    }
    gpu.bdf = bdf;
    quiet_interrupt();
    for (i = 0; i < 6; i++)
        gpu.bar[i] = pci_read32(bdf, 0x10 + i * 4) & 0xFFFFFFF0UL;
    dbg("rvd: virtio-gpu at device "); dbg_hex(bdf);
    dbg(", interrupt line "); dbg_hex(pci_read8(bdf, 0x3C)); dbg("\r\n");

    if (!(pci_read32(bdf, 0x04) & 0x00100000UL))    /* status: capabilities list */
        return 0;
    for (ptr = pci_read8(bdf, 0x34) & 0xFC; ptr; ptr = pci_read8(bdf, ptr + 1) & 0xFC) {
        u32 type;
        if (pci_read8(bdf, ptr) != 0x09)            /* vendor-specific */
            continue;
        type = pci_read8(bdf, ptr + 3);
        if (type == VIRTIO_PCI_CAP_PCI_CFG) {
            win_ptr = ptr;                          /* the window (see reg_read) */
            continue;
        }
        if (type < 1 || type > 4)
            continue;
        gpu.cap[type].bar    = pci_read8(bdf, ptr + 4);
        gpu.cap[type].offset = pci_read32(bdf, ptr + 8);
        gpu.cap[type].length = pci_read32(bdf, ptr + 12);
        if (type == VIRTIO_PCI_CAP_NOTIFY)
            gpu.notify_multiplier = pci_read32(bdf, ptr + 16);
    }
    if (!gpu.cap[VIRTIO_PCI_CAP_COMMON].length || !map_transport() || !start_transport())
        return 0;
    started = 1;
    read_host_info();
    return 1;
}

/* ---- Contexts and buffers --------------------------------------------------------------------- */
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_GEN_FAILURE       31
#define ERROR_NOT_SUPPORTED     50
#define ERROR_NOT_READY         21              /* RVD_PRESENT_WINDOW: show this frame with GDI */
#define ERROR_INVALID_PARAMETER 87
#define ERROR_NO_MORE_ITEMS     259
#define ERROR_TIMEOUT           1460            /* the device is stalled (see `stalled`) */

/* What a failed request tells the caller. */
static u32 failure(void)
{
    return stalled ? ERROR_TIMEOUT : ERROR_GEN_FAILURE;
}

static int valid_context(u32 ctx)
{
    return ctx > 0 && ctx < MAX_CONTEXTS && ctx_owner[ctx] != 0 && ctx_owner[ctx] != ZOMBIE;
}

static struct buffer *find_buffer(u32 handle)
{
    if (handle == 0 || handle > MAX_BUFFERS || buffers[handle - 1].context == 0 ||
        buffers[handle - 1].context == ZOMBIE)
        return 0;
    return &buffers[handle - 1];
}

static int queue_refresh(u32 delay)
{
    if (!refresh_pending) {
        refresh_pending = 1;
        if (!vmm_queue_refresh(delay))
            refresh_pending = 0;
    }
    return refresh_pending != 0;
}

/* A resource's backing list contains one entry per physically contiguous run of pages. */
static int attach_backing(u32 id, u8 *mem, u32 pages)
{
    struct gpu_attach_backing *ab;
    struct gpu_mem_entry *e;
    u32 i, n;

    if (!vmm_page_table(mem, pages, page_table))
        return 0;
    ab = (struct gpu_attach_backing *)request(GPU_CMD_RESOURCE_ATTACH_BACKING, 0, sizeof(*ab));
    ab->id = id;
    e = (struct gpu_mem_entry *)(ab + 1);
    for (i = 0, n = 0; i < pages; i++) {
        u32 phys = page_table[i] & 0xFFFFF000UL;
        if (n && e[n - 1].addr_lo + e[n - 1].length == phys) {
            e[n - 1].length += 4096;
        } else {
            e[n].addr_lo = phys; e[n].addr_hi = 0; e[n].length = 4096; e[n].padding = 0;
            n++;
        }
    }
    ab->entries = n;
    return simple(sizeof(*ab) + n * sizeof(*e));
}

static int desktop_refresh(int paced);

static void end_cpu_flips(void)
{
    if (cpu_flips >= 10) {
        dbg("rvd: CPU flips "); dbg_hex(cpu_flips); dbg(", mirror samples "); dbg_hex(cpu_samples);
        dbg(", uploads "); dbg_hex(cpu_uploads); dbg(", bytes/upload "); dbg_hex(display_w * display_h * 4);
        dbg(", async submitted "); dbg_hex(async_uploads);
        dbg(", async displayed "); dbg_hex(async_shown); dbg("\r\n");
    }
    if (cpu_owner)
        cpu_generation++;
    async_uploads = async_shown = 0;
    cpu_owner = cpu_flips = cpu_samples = cpu_uploads = 0;
}

static void drop_gpu_page(void)
{
    if (gpu_flips >= 10) {
        dbg("rvd: GPU flips "); dbg_hex(gpu_flips); dbg(", display updates ");
        dbg_hex(gpu_updates); dbg(", from timer "); dbg_hex(timer_updates); dbg("\r\n");
    }
    gpu_flips = gpu_updates = timer_updates = gpu_page = pending_gpu = 0;
}

/* The host forgets the buffer; then its memory is free again. While the device is stalled the
   buffer becomes a zombie instead, its memory kept: the request still out may write into it. */
/* Making or releasing a buffer while a submission is out would have to wait for it: the host
   learns of a buffer, and forgets it, by requests of their own, and those go after the
   submission. Mesa releases the buffers of a batch and asks for new ones right after sending it
   (3DMark03's second CPU test: five of each a frame; 6.9 and 2.1 of 41 ms standing in those two
   calls on the host with the slower processor), so the guest stood still for as long as the host
   worked on the batch. Instead such a buffer is only marked: a new one has its memory and its
   handle at once (unborn) and the host is told later; a released one (dying) keeps both until
   the host has been told. late_work() does the telling: at the start of the next call that
   finds the submission answered, before a request that needs the host to know (a transfer, a
   present), and in the next RVD_SUBMIT once it has waited for the one before, so the host knows
   every buffer before commands that name it. Never from inside command(): a request is being
   put together in the one request buffer by then. A failure to make a buffer on the host is
   therefore reported late, in the log only. */
#define LATE_MAX 512
static u16 late[LATE_MAX];
static u32 nlate, late_busy;

/* A released buffer's memory is kept for the next buffer of its size. Windows 98 takes long
   to hand out fixed, zeroed pages and to take them back: Mesa asks for about five new buffers
   of a megabyte a frame in 3DMark03's second CPU test and releases as many, and a tenth of
   that frame on the reference host went by inside _PageAllocate and _PageFree (65 of 600
   stack samples). Up to SPARE_PAGES of memory wait in at most SPARE_MAX pieces, none larger
   than SPARE_ONE; a piece is zeroed again when it is taken, as new pages are. All of it goes
   back to Windows when the last context ends. */
#define SPARE_MAX   24
#define SPARE_ONE   2048UL                      /* pages: 8 MB */
#define SPARE_PAGES 4096UL                      /* 16 MB */
static struct { u32 handle, pages; u8 *mem; } spare[SPARE_MAX];
static u32 spare_total;

/* *pages: asked for, and what the piece has (a spare piece may be up to twice as large: Mesa's
   upload buffers are not all of one size). */
static u8 *pages_get(u32 *pages, u32 *handle)
{
    u32 i, best = SPARE_MAX;
    for (i = 0; i < SPARE_MAX; i++)
        if (spare[i].mem && spare[i].pages >= *pages && spare[i].pages <= *pages * 2 &&
            (best == SPARE_MAX || spare[i].pages < spare[best].pages))
            best = i;
    if (best < SPARE_MAX) {
        u8 *mem = spare[best].mem;
        u32 *w = (u32 *)mem, n = spare[best].pages << 10;
        *handle = spare[best].handle;
        *pages = spare[best].pages;
        spare[best].mem = 0;
        spare_total -= spare[best].pages;
        while (n--)
            *w++ = 0;
        return mem;
    }
    return (u8 *)vmm_alloc_pages(*pages, handle);
}

static void pages_put(u32 handle, u8 *mem, u32 pages)
{
    u32 i;
    if (mem && pages <= SPARE_ONE && spare_total + pages <= SPARE_PAGES)
        for (i = 0; i < SPARE_MAX; i++)
            if (!spare[i].mem) {
                spare[i].handle = handle;
                spare[i].pages = pages;
                spare[i].mem = mem;
                spare_total += pages;
                return;
            }
    vmm_free_pages(handle);
}

static void pages_drop(void)
{
    u32 i;
    for (i = 0; i < SPARE_MAX; i++)
        if (spare[i].mem) {
            vmm_free_pages(spare[i].handle);
            spare[i].mem = 0;
        }
    spare_total = 0;
}

/* Every new and every released buffer waits for late_work, also when no submission is out:
   the requests then go as one train with the others of its stretch (three round trips to the
   host for a new buffer and two for a released one otherwise). Not without the train's
   memory, and not when requests are not waited for at all (a test's setting). */
static int late_always(void)
{
    return submit_flying || (train_buf && ctrlq.size == QUEUE_SIZE && timeout_ms != RVD_TIMEOUT_AT_ONCE);
}

static void buffer_destroy(struct buffer *b, int detach)
{
    u32 id = (u32)(b - buffers) + 1;

    b->dying = 0;                               /* (late_work must not take it a second time) */
    if (b->unborn) {                            /* the host never heard of it */
        b->unborn = 0;
        pages_put(b->mem_handle, b->mem, b->pages);
        b->context = 0;
        b->mem = 0;
        return;
    }

    if (id == gpu_page || id == visible) {
        drop_gpu_page();
        if (!stalled && display_bpp)
            desktop_refresh(0);
        if (takeover)
            queue_refresh(32);
        if (visible == id)
            visible = 0;                        /* this ID may be reassigned after UNREF */
    }
    if (detach)
        one_id(GPU_CMD_CTX_DETACH_RESOURCE, b->context, id);
    one_id(GPU_CMD_RESOURCE_UNREF, 0, id);
    if (stalled) {
        dbg("rvd: buffer "); dbg_hex(id); dbg(" kept until the device answers again\r\n");
        b->context = ZOMBIE;
        return;
    }
    /* (not taken again before the host has let go of it: a new buffer is made by a later call,
       and late_work waits for its requests before it returns) */
    pages_put(b->mem_handle, b->mem, b->pages);
    b->context = 0;
    b->mem = 0;
}

static int attach_backing(u32 id, u8 *mem, u32 pages);

/* Tell the host of a buffer that has its memory. 0, or the error; the buffer is gone or a
   zombie then. */
static u32 host_make(struct buffer *b, const struct rvd_buffer_create *c)
{
    struct gpu_resource_create_3d *rc;
    u32 id = (u32)(b - buffers) + 1;

    rc = (struct gpu_resource_create_3d *)request(GPU_CMD_RESOURCE_CREATE_3D, c->context, sizeof(*rc));
    rc->id = id;
    rc->target = c->target;         rc->format = c->format;         rc->bind = c->bind;
    rc->width = c->width;           rc->height = c->height;         rc->depth = c->depth;
    rc->array_size = c->array_size; rc->last_level = c->last_level; rc->nr_samples = c->nr_samples;
    rc->flags = c->flags;
    if (!simple(sizeof(*rc))) {
        if (stalled) {                          /* the host may make it yet */
            b->context = ZOMBIE;
            return ERROR_TIMEOUT;
        }
        vmm_free_pages(b->mem_handle);
        b->mem = 0;
        b->context = 0;
        return ERROR_GEN_FAILURE;
    }
    if (!attach_backing(id, b->mem, b->pages) ||
        !one_id(GPU_CMD_CTX_ATTACH_RESOURCE, c->context, id)) {
        b->context = c->context;
        buffer_destroy(b, 0);
        return failure();
    }
    return 0;
}

static void late_work(void)
{
    u32 i, n = nlate;

    if (!n || late_busy || stalled)
        return;
    late_busy = 1;                              /* the requests below come back through command() */
    nlate = 0;
    /* They go out as one train: three requests for a new buffer and two for a released one,
       each waited for alone, were 25 trips to the host and back in a frame of 3DMark03's second
       CPU test, a quarter of that frame on the reference host (stack samples: the guest in the
       notification write and in the register read after each answer). */
    train_on = timeout_ms != RVD_TIMEOUT_AT_ONCE;
    for (i = 0; i < n && !stalled; i++) {
        struct buffer *b = &buffers[late[i] - 1];
        if (!b->context || b->context == ZOMBIE)
            continue;
        if (b->unborn) {
            if (b->dying) {                     /* made and released in the same stretch */
                buffer_destroy(b, 0);
                continue;
            }
            b->unborn = 0;
            if (host_make(b, &b->make)) {
                dbg("rvd: the host did not make buffer "); dbg_hex(late[i]); dbg("\r\n");
                continue;
            }
        }
        if (b->dying)
            buffer_destroy(b, 1);
    }
    train_on = 0;
    train_flush();
    if (train_failed) {
        dbg("rvd: the host refused a request about a buffer (above)\r\n");
        train_failed = 0;
    }
    late_busy = 0;
}

static u32 buffer_create(const struct rvd_buffer_create *c, struct rvd_buffer *out)
{
    struct buffer *b;
    u32 i, id, pages, err;

    if (!valid_context(c->context))
        return ERROR_INVALID_PARAMETER;
    pages = (c->size + 4095) >> 12;
    if (pages == 0)
        pages = 1;
    if (c->size > MAX_BUFFER_PAGES * 4096UL)
        return ERROR_INVALID_PARAMETER;
    for (i = 0; i < MAX_BUFFERS; i++) {
        b = &buffers[(next_buffer + i) % MAX_BUFFERS];
        if (b->context == 0)
            break;
    }
    if (i == MAX_BUFFERS)
        return ERROR_NO_MORE_ITEMS;
    id = (u32)(b - buffers) + 1;

    b->mem = pages_get(&pages, &b->mem_handle);
    if (!b->mem)
        return ERROR_NOT_ENOUGH_MEMORY;
    b->pages = pages;                           /* counted by RVD_GET_STATS, zombie or not */
    b->dying = b->unborn = 0;
    if (submit_flying)
        drain_control();
    if (late_always() && !stalled && !late_busy && nlate < LATE_MAX) {
        b->unborn = 1;                          /* the host is told later (late_work) */
        b->make = *c;
        late[nlate++] = (u16)id;
    } else {
        b->context = c->context;                /* (host_make clears it again on failure) */
        err = host_make(b, c);
        if (err)
            return err;
    }
    b->context = c->context;
    b->width = c->width;
    b->height = c->height;
    b->scanout = (c->bind & (1UL << 18)) && c->target == 2 && c->depth == 1 &&
                 c->array_size == 1 && c->nr_samples <= 1;
    next_buffer = id % MAX_BUFFERS;
    out->handle = id;
    out->size = pages << 12;
    out->address = b->mem;
    return 0;
}

static void context_destroy(u32 ctx)
{
    u32 i, n = 0;

    for (i = 0; i < MAX_BUFFERS; i++) {
        if (buffers[i].context == ctx) {
            buffer_destroy(&buffers[i], 0);
            n++;
        }
    }
    dbg("rvd: context "); dbg_hex(ctx); dbg(" ends, buffers left to remove: "); dbg_hex(n); dbg("\r\n");
    if (!stalled) {
        request(GPU_CMD_CTX_DESTROY, ctx, sizeof(struct gpu_ctrl_hdr));
        simple(sizeof(struct gpu_ctrl_hdr));
    }
    win_attached[ctx] = 0;
    ctx_owner[ctx] = stalled ? ZOMBIE : 0;
    for (i = 1; i < MAX_CONTEXTS; i++)
        if (ctx_owner[i] && ctx_owner[i] != ZOMBIE)
            break;
    if (i == MAX_CONTEXTS)
        pages_drop();                           /* the last context: the spare memory goes back */
}

/* Have the host forget the zombies, now that it answers again; stops if it stalls again. */
static void reap(void)
{
    u32 i, n = 0;

    for (i = 0; i < MAX_BUFFERS && !stalled; i++) {
        struct buffer *b = &buffers[i];
        if (b->context != ZOMBIE)
            continue;
        one_id(GPU_CMD_RESOURCE_UNREF, 0, i + 1);   /* an error answer: it was never made */
        if (stalled)
            break;
        vmm_free_pages(b->mem_handle);
        b->context = 0;
        b->mem = 0;
        n++;
    }
    for (i = 1; i < MAX_CONTEXTS && !stalled; i++) {
        if (ctx_owner[i] != ZOMBIE)
            continue;
        request(GPU_CMD_CTX_DESTROY, i, sizeof(struct gpu_ctrl_hdr));
        simple(sizeof(struct gpu_ctrl_hdr));
        if (stalled)
            break;
        ctx_owner[i] = 0;
        n++;
    }
    dbg("rvd: zombies removed: "); dbg_hex(n); dbg("\r\n");
}

/* Can requests go to the device? After a time-out, only once the late answer has come; the
   zombies go then too. Looks once, without waiting. With the test setting RVD_TIMEOUT_AT_ONCE
   the answer is left alone, so a test sees the stalled state for as long as it wants. */
static int device_ready(void)
{
    if (!stalled)
        return 1;
    if (timeout_ms == RVD_TIMEOUT_AT_ONCE)
        return 0;
    drain_control();
    if (!regular_done || submit_flying)
        return 0;
    if (unref_pending)
        finish_late_unref();
    stalled = 0;
    dbg("rvd: the late answer came, the device is back\r\n");
    reap();
    if (!stalled && info_incomplete)
        read_host_info();
    return !stalled;
}

static u32 count_zombies(void)
{
    u32 i, n = 0;

    for (i = 0; buffers && i < MAX_BUFFERS; i++)
        n += buffers[i].context == ZOMBIE;
    for (i = 1; i < MAX_CONTEXTS; i++)
        n += ctx_owner[i] == ZOMBIE;
    return n;
}

/* One desktop can be on screen while a previous upload pins another. A mode change may
   need a third image until the new scanout is acknowledged. Allocate each backing on use. */
#define DESKTOP_SLOTS 3
struct desktop_image {
    u8 *mem;
    u32 handle, w, h;
    int ready, upload, unsafe;
};
static struct desktop_image desktops[DESKTOP_SLOTS];
static unsigned desktop_slot;
static u32 next_fence;
static int release_desktop(unsigned slot);

static void fence_request(struct gpu_ctrl_hdr *h)
{
    h->flags = 1;                                /* VIRTIO_GPU_FLAG_FENCE */
    h->fence_lo = ++next_fence;
}

static struct fence_slot *new_fence(void)
{
    u32 i, slots = ctrlq.size / 2 - 1;
    drain_control();
    if (ctrlq.size == QUEUE_SIZE)
        slots--;                                 /* SUBMIT_HEAD's pair */
    if (slots && !async_failed && timeout_ms != RVD_TIMEOUT_AT_ONCE) {
        if (!fences)
            fences = (struct fence_slot *)vmm_alloc_contig(
                                 (FENCE_SLOTS * sizeof(*fences) + 4095) >> 12, &fences_phys);
        for (i = 0; fences && i < slots; i++) {
            struct fence_slot *s = &fences[i];
            if (fences_busy & (1UL << i))
                continue;
            zero(s, sizeof(*s));
            fence_request(&s->cmd.hdr);
            fences_busy |= 1UL << i;
            return s;
        }
    }
    return 0;
}

/* A request that is sent while QEMU still works on the one before does not come back from its
   notification until QEMU is done: the guest's processor stands still inside the host, and
   Windows 98 loses the timer ticks of that time (seen in a KVM trace: up to 92 ms per display
   update in a GPU-bound scene, the guest clock at 0.53 to 0.70 of real time). Waiting inside
   the guest for an answer costs the same time and no ticks. So a fence that another request
   follows at once goes into the queue quietly (fence_quiet) and the follower's notification
   tells the host of both; the follower's answer then covers the fence's work too. */
static int fence_quiet;

static void send_fence(struct fence_slot *s, u32 bytes)
{
    u32 i = (u32)(s - fences), pa = fences_phys + i * sizeof(*s);
    enqueue_quiet((u16)((i + 1) * 2), pa, bytes, pa + sizeof(s->cmd), sizeof(s->reply));
    if (!fence_quiet)
        kick();
}

/* The renderer fence pushes out the preceding GL work before the display command. */
static int render_fence_queued(u32 ctx)
{
    struct fence_slot *s = new_fence();
    if (!s)
        return 0;
    s->cmd.hdr.type = GPU_CMD_SUBMIT_3D;
    s->cmd.hdr.ctx_id = ctx;
    last_fence = s->cmd.hdr.fence_lo;
    send_fence(s, sizeof(s->cmd.submit));
    return 1;
}

static int render_fence(u32 ctx)
{
    struct gpu_submit *submit;
    if (render_fence_queued(ctx))
        return 1;
    /* Back-pressure: the normal pair always fits, even with all async descriptors in use. */
    submit = (struct gpu_submit *)request(GPU_CMD_SUBMIT_3D, ctx, sizeof(*submit));
    fence_request(&submit->hdr);
    last_fence = submit->hdr.fence_lo;
    if (!simple(sizeof(*submit)))
        return 0;
    if (ctx < MAX_CONTEXTS)
        fence_done[ctx] = last_fence;
    return 1;
}

static int set_scanout(u32 id, u32 w, u32 h)
{
    struct gpu_set_scanout *s;
    if (visible == id)
        return 1;
    s = (struct gpu_set_scanout *)request(GPU_CMD_SET_SCANOUT, 0, sizeof(*s));
    s->id = id;
    s->rect.w = w;
    s->rect.h = h;
    /* Even if the reply is late, QEMU may already have left VGA. */
    takeover = 1;
    if (!simple(sizeof(*s))) {
        visible = 0;
        return 0;
    }
    visible = id;
    return 1;
}

static int flush_scanout(u32 id, u32 w, u32 h, const struct gpu_rect *damage)
{
    struct gpu_flush *f = (struct gpu_flush *)request(GPU_CMD_RESOURCE_FLUSH, 0, sizeof(*f));
    f->id = id;
    f->rect.w = w;
    f->rect.h = h;
    if (damage)
        f->rect = *damage;
    mark('U');
    if (!simple(sizeof(*f)))
        return 0;
    mark('D');
    return 1;
}

static void release_upload_test(void)
{
    upload_test_owner = 0;
    upload_test_held = 0;
}

/* The used-ring handler never issues a command: it can run inside a head-0 request.
   Flush only in a caller that owns the queue, for the CPU stream that submitted the image. */
static void retire_upload(int show)
{
    struct desktop_image *d;
    u32 id;
    if (upload_test_owner && vmm_time_ms() - upload_test_start >= 60000)
        release_upload_test();
    if (!upload.head || stalled)
        return;
    drain_control();
    if ((!upload.result || upload_test_held) && !upload.expired &&
        vmm_time_ms() - upload.start > timeout_ms) {
        upload.expired = 1;
        dbg("rvd: desktop upload timed out, keeping its backing until completion\r\n");
    }
    if (!upload.result || upload_test_held)
        return;
    d = &desktops[upload.slot];
    id = MAX_BUFFERS + 1 + upload.slot;
    if (upload.result < 0) {
        /* The returned descriptor is ours again but the reply did not prove the host
           finished reading the image. Replace it and require a fenced UNREF to free it. */
        d->unsafe = upload_disabled = 1;
        dbg("rvd: invalid desktop upload fence, using synchronous transfers\r\n");
    } else if (show && !upload.expired && upload.serial == display_serial && upload.generation == cpu_generation &&
               upload.owner == cpu_owner && !gpu_page && !dos_active && display_bpp &&
               desktop_slot == upload.slot && visible == id && flush_scanout(id, d->w, d->h, 0)) {
        if (upload.generation == cpu_generation) {
            async_shown++;
            cpu_uploads++;
            d->upload = 0;
        }
    }
    upload.head = 0;
    if (upload.slot != desktop_slot)
        release_desktop(upload.slot);
}

static int begin_upload(unsigned slot, u32 id, u32 w, u32 h, u32 serial)
{
    struct fence_slot *s;
    if (upload.head || upload_disabled || !queue_refresh(2) || !(s = new_fence()))
        return 0;
    if (display_serial != serial) {
        fences_busy &= ~(1UL << (s - fences));
        return 0;
    }
    s->cmd.upload.hdr.type = GPU_CMD_TRANSFER_TO_HOST_2D;
    s->cmd.upload.rect.w = w; s->cmd.upload.rect.h = h; s->cmd.upload.id = id;
    upload.head = ((u32)(s - fences) + 1) * 2;
    upload.fence = s->cmd.hdr.fence_lo;
    upload.slot = slot;
    upload.serial = serial;
    upload.owner = cpu_owner;
    upload.generation = cpu_generation;
    upload.start = vmm_time_ms();
    upload.result = upload.expired = 0;
    if (upload_test_owner && upload_test_owner == cpu_owner)
        upload_test_held = 1;
    send_fence(s, sizeof(s->cmd.upload));
    async_uploads++;
    return 1;
}

static int fence_ok(u32 bytes, u32 fence)
{
    struct gpu_ctrl_hdr *r = (struct gpu_ctrl_hdr *)resp_buf;
    return bytes == sizeof(*r) && r->type == GPU_RESP_OK_NODATA && (r->flags & 1) &&
           r->fence_lo == fence && !r->fence_hi;
}

/* A quarantined resource's UNREF can itself time out. Inspect head 0's saved reply
   before ordinary device recovery reuses it for zombie cleanup. */
static void finish_late_unref(void)
{
    struct desktop_image *d = &desktops[unref_pending - 1];
    if (fence_ok(regular_bytes, unref_fence)) {
        vmm_free_pages(d->handle);
        zero(d, sizeof(*d));
    }
    unref_pending = 0;
}

static int release_desktop(unsigned slot)
{
    struct desktop_image *d = &desktops[slot];
    struct gpu_ctrl_hdr *r = (struct gpu_ctrl_hdr *)resp_buf;
    if (!d->mem)
        return 1;
    if ((upload.head && upload.slot == slot) || visible == MAX_BUFFERS + 1 + slot)
        return 0;
    if (d->unsafe) {
        struct gpu_one_id *unref;
        if (stalled)
            return 0;
        unref = (struct gpu_one_id *)request(GPU_CMD_RESOURCE_UNREF, 0, sizeof(*unref));
        unref->id = MAX_BUFFERS + 1 + slot;
        fence_request(&unref->hdr);
        unref_fence = unref->hdr.fence_lo;
        if (!fence_ok(command(sizeof(*unref), sizeof(*r)), unref_fence)) {
            if (stalled)
                unref_pending = slot + 1;
            return 0;
        }
    } else {
        /* A failed CREATE may never have reached the renderer. Keep the DMA backing unless
           UNREF succeeds or the host confirms it has no resource by this ID. */
        if (stalled || (!one_id(GPU_CMD_RESOURCE_UNREF, 0, MAX_BUFFERS + 1 + slot) &&
                        (stalled || r->type != GPU_RESP_ERR_INVALID_RESOURCE)))
            return 0;
    }
    vmm_free_pages(d->handle);
    zero(d, sizeof(*d));
    return 1;
}

static int make_desktop(unsigned slot, u32 w, u32 h)
{
    struct desktop_image *d = &desktops[slot];
    u32 id = MAX_BUFFERS + 1 + slot, pages = (w * h * 4 + 4095) >> 12;
    struct gpu_create_2d *r;

    if (upload.head && upload.slot == slot)
        return 0;
    if (d->ready && !d->unsafe && d->w == w && d->h == h)
        return 1;
    if (!pages || pages > MAX_BUFFER_PAGES || visible == id)
        return 0;
    if (!release_desktop(slot))
        return 0;
    d->mem = (u8 *)vmm_alloc_pages(pages, &d->handle);
    if (!d->mem)
        return 0;
    r = (struct gpu_create_2d *)request(GPU_CMD_RESOURCE_CREATE_2D, 0, sizeof(*r));
    r->id = id;
    r->format = 2;                              /* VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM */
    r->w = w; r->h = h;
    if (!simple(sizeof(*r)) || !attach_backing(id, d->mem, pages)) {
        release_desktop(slot);
        return 0;
    }
    d->w = w; d->h = h;
    d->ready = d->upload = 1;
    return 1;
}

static unsigned prepare_desktop(u32 w, u32 h)
{
    unsigned slot;
    if (make_desktop(desktop_slot, w, h))
        return desktop_slot;
    for (slot = 0; slot < DESKTOP_SLOTS && !stalled; slot++)
        if (slot != desktop_slot && make_desktop(slot, w, h))
            return slot;
    return DESKTOP_SLOTS;
}

static int valid_page(u32 w, u32 h, u32 bpp, u32 offset)
{
    u32 row;
    if (!w || !h || w > 4096 || h > 4096 || (w & 7) ||
        (bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32))
        return 0;
    row = w * (bpp / 8);
    if (wide_mode)
        return wide_pixels && !offset && h <= WIDE_BYTES / row;
    return offset <= vram_bytes && offset % row == 0 && h <= (vram_bytes - offset) / row;
}

/* The page the CPU's side of the display is read from: in the card's memory at the start of a
   line, or, with in_heap, anywhere in the DirectDraw heap: a flip chain's back buffer the card's
   8 MB had no room for (two pages of 1280x1024 in 32 bits are 10 MB). The card can't show that
   one, the mirror can. The heap may be paged out; every reader runs where a page fault may
   block (a request's thread, or the refresh event, which waits for a passive moment). */
static int valid_source(u32 w, u32 h, u32 bpp, u32 offset, int in_heap)
{
    if (!in_heap)
        return valid_page(w, h, bpp, offset);
    return valid_page(w, h, bpp, 0) && heap.address && offset < heap.size &&
           h <= (heap.size - offset) / (w * (bpp / 8));
}

static const u8 *page_source(u32 offset, int in_heap)
{
    return (in_heap ? (const u8 *)heap.address : wide_mode ? wide_pixels : vram) + offset;
}

/* One row of VGA pixels into the shadow, compared as it is copied: 1 if it changed, and the
   changed columns widen *lo..*hi. */
/* A pixel (00RRGGBB) through the gamma ramp. */
static u32 ramp_pixel(u32 p)
{
    return ((u32)gamma[0][(p >> 16) & 255] << 16) | ((u32)gamma[1][(p >> 8) & 255] << 8) |
           gamma[2][p & 255];
}

static int mirror_row(u32 *dst, const u8 *src, u32 w, u32 bpp, u32 *lo, u32 *hi)
{
    u32 i, pixel, first = w, last = 0;
    if (gamma_on) {                     /* each pixel as 00RRGGBB, then through the ramp */
        const u16 *s16 = (const u16 *)src;
        const u32 *s32 = (const u32 *)src;
        for (i = 0; i < w; i++) {
            if (bpp == 32) {
                pixel = s32[i];
            } else if (bpp == 16) {
                u32 p = s16[i], r = p >> 11, g = (p >> 5) & 63, b = p & 31;
                pixel = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
            } else if (bpp == 24) {
                pixel = src[0] | ((u32)src[1] << 8) | ((u32)src[2] << 16);
                src += 3;
            } else {
                pixel = palette[*src++];
            }
            pixel = ramp_pixel(pixel);
            if (dst[i] != pixel) {
                dst[i] = pixel;
                if (first == w)
                    first = i;
                last = i;
            }
        }
    } else if (bpp == 32) {
        const u32 *s = (const u32 *)src;
        for (i = 0; i < w; i++)
            if (dst[i] != s[i]) {
                dst[i] = s[i];
                if (first == w)
                    first = i;
                last = i;
            }
    } else if (bpp == 16) {
        const u16 *s = (const u16 *)src;
        for (i = 0; i < w; i++) {
            u32 p = s[i], r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            pixel = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
            if (dst[i] != pixel) {
                dst[i] = pixel;
                if (first == w)
                    first = i;
                last = i;
            }
        }
    } else {
        for (i = 0; i < w; i++) {
            if (bpp == 24) {
                pixel = src[0] | ((u32)src[1] << 8) | ((u32)src[2] << 16);
                src += 3;
            } else
                pixel = palette[*src++];
            if (dst[i] != pixel) {
                dst[i] = pixel;
                if (first == w)
                    first = i;
                last = i;
            }
        }
    }
    if (first == w)
        return 0;
    if (first < *lo)
        *lo = first;
    if (last > *hi)
        *hi = last;
    return 1;
}

/* A quiet desktop is sampled one row in QUIET_ROWS, a different set each time, so every row
   is looked at within QUIET_ROWS refreshes; a difference anywhere makes it a full pass. The
   software pointer, a text caret and a line of text are taller than that and show at once. */
#define QUIET_ROWS 4

/* The DIB engine, DirectDraw locks and the software cursor all write these same VGA bytes.
   Sample them at a desktop event so writes without any later driver call remain visible.
   Compare the shadow as we copy; *damage gets the changed rectangle. A still desktop generates no
   device commands. src: the page (page_source). */
static int mirror_pixels(struct desktop_image *d, u32 bpp, const u8 *src, struct gpu_rect *damage,
                         int quiet)
{
    static u32 phase;
    u32 *dst = (u32 *)d->mem;
    u32 w = d->w, h = d->h, pitch = w * (bpp / 8), y, first = h, last = 0, lo = w, hi = 0;
    if (quiet) {
        for (y = phase; y < h; y += QUIET_ROWS)
            if (mirror_row(dst + y * w, src + y * pitch, w, bpp, &lo, &hi)) {
                if (first == h)
                    first = y;
                last = y;
            }
        phase = (phase + 1) % QUIET_ROWS;
        if (first == h)
            return 0;
    }
    for (y = 0; y < h; y++)
        if (mirror_row(dst + y * w, src + y * pitch, w, bpp, &lo, &hi)) {
            if (y < first)
                first = y;
            if (y > last)
                last = y;
        }
    if (first == h)
        return 0;
    damage->x = lo;
    damage->y = first;
    damage->w = hi - lo + 1;
    damage->h = last - first + 1;
    return 1;
}

/* The virtio-vga BAR0 is the VGA's raw RAM. Text characters, attributes and the
   BIOS-loaded font occupy planes 0, 1 and 2 of each four-byte group. */
struct vga_text {
    u32 cols, rows, cw, ch, start, pitch, font[2], cursor, cursor_top, cursor_bottom;
};

static u8 vga_register(u16 port, u8 index)
{
    u8 value;
    __asm {
        pushfd
        cli
        mov dx, port
        in al, dx
        mov ah, al
        mov al, index
        out dx, al
        inc dx
        in al, dx
        mov value, al
        dec dx
        mov al, ah
        out dx, al
        popfd
    }
    return value;
}

static int read_vga_text(struct vga_text *v)
{
    const u16 crtc = 0x3d4;
    u8 gc = vga_register(0x3ce, 6), sr3, overflow, first;
    u32 lines;
    if ((gc & 0x0d) != 0x0c || !vram || vram_bytes < 256UL * 1024)
        return 0;                               /* standard B800 colour text modes */
    v->cols = 1 + vga_register(crtc, 1);
    v->cw = (vga_register(0x3c4, 1) & 1) ? 8 : 9;
    v->ch = 1 + (vga_register(crtc, 9) & 31);
    overflow = vga_register(crtc, 7);
    lines = 1 + vga_register(crtc, 0x12) + ((overflow & 2) << 7) + ((overflow & 0x40) << 3);
    v->rows = lines / v->ch;
    v->start = ((u32)vga_register(crtc, 0x0c) << 8 | vga_register(crtc, 0x0d)) * 4;
    v->pitch = (u32)vga_register(crtc, 0x13) * 8;
    if (v->cols != 80 || v->ch < 8 || v->rows < 1 || v->rows > 60 ||
        lines % v->ch || v->pitch < 4 * v->cols ||
        v->start + (v->rows - 1) * v->pitch + v->cols * 4 > vram_bytes)
        return 0;
    sr3 = vga_register(0x3c4, 3);
    v->font[0] = (((sr3 & 3) * 2) + ((sr3 >> 4) & 1)) * 32768UL;
    v->font[1] = ((((sr3 >> 2) & 3) * 2) + ((sr3 >> 5) & 1)) * 32768UL;
    first = vga_register(crtc, 0x0a);
    v->cursor = (first & 0x20) ? ~0UL :
                ((u32)vga_register(crtc, 0x0e) << 8 | vga_register(crtc, 0x0f)) * 4;
    v->cursor_top = first & 31;
    v->cursor_bottom = vga_register(crtc, 0x0b) & 31;
    return 1;
}

static int mirror_text(struct desktop_image *d, const struct vga_text *v)
{
    static const u32 colours[16] = {
        0x000000, 0x0000aa, 0x00aa00, 0x00aaaa, 0xaa0000, 0xaa00aa, 0xaa5500, 0xaaaaaa,
        0x555555, 0x5555ff, 0x55ff55, 0x55ffff, 0xff5555, 0xff55ff, 0xffff55, 0xffffff
    };
    u32 row, col, y, x, blink = (vmm_time_ms() >> 9) & 1;
    int changed = 0;
    for (row = 0; row < v->rows; row++) {
        for (col = 0; col < v->cols; col++) {
            u32 cell = v->start + row * v->pitch + col * 4;
            u8 ch = vram[cell], attr = vram[cell + 1];
            const u8 *glyph = vram + v->font[(attr >> 3) & 1] + (u32)ch * 128 + 2;
            u32 fg = colours[attr & 15], bg = colours[(attr >> 4) & 7];
            u32 *out = (u32 *)d->mem + row * v->ch * d->w + col * v->cw;
            for (y = 0; y < v->ch; y++, out += d->w) {
                u32 bits = ((attr & 0x80) && blink) ? 0 : (u32)glyph[y * 4] << 1;
                if (ch >= 0xb0 && ch <= 0xdf)
                    bits |= (bits >> 1) & 1;    /* VGA ninth dot for line drawing */
                if (!blink && cell == v->cursor && y >= v->cursor_top && y <= v->cursor_bottom)
                    bits = 511;
                for (x = 0; x < v->cw; x++, bits <<= 1) {
                    u32 pixel = (bits & 256) ? fg : bg;
                    if (out[x] != pixel) {
                        out[x] = pixel;
                        changed = 1;
                    }
                }
            }
        }
    }
    return changed;
}

/* The main VDD owns the DAC ports. Its callbacks let us observe a DOS VM's BIOS
   and application writes, including palette animation, without disturbing an
   interrupted RGB triplet. A palette belongs to the VM that programmed it. */
int __cdecl vgpu_watch_dac(u32 vm, int mode_set)
{
    if (!takeover || !vram || (dos_active && dos_active != vm))
        return 0;
    if (vgpu_dac_vm != vm || mode_set) {
        zero(&dac_resume, sizeof(dac_resume));
        zero(dos_palette, sizeof(dos_palette));
        dac_writing = 0;
        dac_known = 0;
        dac_generation++;
        vgpu_dac_vm = vm;
    }
    return 1;
}

void __cdecl vgpu_forget_dac(u32 vm)
{
    if (dac_resume.vm == vm)
        zero(&dac_resume, sizeof(dac_resume));
    if (vgpu_dac_vm == vm)
        vgpu_dac_vm = 0;
    if (dos_active == vm) {
        dos_active = 0;
        dac_focus_serial = 0;
        display_serial++;
    }
    if (dac_return_vm == vm)
        dac_return_vm = 0;
}

/* QEMU's standard six-bit VGA DAC fills both low bits from bit zero. */
static u32 dac_to_byte(u32 v)
{
    return ((v & 63) << 2) | ((v & 1) * 3);
}

/* Fullscreen restoration can reset the hardware DAC's write index and RGB
   phase. Resume a transaction explicitly indexed by this VM while windowed
   on its first further data write. Selecting the index and replaying at
   most two bytes reconstructs the write latch without committing a colour
   or moving the read index. The main VDD forwards the new guest byte. */
static void resume_dac_write(void)
{
    u32 generation = dac_resume.generation;
    u8 index = dac_index, count = dac_component;
    u8 red = dac_resume.prefix[0], green = dac_resume.prefix[1];
    dac_resume.generation = 0;
    if (generation != display_serial || !dos_active || dos_active != dac_resume.vm ||
        dos_active != vgpu_dac_vm || !dac_writing || count > 2 || !is_vga_mode13() ||
        !vmm_rearm_dac(dos_active))
        return;
    __asm {
        pushfd
        cli
        mov dx,03c8h
        mov al,index
        out dx,al
        cmp count,0
        je resume_done
        inc dx
        mov al,red
        out dx,al
        cmp count,2
        jne resume_done
        mov al,green
        out dx,al
    resume_done:
        popfd
    }
}

void __cdecl vgpu_dac_out(u32 port, u32 value, int physical)
{
    if (port == 0x3c8) {
        dac_resume.generation = 0;
        dac_resume.window_stream = !dos_active && dac_resume.vm && dac_resume.vm == vgpu_dac_vm;
        dac_index = (u8)value;
        dac_component = 0;
        dac_writing = 1;
    } else if (port == 0x3c7) {
        dac_resume.window_stream = 0;
        dac_resume.generation = 0;
        dac_writing = 0;
        /* This very OUT will install a fresh read index and start at red.
           Only here can we bootstrap an unknown palette with physical reads.
           Never touch the write index/cache. The caller forwards the OUT. */
        if (physical && dos_active == vgpu_dac_vm && dac_known < 256) {
            u32 i;
            __asm {
                mov dx, 03c7h
                xor al, al
                out dx, al
            }
            for (i = 0; i < 256; i++) {
                u8 r, g, b;
                __asm {
                    mov dx, 03c9h
                    in al, dx
                    mov r, al
                    in al, dx
                    mov g, al
                    in al, dx
                    mov b, al
                }
                dos_palette[i] = 0x1000000UL | (dac_to_byte(r) << 16) |
                                 (dac_to_byte(g) << 8) | dac_to_byte(b);
            }
            dac_known = 256;
            dac_generation++;
        }
    } else if (port == 0x3c9 && dac_writing) {
        if (dac_resume.generation)
            resume_dac_write();
        if (dac_resume.window_stream && dac_component < 2)
            dac_resume.prefix[dac_component] = (u8)value;
        dac_rgb = ((dac_rgb << 8) & 0xffffff) | dac_to_byte(value);
        if (++dac_component == 3) {
            u32 colour = 0x1000000UL | dac_rgb;
            if (dos_palette[dac_index] != colour) {
                if (!dos_palette[dac_index])
                    dac_known++;
                dos_palette[dac_index] = colour;
                dac_generation++;
            }
            dac_index++;
            dac_component = 0;
        }
    } else if (port == 0x3c9 && dac_known) {
        /* A write without an observed index can change an unknown entry. */
        zero(dos_palette, sizeof(dos_palette));
        dac_known = 0;
        dac_generation++;
    }
}

void __cdecl vgpu_dac_read_data(void)
{
    dac_resume.window_stream = 0;
    dac_resume.generation = 0;
    dac_writing = 0;
}

/* Strict BIOS mode 13h: packed chain-four, 320-byte rows starting at zero,
   400 visible scanlines with each row repeated. Reject planar modes, custom
   stride/start, scanline splits and double-scanning on top of the row repeat. */
static int is_vga_mode13(void)
{
    u8 overflow, scan;
    u32 lines, split;
    if (!vram || vram_bytes < 64000 || (vga_register(0x3ce, 6) & 0x0d) != 5 ||
        (vga_register(0x3ce, 5) & 0x70) != 0x40 ||
        (vga_register(0x3c4, 4) & 0x0e) != 0x0e ||
        vga_register(0x3d4, 1) != 79 || vga_register(0x3d4, 0x13) != 40 ||
        vga_register(0x3d4, 0x0c) || vga_register(0x3d4, 0x0d) ||
        vga_register(0x3d4, 8) || !(vga_register(0x3d4, 0x14) & 0x40))
        return 0;
    overflow = vga_register(0x3d4, 7);
    scan = vga_register(0x3d4, 9);
    lines = 1 + vga_register(0x3d4, 0x12) + ((overflow & 2) << 7) + ((overflow & 0x40) << 3);
    split = vga_register(0x3d4, 0x18) | ((overflow & 0x10) << 4) | ((scan & 0x40) << 3);
    return lines == 400 && (scan & 0x9f) == 1 && split >= 399;
}

/* Some mode sets nest another INT 10h. Re-arm at the outer return, after
   the main VDD has finished its mode-specific trap changes. A consumed
   interrupt or a destroyed VM cannot leave a permanent outstanding callback. */
u32 __cdecl vgpu_arm_dac_return(u32 vm)
{
    u32 now;
    if (!takeover || !vram || (dos_active && dos_active != vm))
        return 0;
    now = vmm_time_ms();
    if (dac_return_vm == vm && now - dac_return_time < 2000)
        return 0;
    if (!++dac_return_token)
        dac_return_token++;
    dac_return_vm = vm;
    dac_return_time = now;
    return dac_return_token;
}

void __cdecl vgpu_dac_return(u32 token, u32 current)
{
    u32 vm = dac_return_vm;
    if (!vm || token != dac_return_token)
        return;
    dac_return_vm = 0;
    if (current == vm && dos_active == vm && vgpu_dac_vm == vm &&
        vmm_time_ms() - dac_return_time < 2000 && is_vga_mode13())
        vmm_rearm_dac(vm);
}

void __cdecl vgpu_focus_dac(u32 serial, u32 vm)
{
    if (serial && serial == dac_focus_serial && serial == display_serial &&
        vm == dos_active && vm == vgpu_dac_vm && is_vga_mode13() && vmm_rearm_dac(vm))
        dac_focus_serial = 0;
}

#include "dos13gpu.h"

static int mirror_mode13(struct desktop_image *d, struct gpu_rect *damage, u32 generation)
{
    const u8 *src = vram;
    u32 *row = (u32 *)d->mem;
    u32 y, x, left = 640, right = 0, top = 200, bottom = 0;
    if (dos_active != vgpu_dac_vm)
        return -1;
    for (y = 0; y < 200; y++, row += 1280) {
        u32 row_left = 640, row_right = 0;
        for (x = 0; x < 640; x += 2) {
            u32 colour = dos_palette[*src++];
            if (!colour)
                return -1;
            colour &= 0xffffff;
            if (row[x] != colour || row[x + 1] != colour ||
                row[640 + x] != colour || row[641 + x] != colour) {
                row[x] = row[x + 1] = row[640 + x] = row[641 + x] = colour;
                if (!row_right)
                    row_left = x;
                row_right = x + 2;
            }
        }
        if (row_right) {
            if (row_left < left) left = row_left;
            if (row_right > right) right = row_right;
            if (y < top) top = y;
            bottom = y + 1;
        }
    }
    if (generation != dac_generation)
        return -1;
    if (!right)
        return 0;
    damage->x = left; damage->w = right - left;
    damage->y = top * 2; damage->h = (bottom - top) * 2;
    return 1;
}

static int desktop_refresh(int paced)
{
    static unsigned last_mode13_slot = DESKTOP_SLOTS;
    static u32 last_mode13_serial, last_mode13_palette;
    u32 w = display_w, h = display_h, bpp = display_bpp, offset = display_offset;
    u32 serial = display_serial, start = vmm_time_ms();
    u32 generation = 0;
    int text = 0, mode13 = 0, changed, in_heap = display_heap;
    struct vga_text v;
    unsigned slot = desktop_slot, previous_mode13_slot, i;
    struct desktop_image *d;
    struct gpu_rect damage;
    const struct gpu_rect *region = 0;
    struct gpu_upload_2d *t;
    u32 id;

    if (stalled)
        return 0;
    paced = paced && cpu_owner && cpu_samples && !gpu_page && !dos_active;
    retire_upload(paced);
    if (stalled || serial != display_serial)
        return 0;
    /* Ordinary flips may continue selecting pages while this shadow is immutable.
       A handoff builds its synchronous image in an available private slot. */
    if (upload.head && upload.slot == slot && paced && !upload.expired &&
        upload.generation == cpu_generation && upload.owner == cpu_owner && queue_refresh(2))
        return 1;
    /* A scan can modify the shadow before a mode switch, incomplete palette, or
       failed transfer ends this attempt. Only a successful refresh restores the baseline. */
    previous_mode13_slot = last_mode13_slot;
    last_mode13_slot = DESKTOP_SLOTS;
    if (dos_active) {
        if ((text = read_vga_text(&v)) != 0) {
            w = v.cols * v.cw;
            h = v.rows * v.ch;
        } else if ((mode13 = is_vga_mode13()) != 0) {
            w = 640;
            h = 400;
        } else {
            pal.valid = 0;
            if (dos_reported != 1) {
                dbg("rvd: waiting for supported VGA mode\r\n");
                dos_reported = 1;
            }
            return 0;
        }
        if (dac_focus_serial && dac_focus_serial == serial) {
            /* The first ordinary sample also covers an unscheduled focus
               event. Each acquisition gets at most one successful rearm. */
            if (!mode13 || dos_active != vgpu_dac_vm || vmm_rearm_dac(dos_active))
                dac_focus_serial = 0;
        }
    } else if (!valid_source(w, h, bpp, offset, in_heap))
        return 0;
    if (!vram) {
        u32 bar = pci_read32(gpu.bdf, 0x10);
        if (!(bar & 0xfffffff0UL) || (bar & 1) ||
            ((bar & 6) == 4 && pci_read32(gpu.bdf, 0x14)))
            return 0;
        vram = (u8 *)vmm_map_phys(bar & 0xfffffff0UL, vram_bytes);
    }
    if (!vram)
        return 0;
    if (mode13) {
        int shown = pal_present(serial);
        if (shown > 0) {
            if (dos_reported != 5) {
                dbg("rvd: displaying DOS mode 13h through indexed GPU texture\r\n");
                dos_reported = 5;
            }
            return 1;
        }
        if (shown < 0 || stalled || serial != display_serial)
            return 0;
    } else
        pal.valid = 0;
    slot = prepare_desktop(w, h);
    if (slot == DESKTOP_SLOTS)
        return 0;
    d = &desktops[slot];
    id = MAX_BUFFERS + 1 + slot;
    if (text)
        changed = mirror_text(d, &v);
    else if (mode13) {
        generation = dac_generation;
        if (previous_mode13_slot != slot || slot != desktop_slot || visible != id ||
            last_mode13_serial != serial)
            d->upload = 1;
        changed = mirror_mode13(d, &damage, generation);
        if (changed > 0 && !d->upload && last_mode13_palette == generation)
            region = &damage;
    } else {
        /* The host already holds this image's earlier pixels: send only the changed rows. */
        int same = !d->upload && slot == desktop_slot && visible == id;
        changed = mirror_pixels(d, bpp, page_source(offset, in_heap), &damage, same && !cpu_owner);
        if (changed && same)
            region = &damage;
    }
    if (changed)
        d->upload = 1;
    if (changed < 0) {
        if (dos_reported != 4) {
            dbg("rvd: waiting for DOS mode 13h palette\r\n");
            dos_reported = 4;
        }
        return 0;
    }
    /* mirror_mode13 checked that its decoded snapshot used one palette. Later
       DAC writes belong to the next sample, including writes during the fence. */
    if (serial != display_serial)
        return 0;
    if (d->upload) {
        if (paced && visible == id && slot == desktop_slot && begin_upload(slot, id, w, h, serial)) {
            last_cpu_sample = start;
            cpu_samples++;
            return 1;
        }
        if (serial != display_serial)
            return 0;
        t = (struct gpu_upload_2d *)request(GPU_CMD_TRANSFER_TO_HOST_2D, 0, sizeof(*t));
        t->id = id; t->rect.w = w; t->rect.h = h;
        if (region) {
            t->rect = *region;
            t->off_lo = (region->y * w + region->x) * 4;
        }
        fence_request(&t->hdr);
        if (!fence_ok(command(sizeof(*t), sizeof(t->hdr)), t->hdr.fence_lo)) {
            d->unsafe = 1;
            return 0;
        }
    }
    if (serial != display_serial)
        return 0;
    if ((visible != id || d->upload) &&
        (!set_scanout(id, w, h) || !flush_scanout(id, w, h, region))) {
        d->upload = 1;
        return 0;
    }
    if (serial != display_serial)
        return 0;
    if (mode13) {
        last_mode13_serial = serial;
        last_mode13_palette = generation;
        last_mode13_slot = slot;
#ifdef RVD_TRACE_DOS13_DAMAGE
        if (d->upload) {
            dbg("rvd: DOS13 upload x y w h: ");
            dbg_hex(region ? region->x : 0); dbg(" "); dbg_hex(region ? region->y : 0);
            dbg(" "); dbg_hex(region ? region->w : w); dbg(" "); dbg_hex(region ? region->h : h);
            dbg("\r\n");
        }
#endif
    }
    if (cpu_owner) {
        last_cpu_sample = start;
        cpu_samples++;
        if (d->upload)
            cpu_uploads++;
    }
    d->upload = 0;
    if (text && dos_reported != 2) {
        dbg("rvd: displaying DOS text "); dbg_hex(v.cols); dbg(" x "); dbg_hex(v.rows); dbg("\r\n");
        dos_reported = 2;
    } else if (mode13 && dos_reported != 3) {
        dbg("rvd: displaying DOS mode 13h 320x200\r\n");
        dos_reported = 3;
    }
    desktop_slot = slot;
    for (i = 0; i < DESKTOP_SLOTS && !stalled; i++)
        if (i != slot)
            release_desktop(i);
    pal_release();
    return !stalled && serial == display_serial;
}

u32 __cdecl vgpu_wide_desktop(u32 operation)
{
    u32 handle;
    if (!req_buf || stalled)
        return 0;
    if (!lock)
        lock = vmm_mutex_create();
    if (!lock)
        return 0;
    if (operation == 0x52565701UL)
        return 0x34445652UL;
    if (!wide_pixels)
        wide_pixels = (u8 *)vmm_alloc_pages(WIDE_BYTES >> 12, &handle);
    return (u32)wide_pixels;
}

/* Display callbacks merely record the VGA layout. No GPU command runs with the Win16 lock
   in a mode-change or palette callback. Older display drivers never send these messages. */
void __cdecl vgpu_display_mode(u32 bpp, u32 size, u32 bytes)
{
    end_cpu_flips();
    display_serial++;
    dos_active = 0;
    dac_resume.generation = 0;
    dac_focus_serial = 0;
    display_w = size >> 16;
    display_h = size & 0xffff;
    vram_bytes = bytes;
    wide_mode = 0;
    if (wide_pixels && display_w && display_h && display_w <= 4096 && display_h <= 4096 &&
        (bpp == 8 || bpp == 16 || bpp == 24 || bpp == 32)) {
        u32 visible_bytes = display_w * display_h * (bpp / 8);
        if (visible_bytes > bytes && visible_bytes <= WIDE_BYTES) {
            wide_mode = 1;
            zero(wide_pixels, visible_bytes);    /* a mode set clears its physical VGA counterpart */
        }
    }
    display_bpp = bpp;
    display_offset = presenter = 0;
    display_heap = 0;
    drop_gpu_page();
    if (takeover || wide_mode)
        queue_refresh(1);
}

void __cdecl vgpu_display_colour(u32 index, u32 colour)
{
    palette[index] = colour & 0xffffff;
}

/* The display driver's gamma ramp, an entry at a time: index 0 to 255 with the entry's values
   as 00RRGGBB, then index 256, which puts the collected ramp in force. Only recorded here (the
   caller holds the Win16 lock): the next refresh finds every pixel of the mirror changed, and
   the OpenGL driver sees a new serial at its next present. */
void __cdecl vgpu_display_gamma(u32 index, u32 value)
{
    u32 i, on = 0;
    if (index < 256) {
        gamma_next[0][index] = (u8)(value >> 16);
        gamma_next[1][index] = (u8)(value >> 8);
        gamma_next[2][index] = (u8)value;
        return;
    }
    for (i = 0; i < 256; i++) {
        gamma[0][i] = gamma_next[0][i];
        gamma[1][i] = gamma_next[1][i];
        gamma[2][i] = gamma_next[2][i];
        if (gamma[0][i] != i || gamma[1][i] != i || gamma[2][i] != i)
            on = 1;
    }
    gamma_on = on;
    gamma_serial++;
}

/* SET_SCANOUT takes the console from VGA for this boot. The DOS image uses the same
   transport so the GPU contexts and display resources stay valid across a switch. */
static void cursor_hide_now(void);
static void cursor_tick(void);
static u8 *cursor_reqs;                 /* the cursor queue's requests (the pointer, below) */

u32 __cdecl vgpu_show_dos(u32 vm)
{
    if (takeover && vram) {
        end_cpu_flips();
        display_serial++;
        dos_active = vm;
        if (dac_resume.vm == vm && dac_resume.window_stream && dac_writing && is_vga_mode13())
            dac_resume.generation = display_serial;
        dac_resume.window_stream = 0;
        dac_focus_serial = vgpu_dac_vm == vm ? display_serial : 0;
        dos_reported = 0;
        cursor_hide_now();
        queue_refresh(1);
        return dac_focus_serial;
    }
    return 0;
}

void __cdecl vgpu_leave_windows(void)
{
    if (dos_active) {
        zero(&dac_resume, sizeof(dac_resume));
        if (dos_active == vgpu_dac_vm && is_vga_mode13())
            dac_resume.vm = dos_active;
    }
    end_cpu_flips();
    cursor_hide_now();
    display_serial++;
    dos_active = 0;
    dac_focus_serial = 0;
    display_bpp = presenter = 0;
    drop_gpu_page();
}

/* The update for a program's image, queued behind its renderer fence; drain_control collects
   the answer. Without a free queue slot, or for a new scanout, the waited kind. */
static int flush_gpu(u32 id, u32 w, u32 h)
{
    struct fence_slot *s;
    u32 start;
    if (visible == id && !flush_waited && (s = new_fence()) != 0) {
        s->cmd.flush.hdr.type = GPU_CMD_RESOURCE_FLUSH;
        s->cmd.flush.hdr.flags = 0;
        s->cmd.flush.hdr.fence_lo = 0;
        s->cmd.flush.id = id;
        s->cmd.flush.rect.w = w;
        s->cmd.flush.rect.h = h;
        flush_flying = 1;
        flush_start = vmm_time_ms();
        mark('U');
        fence_quiet = 0;                         /* this notification tells the host of both */
        send_fence(s, sizeof(s->cmd.flush));
        return 1;
    }
    wait_submit();                               /* not counted as the update's own time */
    start = vmm_time_ms();
    if (!set_scanout(id, w, h) || !flush_scanout(id, w, h, 0))
        return 0;
    gpu_cost = gpu_cost - gpu_cost / 8 + (vmm_time_ms() - start) * 32;
    if (gpu_cost < 96)                           /* under about 0.4 ms */
        gpu_period = GPU_FAST_MS;
    else if (gpu_cost > 176)                     /* over about 0.7 ms */
        gpu_period = DISPLAY_PERIOD_MS;
    return 1;
}

static int publish_gpu(u32 id, struct buffer *b)
{
    u32 serial = display_serial, start = vmm_time_ms();
    pending_gpu = 0;
    fence_quiet = 1;                             /* the flush right behind tells the host of both */
    if (b && b->width == display_w && b->height == display_h && display_bpp &&
        render_fence(b->context) && flush_gpu(id, b->width, b->height) &&
        display_serial == serial) {
        fence_quiet = 0;
        end_cpu_flips();
        if (!gpu_page)
            dbg("rvd: presenting GPU image\r\n");
        gpu_page = id;
        last_gpu_update = start;
        gpu_updates++;
        pal_release();
        return 1;
    }
    if (fence_quiet) {                           /* a fence may sit in the queue untold */
        fence_quiet = 0;
        kick();
    }
    drop_gpu_page();
    if (!stalled && display_bpp)
        desktop_refresh(0);
    if (display_bpp)
        queue_refresh(1);
    return 0;
}

/* May a pending image go now? Not while an update is out (unless the host has kept it for a
   second: then the waited kind finds out what is wrong), nor sooner than gpu_period. */
static int gpu_update_due(void)
{
    u32 now;
    if (flush_flying)
        drain_control();
    now = vmm_time_ms();
    if (flush_flying && now - flush_start < 1000)
        return 0;
    flush_flying = 0;
    return now - last_gpu_update >= gpu_period;
}

static struct gpu_rect win_damage;       /* RVD_PRESENT_WINDOW: copied, not yet flushed */
static void win_flush(void);

void __cdecl vgpu_desktop_tick(void)
{
    u32 age, start = vmm_time_ms();
    refresh_pending = 0;
    tsc_calibrate();
    /* Before the desktop is ours (VGA shows the card's memory) only the pointer is. */
    if (!takeover && cursor_reqs && lock && !vmm_mutex_owner(lock)) {
        vmm_mutex_enter(lock);
        if (device_ready())
            cursor_tick();
        vmm_mutex_leave(lock);
    }
    if ((!takeover && !wide_mode) || (!upload.head && ((!display_bpp && !dos_active) || (gpu_page && !pending_gpu))))
        return;
    if (lock && !vmm_mutex_owner(lock)) {
        vmm_mutex_enter(lock);
        if (upload.head && device_ready())
            retire_upload(1);
        if ((takeover || wide_mode) && (display_bpp || dos_active) && device_ready()) {
            cursor_tick();
            if (!gpu_page) {
                if (!cpu_owner || vmm_time_ms() - last_cpu_sample >= DISPLAY_PERIOD_MS)
                    desktop_refresh(cpu_owner != 0);
                if (win_damage.w)
                    win_flush();         /* an OpenGL window's last frame */
            } else if (pending_gpu == gpu_page && gpu_update_due() &&
                     publish_gpu(gpu_page, find_buffer(gpu_page)))
                timer_updates++;
        }
        vmm_mutex_leave(lock);
    }
    if (upload.head)
        queue_refresh(upload.expired || upload_test_held ? 17 : 2);
    else if ((takeover || wide_mode) && (display_bpp || dos_active)) {
        if (!gpu_page && !cpu_owner) {
            if (dos_active && pal.valid && pal.serial == display_serial && visible == PAL_TARGET)
                queue_refresh(DOS13_PERIOD_MS);
            else if (dos_active)
                queue_refresh(50);
            else {
                /* Every 32 ms from the start of this sample, not from its end: the compare
                   and upload of a busy desktop count against the period. */
                age = vmm_time_ms() - start;
                queue_refresh(age < 32 - 8 ? 32 - age : 8);
            }
        }
        else if (!gpu_page) {
            age = vmm_time_ms() - last_cpu_sample;
            queue_refresh(age < DISPLAY_PERIOD_MS ? DISPLAY_PERIOD_MS - age : 1);
        } else if (pending_gpu) {
            age = vmm_time_ms() - last_gpu_update;
            queue_refresh(!flush_flying && age < gpu_period ? gpu_period - age : 1);
        }
    }
}

static u32 present_image(const struct rvd_present *p, u32 process)
{
    struct buffer *b = find_buffer(p->buffer);
    u32 age;
    static int reported = 0;
    if (!lock)                                   /* required for periodic desktop updates */
        return ERROR_NOT_ENOUGH_MEMORY;
    if (!b || b->context != p->context || !valid_context(p->context) ||
        ctx_owner[p->context] != process || !b->scanout ||
        b->width != p->width || b->height != p->height ||
        display_w != p->width || display_h != p->height ||
        !valid_source(display_w, display_h, display_bpp, display_offset, display_heap)) {
        if (!reported) {
            dbg("rvd: scanout rejected, context "); dbg_hex(p->context);
            dbg(", resource "); dbg_hex(p->buffer);
            dbg(", scanout bind "); dbg_hex(b ? b->scanout : 0);
            dbg(", mode "); dbg_hex(display_w); dbg(" x "); dbg_hex(display_h);
            dbg(" x "); dbg_hex(display_bpp); dbg("\r\n");
            reported = 1;
        }
        return ERROR_INVALID_PARAMETER;
    }
    if (!takeover) {
        if (!queue_refresh(1) || !desktop_refresh(0)) {
            if (takeover && display_bpp)
                queue_refresh(1);
            dbg("rvd: could not prepare desktop scanout\r\n");
            return failure();
        }
        dbg("rvd: desktop scanout ready\r\n");
    }
    presenter = process;
    gpu_flips++;
    mark('F');
    /* The resource already on screen can be drawn many times between display refreshes.
       Retain the most recent content there and arm the event even for a single final flip. */
    if (gpu_page == p->buffer && visible == p->buffer && !gpu_update_due()) {
        pending_gpu = p->buffer;
        age = vmm_time_ms() - last_gpu_update;
        if (queue_refresh(!flush_flying && age < gpu_period ? gpu_period - age : 1))
            return 0;
    }
    return publish_gpu(p->buffer, b) ? 0 : failure();
}

/* ---- An OpenGL window shown from the GPU (RVD_PRESENT_WINDOW) -------------------------------- */
/* The window's image is copied on the host into the desktop image, inside the rectangles GDI
   reports visible, in the program's own context right after its drawing. The card's memory
   under the window keeps what GDI last drew there: Mesa sends a GDI frame now and then and
   whenever the pointer is over the window, so GDI's own reads (a window dragged, a screen
   capture) find a recent picture, and the desktop copy only sends rows where that memory
   changed, which the next window frame covers again. Display updates are paced like
   full-screen ones; the desktop tick sends what is left when the program stops. */
/* VIRGL_CCMD_BLIT. Rows: the window's image is an OpenGL picture, its top row last. Hosts differ
   in how a blit counts rows in the desktop image, which QEMU makes with its top row first:
   - QEMU 10.0 with virglrenderer 1.1.0 (Linux, Intel): both rectangles are counted from the
     bottom, and the host turns the copy over itself.
   - UTM on macOS (its own virglrenderer, over ANGLE): the desktop's rows are counted from the
     top and the copy keeps the order of rows it finds, so the picture came out upside down and
     40 rows too low (#345). There the source rectangle is given turned over (from its top row
     downwards: a negative height).
   window_rows() finds out which, once, by copying one row between two small images of the same
   kinds and reading the result back. Checked with tools/win9x/glband on both hosts. */
#define VIRGL_BLIT          16
#define VIRGL_BLIT_WORDS    21      /* mask/filter, scissor x2, then dst and src: res, level, format,
                                       x, y, z, w, h, d */
#define DESKTOP_FORMAT      2       /* VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM, as make_desktop creates it */
static u32 win_image, last_win_flush, window_frames, win_logged_ctx, win_logged_count;

#define PROBE_SRC   (MAX_BUFFERS + 1 + DESKTOP_SLOTS)   /* window_rows()'s two images */
#define PROBE_DST   (PROBE_SRC + 1)
#define PROBE_DARK  0x40404040UL                        /* the same in every channel order */
#define PROBE_LIGHT 0xC0C0C0C0UL
static int win_rows_down = -1;  /* 1: rows counted from the top, the copy turned over by us */

/* 1 when the host counts the desktop's rows from the top and copies rows as they are; 0 when it
   counts from the bottom and turns the copy over itself (and when the check can't tell). The
   source is a 4x2 image like the window's (its format, a render target), dark in its first row
   in memory and light in its second; the destination a 4x2 image made as the desktop is. Row 0
   is copied to row 0. Read back, the dark row is the destination's first (top) row on a host
   that takes rows as they are, its second on one that turns them over. */
static int window_rows(u32 ctx, u32 format)
{
    struct gpu_resource_create_3d *rc;
    struct gpu_create_2d *r2;
    struct gpu_transfer_3d *t;
    struct gpu_submit *s;
    u32 *w, *src, *dst, handle, i, made = 0, answer = 0;
    u8 *mem;

    if (win_rows_down >= 0)
        return win_rows_down;
    win_rows_down = 0;
    mem = (u8 *)vmm_alloc_pages(2, &handle);
    if (!mem)
        return 0;
    src = (u32 *)mem;
    dst = (u32 *)(mem + 4096);
    for (i = 0; i < 8; i++) {
        src[i] = i < 4 ? PROBE_DARK : PROBE_LIGHT;
        dst[i] = 0;
    }
    rc = (struct gpu_resource_create_3d *)request(GPU_CMD_RESOURCE_CREATE_3D, ctx, sizeof(*rc));
    rc->id = PROBE_SRC;
    rc->target = 2;                             /* PIPE_TEXTURE_2D */
    rc->format = format;
    rc->bind = 2 | 8;                           /* render target, sampler view */
    rc->width = 4; rc->height = 2; rc->depth = 1; rc->array_size = 1;
    if (!simple(sizeof(*rc)))
        goto out;
    made = 1;
    if (!attach_backing(PROBE_SRC, mem, 1) || !one_id(GPU_CMD_CTX_ATTACH_RESOURCE, ctx, PROBE_SRC))
        goto out;
    r2 = (struct gpu_create_2d *)request(GPU_CMD_RESOURCE_CREATE_2D, 0, sizeof(*r2));
    r2->id = PROBE_DST;
    r2->format = DESKTOP_FORMAT;
    r2->w = 4; r2->h = 2;
    if (!simple(sizeof(*r2)))
        goto out;
    made = 2;
    if (!attach_backing(PROBE_DST, mem + 4096, 1) ||
        !one_id(GPU_CMD_CTX_ATTACH_RESOURCE, ctx, PROBE_DST))
        goto out;
    t = (struct gpu_transfer_3d *)request(GPU_CMD_TRANSFER_TO_HOST_3D, ctx, sizeof(*t));
    t->w = 4; t->h = 2; t->d = 1; t->id = PROBE_SRC; t->stride = 16;
    if (!simple(sizeof(*t)))
        goto out;
    t = (struct gpu_transfer_3d *)request(GPU_CMD_TRANSFER_TO_HOST_3D, ctx, sizeof(*t));
    t->w = 4; t->h = 2; t->d = 1; t->id = PROBE_DST; t->stride = 16;
    if (!simple(sizeof(*t)))
        goto out;
    s = (struct gpu_submit *)request(GPU_CMD_SUBMIT_3D, ctx, sizeof(*s));
    w = (u32 *)(s + 1);
    *w++ = VIRGL_BLIT | ((u32)VIRGL_BLIT_WORDS << 16);
    *w++ = 0xf; *w++ = 0; *w++ = 0;
    *w++ = PROBE_DST; *w++ = 0; *w++ = DESKTOP_FORMAT; *w++ = 0; *w++ = 0; *w++ = 0;
    *w++ = 4; *w++ = 1; *w++ = 1;
    *w++ = PROBE_SRC; *w++ = 0; *w++ = format; *w++ = 0; *w++ = 0; *w++ = 0;
    *w++ = 4; *w++ = 1; *w++ = 1;
    s->size = (VIRGL_BLIT_WORDS + 1) * 4;
    if (!simple(sizeof(*s) + s->size))
        goto out;
    t = (struct gpu_transfer_3d *)request(GPU_CMD_TRANSFER_FROM_HOST_3D, ctx, sizeof(*t));
    t->w = 4; t->h = 2; t->d = 1; t->id = PROBE_DST; t->stride = 16;
    if (!simple(sizeof(*t)))
        goto out;
    answer = 1;
out:
    if (made >= 2) {
        one_id(GPU_CMD_CTX_DETACH_RESOURCE, ctx, PROBE_DST);
        one_id(GPU_CMD_RESOURCE_UNREF, 0, PROBE_DST);
    }
    if (made >= 1) {
        one_id(GPU_CMD_CTX_DETACH_RESOURCE, ctx, PROBE_SRC);
        one_id(GPU_CMD_RESOURCE_UNREF, 0, PROBE_SRC);
    }
    dbg("rvd: window copy check, rows read back ");
    dbg_hex(dst[0]); dbg(" "); dbg_hex(dst[4]);
    if (answer && (dst[0] & 0xFFFFFF) == (PROBE_DARK & 0xFFFFFF) && !(dst[4] & 0xFFFFFF))
        win_rows_down = 1;
    dbg(win_rows_down ? ": the host takes rows as they are (UTM)\r\n" :
        ": the host turns rows over\r\n");
    if (!stalled)                               /* (else the host may still write there) */
        vmm_free_pages(handle);
    return win_rows_down;
}

static void win_flush(void)
{
    if (win_damage.w && win_image == MAX_BUFFERS + 1 + desktop_slot && visible == win_image &&
        !gpu_page && !dos_active && flush_scanout(win_image, display_w, display_h, &win_damage))
        last_win_flush = vmm_time_ms();
    win_damage.w = win_damage.h = 0;
}

static void win_union(u32 l, u32 t, u32 r, u32 b)
{
    if (win_damage.w) {
        if (win_damage.x < l) l = win_damage.x;
        if (win_damage.y < t) t = win_damage.y;
        if (win_damage.x + win_damage.w > r) r = win_damage.x + win_damage.w;
        if (win_damage.y + win_damage.h > b) b = win_damage.y + win_damage.h;
    }
    win_damage.x = l;
    win_damage.y = t;
    win_damage.w = r - l;
    win_damage.h = b - t;
}

static u32 present_window(const struct rvd_window *p, u32 in_len, u32 process)
{
    const struct rvd_rect *rect = (const struct rvd_rect *)(p + 1);
    struct buffer *b = find_buffer(p->buffer);
    struct gpu_submit *s;
    u32 *w, *words, id, i, age;
    long x0 = (long)p->x, y0 = (long)p->y;
    int down;

    if (!lock)
        return ERROR_NOT_ENOUGH_MEMORY;
    if (!p->count || p->count > RVD_WINDOW_RECTS ||
        in_len < sizeof(*p) + p->count * sizeof(*rect) || !b || b->context != p->context ||
        !valid_context(p->context) || ctx_owner[p->context] != process ||
        b->width != p->width || b->height != p->height)
        return ERROR_INVALID_PARAMETER;
    if (stalled)
        return ERROR_TIMEOUT;
    /* A full-screen image, a DOS session or a game flipping VGA pages owns the display:
       the program shows this frame through GDI instead. */
    if (gpu_page || dos_active || cpu_owner || display_bpp < 16 ||
        !valid_source(display_w, display_h, display_bpp, display_offset, display_heap))
        return ERROR_NOT_READY;
    id = MAX_BUFFERS + 1 + desktop_slot;
    if (!takeover || visible != id) {
        if (!queue_refresh(1) || !desktop_refresh(0))
            return failure();
        if (!takeover)
            return ERROR_NOT_READY;
        id = MAX_BUFFERS + 1 + desktop_slot;
        if (visible != id)
            return ERROR_NOT_READY;
        dbg("rvd: desktop scanout ready for an OpenGL window\r\n");
    }
    if (p->context != win_logged_ctx || p->count != win_logged_count) {  /* a new window or shape */
        win_logged_ctx = p->context;
        win_logged_count = p->count;
        dbg("rvd: window at "); dbg_hex(p->x); dbg(" "); dbg_hex(p->y); dbg(", image ");
        dbg_hex(p->width); dbg(" x "); dbg_hex(p->height); dbg(", rectangles "); dbg_hex(p->count);
        for (i = 0; i < p->count && i < 4; i++) {
            dbg(", "); dbg_hex(rect[i].left); dbg(" "); dbg_hex(rect[i].top); dbg(" ");
            dbg_hex(rect[i].right); dbg(" "); dbg_hex(rect[i].bottom);
        }
        dbg("\r\n");
    }
    if (win_attached[p->context] != id) {
        if (!one_id(GPU_CMD_CTX_ATTACH_RESOURCE, p->context, id))
            return failure();
        win_attached[p->context] = id;
    }
    down = window_rows(p->context, p->format);
    s = (struct gpu_submit *)request(GPU_CMD_SUBMIT_3D, p->context, sizeof(*s));
    w = words = (u32 *)(s + 1);
    for (i = 0; i < p->count; i++) {
        long l = (long)rect[i].left, t = (long)rect[i].top;
        long r = (long)rect[i].right, bt = (long)rect[i].bottom;
        if (l < x0) l = x0;
        if (t < y0) t = y0;
        if (r > x0 + (long)p->width) r = x0 + (long)p->width;
        if (bt > y0 + (long)p->height) bt = y0 + (long)p->height;
        if (l < 0) l = 0;
        if (t < 0) t = 0;
        if (r > (long)display_w) r = (long)display_w;
        if (bt > (long)display_h) bt = (long)display_h;
        if (l >= r || t >= bt)
            continue;
        *w++ = VIRGL_BLIT | ((u32)VIRGL_BLIT_WORDS << 16);
        *w++ = 0xf;                              /* RGBA, nearest, no scissor */
        *w++ = 0; *w++ = 0;
        *w++ = id; *w++ = 0; *w++ = DESKTOP_FORMAT;
        *w++ = (u32)l; *w++ = down ? (u32)t : display_h - (u32)bt; *w++ = 0;
        *w++ = (u32)(r - l); *w++ = (u32)(bt - t); *w++ = 1;
        *w++ = p->buffer; *w++ = 0; *w++ = p->format;
        *w++ = (u32)(l - x0);
        *w++ = down ? p->height - (u32)(t - y0) : p->height - (u32)(bt - y0);
        *w++ = 0;
        *w++ = (u32)(r - l); *w++ = down ? (u32)(t - bt) : (u32)(bt - t);
        *w++ = 1;
        win_union((u32)l, (u32)t, (u32)r, (u32)bt);
    }
    if (w == words)
        return 0;                                /* nothing of the window is on the screen */
    s->size = (u32)((u8 *)w - (u8 *)words);
    if (!simple(sizeof(*s) + s->size) || !render_fence(p->context))
        return failure();
    mark('F');
    if (!window_frames++)
        dbg("rvd: OpenGL window shown from the GPU\r\n");
    win_image = id;
    age = vmm_time_ms() - last_win_flush;
    if (age < DISPLAY_PERIOD_MS && queue_refresh(DISPLAY_PERIOD_MS - age))
        return 0;
    win_flush();
    return 0;
}

/* ---- The pointer on the host's cursor plane (#263, #344) ------------------------------------ */
/* Windows 9x draws the pointer into the frame buffer itself unless the display driver takes it;
   then every move waited for the next desktop copy (about 27 a second in UTM, fewer under load).
   The display driver hands us SetCursor's shape and MoveCursor's position instead
   (VDD_REGISTER_DISPLAY_DRIVER_INFO, RVD_CURSOR_SHAPE and RVD_CURSOR_MOVE in ripplevd.asm). A
   move goes out at once on the cursor queue: one small request, no answer to wait for, at most
   CURSOR_SLOTS of them on the way (a move made while they all are goes with the next one or the
   desktop tick). The shape, 64x64 in B8G8R8A8, is sent by the desktop tick, which also takes the
   pointer off the screen for a DOS session and puts it back after. MoveCursor can come at
   interrupt time: the move path touches only the cursor queue and these variables. */
#define GPU_CMD_UPDATE_CURSOR   0x0300
#define GPU_CMD_MOVE_CURSOR     0x0301
#define CURSOR_ID       (MAX_BUFFERS + 1 + DESKTOP_SLOTS + 2)   /* after window_rows()'s two */
#define CURSOR_SIZE     64
#define CURSOR_SLOTS    4
#define CURSOR_FORMAT   1           /* VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM */
#define RVD_SIGNATURE3  0x33445652UL /* "RVD3": the pointer is ours (r9x.h) */
struct gpu_cursor {
    struct gpu_ctrl_hdr hdr;
    u32 scanout, x, y, padding;
    u32 id, hot_x, hot_y, padding2;
};
struct cursor_shape { short hot_x, hot_y, cx, cy, width_bytes; u8 planes, bits; };
static u32 cursor_next[CURSOR_SIZE * CURSOR_SIZE];  /* the shape SetCursor gave, not yet sent */
static u8 *cursor_mem;
static u32 cursor_handle, cursor_reqs_phys, cursor_made, cursor_sent_slots;
static u32 cursor_serial, cursor_host_serial, cursor_on, cursor_host_on, cursor_hot;
static volatile u32 cursor_xy, cursor_moved, cursor_moves;

/* One request on the cursor queue, if a slot is free. */
static int cursor_send(u32 type, u32 id)
{
    struct vq *q = &cursorq;
    struct gpu_cursor *c;
    u32 slot, xy = cursor_xy;

    if (!q->size || !cursor_reqs || stalled ||
        (u16)(q->avail->idx - q->used->idx) >= CURSOR_SLOTS || q->size < CURSOR_SLOTS)
        return 0;
    slot = cursor_sent_slots++ % CURSOR_SLOTS;
    c = (struct gpu_cursor *)(cursor_reqs + slot * 64);
    zero(c, sizeof(*c));
    c->hdr.type = type;
    c->x = (u32)(long)(short)(xy & 0xFFFF);
    c->y = (u32)(long)(short)(xy >> 16);
    c->id = id;
    c->hot_x = cursor_hot & 0xFFFF;
    c->hot_y = cursor_hot >> 16;
    q->desc[slot].addr_lo = cursor_reqs_phys + slot * 64; q->desc[slot].addr_hi = 0;
    q->desc[slot].len = sizeof(*c); q->desc[slot].flags = 0; q->desc[slot].next = 0;
    q->avail->ring[q->avail->idx % q->size] = (u16)slot;
    q->avail->idx++;
    wr16(q->notify, 0, q->index);
    return 1;
}

static int cursor_usable(void)
{
    return cursorq.size >= CURSOR_SLOTS && display_bpp && !dos_active && !stalled;
}

/* RVD_CURSOR_SHAPE: shape is SetCursor's CURSORSHAPE (flat), 0 to hide the pointer. RVD_SIGNATURE3
   when the pointer is ours from here on; anything else and the display driver draws it. */
u32 __cdecl vgpu_cursor_shape(const struct cursor_shape *shape)
{
    const u8 *and_mask, *xor_mask;
    u32 x, y, a, b;
    static u32 refusals;

    if (!cursor_usable()) {
        if (refusals++ < 3) {
            dbg("rvd: pointer not taken: queue "); dbg_hex(cursorq.size); dbg(", takeover ");
            dbg_hex(takeover); dbg(", bpp "); dbg_hex(display_bpp); dbg(", DOS ");
            dbg_hex(dos_active); dbg("\r\n");
        }
        return 0;
    }
    if (!lock)                                  /* (made by the first DeviceIoControl else) */
        lock = vmm_mutex_create();
    if (!cursor_reqs) {
        cursor_reqs = (u8 *)vmm_alloc_contig(1, &cursor_reqs_phys);
        if (!cursor_reqs)
            return 0;
    }
    if (!shape) {
        cursor_on = 0;
        cursor_serial++;
        queue_refresh(1);
        return RVD_SIGNATURE3;
    }
    if (shape->planes != 1 || shape->bits != 1 || shape->cx <= 0 || shape->cy <= 0 ||
        shape->cx > CURSOR_SIZE || shape->cy > CURSOR_SIZE || shape->width_bytes * 8 < shape->cx ||
        shape->width_bytes > CURSOR_SIZE / 8 * 2) {
        cursor_on = 0;                          /* a colour pointer: the DIB engine draws it, */
        cursor_serial++;                        /* and ours leaves the screen */
        queue_refresh(1);
        return 0;
    }
    and_mask = (const u8 *)(shape + 1);
    xor_mask = and_mask + shape->width_bytes * shape->cy;
    zero(cursor_next, sizeof(cursor_next));
    for (y = 0; y < (u32)shape->cy; y++)
        for (x = 0; x < (u32)shape->cx; x++) {
            a = and_mask[y * shape->width_bytes + x / 8] >> (7 - x % 8) & 1;
            b = xor_mask[y * shape->width_bytes + x / 8] >> (7 - x % 8) & 1;
            /* AND 1 XOR 0: the screen shows through. AND 0: black or white. AND 1 XOR 1 turns
               the screen's colour over, which a cursor plane can't: black, as the I-beam on a
               white page shows. */
            cursor_next[y * CURSOR_SIZE + x] = a && !b ? 0 : !a && b ? 0xFFFFFFFFUL : 0xFF000000UL;
        }
    cursor_hot = ((u32)(u16)shape->hot_y << 16) | (u16)shape->hot_x;
    cursor_on = 1;
    cursor_serial++;
    queue_refresh(1);
    return RVD_SIGNATURE3;
}

/* RVD_CURSOR_MOVE: xy is y << 16 | x, where MoveCursor puts the hot spot; virtio-gpu takes the
   hot spot's position too and draws the image that far up and left of it. */
u32 __cdecl vgpu_cursor_move(u32 xy)
{
    cursor_xy = xy;
    if (!cursor_host_on || !cursor_usable())
        return cursor_usable() ? RVD_SIGNATURE3 : 0;
    cursor_moved = !cursor_send(GPU_CMD_MOVE_CURSOR, CURSOR_ID);
    if (cursor_moves++ < 3) {                  /* (the first moves, to show the path works) */
        dbg("rvd: pointer to "); dbg_hex(xy); dbg(cursor_moved ? ", queue full\r\n" : "\r\n");
    }
    return RVD_SIGNATURE3;
}

/* Off the screen now: a DOS session or Windows leaving its mode. */
static void cursor_hide_now(void)
{
    if (cursor_host_on && cursor_send(GPU_CMD_UPDATE_CURSOR, 0))
        cursor_host_on = 0;
}

/* From the desktop tick, under the lock: the shape, showing and hiding, a move left over. */
static void cursor_tick(void)
{
    struct gpu_create_2d *r2;
    struct gpu_upload_2d *u;
    u32 want = cursor_on && cursor_usable();

    if (!cursor_reqs)
        return;
    if (want && (cursor_serial != cursor_host_serial || !cursor_host_on)) {  /* (back from DOS) */
        if (!cursor_made) {
            cursor_mem = (u8 *)vmm_alloc_pages(CURSOR_SIZE * CURSOR_SIZE * 4 / 4096, &cursor_handle);
            if (!cursor_mem)
                return;
            r2 = (struct gpu_create_2d *)request(GPU_CMD_RESOURCE_CREATE_2D, 0, sizeof(*r2));
            r2->id = CURSOR_ID;
            r2->format = CURSOR_FORMAT;
            r2->w = r2->h = CURSOR_SIZE;
            if (!simple(sizeof(*r2)) ||
                !attach_backing(CURSOR_ID, cursor_mem, CURSOR_SIZE * CURSOR_SIZE * 4 / 4096)) {
                dbg("rvd: no pointer image on the host\r\n");
                cursor_on = 0;
                return;
            }
            cursor_made = 1;
            dbg("rvd: the pointer is on the host's cursor plane\r\n");
        }
        copy(cursor_mem, cursor_next, sizeof(cursor_next));
        u = (struct gpu_upload_2d *)request(GPU_CMD_TRANSFER_TO_HOST_2D, 0, sizeof(*u));
        u->rect.w = u->rect.h = CURSOR_SIZE;
        u->id = CURSOR_ID;
        if (!simple(sizeof(*u)))
            return;
        if (cursor_send(GPU_CMD_UPDATE_CURSOR, CURSOR_ID)) {
            cursor_host_serial = cursor_serial;
            cursor_host_on = 1;
            cursor_moved = 0;
        }
    } else if (!want)
        cursor_hide_now();
    else if (cursor_moved && cursor_host_on)
        cursor_moved = !cursor_send(GPU_CMD_MOVE_CURSOR, CURSOR_ID);
}

/* ---- The interface for user-mode drivers: DeviceIoControl on \\.\RIPPLEVD (rvd.h) ------------- */
/* What VMM hands over with the W32_DEVICEIOCONTROL message (in ESI). */
struct dioc {
    u32   internal1, vm, internal2, code;
    void *in;   u32 in_len;
    void *out;  u32 out_len;
    u32  *returned;
    void *overlapped;
    u32   device, process;
};
#define DIOC_OPEN   0UL
#define DIOC_CLOSE  0xFFFFFFFFUL

/* Handles open, by process. A process can hold more than one: the DirectDraw DLL keeps one for
   RVD_HEAP, Mesa's winsys one for OpenGL. Its GPU contexts end when its last one is closed;
   ending them at the first close took OpenGL's context away from a program that released one
   DirectDraw object and made another (Tomb Raider: The Last Revelation: every allocation after
   that failed). Returns the count after the change; a process not found counts as 0. */
#define MAX_PROCESSES 64
static struct { u32 process, handles; } openers[MAX_PROCESSES];

static u32 opened(u32 process, int change)
{
    u32 i, free_slot = MAX_PROCESSES;

    for (i = 0; i < MAX_PROCESSES; i++) {
        if (openers[i].handles && openers[i].process == process)
            break;
        if (!openers[i].handles && free_slot == MAX_PROCESSES)
            free_slot = i;
    }
    if (i == MAX_PROCESSES) {
        if (change < 0 || free_slot == MAX_PROCESSES)
            return 0;                           /* not counted: treat as the last handle */
        i = free_slot;
        openers[i].process = process;
    }
    openers[i].handles += change;
    return openers[i].handles;
}

/* Keep the logical page current on every Flip, including a flip to page zero. Its pixels
   remain in VGA RAM. Only sample them when the display is due. The event also catches
   writes to a held front buffer after the last Flip. GDI and ownership changes are immediate. */
static u32 show_cpu_page(u32 process, u32 offset, int flip, int in_heap)
{
    u32 previous = display_offset, serial = display_serial, age;
    int previous_heap = display_heap;
    if (!valid_source(display_w, display_h, display_bpp, offset, in_heap) || dos_active)
        return ERROR_INVALID_PARAMETER;
    if (stalled)
        return ERROR_TIMEOUT;
    if (flip && cpu_owner == process && !gpu_page && cpu_samples) {
        retire_upload(1);
        if (stalled || serial != display_serial)
            return failure();
        age = vmm_time_ms() - last_cpu_sample;
        if (age < DISPLAY_PERIOD_MS && queue_refresh(DISPLAY_PERIOD_MS - age)) {
            display_offset = offset;
            display_heap = in_heap;
            cpu_flips++;
            mark('F');
            return 0;
        }
    }
    if (!flip || cpu_owner != process)
        end_cpu_flips();
    if (flip)
        cpu_owner = process;
    display_offset = offset;
    display_heap = in_heap;
    if (!desktop_refresh(flip)) {
        if (serial == display_serial) {
            display_offset = previous;
            display_heap = previous_heap;
            end_cpu_flips();
            if (gpu_page)
                pending_gpu = gpu_page;
            queue_refresh(1);
        }
        return failure();
    }
    if (gpu_page)
        drop_gpu_page();
    if (presenter != process)
        presenter = 0;
    if (flip) {
        /* The HAL closes its temporary ioctl handle after each Flip. A separately open
           device handle lets final process cleanup return the display start to page zero. */
        if (opened(process, 0) > 1)
            presenter = process;
        cpu_flips++;
        mark('F');
    }
    queue_refresh(flip ? DISPLAY_PERIOD_MS : 32);
    return 0;
}

/* The last device handle closes even when the presenting program is terminated before its
   DirectDraw cleanup can run. Page zero belongs to GDI; a previous software flip may have
   left both our mirror and the card's display-start register on a different page. Keep the
   other display client's page if it has already taken over. */
static void presenter_closed(u32 process)
{
    if (!presenter || presenter != process)
        return;
    end_cpu_flips();
    presenter = 0;
    display_offset = 0;
    display_heap = 0;
    drop_gpu_page();
    if (!display_bpp)
        return;
    __asm {
        pushfd
        cli
        mov dx, 01ceh
        in ax, dx
        mov cx, ax                          ; preserve the VBE index across the two writes
        mov ax, 9                           ; VBE_Y_OFFSET
        out dx, ax
        inc dx
        xor ax, ax
        out dx, ax
        dec dx
        mov ax, cx
        out dx, ax
        popfd
    }
    if (takeover) {
        queue_refresh(1);
        if (!stalled)
            desktop_refresh(0);
    }
}

static u32 dispatch(struct dioc *p)
{
    u32 n = 0, i, err;

    if (p->code == DIOC_CLOSE) {                /* the handle is closed, or its program ended */
        if (opened(p->process, -1) > 0)
            return 0;                           /* the process has another handle open */
        if (upload_test_owner == p->process)
            release_upload_test();
        if (timeout_owner == p->process) {      /* a test setting ends with its program */
            timeout_ms = DEFAULT_TIMEOUT_MS;
            timeout_owner = 0;
        }
        if (common)
            device_ready();                     /* stalled or not, its contexts go */
        presenter_closed(p->process);
        for (i = 1; common && i < MAX_CONTEXTS; i++) {
            if (ctx_owner[i] == p->process)
                context_destroy(i);
        }
        return 0;
    }
    if (p->code == RVD_DESKTOP && !p->in_len) {
        if (!p->out || p->out_len < sizeof(u32))
            return ERROR_INVALID_PARAMETER;
        *(u32 *)p->out = takeover;
        n = sizeof(u32);
        if (p->out_len >= 2 * sizeof(u32)) {    /* the flags this VxD knows */
            ((u32 *)p->out)[1] = RVD_DESKTOP_FLIP | RVD_DESKTOP_HEAP;
            n = 2 * sizeof(u32);
        }
        if (p->returned)
            *p->returned = n;
        return 0;
    }
    if (p->code == RVD_GET_STATS) {             /* what is held now: no device needed */
        struct rvd_stats st;
        zero(&st, sizeof(st));
        for (i = 0; buffers && i < MAX_BUFFERS; i++) {
            if (buffers[i].context == 0)
                continue;
            st.buffers += buffers[i].context != ZOMBIE;
            st.buffer_pages += buffers[i].pages;
        }
        for (i = 1; i < MAX_CONTEXTS; i++)
            st.contexts += ctx_owner[i] != 0 && ctx_owner[i] != ZOMBIE;
        st.zombies = count_zombies();
        st.heap_bytes = heap.size;
        n = p->out_len < sizeof(st) ? p->out_len : sizeof(st);
        copy(p->out, &st, n);
        if (p->returned)
            *p->returned = n;
        return 0;
    }
    /* Buffers made or released since the host was last told. Not before another such call:
       Mesa makes and releases several in a row, and they go to the host together. */
    if (nlate && !late_busy && p->code != RVD_BUFFER_CREATE && p->code != RVD_BUFFER_DESTROY) {
        drain_control();
        if (!submit_flying)
            late_work();
    }
    if (p->code == RVD_GAMMA) {                 /* the ramp in force: no device needed */
        struct rvd_gamma g;
        g.serial = gamma_serial;
        g.on = gamma_on;
        copy(g.ramp, gamma, sizeof(g.ramp));
        n = p->out_len < sizeof(g) ? p->out_len : sizeof(g);
        copy(p->out, &g, n);
        if (p->returned)
            *p->returned = n;
        return 0;
    }
    if (p->code == RVD_HEAP) {                  /* system memory for DirectDraw: no device needed */
        if (p->out_len < sizeof(heap))
            return ERROR_INVALID_PARAMETER;
        if (!heap.address && p->in_len >= 4) {
            u32 pages = (*(u32 *)p->in + 4095) >> 12;
            for (; pages >= 256 && !heap.address; pages /= 2) {   /* less if memory is short */
                heap.address = vmm_alloc_pageable(pages);
                heap.size = heap.address ? pages << 12 : 0;
            }
            dbg("rvd: DirectDraw heap of "); dbg_hex(heap.size); dbg(" bytes at ");
            dbg_hex((u32)heap.address); dbg("\r\n");
        }
        copy(p->out, &heap, sizeof(heap));
        if (p->returned)
            *p->returned = sizeof(heap);
        return 0;
    }
    if (!common)
        return ERROR_NOT_SUPPORTED;
    if (p->code == RVD_DESKTOP && !takeover &&
        !(p->in_len >= sizeof(struct rvd_desktop) &&
          (((const struct rvd_desktop *)p->in)->flags & RVD_DESKTOP_HEAP))) {
        if (p->in_len < sizeof(u32))
            return ERROR_INVALID_PARAMETER;
        if (p->returned)
            *p->returned = 0;
        return 0;                               /* VGA follows its own display-start register */
    }
    if (p->code == RVD_SET_TIMEOUT) {           /* for tests; 0 is the default again */
        if (p->in_len == sizeof(struct rvd_upload_test)) {
            const struct rvd_upload_test *test = (const struct rvd_upload_test *)p->in;
            u32 status = RVD_UPLOAD_SUPPORTED;
            if (!p->in || test->ms || !p->out || p->out_len < sizeof(status) ||
                test->action > RVD_UPLOAD_TIMEOUT)
                return ERROR_INVALID_PARAMETER;
            if (upload_test_owner && vmm_time_ms() - upload_test_start >= 60000)
                release_upload_test();
            if (test->action == RVD_UPLOAD_ARM) {
                if (upload_test_owner)
                    return ERROR_INVALID_PARAMETER;
                upload_test_owner = p->process;
                upload_test_start = vmm_time_ms();
            } else if (upload_test_owner == p->process) {
                if (test->action == RVD_UPLOAD_RELEASE) {
                    release_upload_test();
                    retire_upload(1);
                } else if (test->action == RVD_UPLOAD_TIMEOUT) {
                    if (!upload_test_held || timeout_ms == RVD_TIMEOUT_AT_ONCE)
                        return ERROR_INVALID_PARAMETER;
                    /* Exercise the production deadline check with a real submitted transfer.
                       The test delays retirement even if the used entry already arrived. */
                    upload.start = vmm_time_ms() - timeout_ms - 1;
                    retire_upload(0);
                }
            }
            if (upload.head && !stalled)
                drain_control();
            if (upload_test_owner == p->process) {
                status |= RVD_UPLOAD_ARMED;
                if (upload_test_held)
                    status |= RVD_UPLOAD_HELD | (upload.expired ? RVD_UPLOAD_TIMED_OUT : 0) |
                              (upload.result > 0 ? RVD_UPLOAD_REPLIED : 0);
            }
            *(u32 *)p->out = status;
            if (p->returned)
                *p->returned = sizeof(status);
            return 0;
        }
        if (p->in_len < 4)
            return ERROR_INVALID_PARAMETER;
        if (p->out_len >= 4) {                  /* what is held for the host before this call */
            *(u32 *)p->out = count_zombies();
            n = 4;
        }
        timeout_ms = *(u32 *)p->in ? *(u32 *)p->in : DEFAULT_TIMEOUT_MS;
        timeout_owner = *(u32 *)p->in ? p->process : 0;
        if (p->returned)
            *p->returned = n;
        return 0;
    }
    /* While stalled, requests that need the device are refused straight away; letting go of
       contexts and buffers still works (they become zombies). */
    if (!device_ready() && (p->code == RVD_GET_CAPS || p->code == RVD_CONTEXT_CREATE ||
                            p->code == RVD_BUFFER_CREATE || p->code == RVD_SUBMIT ||
                            p->code == RVD_TRANSFER || p->code == RVD_PRESENT))
        return ERROR_TIMEOUT;
    /* a request about a buffer the host has not heard of yet: tell it first */
    if (nlate && !late_busy) {
        struct buffer *lb = 0;
        if (p->code == RVD_TRANSFER && p->in_len >= sizeof(struct rvd_transfer))
            lb = find_buffer(((const struct rvd_transfer *)p->in)->buffer);
        else if (p->code == RVD_PRESENT && p->in_len >= sizeof(struct rvd_present))
            lb = find_buffer(((const struct rvd_present *)p->in)->buffer);
        else if (p->code == RVD_PRESENT_WINDOW && p->in_len >= sizeof(struct rvd_window))
            lb = find_buffer(((const struct rvd_window *)p->in)->buffer);
        if (((lb && lb->unborn) || p->code == RVD_CONTEXT_DESTROY) && wait_submit())
            late_work();
    }
    switch (p->code) {
    case RVD_GET_INFO:
        if (p->out_len < sizeof(info))
            return ERROR_INVALID_PARAMETER;
        copy(p->out, &info, sizeof(info));
        n = sizeof(info);
        break;
    case RVD_GET_CAPS: {
        struct gpu_get_capset *r;
        u32 got;
        if (p->in_len < 8)
            return ERROR_INVALID_PARAMETER;
        r = (struct gpu_get_capset *)request(GPU_CMD_GET_CAPSET, 0, sizeof(*r));
        r->id = ((u32 *)p->in)[0];
        r->version = ((u32 *)p->in)[1];
        got = command(sizeof(*r), RESP_BYTES);
        if (got <= sizeof(struct gpu_ctrl_hdr) ||
            ((struct gpu_ctrl_hdr *)resp_buf)->type != GPU_RESP_OK_CAPSET)
            return failure();
        n = got - sizeof(struct gpu_ctrl_hdr);
        if (n > p->out_len)
            n = p->out_len;
        copy(p->out, resp_buf + sizeof(struct gpu_ctrl_hdr), n);
        break;
    }
    case RVD_CONTEXT_CREATE: {
        struct gpu_ctx_create *r;
        if (p->out_len < 4)
            return ERROR_INVALID_PARAMETER;
        quiet_interrupt();
        for (i = 1; i < MAX_CONTEXTS && ctx_owner[i]; i++)
            ;
        if (i == MAX_CONTEXTS)
            return ERROR_NO_MORE_ITEMS;
        r = (struct gpu_ctx_create *)request(GPU_CMD_CTX_CREATE, i, sizeof(*r));
        r->name_len = p->in_len < sizeof(r->name) ? p->in_len : sizeof(r->name) - 1;
        copy(r->name, p->in, r->name_len);
        if (!simple(sizeof(*r))) {
            if (stalled)                        /* the host may make it yet */
                ctx_owner[i] = ZOMBIE;
            return failure();
        }
        ctx_owner[i] = p->process;
        fence_done[i] = next_fence;             /* nothing of the number's last user is waited for */
        dbg("rvd: context "); dbg_hex(i); dbg(" for process "); dbg_hex(p->process); dbg("\r\n");
        *(u32 *)p->out = i;
        n = 4;
        break;
    }
    case RVD_CONTEXT_DESTROY:
        if (p->in_len < 4 || !valid_context(*(u32 *)p->in))
            return ERROR_INVALID_PARAMETER;
        context_destroy(*(u32 *)p->in);
        break;
    case RVD_BUFFER_CREATE:
        if (p->in_len < sizeof(struct rvd_buffer_create) || p->out_len < sizeof(struct rvd_buffer))
            return ERROR_INVALID_PARAMETER;
        err = buffer_create((const struct rvd_buffer_create *)p->in, (struct rvd_buffer *)p->out);
        if (err)
            return err;
        n = sizeof(struct rvd_buffer);
        break;
    case RVD_BUFFER_DESTROY: {
        struct buffer *b;
        if (p->in_len < 4 || !(b = find_buffer(*(u32 *)p->in)))
            return ERROR_INVALID_PARAMETER;
        if (submit_flying)
            drain_control();
        i = (u32)(b - buffers) + 1;
        if (late_always() && !stalled && !late_busy && !b->dying && nlate < LATE_MAX && i != gpu_page &&
            i != visible) {
            b->dying = 1;                       /* released later (late_work) */
            late[nlate++] = (u16)i;
            break;
        }
        buffer_destroy(b, 1);
        break;
    }
    case RVD_SUBMIT: {
        const struct rvd_submit *s = (const struct rvd_submit *)p->in;
        struct gpu_submit *r;
        if (p->in_len < sizeof(*s) || s->bytes > p->in_len - sizeof(*s) ||
            s->bytes > info.max_submit || (s->bytes & 3) || !valid_context(s->context))
            return ERROR_INVALID_PARAMETER;
        /* The host writes a buffer's new contents without waiting for the draws it still has
           to do from it (virglrenderer maps it unsynchronized), so a buffer these commands
           name must not be written again before the GPU is through with them: 3DMark03's
           second CPU test drew triangles from recycled buffers. A renderer fence is queued
           behind every submission and its number handed back; the caller keeps the named
           buffers as busy until RVD_FENCE says the fence has come back. The same fence covers
           the time the commands themselves are still out (below). */
        if (sub_buf && ctrlq.size == QUEUE_SIZE && timeout_ms != RVD_TIMEOUT_AT_ONCE && !async_failed) {
            if (stalled || !wait_submit())
                return failure();
            late_work();
            if (stalled)
                return failure();
            if (submit_failed) {                 /* the one before: reported one call late */
                submit_failed = 0;
                return failure();
            }
            r = (struct gpu_submit *)sub_buf;
            zero(r, sizeof(*r));
            r->hdr.type = GPU_CMD_SUBMIT_3D;
            r->hdr.ctx_id = s->context;
            r->size = s->bytes;
            copy(r + 1, s + 1, s->bytes);
            submit_flying = 1;
            enqueue_quiet(SUBMIT_HEAD, sub_phys, sizeof(*r) + s->bytes, sub_phys + SUB_REPLY,
                          sizeof(struct gpu_ctrl_hdr));
            /* Its fence right behind it, one word to the host for both. With no fence slot
               free the waited kind follows: it waits for the submission first. */
            if (!render_fence_queued(s->context)) {
                kick();
                if (!render_fence(s->context))
                    return failure();
            }
        } else {
            r = (struct gpu_submit *)request(GPU_CMD_SUBMIT_3D, s->context, sizeof(*r));
            r->size = s->bytes;
            copy(r + 1, s + 1, s->bytes);
            if (!simple(sizeof(*r) + s->bytes) || !render_fence(s->context))
                return failure();
        }
        if (p->out && p->out_len >= sizeof(u32)) {
            *(u32 *)p->out = last_fence;
            n = sizeof(u32);
        }
        /* A flip's image that had to wait goes with the first commands after its time has
           come, not at the timer's next tick. */
        if (pending_gpu && pending_gpu == gpu_page && gpu_update_due())
            publish_gpu(gpu_page, find_buffer(gpu_page));
        break;
    }
    case RVD_FENCE: {
        const struct rvd_fence_query *q = (const struct rvd_fence_query *)p->in;
        u32 start, spins = 0;
        if (p->in_len < sizeof(*q) || p->out_len < sizeof(u32) || !valid_context(q->context))
            return ERROR_INVALID_PARAMETER;
        drain_control();
        if (q->wait) {
            start = vmm_time_ms();
            while ((long)(fence_done[q->context] - q->fence) < 0 && !stalled) {
                drain_control();
                if ((++spins & 0xFFF) == 0 && vmm_time_ms() - start > timeout_ms)
                    break;
            }
        }
        *(u32 *)p->out = (long)(fence_done[q->context] - q->fence) >= 0;
        n = sizeof(u32);
        break;
    }
    case RVD_TRANSFER: {
        const struct rvd_transfer *t = (const struct rvd_transfer *)p->in;
        struct gpu_transfer_3d *r;
        if (p->in_len < sizeof(*t) || !valid_context(t->context) || !find_buffer(t->buffer))
            return ERROR_INVALID_PARAMETER;
        r = (struct gpu_transfer_3d *)request(t->direction == RVD_FROM_HOST ?
                GPU_CMD_TRANSFER_FROM_HOST_3D : GPU_CMD_TRANSFER_TO_HOST_3D, t->context, sizeof(*r));
        r->x = t->x; r->y = t->y; r->z = t->z; r->w = t->width; r->h = t->height; r->d = t->depth;
        r->offset_lo = t->offset;
        r->id = t->buffer;
        r->level = t->level;
        r->stride = t->stride;
        r->layer_stride = t->layer_stride;
        if (!simple(sizeof(*r)))
            return failure();
        break;
    }
    case RVD_PRESENT:
        if (p->in_len < sizeof(struct rvd_present))
            return ERROR_INVALID_PARAMETER;
        err = present_image((const struct rvd_present *)p->in, p->process);
        if (err)
            return err;
        break;
    case RVD_PRESENT_WINDOW:
        if (p->in_len < sizeof(struct rvd_window))
            return ERROR_INVALID_PARAMETER;
        err = present_window((const struct rvd_window *)p->in, p->in_len, p->process);
        if (err)
            return err;
        break;
    case RVD_DESKTOP: {
        const struct rvd_desktop *d = (const struct rvd_desktop *)p->in;
        if (p->in_len < sizeof(d->offset))
            return ERROR_INVALID_PARAMETER;
        err = show_cpu_page(p->process, d->offset, p->in_len >= sizeof(*d) &&
                            (d->flags & RVD_DESKTOP_FLIP), p->in_len >= sizeof(*d) &&
                            (d->flags & RVD_DESKTOP_HEAP));
        if (err)
            return err;
        break;
    }
    default:
        return ERROR_NOT_SUPPORTED;
    }
    if (p->returned)
        *p->returned = n;
    return 0;
}

/* One request at a time. The request and answer buffers, the page-table scratch and the tables
   above are shared by every caller, and a caller can block inside a request (allocating memory
   may page), which lets another thread in. The mutex is made at the first call, in a thread:
   nothing between the test and the store can block, so two threads can't both make one. */
u32 __cdecl vgpu_ioctl(struct dioc *p)
{
    u32 err;

    if (p->code == DIOC_OPEN) {                /* counted outside the mutex: an open can come
                                                   where blocking is not allowed, and nothing
                                                   in opened() blocks or lets another thread in */
        opened(p->process, 1);
        return 0;
    }
    if (!lock)
        lock = vmm_mutex_create();
    if (lock)
        vmm_mutex_enter(lock);
    err = dispatch(p);
    if (lock)
        vmm_mutex_leave(lock);
    return err;
}
