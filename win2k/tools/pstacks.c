/* pstacks: where a program's threads stand. For a program that lingers or hangs:
 *   pstacks 3DMark03.exe
 * prints, per thread, its state and wait reason, its processor times, and the code addresses
 * found on its stack as module+offset (a scan, not an unwind: stale addresses can appear),
 * and then the program's top-level windows, hidden ones too.
 * Lines start with PSTACKS. Development only. */
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    LARGE_INTEGER kernel, user, created;
    ULONG waitTime;
    PVOID start;
    HANDLE process, thread;
    LONG priority, basePriority;
    ULONG switches, state, waitReason;
} THREAD_INFO;

typedef struct {
    ULONG next, threads;
    LARGE_INTEGER reserved[3], created, user, kernel;
    USHORT nameLength, nameMaximum;
    PWSTR name;
    LONG basePriority;
    HANDLE pid;
} PROCESS_INFO;   /* the threads follow at offset 0xb8 on 32-bit Windows 2000 and XP */

typedef LONG (WINAPI *QUERY)(ULONG, PVOID, ULONG, PULONG);
typedef HANDLE (WINAPI *OPEN_THREAD)(DWORD, BOOL, DWORD);

static MODULEENTRY32 modules[256];
static int moduleCount;

static const MODULEENTRY32 *module_of(DWORD address)
{
    int i;
    for (i = 0; i < moduleCount; ++i)
        if (address >= (DWORD)(ULONG_PTR)modules[i].modBaseAddr &&
            address - (DWORD)(ULONG_PTR)modules[i].modBaseAddr < modules[i].modBaseSize) return &modules[i];
    return NULL;
}

static void stack(HANDLE process, DWORD tid, OPEN_THREAD open)
{
    static DWORD words[2048];
    CONTEXT c;
    SIZE_T got = 0;
    DWORD i, shown = 0;
    const MODULEENTRY32 *m;
    HANDLE t = open ? open(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid) : NULL;
    if (!t) { printf("PSTACKS   no access to the thread (%lu)\n", GetLastError()); return; }
    if (SuspendThread(t) == (DWORD)-1) { CloseHandle(t); return; }
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (GetThreadContext(t, &c)) {
        m = module_of(c.Eip);
        printf("PSTACKS   eip=%08lx %s+%lx esp=%08lx\n", c.Eip, m ? m->szModule : "?",
               m ? c.Eip - (DWORD)(ULONG_PTR)m->modBaseAddr : 0, c.Esp);
        ReadProcessMemory(process, (PVOID)(ULONG_PTR)c.Esp, words, sizeof(words), &got);
        if (!got) ReadProcessMemory(process, (PVOID)(ULONG_PTR)c.Esp, words, 4096 - (c.Esp & 4095), &got);
        for (i = 0; i < got / sizeof(DWORD) && shown < 40; ++i) {
            m = module_of(words[i]);
            if (!m) continue;
            printf("PSTACKS   +%03lx %s+%lx\n", i * 4, m->szModule, words[i] - (DWORD)(ULONG_PTR)m->modBaseAddr);
            ++shown;
        }
    }
    ResumeThread(t);
    CloseHandle(t);
}

static DWORD listedPid;

/* The program's top-level windows, hidden ones too: what a close would have to reach. */
static BOOL CALLBACK window(HWND w, LPARAM arg)
{
    DWORD pid = 0;
    char title[96], name[96];
    (void)arg;
    GetWindowThreadProcessId(w, &pid);
    if (pid != listedPid) return TRUE;
    title[0] = name[0] = 0;
    GetWindowTextA(w, title, sizeof(title));
    GetClassNameA(w, name, sizeof(name));
    printf("PSTACKS window=%08lx visible=%d enabled=%d owner=%08lx style=%08lx class=\"%s\" title=\"%s\"\n",
           (DWORD)(ULONG_PTR)w, IsWindowVisible(w) != 0, IsWindowEnabled(w) != 0,
           (DWORD)(ULONG_PTR)GetWindow(w, GW_OWNER), (DWORD)GetWindowLongA(w, GWL_STYLE), name, title);
    return TRUE;
}

int main(int argc, char **argv)
{
    static char buffer[1 << 20];
    QUERY query = (QUERY)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySystemInformation");
    OPEN_THREAD open = (OPEN_THREAD)GetProcAddress(GetModuleHandleA("kernel32.dll"), "OpenThread");
    PROCESSENTRY32 pe;
    HANDLE snap, process;
    DWORD pid = 0;
    ULONG offset = 0, i;
    if ((argc != 2 && argc != 4) || !query) {
        printf("PSTACKS usage: pstacks <program.exe> [<hex offset in the program> <hex bytes>]\n");
        return 2;
    }
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    pe.dwSize = sizeof(pe);
    if (Process32First(snap, &pe)) do {
        if (!lstrcmpiA(pe.szExeFile, argv[1])) pid = pe.th32ProcessID;
    } while (Process32Next(snap, &pe));
    CloseHandle(snap);
    if (!pid) { printf("PSTACKS %s is not running\n", argv[1]); return 1; }
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32 me;
        me.dwSize = sizeof(me);
        if (Module32First(snap, &me)) do {
            if (moduleCount < 256) modules[moduleCount++] = me;
        } while (Module32Next(snap, &me));
        CloseHandle(snap);
    }
    process = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (argc == 4) {   /* the program's own code as hex, for a disassembler on the host */
        static unsigned char bytes[4096];
        DWORD at = strtoul(argv[2], NULL, 16), length = strtoul(argv[3], NULL, 16);
        SIZE_T got = 0;
        if (length > sizeof(bytes)) length = sizeof(bytes);
        if (process && moduleCount)
            ReadProcessMemory(process, modules[0].modBaseAddr + at, bytes, length, &got);
        for (i = 0; i < got; ++i) {
            if (!(i % 32)) printf("%sPSTACKS code +%lx ", i ? "\n" : "", at + i);
            printf("%02x", bytes[i]);
        }
        printf("\nPSTACKS end\n");
        return got ? 0 : 1;
    }
    if (query(5, buffer, sizeof(buffer), NULL) < 0) { printf("PSTACKS no process list\n"); return 1; }
    for (;;) {
        PROCESS_INFO *p = (PROCESS_INFO *)(buffer + offset);
        if ((DWORD)(ULONG_PTR)p->pid == pid) {
            THREAD_INFO *t = (THREAD_INFO *)((char *)p + 0xb8);
            printf("PSTACKS %s pid=%lu threads=%lu modules=%d\n", argv[1], pid, p->threads, moduleCount);
            for (i = 0; i < p->threads; ++i, ++t) {
                const MODULEENTRY32 *m = module_of((DWORD)(ULONG_PTR)t->start);
                printf("PSTACKS thread=%lu state=%lu wait_reason=%lu kernel_ms=%lu user_ms=%lu switches=%lu start=%s+%lx\n",
                       (DWORD)(ULONG_PTR)t->thread, t->state, t->waitReason, (ULONG)(t->kernel.QuadPart / 10000),
                       (ULONG)(t->user.QuadPart / 10000), t->switches, m ? m->szModule : "?",
                       m ? (DWORD)(ULONG_PTR)t->start - (DWORD)(ULONG_PTR)m->modBaseAddr : (DWORD)(ULONG_PTR)t->start);
                if (process) stack(process, (DWORD)(ULONG_PTR)t->thread, open);
            }
            break;
        }
        if (!p->next) break;
        offset += p->next;
    }
    listedPid = pid;
    EnumWindows(window, 0);
    printf("PSTACKS end\n");
    return 0;
}
