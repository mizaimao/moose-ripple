#pragma once

extern int virtioDebugLevel;
extern int bDebugPrint;
typedef void (*tDebugPrintFunc)(const char *format, ...);
extern tDebugPrintFunc VirtioDebugPrintProc;

#ifdef RIPPLE_NO_KMD_LOG
#define DPrintf(...) ((void)0)
#else
#define DPrintf(Level, MSG, ...)                      \
    if ((!bDebugPrint) || Level > virtioDebugLevel) { \
    } else                                            \
        VirtioDebugPrintProc(MSG, __VA_ARGS__)
#endif

#define DEBUG_ENTRY(level) DPrintf(level, "[%s]=>\n", __FUNCTION__)
#define DEBUG_EXIT_STATUS(level, status) \
    DPrintf((status == NDIS_STATUS_SUCCESS ? level : 0), "[%s]<=0x%X\n", __FUNCTION__, (status))
