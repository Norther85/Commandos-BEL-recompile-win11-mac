/*
 * Commandos: Behind Enemy Lines - static recompilation host.
 *
 * A 32-bit host on pcrecomp's runtime/native32 (the native bridge, callbacks
 * and machine lock; see its header), laid out like discworld-recomp's and
 * shogo-recomp's. One guest module, lifted: COMANDOS.EXE (Pyro Studios, 1998,
 * MSVC), at its linked base 0x00400000. Its other DLLs are Windows' own and
 * the game's Miles Sound System (mss32.dll), which is loaded natively from
 * the game folder.
 *
 * This file:
 *   - maps and binds the exe, and enters it on a thread with a large stack;
 *   - the loader's shims, so the guest sees its own module as the game's exe;
 *   - the picture: each blit to the primary can be taken
 *     (native32_on_present_take) and shown by pcrecomp's presenter, or with
 *     --classic the game draws itself;
 *   - diagnostics: crash reports (commandos_crash.log), a watchdog, --shot.
 *
 * Linked at /BASE:0x60000000 (CMakeLists.txt) so 0x00400000 is free.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dbghelp.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")

#include "native32.h"
#include "recomp_trace.h"
#include "present/present.h"

/* ---- the guest module: same base as tools/rebase.py ---------------------- */
#define EXE_NAME "Comandos.exe"
#define EXE_BASE 0x00400000u

static char g_game_dir[MAX_PATH];
static char g_host_dir[MAX_PATH];
static char g_guest_cmdline[1024];
static DWORD g_watchdog_s;
static int g_classic;                /* --classic: the game's own blits, no presenter */
static int g_bpp;                    /* --bpp N: relaunch under Windows' N-bit colour layer */

#define ARG(n) MEM32(g_esp + 4 + 4 * (n))

