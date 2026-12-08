/* Frame times at the program's Present, for d9trace and d8trace: the same measure on any
 * Direct3D 8 or 9 driver, ours or another's. It follows D7PACE (rb2kd3d7.h) as closely as a
 * program-side count can:
 * - A stretch starts with a device, and again after two seconds or more without a present.
 * - A frame with fewer than PT_SCENE_DRAWS draw calls is light (a loading or menu screen), and so
 *   is the frame after one. Only the other frames, the scene frames, are counted by time.
 * The times are from the program's view: from one Present call's return to the next. D7PACE times
 * the presents the miniport puts on the screen. Each stretch ends as a line in presents.log:
 *   PTPACE stretch=N at_s=S presents=P scene_frames=F scene_s=T fps_x10=R median_ms=a p95_ms=b
 *          p99_ms=c longest_ms=d over_33ms=e over_100ms=f light_frames=L draws=D
 * Percentiles are to 0.1 ms (frames of 1 s or more share the last place). The file is written
 * when a stretch ends and when the program closes, so a run costs nothing while it draws.
 * The clock is the processor's time-stamp counter, which a guest reads without leaving the
 * processor; QueryPerformanceCounter reads a timer device, and in a virtual machine that read
 * can wait for the emulator's lock: at a few hundred frames a second it cost 3DMark03 up to 14%.
 * The counter's rate is measured once against QueryPerformanceCounter when the DLL loads. */
#include <intrin.h>

#define PT_SCENE_DRAWS 16
#define PT_PLACES 10000   /* 0.1 ms places up to 1 s */

static struct {
    LARGE_INTEGER second, start, last, first;
    BOOL running, lastLight;
    ULONG stretch, presents, scenes, lights, draws, frameDraws, over33, over100;
    LONGLONG sceneTicks, longest;
    ULONG places[PT_PLACES + 1];
} pt;
static CRITICAL_SECTION ptLock;
static BOOL ptLockMade;

/* D9TRACE_CLOCKS=1: count the program's own calls to the three Windows clocks (QueryPerformanceCounter,
 * timeGetTime, GetTickCount) by patching its executable's import table, and add the calls made within
 * each stretch to its line (qpc= tgt= gtc=). Calls through GetProcAddress or from other DLLs are not seen. */
static volatile LONG ptClock[3];
static LONG ptClockStart[3];
static BOOL ptClocks;
static BOOL (WINAPI *ptRealQpc)(LARGE_INTEGER *);
static DWORD (WINAPI *ptRealTgt)(void);
static DWORD (WINAPI *ptRealGtc)(void);
static BOOL WINAPI pt_qpc(LARGE_INTEGER *c) { InterlockedIncrement(&ptClock[0]); return ptRealQpc(c); }
static DWORD WINAPI pt_tgt(void) { InterlockedIncrement(&ptClock[1]); return ptRealTgt(); }
static DWORD WINAPI pt_gtc(void) { InterlockedIncrement(&ptClock[2]); return ptRealGtc(); }

static void pt_clock_hooks(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *d;
    DWORD rva;
    char value[8];
    if (!GetEnvironmentVariableA("D9TRACE_CLOCKS", value, sizeof(value)) || value[0] != '1') return;
    nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva) return;
    for (d = (IMAGE_IMPORT_DESCRIPTOR *)(base + rva); d->Name; ++d) {
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA *slots = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            const char *name;
            void *hook = NULL, **real = NULL;
            DWORD old;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            name = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
            if (!lstrcmpA(name, "QueryPerformanceCounter")) { hook = (void *)pt_qpc; real = (void **)&ptRealQpc; }
            else if (!lstrcmpA(name, "timeGetTime")) { hook = (void *)pt_tgt; real = (void **)&ptRealTgt; }
            else if (!lstrcmpA(name, "GetTickCount")) { hook = (void *)pt_gtc; real = (void **)&ptRealGtc; }
            if (!hook || *real) continue;
            if (!VirtualProtect(&slots->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) continue;
            *real = (void *)slots->u1.Function;
            slots->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&slots->u1.Function, sizeof(void *), old, &old);
            ptClocks = TRUE;
        }
    }
}

