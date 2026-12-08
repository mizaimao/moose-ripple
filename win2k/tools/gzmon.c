/* gzmon: log a graphics card's clocks, temperature and fan once a second from GPU-Z's shared
 * memory (GPU-Z must be running), for card checks in a test machine.
 *
 *   gzmon <log file> [stop file]
 *
 * Each second one line goes to the log file (flushed at once, so the file can be read while
 * gzmon runs): the tick count, then the core, memory and shader clock, the temperature, the fan
 * in percent and in RPM, and the GPU load (blank when GPU-Z does not give the sensor). Every
 * fifth second the same line goes to COM1 as "GZ <line>"; if another program holds COM1 that
 * line is skipped. gzmon ends when the stop file exists. Field 5 of the line (counting the tick
 * as 1) is the temperature, which the host watches. */
#include <windows.h>
#include <stdio.h>

#pragma pack(push, 1)
typedef struct { WCHAR key[256]; WCHAR value[256]; } GZRECORD;
typedef struct { WCHAR name[256]; WCHAR unit[8]; UINT32 digits; double value; } GZSENSOR;
typedef struct { UINT32 version; volatile LONG busy; UINT32 lastUpdate; GZRECORD data[128]; GZSENSOR sensors[128]; } GZSHMEM;
#pragma pack(pop)

static const WCHAR *names[] = { L"GPU Clock", L"Memory Clock", L"Shader Clock", L"GPU Temperature",
                                L"Fan Speed (%)", L"Fan Speed (RPM)", L"GPU Load" };
enum { Names = sizeof(names) / sizeof(names[0]) };

static void field(char *out, size_t size, const GZSHMEM *m, const WCHAR *name)
{
    int i;
    out[0] = 0;
    for (i = 0; i < 128 && m->sensors[i].name[0]; ++i)
        if (!lstrcmpW(m->sensors[i].name, name)) { _snprintf(out, size, "%.1f", m->sensors[i].value); return; }
}

int main(int argc, char **argv)
{
    HANDLE map = NULL;
    const GZSHMEM *m = NULL;
    FILE *log;
    unsigned long n = 0;
    if (argc < 2) { fprintf(stderr, "gzmon <log file> [stop file]\n"); return 2; }
    log = fopen(argv[1], "a");
    if (!log) { fprintf(stderr, "gzmon: cannot open %s\n", argv[1]); return 1; }
    fprintf(log, "tick , core MHz , memory MHz , shader MHz , temperature C , fan %% , fan RPM , load %%\n");
    fflush(log);
    for (;; Sleep(1000), ++n) {
        char line[512], v[Names][32];
        int i, len;
        if (argc > 2 && GetFileAttributesA(argv[2]) != INVALID_FILE_ATTRIBUTES) break;
        if (!m) {
            map = OpenFileMappingA(FILE_MAP_READ, FALSE, "GPUZShMem");
            if (map) m = (const GZSHMEM *)MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
            if (!m) {
                if (map) { CloseHandle(map); map = NULL; }
            }
        }
        if (m) {
            for (i = 0; i < Names; ++i) field(v[i], sizeof(v[i]), m, names[i]);
            len = _snprintf(line, sizeof(line), "%lu , %s , %s , %s , %s , %s , %s , %s\n", (unsigned long)GetTickCount(),
                            v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
        } else
            len = _snprintf(line, sizeof(line), "%lu , no GPU-Z shared memory\n", (unsigned long)GetTickCount());
        if (len < 1) continue;
        fputs(line, log);
        fflush(log);
        if (n % 5 == 0) {
            HANDLE com = CreateFileA("COM1", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (com != INVALID_HANDLE_VALUE) {
                DWORD written;
                WriteFile(com, "GZ ", 3, &written, NULL);
                line[len - 1] = '\r';
                WriteFile(com, line, (DWORD)len, &written, NULL);
                WriteFile(com, "\n", 1, &written, NULL);
                CloseHandle(com);
            }
        }
    }
    if (m) UnmapViewOfFile(m);
    if (map) CloseHandle(map);
    fclose(log);
    return 0;
}