static IMAGE_NT_HEADERS32* nt_of(uint32_t base) {
    uint8_t* b = (uint8_t*)(uintptr_t)base;
    return (IMAGE_NT_HEADERS32*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
}

static int is_exe_name(const char* path) {
    const char* p = path;
    for (const char* s = path; *s; s++)
        if (*s == '\\' || *s == '/' || *s == ':') p = s + 1;
    return !_stricmp(p, EXE_NAME);
}

/* ---- the loader's shims (stdcall, arguments from g_esp) ----------------- */

static void shim_GetModuleHandleA(void) {
    const char* name = (const char*)(uintptr_t)ARG(0);
    g_eax = (!name || is_exe_name(name)) ? EXE_BASE : (uint32_t)(uintptr_t)GetModuleHandleA(name);
    g_esp += 4 + 1 * 4;
}

static void shim_GetModuleFileNameA(void) {
    char* out = (char*)(uintptr_t)ARG(1);
    uint32_t size = ARG(2);
    if (!ARG(0) || ARG(0) == EXE_BASE) {
        char path[MAX_PATH];
        _snprintf(path, sizeof path - 1, "%s\\%s", g_game_dir, EXE_NAME);
        path[MAX_PATH - 1] = 0;
        uint32_t len = (uint32_t)strlen(path);
        if (size) {
            uint32_t k = len < size ? len : size - 1;
            memcpy(out, path, k);
            out[k] = 0;
            len = k;
        }
        g_eax = len;
    } else {
        g_eax = GetModuleFileNameA((HMODULE)(uintptr_t)ARG(0), out, size);
    }
    g_esp += 4 + 3 * 4;
}

/* A message box is logged as well as shown: the game's errors (a missing
 * CD, a failed video mode) are what a test run needs to see. */
static void shim_MessageBoxA(void) {
    fprintf(stderr, "[messagebox] %s: %s\n", (char*)(uintptr_t)ARG(2), (char*)(uintptr_t)ARG(1));
    g_eax = MessageBoxA((HWND)(uintptr_t)ARG(0), (char*)(uintptr_t)ARG(1), (char*)(uintptr_t)ARG(2), ARG(3));
    g_esp += 4 + 4 * 4;
}

/* The game's own exit: logged with where it came from, then the real call. */
static void shim_ExitProcess(void) {
    fprintf(stderr, "[exit] ExitProcess(%u) in sub_%08X, last native call %s\n", ARG(0), g_cur_func, g_cur_import);
    fflush(stderr);
    ExitProcess(ARG(0));
}

/* ---- the CD ---------------------------------------------------------------
 * The game looks for its CD at start of a mission: GetDriveTypeA on A: to Z:,
 * and on the first CD-ROM it opens X:\TBTP.AFP (and BBVN.AFP), seeks some
 * 696 MB in and checks one byte (the decoys' extents run into the disc's
 * second data track). One free letter is made a CD-ROM here, and paths on it
 * are the extracted disc (--cd DIR, default: the folder above the game's
 * real folder), where tools/make_afp.py put the decoys back with those
 * bytes. */
static char g_cd_dir[MAX_PATH];
static char g_cd_letter;

static void cd_setup(void) {
    if (!g_cd_dir[0]) {
        HANDLE h = CreateFileA(g_game_dir, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS, NULL);
        char real[MAX_PATH];
        if (h != INVALID_HANDLE_VALUE &&
            GetFinalPathNameByHandleA(h, real, sizeof real, FILE_NAME_NORMALIZED) && real[0]) {
            const char* r = !strncmp(real, "\\\\?\\", 4) ? real + 4 : real;
            strcpy_s(g_cd_dir, sizeof g_cd_dir, r);
            char* s = strrchr(g_cd_dir, '\\');
            if (s) *s = 0;
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    DWORD used = GetLogicalDrives();
    for (char c = 'D'; c <= 'Z'; c++)
        if (!(used & (1u << (c - 'A')))) { g_cd_letter = c; break; }
    char probe[MAX_PATH];
    _snprintf(probe, sizeof probe - 1, "%s\\TBTP.AFP", g_cd_dir);
    probe[sizeof probe - 1] = 0;
    printf("  CD: %c: is %s%s\n", g_cd_letter, g_cd_dir,
           GetFileAttributesA(probe) == INVALID_FILE_ATTRIBUTES ? "  (no TBTP.AFP there: run tools/make_afp.py)" : "");
}

/* A path on the virtual drive, made a path in the disc folder (out), or 0. */
static int cd_path(const char* p, char* out, size_t n) {
    if (!g_cd_letter || !p || (p[0] & ~0x20) != g_cd_letter || p[1] != ':') return 0;
    const char* rest = p + 2;
    while (*rest == '\\' || *rest == '/') rest++;
    _snprintf(out, n - 1, "%s\\%s", g_cd_dir, rest);
    out[n - 1] = 0;
    return 1;
}

static void shim_GetDriveTypeA(void) {
    const char* root = (const char*)(uintptr_t)ARG(0);
    if (root && g_cd_letter && (root[0] & ~0x20) == g_cd_letter) g_eax = DRIVE_CDROM;
    else g_eax = GetDriveTypeA(root);
    g_esp += 4 + 1 * 4;
}
static void shim_CreateFileA(void) {
    char alt[MAX_PATH];
    const char* p = (const char*)(uintptr_t)ARG(0);
    if (cd_path(p, alt, sizeof alt)) p = alt;
    g_eax = (uint32_t)(uintptr_t)CreateFileA(p, ARG(1), ARG(2), (LPSECURITY_ATTRIBUTES)(uintptr_t)ARG(3), ARG(4),
                                             ARG(5), (HANDLE)(uintptr_t)ARG(6));
    /* The saves: every file opened for writing, and every open that fails. */
    if ((ARG(1) & GENERIC_WRITE) || g_eax == (uint32_t)-1)
        fprintf(stderr, "[file] %s %s (disposition %u)%s%lu\n", (ARG(1) & GENERIC_WRITE) ? "write" : "read", p, ARG(4),
                g_eax == (uint32_t)-1 ? ": failed, error " : ": ok ", g_eax == (uint32_t)-1 ? GetLastError() : 0ul);
    g_esp += 4 + 7 * 4;
}
static void shim_FindFirstFileA(void) {
    char alt[MAX_PATH];
    const char* p = (const char*)(uintptr_t)ARG(0);
    if (cd_path(p, alt, sizeof alt)) p = alt;
    g_eax = (uint32_t)(uintptr_t)FindFirstFileA(p, (WIN32_FIND_DATAA*)(uintptr_t)ARG(1));
    g_esp += 4 + 2 * 4;
}

static void shim_SetUnhandledExceptionFilter(void);
static void shim_PeekMessageA(void);
static void shim_GetCursorPos(void);
static void shim_SetCursorPos(void);
static void shim_WindowFromPoint(void);
static void shim_ClientToScreen(void);
static void shim_GetSystemMetrics(void);
static void shim_GetClientRect(void);
static void shim_GetWindowRect(void);
static void shim_SetWindowPos(void);
static void shim_MoveWindow(void);
static void shim_SetWindowLongA(void);
static native32_shim_t g_shims[] = {
    { "ExitProcess", shim_ExitProcess },
    { "GetModuleHandleA", shim_GetModuleHandleA },
    { "GetModuleFileNameA", shim_GetModuleFileNameA },
    { "MessageBoxA", shim_MessageBoxA },
    { "SetUnhandledExceptionFilter", shim_SetUnhandledExceptionFilter },
    { "GetDriveTypeA", shim_GetDriveTypeA },
    { "CreateFileA", shim_CreateFileA },
    { "FindFirstFileA", shim_FindFirstFileA },
    /* the window, while the presenter shows the game (see "the picture") */
    { "PeekMessageA", shim_PeekMessageA },
    { "GetCursorPos", shim_GetCursorPos },
    { "SetCursorPos", shim_SetCursorPos },
    { "WindowFromPoint", shim_WindowFromPoint },
    { "ClientToScreen", shim_ClientToScreen },
    { "GetSystemMetrics", shim_GetSystemMetrics },
    { "GetClientRect", shim_GetClientRect },
    { "GetWindowRect", shim_GetWindowRect },
    { "SetWindowPos", shim_SetWindowPos },
    { "MoveWindow", shim_MoveWindow },
    { "SetWindowLongA", shim_SetWindowLongA },
};

/* ---- the registry --------------------------------------------------------
 * HKLM\SOFTWARE\Pyro\Commandos\1.0 is what the original installer wrote
 * (INSTALL\setup.ins): DirCd, where the CD is, and DirIns, where the game was
 * installed. Without the key the game stops at start-up with "DIRECTX 5 NOT
 * FOUND". It is served from commandos.reg beside the host (native32_registry),
 * made on the first run; nothing is written to the real registry. */
static void reg_escape(char* out, size_t n, const char* in) {
    size_t k = 0;
    for (; *in && k + 2 < n; in++) {
        if (*in == '\\' || *in == '"') out[k++] = '\\';
        out[k++] = *in;
    }
    out[k] = 0;
}

static int registry_setup(void) {
    char file[MAX_PATH];
    _snprintf(file, sizeof file - 1, "%s\\commandos.reg", g_host_dir);
    file[sizeof file - 1] = 0;
    if (GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) {
        char dir[2 * MAX_PATH];
        reg_escape(dir, sizeof dir, g_game_dir);
        FILE* f = fopen(file, "w");
        if (!f) { fprintf(stderr, "cannot write %s\n", file); return 0; }
        fprintf(f, "REGEDIT4\n\n[HKEY_LOCAL_MACHINE\\SOFTWARE\\Pyro\\Commandos\\1.0]\n"
                   "\"DirCd\"=\"%s\\\\\"\n\"DirIns\"=\"%s\\\\\"\n\n", dir, dir);
        fclose(f);
        printf("  made %s\n", file);
    }
    return native32_registry(file);
}

/* ---- the picture: pcrecomp's presenter ----------------------------------- */
present_hooks present_title = {
    .name = "Commandos: Behind Enemy Lines", .ini = "commandos.ini", .section = "display",
    .shape_w = 4, .shape_h = 3,
};

static uint32_t* g_frame;            /* the last picture, 0x00RRGGBB */
static int g_frame_w, g_frame_h;
static HWND g_game_hwnd;
static unsigned g_frames;

static BOOL CALLBACK find_game_window(HWND w, LPARAM out) {
    DWORD pid;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && !GetParent(w)) { *(HWND*)out = w; return FALSE; }
    return TRUE;
}

static int mask_shift(uint32_t m) { int s = 0; while (m && !(m & 1)) m >>= 1, s++; return s; }
static int mask_bits(uint32_t m) { int b = 0; m >>= mask_shift(m); while (m & 1) m >>= 1, b++; return b; }
static uint32_t expand(uint32_t v, uint32_t m) {
    int b = mask_bits(m);
    v = (v & m) >> mask_shift(m);
    return b >= 8 ? v >> (b - 8) : (v << (8 - b)) | (v >> (2 * b - 8 > 0 ? 2 * b - 8 : 0));
}

/* Always active. The game stops while WM_ACTIVATEAPP says it is not the
 * active application (its window object's +0x380, sub_005B5100) and, on the
 * next activation, releases and remakes every surface: right for an exclusive
 * full-screen game, wrong for one in a window beside others (and a window
 * that started behind another never ran at all). So ahead of the presenter's
 * and the game's procedures, a deactivation is not passed on, and the game is
 * told once that it is active. */
static WNDPROC g_active_proc;
static LRESULT CALLBACK active_proc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_ACTIVATEAPP && !wp) return 0;
    /* The window's size and place are the presenter's (F11, a drag): the
     * game, which holds its full-screen window at 640x480, does not see them
     * asked for (F11 moved the window to the corner and left it small). */
    if (m == WM_WINDOWPOSCHANGING || m == WM_GETMINMAXINFO || m == WM_SIZING || m == WM_NCCALCSIZE)
        return DefWindowProcA(h, m, wp, lp);
    return CallWindowProcA(g_active_proc, h, m, wp, lp);
}
static void keep_active(HWND w) {
    g_active_proc = (WNDPROC)SetWindowLongPtrA(w, GWLP_WNDPROC, (LONG_PTR)active_proc);
    PostMessageA(w, WM_ACTIVATEAPP, TRUE, 0);   /* through the game's loop, on its thread */
}

