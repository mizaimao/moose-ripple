/* glpace: frame times at an OpenGL program's buffer swap, for comparing OpenGL drivers (ours and
 * other virtual machines') the way d9trace and d8trace compare Direct3D ones. Copy it into the
 * program's folder as opengl32.dll, with the opengl32.dll the program would otherwise load beside
 * it as opengl32real.dll (the system's, or a virtual machine's own wrapper); every other export is
 * forwarded there. Each wglSwapBuffers (which GDI's SwapBuffers also calls) is timed, and
 * presents.log gets a PTPACE line per stretch (presenttime.h). Draw calls are not counted, so
 * every frame of a stretch is a scene frame: time a timedemo, not a menu. */
#include <windows.h>
#include "presenttime.h"

static BOOL (WINAPI *realSwap)(HDC);

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    (void)module; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) pt_attach();
    if (reason == DLL_PROCESS_DETACH) pt_detach();
    return TRUE;
}

BOOL WINAPI glpace_swap(HDC dc)
{
    BOOL done;
    if (!realSwap) {
        HMODULE m = LoadLibraryA("opengl32real.dll");
        realSwap = m ? (BOOL (WINAPI *)(HDC))GetProcAddress(m, "wglSwapBuffers") : NULL;
        if (!realSwap) { pt_write("opengl32real.dll missing\r\n"); return FALSE; }
    }
    done = realSwap(dc);
    pt.frameDraws = PT_SCENE_DRAWS;
    pt_present();
    return done;
}
