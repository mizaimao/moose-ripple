/* psample: where a program's threads spend processor time, sampled from inside the guest.
 *   psample 3DMark03.exe [seconds [interval_ms [block_seconds]]]
 * Waits for the program, then every interval (default 5 ms) suspends each of its threads,
 * reads its instruction pointer and resumes it. A sample counts only if the thread has used
 * processor time since the last one. Per block (default 5 s) it prints the user and kernel
 * time the process used (exact, from the thread times) and the samples by module; a thread
 * inside a system call counts for the module that called into the system DLLs (first return
 * address on its stack outside ntdll, kernel32, user32 and gdi32), marked "sys<". The
 * busiest 4 KB pages follow, and for the samples inside a system call the system DLL function
 * the program called ("PSAMPLE call gdi32.dll!DdEntry11+c(nt=1067) 120": nearest export, offset, and the system
 * call's number when the address follows a stub). Unlike samples taken through QEMU's monitor these do not favour
 * instructions that leave to the host. Lines start with PSAMPLE. Development only. */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef HANDLE (WINAPI *OPEN_THREAD)(DWORD, BOOL, DWORD);
enum { MaxModules = 256, MaxThreads = 64, MaxPages = 4096 };
static MODULEENTRY32 modules[MaxModules];
static int moduleCount;
static struct { DWORD id; HANDLE h; ULONGLONG used; } threads[MaxThreads];
static int threadCount;
static struct { int module; int sys; DWORD page; DWORD count; } pages[MaxPages];
static int pageCount;
static DWORD byModule[MaxModules + 1][2];

/* The system calls sampled: the innermost return address in a system DLL, named by the nearest
 * export below it in this process's copy of that DLL (system DLLs load at the same address in
 * every process). */
enum { MaxCalls = 64 };
static struct { DWORD address; char name[80]; DWORD count; } calls[MaxCalls];
static int callCount;

static void name_call(DWORD address, const char *dll, char *name, size_t room)
{
    HMODULE h = LoadLibraryA(dll);
    const BYTE *base = (const BYTE *)h;
    const IMAGE_NT_HEADERS *nt;
    const IMAGE_EXPORT_DIRECTORY *x;
    const DWORD *names, *functions;
    const WORD *ordinals;
    DWORD i, best = 0, rva;
    const char *found = "?";
    _snprintf(name, room, "%s+%lx", dll, h ? address - (DWORD)(ULONG_PTR)h : address);
    name[room - 1] = 0;
    if (!h || address < (DWORD)(ULONG_PTR)h) return;
    nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
    if (!rva) return;
    x = (const IMAGE_EXPORT_DIRECTORY *)(base + rva);
    names = (const DWORD *)(base + x->AddressOfNames);
    functions = (const DWORD *)(base + x->AddressOfFunctions);
    ordinals = (const WORD *)(base + x->AddressOfNameOrdinals);
    for (i = 0; i < x->NumberOfNames; ++i) {
        DWORD f = functions[ordinals[i]];
        if (f <= address - (DWORD)(ULONG_PTR)h && f >= best) { best = f; found = (const char *)(base + names[i]); }
    }
    /* A system call stub starts "mov eax, number" 12 bytes before its return address. */
    if (address - (DWORD)(ULONG_PTR)h >= 12 && ((const BYTE *)(ULONG_PTR)address)[-12] == 0xb8)
        _snprintf(name, room, "%s!%s+%lx(nt=%lx)", dll, found, address - (DWORD)(ULONG_PTR)h - best,
                  *(const DWORD *)((const BYTE *)(ULONG_PTR)address - 11));
    else _snprintf(name, room, "%s!%s+%lx", dll, found, address - (DWORD)(ULONG_PTR)h - best);
    name[room - 1] = 0;
}

static void count_call(DWORD address, const char *dll)
{
    int i;
    for (i = 0; i < callCount && calls[i].address != address; ++i) {}
    if (i == callCount) {
        if (callCount == MaxCalls) return;
        calls[i].address = address; calls[i].count = 0;
        name_call(address, dll, calls[i].name, sizeof(calls[i].name));
        ++callCount;
    }
    ++calls[i].count;
}