/* The presenter's thread. Showing a frame (Direct3D's Present) waits for the
 * display when frames come faster than it takes them, and on the game's
 * thread that held the game to the display's rate or worse (fast at first,
 * then slowing almost to a stop). So the game's thread only copies the frame
 * (g_frame, under g_pcs) and wakes this thread, which shows the newest. */
static CRITICAL_SECTION g_pcs;
static HANDLE g_pev, g_pthread;
static DWORD WINAPI presenter_thread(void* arg) {
    (void)arg;
    uint32_t* buf = NULL;
    int bw = 0, bh = 0;
    for (;;) {
        WaitForSingleObject(g_pev, INFINITE);
        EnterCriticalSection(&g_pcs);
        HWND hw = g_game_hwnd;
        int w = g_frame_w, h = g_frame_h;
        if (w != bw || h != bh) { free(buf); buf = (uint32_t*)malloc((size_t)w * h * 4); bw = w, bh = h; }
        if (buf && g_frame) memcpy(buf, g_frame, (size_t)w * h * 4);
        LeaveCriticalSection(&g_pcs);
        if (!hw || !buf) continue;
        present_frame f = { buf, w, h, 32, w * 4, NULL, 0, 0 };
        present_show(hw, &f);
    }
    return 0;
}

/* The blit of the back buffer to the primary: copy what it covers into the
 * frame, convert, and show the whole frame. 16- and 32-bit surfaces only; an
 * 8-bit one is left to the game's own blit (returns 0). */
