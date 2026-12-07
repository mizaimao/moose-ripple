/*
 * The guest's clocks against the host's: once a second (by the guest's own Sleep) one line with
 * the performance counter (QPC), the tick count, timeGetTime, the processor's time stamp
 * counter and the system time, written to COM1 and to a file. The host stamps each COM1 line
 * as it arrives (QEMU -serial file:...), so the slope of each clock against host time shows a
 * clock that runs slow or fast, for instance while a benchmark loads the guest. COM1 is opened
 * with write timeouts, so a port another driver holds cannot stop the program; the file gets
 * every line in any case.
 *   clockwatch.exe SECONDS [FILE]       default 600 seconds, file clockwatch.txt
 * Line: "clockwatch n=N qpc_us=.. tick_ms=.. tgt_ms=.. tsc=.. sys_ms=.. com=0|1"
 * MIT licence (LICENSE at the repository root).
 */
#include <windows.h>
#include <mmsystem.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 600;
    const char *path = argc > 2 ? argv[2] : "clockwatch.txt";
    LARGE_INTEGER freq, start, now;
    FILETIME ft;
    COMMTIMEOUTS timeouts = {0};
    HANDLE com;
    FILE *f = fopen(path, "wb");
    char line[256];
    unsigned n;

    if (!f || !QueryPerformanceFrequency(&freq)) {
        return 1;
    }
    com = CreateFileA("\\\\.\\COM1", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (com != INVALID_HANDLE_VALUE) {
        timeouts.WriteTotalTimeoutConstant = 200;
        SetCommTimeouts(com, &timeouts);
    }
    fprintf(f, "clockwatch qpc_frequency=%lld com1=%s\r\n", freq.QuadPart,
            com != INVALID_HANDLE_VALUE ? "open" : "unavailable");
    fflush(f);
    QueryPerformanceCounter(&start);
    for (n = 0; n <= seconds; ++n) {
        DWORD written = 0;
        int sent = 0;
        ULARGE_INTEGER sys;

        QueryPerformanceCounter(&now);
        GetSystemTimeAsFileTime(&ft);
        sys.LowPart = ft.dwLowDateTime;
        sys.HighPart = ft.dwHighDateTime;
        _snprintf(line, sizeof line,
                  "clockwatch n=%u qpc_us=%lld tick_ms=%lu tgt_ms=%lu tsc=%llu sys_ms=%llu",
                  n, (now.QuadPart - start.QuadPart) * 1000000 / freq.QuadPart,
                  (unsigned long)GetTickCount(), (unsigned long)timeGetTime(),
                  (unsigned long long)__rdtsc(), (unsigned long long)(sys.QuadPart / 10000));
        line[sizeof line - 1] = 0;
        if (com != INVALID_HANDLE_VALUE) {
            char out[272];
            int len = _snprintf(out, sizeof out, "%s\r\n", line);
            sent = len > 0 && WriteFile(com, out, (DWORD)len, &written, NULL) && written == (DWORD)len;
        }
        fprintf(f, "%s com=%d\r\n", line, sent);
        fflush(f);
        if (n < seconds) {
            Sleep(1000);
        }
    }
    if (com != INVALID_HANDLE_VALUE) {
        CloseHandle(com);
    }
    fclose(f);
    return 0;
}
