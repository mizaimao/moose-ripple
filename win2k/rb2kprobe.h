/* Display defaults and diagnostic interface shared with the guest tools. */
#ifndef RB2K_PROBE_H
#define RB2K_PROBE_H

#define RB2K_DEFAULT_WIDTH 1024UL
#define RB2K_DEFAULT_HEIGHT 768UL

enum RB2K_DDRAW_TEST { RB2K_DDRAW_FILL, RB2K_DDRAW_COPY, RB2K_DDRAW_WINDOW,
                      RB2K_DDRAW_FLIP, RB2K_DDRAW_PAIR, RB2K_DDRAW_FLIP16, RB2K_DDRAW_FLIP8 };

#define RB2K_GPU_VERSION 1
#define RB2K_GPU_ESCAPE 0x52420001
#define RB2K_DD_STATS_ESCAPE 0x52420002
#define RB2K_DD_SCANOUT_ESCAPE 0x52420003
/* Current Bochs framebuffer layout and verified page changes. Pitch and page
 * size are bytes; yOffset is the hardware scanout origin in pixels. */
typedef struct {
    ULONG pageBytes, pageCount, visiblePage, flips, width, height, pitch, yOffset;
} RB2K_DD_FLIP_INFO;
#define IOCTL_RB2K_GPU_PROBE CTL_CODE(FILE_DEVICE_VIDEO, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* The miniport's request routine, for the display driver to call without an I/O request packet.
 * Windows completes each packet with a kernel APC, which the ACPI APIC HAL asks for with an
 * interrupt to itself: under KVM without APIC virtualization that is six trips out of the guest
 * a request (3DMark03 on XP: 10,500 requests a second in Wings of Fury, 8% of the time).
 * call() takes one buffer for input and output, as a buffered request does, and returns the
 * request's status with the bytes written. */
typedef struct {
    PVOID context;
    ULONG (__stdcall *call)(PVOID context, ULONG code, PVOID buffer, ULONG inSize, ULONG outSize, ULONG *written);
} RB2K_DIRECT;
#define IOCTL_RB2K_DIRECT CTL_CODE(FILE_DEVICE_VIDEO, 0x9f0, METHOD_BUFFERED, FILE_ANY_ACCESS)

enum {
    RB2K_STAGE_TRANSPORT = 1,
    RB2K_STAGE_CONTEXT,
    RB2K_STAGE_RESOURCE,
    RB2K_STAGE_BACKING,
    RB2K_STAGE_ATTACH,
    RB2K_STAGE_CLEAR,
    RB2K_STAGE_TRANSFER,
    RB2K_STAGE_COMPARE,
    RB2K_STAGE_CLEANUP,
    RB2K_STAGE_DONE
};

typedef struct {
    ULONG version;
    ULONG stage;
    ULONG status;
    ULONG response;
    ULONG expected;
    ULONG observed;
    ULONG features;
} RB2K_GPU_RESULT;

typedef struct {
    ULONG hostFills;
    ULONG readbacks;
    ULONG uploads;
} RB2K_DD_STATS;

typedef struct {
    RB2K_DD_STATS transfers;
    ULONG hostCopies;
} RB2K_DD_COPY_STATS;

typedef struct {
    RB2K_DD_COPY_STATS offscreen;
    ULONG presents, presentReadbacks, presentBytes;
} RB2K_DD_PRESENT_STATS;

#endif