static int take_present(void* surface, int version, const void* src_rect) {
    typedef HRESULT (WINAPI *lock_t)(void*, RECT*, void*, DWORD, HANDLE);
    typedef HRESULT (WINAPI *unlock_t)(void*, RECT*);
    void** vt = *(void***)surface;
    if (!vt) return 0;   /* released while a frame was pending (the game quitting) */
    uint8_t d[0x7C] = { 0 };
    *(DWORD*)d = version >= 4 ? 0x7C : 0x6C;
    /* No DDLOCK_WAIT: the game may hold its own lock on this surface (the
     * windowed stand-in primary) while it pumps messages, and a waiting lock
     * on the same thread never returns. Busy: no frame this time. */
    if (((lock_t)vt[25])(surface, NULL, d, 0x10 /* READONLY */ | 0x800 /* NOSYSLOCK */, NULL) < 0) return 0;
    int h = *(int*)(d + 0x08), w = *(int*)(d + 0x0C), pitch = *(int*)(d + 0x10);
    const uint8_t* px = *(const uint8_t**)(d + 0x24);
    uint32_t bits = *(uint32_t*)(d + 0x54), rm = *(uint32_t*)(d + 0x58), gm = *(uint32_t*)(d + 0x5C),
             bm = *(uint32_t*)(d + 0x60);
    if (g_frames++ == 0)
        fprintf(stderr, "[present] %dx%d %ubpp masks %08X %08X %08X\n", w, h, bits, rm, gm, bm);
    if (bits != 16 && bits != 32) {
        ((unlock_t)vt[32])(surface, NULL);
        return 0;
    }
    if (!g_pev) { InitializeCriticalSection(&g_pcs); g_pev = CreateEventA(NULL, FALSE, FALSE, NULL); }
    EnterCriticalSection(&g_pcs);
    if (w != g_frame_w || h != g_frame_h) {
        free(g_frame);
        g_frame = (uint32_t*)calloc((size_t)w * h, 4);
        g_frame_w = w, g_frame_h = h;
    }
    RECT r = { 0, 0, w, h };
    if (src_rect) {
        r = *(const RECT*)src_rect;
        if (r.left < 0) r.left = 0;
        if (r.top < 0) r.top = 0;
        if (r.right > w) r.right = w;
        if (r.bottom > h) r.bottom = h;
    }
    /* 16 bits: through a table of all 65536 pixels, made once per format
     * (the masks worked out per pixel cost some 7 ms a frame). */
    static uint32_t* lut;
    static uint32_t lut_rm, lut_gm, lut_bm;
    if (bits == 16 && (!lut || lut_rm != rm || lut_gm != gm || lut_bm != bm)) {
        if (!lut) lut = (uint32_t*)malloc(65536 * 4);
        for (uint32_t v = 0; v < 65536; v++) lut[v] = (expand(v, rm) << 16) | (expand(v, gm) << 8) | expand(v, bm);
        lut_rm = rm, lut_gm = gm, lut_bm = bm;
    }
    for (int y = r.top; y < r.bottom; y++) {
        const uint8_t* row = px + (size_t)y * pitch;
        uint32_t* o = g_frame + (size_t)y * w;
        if (bits == 16) {
            const uint16_t* s = (const uint16_t*)row;
            for (int x = r.left; x < r.right; x++) o[x] = lut[s[x]];
        } else {
            const uint32_t* s = (const uint32_t*)row;
            for (int x = r.left; x < r.right; x++) o[x] = s[x] & 0xFFFFFFu;
        }
    }
    LeaveCriticalSection(&g_pcs);
    ((unlock_t)vt[32])(surface, NULL);
    /* The game may make a new window (its own one per display mode): the
     * presenter follows whichever is the game's now. */
    if (g_game_hwnd && !IsWindow(g_game_hwnd)) g_game_hwnd = NULL, g_active_proc = NULL;
    if (!g_game_hwnd) {
        EnumWindows(find_game_window, (LPARAM)&g_game_hwnd);
        if (g_game_hwnd) fprintf(stderr, "[host] the game's window: %p\n", (void*)g_game_hwnd);
    }
    if (!g_game_hwnd) return 0;
    if (!g_pthread) {
        /* The first frame here: the presenter takes the window over on the
         * window's own thread; from then on its thread shows the frames. */
        present_frame f = { g_frame, w, h, 32, w * 4, NULL, 0, 0 };   /* square pixels */
        present_show(g_game_hwnd, &f);
        g_pthread = CreateThread(NULL, 0, presenter_thread, NULL, 0, NULL);
    } else
        SetEvent(g_pev);
    if (g_present_owns_window && !g_active_proc) keep_active(g_game_hwnd);
    return 1;
}

/* The window. Commandos is an exclusive full-screen game: it takes its window
 * to be the whole 640x480 screen at (0, 0), reads the pointer in screen
 * pixels, and sizes its window to the screen. Kept in a window
 * (native32_dd_windowed) and scaled by the presenter, it is told just that:
 * the pointer in frame pixels, the screen and its window the frame's size,
 * and its own moves of the window ignored. Before the presenter has the
 * window (and with --classic) every call is the real one. */
static int ours(HWND w) {
    if (g_classic || !g_present_owns_window || !g_game_hwnd) return 0;
    return !w || w == g_game_hwnd;
}
static int frame_w(void) { return g_frame_w ? g_frame_w : 640; }
static int frame_h(void) { return g_frame_h ? g_frame_h : 480; }

/* A frame drawn since the last present goes out once per pass of the game's loop. */
static volatile LONG g_peeks;
static void shim_PeekMessageA(void) {
    InterlockedIncrement(&g_peeks);
    if (!g_classic) native32_dd_flush();
    void* msg = (void*)(uintptr_t)ARG(0);
    void* w = (void*)(uintptr_t)ARG(1);
    unsigned lo = ARG(2), hi = ARG(3), rm = ARG(4);
    g_eax = (uint32_t)native32_peek_message(msg, w, lo, hi, rm);   /* other guest threads may run meanwhile */
    g_esp += 4 + 5 * 4;
}
static void shim_GetCursorPos(void) {
    POINT* p = (POINT*)(uintptr_t)ARG(0);
    g_eax = GetCursorPos(p);
    if (g_eax && ours(NULL)) {
        int x, y;
        ScreenToClient(g_game_hwnd, p);
        x = p->x, y = p->y;
        if (present_client_to_frame(g_game_hwnd, &x, &y)) p->x = x, p->y = y;
    }
    g_esp += 4 + 1 * 4;
}
/* Frame pixels to the screen: present_client_to_frame is a scale and an
 * offset, measured from two client points inside the picture. */