static int module_of(DWORD a)
{
    int i;
    for (i = 0; i < moduleCount; ++i)
        if (a - (DWORD)(ULONG_PTR)modules[i].modBaseAddr < modules[i].modBaseSize) return i;
    return MaxModules;
}

static int system_dll(int m)
{
    static const char *names[] = { "ntdll.dll", "kernel32.dll", "user32.dll", "gdi32.dll" };
    int i;
    if (m == MaxModules) return 0;
    for (i = 0; i < 4; ++i) if (!lstrcmpiA(modules[m].szModule, names[i])) return 1;
    return 0;
}

static void load_modules(DWORD pid)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    MODULEENTRY32 me;
    if (snap == INVALID_HANDLE_VALUE) return;
    moduleCount = 0;
    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) do { if (moduleCount < MaxModules) modules[moduleCount++] = me; } while (Module32Next(snap, &me));
    CloseHandle(snap);
}

static void load_threads(DWORD pid, OPEN_THREAD open)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te;
    int i;
    if (snap == INVALID_HANDLE_VALUE) return;
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) do {
        if (te.th32OwnerProcessID != pid) continue;
        for (i = 0; i < threadCount && threads[i].id != te.th32ThreadID; ++i) {}
        if (i < threadCount || threadCount == MaxThreads) continue;
        threads[i].h = open(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!threads[i].h) continue;
        threads[i].id = te.th32ThreadID;
        threads[i].used = 0;
        ++threadCount;
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
}

static ULONGLONG ft(const FILETIME *f) { return ((ULONGLONG)f->dwHighDateTime << 32) | f->dwLowDateTime; }

static void count(int module, int sys, DWORD address)
{
    DWORD page = address >> 12;
    int i;
    ++byModule[module][sys];
    for (i = 0; i < pageCount && !(pages[i].page == page && pages[i].sys == sys); ++i) {}
    if (i == pageCount) {
        if (pageCount == MaxPages) return;
        pages[i].module = module; pages[i].sys = sys; pages[i].page = page; pages[i].count = 0;
        ++pageCount;
    }
    ++pages[i].count;
}

static int by_count(const void *a, const void *b)
{
    return (int)((const DWORD *)b)[3] - (int)((const DWORD *)a)[3];
}