/* D9TRACE_FRAMES=1: also keep each present's raw time-stamp counter and its draw count, and write them
 * to frames.log when the stretch ends: "FTSTRETCH n count tsc_per_s", then one line per present,
 * "tsc(16 hex digits) draws". Under KVM the guest's counter is the host's plus a fixed offset, so these
 * can be set against host traces taken with the x86-tsc clock. At most PT_FRAMES presents a stretch. */
#define PT_FRAMES 32768
static BOOL ptFrames;
static ULONG ptFrameCount;
static ULONGLONG ptFrameTsc[PT_FRAMES];
static USHORT ptFrameDraws[PT_FRAMES];

static void pt_write_frames(ULONG stretch, LONGLONG perSecond)
{
    static char buf[65536];
    ULONG i, n;
    HANDLE f;
    DWORD done;
    if (!ptFrames || !ptFrameCount) return;
    f = CreateFileA("frames.log", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    n = wsprintfA(buf, "FTSTRETCH %lu %lu %lu\r\n", stretch, ptFrameCount, (ULONG)perSecond);
    for (i = 0; i < ptFrameCount; ++i) {
        if (n > sizeof(buf) - 64) { WriteFile(f, buf, n, &done, NULL); n = 0; }
        n += wsprintfA(buf + n, "%08lx%08lx %u\r\n", (ULONG)(ptFrameTsc[i] >> 32), (ULONG)ptFrameTsc[i], ptFrameDraws[i]);
    }
    WriteFile(f, buf, n, &done, NULL);
    CloseHandle(f);
    ptFrameCount = 0;
}

static void pt_keep_frame(LARGE_INTEGER now, ULONG draws)
{
    if (!ptFrames || ptFrameCount >= PT_FRAMES) return;
    ptFrameTsc[ptFrameCount] = (ULONGLONG)now.QuadPart;
    ptFrameDraws[ptFrameCount++] = (USHORT)(draws < 65535 ? draws : 65535);
}

static void pt_write(const char *text)
{
    HANDLE f = CreateFileA("presents.log", FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written;
    if (f == INVALID_HANDLE_VALUE) return;
    WriteFile(f, text, lstrlenA(text), &written, NULL);
    CloseHandle(f);
}

/* A place (0.1 ms) as "m.t" milliseconds. */
static void pt_place_text(char *out, ULONG place)
{
    wsprintfA(out, "%lu.%lu", place / 10, place % 10);
}

static ULONG pt_percentile(ULONG share)   /* share in thousandths */
{
    ULONG want = (ULONG)(((ULONGLONG)pt.scenes * share + 999) / 1000), sum = 0, i;
    if (!want) want = 1;
    for (i = 0; i <= PT_PLACES; ++i) {
        sum += pt.places[i];
        if (sum >= want) return i;
    }
    return PT_PLACES;
}

static void pt_end_stretch(void)
{
    char line[512], median[16], p95[16], p99[16], longest[16];
    LONGLONG freq = pt.second.QuadPart;
    ULONG sceneMs10, fps10;
    if (!pt.running || !pt.presents) { pt.running = FALSE; return; }
    sceneMs10 = (ULONG)(pt.sceneTicks * 10000 / freq);
    fps10 = pt.sceneTicks ? (ULONG)((LONGLONG)pt.scenes * freq * 10 / pt.sceneTicks) : 0;
    pt_place_text(median, pt_percentile(500));
    pt_place_text(p95, pt_percentile(950));
    pt_place_text(p99, pt_percentile(990));
    pt_place_text(longest, (ULONG)(pt.longest * 10000 / freq));
    wsprintfA(line, "PTPACE stretch=%lu at_s=%lu presents=%lu scene_frames=%lu scene_s=%lu.%lu fps_x10=%lu "
              "median_ms=%s p95_ms=%s p99_ms=%s longest_ms=%s over_33ms=%lu over_100ms=%lu light_frames=%lu draws=%lu clock_mhz=%lu\r\n",
              pt.stretch, (ULONG)((pt.start.QuadPart - pt.first.QuadPart) / freq), pt.presents, pt.scenes,
              sceneMs10 / 10000, (sceneMs10 / 1000) % 10, fps10, median, p95, p99, longest, pt.over33, pt.over100,
              pt.lights, pt.draws, (ULONG)(freq / 1000000));
    if (ptClocks) {   /* replace the line end with the clock calls made within the stretch */
        int n = lstrlenA(line) - 2;
        wsprintfA(line + n, " qpc=%lu tgt=%lu gtc=%lu\r\n", (ULONG)(ptClock[0] - ptClockStart[0]),
                  (ULONG)(ptClock[1] - ptClockStart[1]), (ULONG)(ptClock[2] - ptClockStart[2]));
    }
    pt_write(line);
    pt_write_frames(pt.stretch, freq);
    ++pt.stretch;
    pt.running = FALSE;
}

static void pt_begin(LARGE_INTEGER now)
{
    ULONG stretch = pt.stretch;
    LARGE_INTEGER second = pt.second, first = pt.first;
    ZeroMemory(&pt, sizeof(pt));
    pt.stretch = stretch;
    pt.second = second;
    pt.first = first.QuadPart ? first : now;
    pt.start = pt.last = now;
    pt.running = TRUE;
    pt.presents = 1;
    pt.lastLight = TRUE;   /* the first frame's time is not known */
    ptClockStart[0] = ptClock[0]; ptClockStart[1] = ptClock[1]; ptClockStart[2] = ptClock[2];
}

/* After the program's Present has returned. */
static void pt_present(void)
{
    LARGE_INTEGER now;
    LONGLONG dt;
    BOOL light;
    ULONG frameDraws;
    if (!ptLockMade || !pt.second.QuadPart) return;
    now.QuadPart = (LONGLONG)__rdtsc();
    EnterCriticalSection(&ptLock);
    light = pt.frameDraws < PT_SCENE_DRAWS;
    frameDraws = pt.frameDraws;
    pt.draws += pt.frameDraws;
    pt.frameDraws = 0;
    dt = now.QuadPart - pt.last.QuadPart;
    if (!pt.running || dt < 0 || dt >= 2 * pt.second.QuadPart) {
        pt_end_stretch();
        pt_begin(now);
        pt_keep_frame(now, frameDraws);
        LeaveCriticalSection(&ptLock);
        return;
    }
    ++pt.presents;
    pt_keep_frame(now, frameDraws);
    if (light || pt.lastLight) ++pt.lights;
    else {
        ULONG place = (ULONG)(dt * 10000 / pt.second.QuadPart);
        ++pt.scenes;
        ++pt.places[place < PT_PLACES ? place : PT_PLACES];
        pt.sceneTicks += dt;
        if (dt > pt.longest) pt.longest = dt;
        if (dt * 1000 > pt.second.QuadPart * 33) ++pt.over33;
        if (dt * 10 > pt.second.QuadPart) ++pt.over100;
    }
    pt.last = now;
    pt.lastLight = light;
    LeaveCriticalSection(&ptLock);
}

/* A device was made: what is presented next starts a stretch (as D7PACE at the first image). */
static void pt_device(void)
{
    if (!ptLockMade) return;
    EnterCriticalSection(&ptLock);
    pt_end_stretch();
    LeaveCriticalSection(&ptLock);
}

static void pt_attach(void)
{
    LARGE_INTEGER frequency, q0, q1;
    ULONGLONG t0, t1;
    InitializeCriticalSection(&ptLock);
    ptLockMade = TRUE;
    pt_clock_hooks();
    {
        char value[8];
        ptFrames = GetEnvironmentVariableA("D9TRACE_FRAMES", value, sizeof(value)) && value[0] == '1';
    }
    /* the time-stamp counter's rate, over 50 ms of the performance counter */
    if (!QueryPerformanceFrequency(&frequency) || !frequency.QuadPart) return;
    QueryPerformanceCounter(&q0);
    t0 = __rdtsc();
    Sleep(50);
    QueryPerformanceCounter(&q1);
    t1 = __rdtsc();
    if (q1.QuadPart > q0.QuadPart && t1 > t0)
        pt.second.QuadPart = (LONGLONG)((t1 - t0) * (ULONGLONG)frequency.QuadPart / (ULONGLONG)(q1.QuadPart - q0.QuadPart));
}

static void pt_detach(void)
{
    if (!ptLockMade) return;
    EnterCriticalSection(&ptLock);
    pt_end_stretch();
    LeaveCriticalSection(&ptLock);
}