static void shim_SetCursorPos(void) {
    int fx = (int)ARG(0), fy = (int)ARG(1);
    if (ours(NULL)) {
        RECT rc;
        GetClientRect(g_game_hwnd, &rc);
        int cx = rc.right / 2, cy = rc.bottom / 2, d = 64;
        int ax = cx, ay = cy, bx = cx + d, by = cy + d;
        present_client_to_frame(g_game_hwnd, &ax, &ay);
        present_client_to_frame(g_game_hwnd, &bx, &by);
        if (bx != ax && by != ay) {
            POINT p = { cx + (fx - ax) * d / (bx - ax), cy + (fy - ay) * d / (by - ay) };
            ClientToScreen(g_game_hwnd, &p);
            fx = p.x, fy = p.y;
        }
    }
    g_eax = SetCursorPos(fx, fy);
    g_esp += 4 + 2 * 4;
}
static void shim_WindowFromPoint(void) {
    POINT p = { (LONG)ARG(0), (LONG)ARG(1) };
    g_eax = ours(NULL) ? (uint32_t)(uintptr_t)g_game_hwnd : (uint32_t)(uintptr_t)WindowFromPoint(p);
    g_esp += 4 + 2 * 4;
}
static void shim_ClientToScreen(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    g_eax = ours(w) && w ? 1 : ClientToScreen(w, (POINT*)(uintptr_t)ARG(1));   /* the window is at (0, 0) */
    g_esp += 4 + 2 * 4;
}
static void shim_GetSystemMetrics(void) {
    int i = (int)ARG(0);
    if (ours(NULL) && (i == SM_CXSCREEN || i == SM_CYSCREEN)) g_eax = i == SM_CXSCREEN ? frame_w() : frame_h();
    else g_eax = GetSystemMetrics(i);
    g_esp += 4 + 1 * 4;
}
static void shim_GetClientRect(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    RECT* r = (RECT*)(uintptr_t)ARG(1);
    if (w && ours(w)) { SetRect(r, 0, 0, frame_w(), frame_h()); g_eax = 1; }
    else g_eax = GetClientRect(w, r);
    g_esp += 4 + 2 * 4;
}
static void shim_GetWindowRect(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    RECT* r = (RECT*)(uintptr_t)ARG(1);
    if (w && ours(w)) { SetRect(r, 0, 0, frame_w(), frame_h()); g_eax = 1; }
    else g_eax = GetWindowRect(w, r);
    g_esp += 4 + 2 * 4;
}
static void shim_SetWindowPos(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    g_eax = w && ours(w) ? 1 : SetWindowPos(w, (HWND)(uintptr_t)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4),
                                             (int)ARG(5), ARG(6));
    g_esp += 4 + 7 * 4;
}
/* Its style: the game makes its window a borderless popup for each mode it
 * sets (after the intro, for the menu), which took the presenter's frame,
 * title bar and F11 away. The style is the presenter's once it has the
 * window. */
static void shim_SetWindowLongA(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    int idx = (int)ARG(1);
    if (w && ours(w) && (idx == GWL_STYLE || idx == GWL_EXSTYLE)) g_eax = (uint32_t)GetWindowLongA(w, idx);
    else g_eax = (uint32_t)SetWindowLongA(w, idx, (LONG)ARG(2));
    g_esp += 4 + 3 * 4;
}
static void shim_MoveWindow(void) {
    HWND w = (HWND)(uintptr_t)ARG(0);
    g_eax = w && ours(w) ? 1 : MoveWindow(w, (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), (BOOL)ARG(5));
    g_esp += 4 + 6 * 4;
}

/* ---- diagnostics ---------------------------------------------------------- */

void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 2);
}

static const char* module_of(uint32_t va) {
    if (va >= EXE_BASE && native32_in_guest(EXE_BASE) && va < EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.SizeOfImage)
        return EXE_NAME;
    return "";
}

static char g_crash_buf[8192];
static int g_crash_len;
static void crash_emit(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(g_crash_buf + g_crash_len, sizeof g_crash_buf - 1 - g_crash_len, fmt, ap);
    va_end(ap);
    if (n > 0) g_crash_len += n;
}

/* The report and the end of the process: a fault in lifted code (the host
 * image), an execute fault anywhere, or whatever no handler took. */