int main(int argc, char **argv)
{
    OPEN_THREAD open = (OPEN_THREAD)GetProcAddress(GetModuleHandleA("kernel32.dll"), "OpenThread");
    int seconds = argc > 2 ? atoi(argv[2]) : 600, interval = argc > 3 ? atoi(argv[3]) : 5, block = argc > 4 ? atoi(argv[4]) : 5;
    PROCESSENTRY32 pe;
    HANDLE snap, process;
    DWORD pid = 0, start, blockStart, samples = 0, idle = 0;
    FILETIME c, e, k, u;
    ULONGLONG k0 = 0, u0 = 0;
    int i, tries;
    if (argc < 2 || !open) { printf("PSAMPLE usage: psample <program.exe> [seconds [interval_ms [block_seconds]]]\n"); return 2; }
    for (tries = 0; !pid && tries < 600; ++tries) {
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        pe.dwSize = sizeof(pe);
        if (Process32First(snap, &pe)) do { if (!lstrcmpiA(pe.szExeFile, argv[1])) pid = pe.th32ProcessID; } while (Process32Next(snap, &pe));
        CloseHandle(snap);
        if (!pid) Sleep(500);
    }
    process = pid ? OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, pid) : NULL;
    if (!process) { printf("PSAMPLE %s not found\n", argv[1]); return 1; }
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    printf("PSAMPLE begin %s pid=%lu interval_ms=%d block_s=%d\n", argv[1], pid, interval, block);
    start = blockStart = GetTickCount();
    if (GetProcessTimes(process, &c, &e, &k, &u)) { k0 = ft(&k); u0 = ft(&u); }
    load_modules(pid);
    load_threads(pid, open);
    for (;;) {
        DWORD now, code;
        Sleep(interval);
        for (i = 0; i < threadCount; ++i) {
            static DWORD words[512];
            CONTEXT ctx;
            ULONGLONG used;
            SIZE_T got = 0;
            DWORD w;
            int m;
            if (!GetThreadTimes(threads[i].h, &c, &e, &k, &u)) continue;
            used = ft(&k) + ft(&u);
            if (used == threads[i].used) { ++idle; continue; }
            threads[i].used = used;
            if (SuspendThread(threads[i].h) == (DWORD)-1) continue;
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(threads[i].h, &ctx)) {
                m = module_of(ctx.Eip);
                if (system_dll(m)) {
                    ReadProcessMemory(process, (PVOID)(ULONG_PTR)ctx.Esp, words, sizeof(words), &got);
                    if (!got) ReadProcessMemory(process, (PVOID)(ULONG_PTR)ctx.Esp, words, 4096 - (ctx.Esp & 4095), &got);
                    for (w = 0; w < got / 4; ++w) {
                        int cm = module_of(words[w]);
                        if (cm != MaxModules && !system_dll(cm)) {
                            DWORD v;
                            count(cm, 1, words[w]);
                            /* the system call stub it is in: the innermost return address in a system DLL */
                            for (v = 0; v < w; ++v) {
                                int sm = module_of(words[v]);
                                if (sm != MaxModules && system_dll(sm)) { count_call(words[v], modules[sm].szModule); break; }
                            }
                            break;
                        }
                    }
                    if (w == got / 4) count(m, 0, ctx.Eip);
                } else count(m, 0, ctx.Eip);
                ++samples;
            }
            ResumeThread(threads[i].h);
        }
        now = GetTickCount();
        if (now - blockStart >= (DWORD)block * 1000 || !GetExitCodeProcess(process, &code) || code != STILL_ACTIVE ||
            now - start >= (DWORD)seconds * 1000) {
            ULONGLONG k1 = k0, u1 = u0;
            if (GetProcessTimes(process, &c, &e, &k, &u)) { k1 = ft(&k); u1 = ft(&u); }
            printf("PSAMPLE block t=%lu ms=%lu user_ms=%lu kernel_ms=%lu samples=%lu idle=%lu\n", (now - start) / 1000,
                   now - blockStart, (DWORD)((u1 - u0) / 10000), (DWORD)((k1 - k0) / 10000), samples, idle);
            for (i = 0; i <= MaxModules; ++i) {
                if (byModule[i][0]) printf("PSAMPLE in %s %lu\n", i == MaxModules ? "(no module)" : modules[i].szModule, byModule[i][0]);
                if (byModule[i][1]) printf("PSAMPLE sys< %s %lu\n", i == MaxModules ? "(no module)" : modules[i].szModule, byModule[i][1]);
            }
            qsort(pages, pageCount, sizeof(pages[0]), by_count);
            for (i = 0; i < pageCount && i < 10; ++i)
                printf("PSAMPLE page %s%s+%lx %lu\n", pages[i].sys ? "sys< " : "", pages[i].module == MaxModules ? "(no module)" :
                       modules[pages[i].module].szModule, pages[i].module == MaxModules ? pages[i].page << 12 :
                       (pages[i].page << 12) - (DWORD)(ULONG_PTR)modules[pages[i].module].modBaseAddr, pages[i].count);
            for (i = 0; i < callCount; ++i)
                if (calls[i].count) { printf("PSAMPLE call %s %lu\n", calls[i].name, calls[i].count); calls[i].count = 0; }
            fflush(stdout);
            memset(byModule, 0, sizeof(byModule));
            pageCount = 0; samples = idle = 0; k0 = k1; u0 = u1; blockStart = now;
            load_modules(pid);
            load_threads(pid, open);
            if (!GetExitCodeProcess(process, &code) || code != STILL_ACTIVE || now - start >= (DWORD)seconds * 1000) break;
        }
    }
    printf("PSAMPLE end\n");
    return 0;
}