static LONG crash_report(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if (InterlockedExchange(&once, 1)) {
        char buf[160];
        int n = _snprintf(buf, sizeof buf, "\n[crash] SECOND fault 0x%08lX at %p while reporting; terminating\n",
                          r->ExceptionCode, r->ExceptionAddress);
        DWORD w;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), buf, n > 0 ? (DWORD)n : 0, &w, NULL);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    crash_emit("\n=== fault 0x%08lX at 0x%p, thread %lu, t=%lu ===\n", r->ExceptionCode, r->ExceptionAddress,
               GetCurrentThreadId(), GetTickCount());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
        ULONG_PTR op = r->ExceptionInformation[0];
        uint32_t at = (uint32_t)r->ExceptionInformation[1];
        crash_emit("  %s of 0x%08X %s\n", op == 0 ? "read" : op == 1 ? "write" : "execute", at, module_of(at));
    }
    crash_emit("  in lifted sub_%08X (%s), last native call %s\n", g_cur_func, module_of(g_cur_func),
               g_cur_import);
    if (r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        crash_emit("  stack overflow: esp 0x%p\n", (void*)(uintptr_t)ep->ContextRecord->Esp);
    } else {
        HANDLE proc = GetCurrentProcess(), thr = GetCurrentThread();
        STACKFRAME64 sf;
        CONTEXT ctx = *ep->ContextRecord;
        memset(&sf, 0, sizeof sf);
        sf.AddrPC.Offset = ctx.Eip; sf.AddrPC.Mode = AddrModeFlat;
        sf.AddrFrame.Offset = ctx.Ebp; sf.AddrFrame.Mode = AddrModeFlat;
        sf.AddrStack.Offset = ctx.Esp; sf.AddrStack.Mode = AddrModeFlat;
        SymSetOptions(SymGetOptions() | SYMOPT_LOAD_LINES);
        SymInitialize(proc, NULL, TRUE);
        __try {
            char sym[256] = "";
            DWORD64 disp = 0;
            SYMBOL_INFO* si = (SYMBOL_INFO*)sym;
            si->SizeOfStruct = sizeof(SYMBOL_INFO);
            si->MaxNameLen = sizeof(sym) - sizeof(SYMBOL_INFO);
            if (SymFromAddr(proc, (DWORD64)(uintptr_t)r->ExceptionAddress, &disp, si))
                crash_emit("  faulting instruction in %s+0x%X\n", si->Name, (unsigned)disp);
            IMAGEHLP_LINE64 ln;
            DWORD ld = 0;
            memset(&ln, 0, sizeof ln);
            ln.SizeOfStruct = sizeof ln;
            if (SymGetLineFromAddr64(proc, (DWORD64)(uintptr_t)r->ExceptionAddress, &ld, &ln))
                crash_emit("  at %s:%lu\n", ln.FileName, ln.LineNumber);
            crash_emit("  native stack:\n");
            for (int i = 0; i < 16; i++) {
                if (!StackWalk64(IMAGE_FILE_MACHINE_I386, proc, thr, &sf, &ctx, NULL,
                                 SymFunctionTableAccess64, SymGetModuleBase64, NULL) || !sf.AddrPC.Offset)
                    break;
                char sname[160] = "";
                DWORD64 sd = 0;
                SYMBOL_INFO* si2 = (SYMBOL_INFO*)sname;
                si2->SizeOfStruct = sizeof(SYMBOL_INFO);
                si2->MaxNameLen = sizeof(sname) - sizeof(SYMBOL_INFO);
                if (SymFromAddr(proc, sf.AddrPC.Offset, &sd, si2))
                    crash_emit("    %p  %s+0x%X\n", (void*)(uintptr_t)sf.AddrPC.Offset, si2->Name, (unsigned)sd);
                else
                    crash_emit("    %p\n", (void*)(uintptr_t)sf.AddrPC.Offset);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            crash_emit("  (native stack walk faulted; the rest of the report stands)\n");
        }
    }
    crash_emit("  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
               g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    crash_emit("last indirect calls (newest first):\n");
    for (int i = 1; i <= 12 && i <= (int)g_icall_trace_idx; i++) {
        uint32_t k = (g_icall_trace_idx - i) & (ICALL_TRACE_SIZE - 1);
        const char* nm = native32_name(g_icall_trace[k]);
        if (!nm) nm = native32_shim_name_by_va(g_icall_trace[k]);
        crash_emit("  0x%08X  from 0x%08X  %s%s\n", g_icall_trace[k], g_icall_from[k], nm ? nm : "",
                   nm ? "" : module_of(g_icall_trace[k]));
    }
    DWORD w;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), g_crash_buf, (DWORD)g_crash_len, &w, NULL);
    char path[MAX_PATH];
    _snprintf(path, sizeof path - 1, "%s\\commandos_crash.log", g_host_dir);
    path[sizeof path - 1] = 0;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        WriteFile(f, g_crash_buf, (DWORD)g_crash_len, &w, NULL);
        CloseHandle(f);
    }
    recomp_trace_flush();
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    /* A fault inside a native DLL that is not an execute fault is first-chance:
     * leave it to the DLL's own __try; one nobody handles reaches
     * crash_unhandled. */
    if (!(r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
          r->ExceptionInformation[0] == 8)) {
        HMODULE fm = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)r->ExceptionAddress, &fm) && fm && fm != GetModuleHandleA(NULL))
            return EXCEPTION_CONTINUE_SEARCH;
    }
    return crash_report(ep);
}

static LONG WINAPI crash_unhandled(EXCEPTION_POINTERS* ep) { return crash_report(ep); }

/* The guest CRT installs its own unhandled-exception filter: a lifted
 * address native code cannot call, and it would replace the host's report. */
static void shim_SetUnhandledExceptionFilter(void) { g_eax = 0; g_esp += 4 + 4; }

/* ---- --shot S FILE: the presenter's last frame, as a .bmp ---------------- */
static DWORD g_shot_s[8];
static char g_shot_file[8][MAX_PATH];
static int g_shots;

static void shot(const char* file) {
    int w = g_frame_w, h = g_frame_h;
    if (!g_frame || !w || !h) { printf("[shot] no frame yet (the presenter takes 16/32-bit only)\n"); return; }
    DWORD stride = (w * 3 + 3) & ~3u, size = stride * h;
    uint8_t* out = (uint8_t*)calloc(1, size);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t p = g_frame[(size_t)y * w + x];
            uint8_t* o = out + (size_t)(h - 1 - y) * stride + x * 3;
            o[0] = (uint8_t)p, o[1] = (uint8_t)(p >> 8), o[2] = (uint8_t)(p >> 16);
        }
    BITMAPINFOHEADER bh = { sizeof bh, w, h, 1, 24, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bh + size, 0, 0, sizeof fh + sizeof bh };
    FILE* f = fopen(file, "wb");
    if (f) {
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&bh, sizeof bh, 1, f);
        fwrite(out, size, 1, f);
        fclose(f);
        printf("[shot] frame %dx%d -> %s\n", w, h, file);
    }
    free(out);
}

/* ---- --key S VK: a key press posted to the game's window at S seconds ------
 * ---- --profile S N: where the game thread is, sampled each ms for N s ----- */
static DWORD g_key_s[16], g_key_vk[16];
static int g_keys;
static DWORD g_prof_s, g_prof_n;

static DWORD WINAPI key_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_keys; i++) {
        DWORD at = t0 + g_key_s[i] * 1000, now = GetTickCount();
        if (at > now) Sleep(at - now);
        HWND w = g_game_hwnd;
        if (!w) EnumWindows(find_game_window, (LPARAM)&w);
        if (!w) continue;
        UINT sc = MapVirtualKeyA(g_key_vk[i], 0);
        PostMessageA(w, WM_KEYDOWN, g_key_vk[i], 1 | (sc << 16));
        Sleep(80);
        PostMessageA(w, WM_KEYUP, g_key_vk[i], 1 | (sc << 16) | 0xC0000000u);
        printf("[key] %lu s: vk %02lX\n", g_key_s[i], g_key_vk[i]);
    }
    return 0;
}

typedef struct { uint32_t key; const char* imp; unsigned n; } prof_t;
static int prof_cmp(const void* a, const void* b) { return (int)((const prof_t*)b)->n - (int)((const prof_t*)a)->n; }
static DWORD WINAPI prof_thread(LPVOID unused) {
    (void)unused;
    enum { N = 4096 };
    static prof_t fn[N], im[256];
    int nf = 0, ni = 0;
    unsigned total = 0, frames0;
    timeBeginPeriod(1);
    Sleep(g_prof_s * 1000);
    frames0 = g_frames;
    LONG peeks0 = g_peeks;
    /* the mission's tick counter, [[0x0060F444] + 0x118] (sub_0044AEA0) */
    uint32_t gobj = MEM32(0x0060F444u), ticks0 = gobj ? MEM32(gobj + 0x118) : 0;
    DWORD end = GetTickCount() + g_prof_n * 1000;
    while (GetTickCount() < end) {
        uint32_t f = g_cur_func;
        const char* i = g_cur_import;
        int k;
        for (k = 0; k < nf && fn[k].key != f; k++) {}
        if (k == nf && nf < N) fn[nf++].key = f;
        if (k < N) fn[k].n++;
        for (k = 0; k < ni && im[k].imp != i; k++) {}
        if (k == ni && ni < 256) im[ni++].imp = i;
        if (k < 256) im[k].n++;
        total++;
        Sleep(1);
    }
    qsort(fn, nf, sizeof *fn, prof_cmp);
    qsort(im, ni, sizeof *im, prof_cmp);
    fprintf(stderr, "\n[profile] %lu s from %lu s: %u samples, %u frames presented (%.1f/s)\n", g_prof_n, g_prof_s,
            total, g_frames - frames0, (g_frames - frames0) / (double)g_prof_n);
    fprintf(stderr, "  PeekMessageA: %.1f/s\n", (g_peeks - peeks0) / (double)g_prof_n);
    if (gobj && gobj == MEM32(0x0060F444u))
        fprintf(stderr, "  game ticks: %.1f/s\n", (MEM32(gobj + 0x118) - ticks0) / (double)g_prof_n);
    for (int k = 0; k < nf && k < 20; k++)
        fprintf(stderr, "  %5.1f%%  sub_%08X\n", 100.0 * fn[k].n / total, fn[k].key);
    fprintf(stderr, "  last native call:\n");
    for (int k = 0; k < ni && k < 12; k++)
        fprintf(stderr, "  %5.1f%%  %s\n", 100.0 * im[k].n / total, im[k].imp ? im[k].imp : "?");
    return 0;
}

static DWORD WINAPI shot_thread(LPVOID unused) {
    (void)unused;
    DWORD t0 = GetTickCount();
    for (int i = 0; i < g_shots; i++) {
        DWORD at = t0 + g_shot_s[i] * 1000, now = GetTickCount();
        if (at > now) Sleep(at - now);
        shot(g_shot_file[i]);
    }
    return 0;
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X (%s), last native call %s, %u indirect calls, %u frames\n",
            g_watchdog_s, g_cur_func, module_of(g_cur_func), g_cur_import, g_icall_count, g_frames);
    native32_dump_icalls(8);
    recomp_trace_flush();
    fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

recomp_func_t recomp_lookup_manual(uint32_t va) {
    (void)va;
    return NULL;
}

#define GAME_STACK (64u << 20)          /* the game thread's stack reserve */
static const char* g_run_rebased;
static int g_run;
static DWORD WINAPI game_thread(LPVOID unused);

int main(int argc, char** argv) {
    const char* game = "game";
    char rebased[MAX_PATH] = "work\\rebased";
    int run = 0;
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    present_load_settings();   /* the ini beside the program; the command line wins */
    /* Vsync as the ini says (on): the frames are shown on the presenter's
     * own thread, so its wait for the display never holds the game. */
    for (int i = 1; i < argc; i++) {
        int n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (present_arg(argc, argv, &i)) continue;   /* --fullscreen, --windowed, --vsync 0|1, ... */
        if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--classic")) g_classic = 1;
        else if (!strcmp(argv[i], "--bpp") && i + 1 < argc) g_bpp = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--game") && i + 1 < argc) game = argv[++i];
        else if (!strcmp(argv[i], "--cd") && i + 1 < argc) GetFullPathNameA(argv[++i], MAX_PATH, g_cd_dir, NULL);
        else if (!strcmp(argv[i], "--rebased") && i + 1 < argc) strcpy_s(rebased, sizeof rebased, argv[++i]);
        else if (!strcmp(argv[i], "--watchdog") && i + 1 < argc) g_watchdog_s = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--shot") && i + 2 < argc && g_shots < 8) {
            g_shot_s[g_shots] = strtoul(argv[++i], NULL, 0);
            GetFullPathNameA(argv[++i], MAX_PATH, g_shot_file[g_shots++], NULL);
        }
        else if (!strcmp(argv[i], "--key") && i + 2 < argc && g_keys < 16) {
            g_key_s[g_keys] = strtoul(argv[++i], NULL, 0);
            g_key_vk[g_keys++] = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--profile") && i + 2 < argc) {
            g_prof_s = strtoul(argv[++i], NULL, 0);
            g_prof_n = strtoul(argv[++i], NULL, 0);
        }
        else if (!strcmp(argv[i], "--fps") && i + 1 < argc) native32_dd_fps(atoi(argv[++i]));
        else if (!strcmp(argv[i], "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(argv[i], "--callbacks")) native32_trace_callbacks = 1;
        else {
            printf("usage: commandos [--run] [--classic] [--bpp 8|16] [--game game] [--rebased work\\rebased]\n"
                   "                 [--watchdog S] [--shot S FILE.bmp] [--native-trace] [--callbacks]\n");
            recomp_trace_help();
            return argv[i][1] == 'h' || argv[i][2] == 'h' ? 0 : 1;
        }
    }
    GetFullPathNameA(game, MAX_PATH, g_game_dir, NULL);
    GetModuleFileNameA(NULL, g_host_dir, MAX_PATH);
    { char* s = strrchr(g_host_dir, '\\'); if (s) *s = 0; }
    _snprintf(g_guest_cmdline, sizeof g_guest_cmdline - 1, "\"%s\\%s\"", g_game_dir, EXE_NAME);

    if (run && g_bpp) {
        /* 8- or 16-bit DirectDraw modes on a 32-bit desktop: the host again,
         * under Windows' reduced colour layer (returns its exit code). */
        int rc = native32_require_color_depth(g_bpp);
        if (rc >= 0) return rc;
    }
    {
        /* And again with the game's span reserved before the loader runs, so
         * the main thread's stack is not placed at 0x00400000. The layer has
         * to be named again for that child: Windows strips it from the
         * environment this process sees. */
        char layer[64];
        if (GetEnvironmentVariableA("PCRECOMP_COLOR_CHILD", layer, sizeof layer))
            SetEnvironmentVariableA("__COMPAT_LAYER", layer);
        char exe[MAX_PATH];
        _snprintf(exe, sizeof exe - 1, "%s\\%s", rebased, EXE_NAME);
        if (!native32_hold_image(exe, EXE_BASE))
            fprintf(stderr, "warning: could not reserve the game's address range; running without\n");
    }
    /* The lifted code runs on a thread with a large stack (the host links a
     * small /STACK, so that its main stack fits below 0x00400000). */
    g_run_rebased = rebased;
    g_run = run;
    HANDLE t = CreateThread(NULL, GAME_STACK, game_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) { fprintf(stderr, "cannot start the game thread (%lu)\n", GetLastError()); return 1; }
    WaitForSingleObject(t, INFINITE);
    DWORD code = 1;
    GetExitCodeThread(t, &code);
    fprintf(stderr, "[host] pid %lu: the game thread ended, %lu\n", GetCurrentProcessId(), code);
    return (int)code;
}

static DWORD WINAPI game_thread(LPVOID unused) {
    (void)unused;
    const char* rebased = g_run_rebased;
    int run = g_run;
    present_dpi_aware();
    native32_init();
    if (!g_classic) {
        native32_on_present_take(take_present);
        native32_dd_windowed();   /* full-screen DirectDraw kept in the window, at 4:3 */
    }
    native32_set_command_line(g_guest_cmdline);
    if (!registry_setup()) { fprintf(stderr, "no registry file\n"); return 1; }
    cd_setup();
    AddVectoredExceptionHandler(0, crash);
    SetUnhandledExceptionFilter(crash_unhandled);
    printf("Commandos recomp host\n  lifted functions in dispatch: %u\n", recomp_dispatch_count);

    /* mss32.dll (and the providers it loads) come from the game folder. */
    SetDllDirectoryA(g_game_dir);

    char path[MAX_PATH];
    _snprintf(path, sizeof path - 1, "%s\\%s", rebased, EXE_NAME);
    uint32_t span = native32_map(path, EXE_BASE);
    if (!span) { fprintf(stderr, "cannot map %s at 0x%08X\n", path, EXE_BASE); return 1; }
    printf("  mapped %-12s 0x%08X-0x%08X\n", EXE_NAME, EXE_BASE, EXE_BASE + span);
    int missing = native32_bind(EXE_BASE, g_shims, (int)(sizeof g_shims / sizeof g_shims[0]));
    printf("  imports: %d unresolved\n", missing);

    uint32_t entry = EXE_BASE + nt_of(EXE_BASE)->OptionalHeader.AddressOfEntryPoint;
    if (!run) {
        printf("\n(dry run: mapped and bound; --run enters 0x%08X)\n", entry);
        return missing ? 1 : 0;
    }
    if (!SetCurrentDirectoryA(g_game_dir)) { fprintf(stderr, "cannot enter %s\n", g_game_dir); return 1; }
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    if (g_shots) CloseHandle(CreateThread(NULL, 0, shot_thread, NULL, 0, NULL));
    if (g_keys) CloseHandle(CreateThread(NULL, 0, key_thread, NULL, 0, NULL));
    if (g_prof_n) CloseHandle(CreateThread(NULL, 0, prof_thread, NULL, 0, NULL));
    printf("  entering 0x%08X\n\n", entry);
    native32_call_guest(entry, 0, NULL);
    printf("\nentry returned eax=%08X\n", g_eax);
    return (DWORD)g_eax;
}
