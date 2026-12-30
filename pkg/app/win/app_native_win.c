// Plume, éléments natifs du processus principal sous Windows (Win32, Shell, taskbar, dialogues).
// Aucune règle métier ici : l'application Blood décide de l'état et consomme la file d'actions.
// Même C ABI `plume_app_*` que pkg/app/mac/app_native.m.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <commctrl.h>
#include <objbase.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef WM_APP
#define WM_APP 0x8000
#endif

#define WM_PLUME_TRAY (WM_APP + 1)
#define WM_PLUME_TASKBAR (WM_APP + 2)
#define WM_PLUME_CAPTURE (WM_APP + 4)

#define TRAY_ICON_ID 1u
#define TIMER_TRAY_TEMP 1u
#define PIN_SUBCLASS_ID 1u

#define CMD_DICTATE 2001
#define CMD_TOGGLE_MEETING 2002
#define CMD_OPEN_SETTINGS 2003
#define CMD_QUIT 2004

static const wchar_t *kTrayClass = L"PlumeTrayWindow";

// --- Verrous et file d'actions ---

static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_lock;
static CRITICAL_SECTION g_queue_lock;

typedef struct ActionNode {
    char *text;
    struct ActionNode *next;
} ActionNode;

static ActionNode *g_actions_head = NULL;
static ActionNode *g_actions_tail = NULL;

static BOOL CALLBACK plume_init_locks(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&g_lock);
    InitializeCriticalSection(&g_queue_lock);
    return TRUE;
}

static void plume_locks(void) {
    InitOnceExecuteOnce(&g_init_once, plume_init_locks, NULL, NULL);
}

static void plume_log_failure(const wchar_t *what, unsigned long code) {
    wchar_t message[192];
    _snwprintf_s(message, sizeof(message) / sizeof(message[0]), _TRUNCATE,
                 L"Plume : %ls a échoué (code %lu)\n", what, code);
    OutputDebugStringW(message);
}

static void plume_push_action(const char *utf8) {
    if (utf8 == NULL || utf8[0] == '\0') {
        return;
    }
    plume_locks();
    size_t len = strlen(utf8);
    char *copy = (char *)malloc(len + 1u);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, utf8, len + 1u);
    ActionNode *node = (ActionNode *)malloc(sizeof(ActionNode));
    if (node == NULL) {
        free(copy);
        return;
    }
    node->text = copy;
    node->next = NULL;
    EnterCriticalSection(&g_queue_lock);
    if (g_actions_tail == NULL) {
        g_actions_head = node;
        g_actions_tail = node;
    } else {
        g_actions_tail->next = node;
        g_actions_tail = node;
    }
    LeaveCriticalSection(&g_queue_lock);
}

// --- Conversions UTF-8 / UTF-16 ---

static wchar_t *plume_utf8_to_wide(const char *s) {
    if (s == NULL) {
        s = "";
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) {
        n = 1;
    }
    wchar_t *out = (wchar_t *)calloc((size_t)n, sizeof(wchar_t));
    if (out == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n) <= 0) {
        out[0] = L'\0';
    }
    return out;
}

static char *plume_wide_to_utf8(const wchar_t *w) {
    if (w == NULL) {
        w = L"";
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) {
        n = 1;
    }
    char *out = (char *)calloc((size_t)n, 1u);
    if (out == NULL) {
        return NULL;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) <= 0) {
        out[0] = '\0';
    }
    return out;
}

// --- État du module ---

static HWND g_tray_hwnd = NULL;
static HANDLE g_tray_ready = NULL;
static BOOL g_tray_started = FALSE;
static BOOL g_tray_added = FALSE;
static BOOL g_tray_wanted = FALSE;
static HICON g_tray_icon = NULL;
static HICON g_overlay_icon = NULL;
static BOOL g_recording = FALSE;
static char g_duration[64] = "";
static int g_status_state = 0;
static int32_t g_notif_status = 2;
static char g_balloon_ident[256] = "";

static BOOL g_capture = FALSE;
static HHOOK g_keyboard_hook = NULL;

static int g_pin_width = 0;
static int g_pin_height = 0;
static HWND g_pin_subclass_hwnd = NULL;

static ITaskbarList3 *g_taskbar = NULL;

// --- Fenêtre principale de Blood ---

typedef struct FindWindowCtx {
    DWORD pid;
    HWND result;
    HWND result_visible;
} FindWindowCtx;

static BOOL CALLBACK plume_enum_windows(HWND hwnd, LPARAM lparam) {
    FindWindowCtx *ctx = (FindWindowCtx *)lparam;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) {
        return TRUE;
    }
    wchar_t cls[128];
    cls[0] = L'\0';
    GetClassNameW(hwnd, cls, 128);
    if (wcscmp(cls, kTrayClass) == 0) {
        return TRUE;
    }
    if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) != 0) {
        return TRUE;
    }
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) != 0) {
        return TRUE;
    }
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & WS_CAPTION) != WS_CAPTION) {
        return TRUE;
    }
    if (GetWindow(hwnd, GW_OWNER) != NULL) {
        return TRUE;
    }
    if (ctx->result == NULL) {
        ctx->result = hwnd;
    }
    if (IsWindowVisible(hwnd) && ctx->result_visible == NULL) {
        ctx->result_visible = hwnd;
    }
    return TRUE;
}

static HWND plume_find_main_window(void) {
    FindWindowCtx ctx;
    ctx.pid = GetCurrentProcessId();
    ctx.result = NULL;
    ctx.result_visible = NULL;
    EnumWindows(plume_enum_windows, (LPARAM)&ctx);
    if (ctx.result_visible != NULL) {
        return ctx.result_visible;
    }
    return ctx.result;
}

// --- Icône du point rouge (barre des tâches) ---

static HICON plume_make_red_dot_icon(void) {
    const int w = 16;
    const int h = 16;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP color = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HBITMAP mask = CreateBitmap(w, h, 1, 1, NULL);
    if (dc != NULL) {
        DeleteDC(dc);
    }
    if (color == NULL || mask == NULL || bits == NULL) {
        if (color != NULL) DeleteObject(color);
        if (mask != NULL) DeleteObject(mask);
        return NULL;
    }
    unsigned char *px = (unsigned char *)bits;
    const double cx = 7.5;
    const double cy = 7.5;
    const double r = 6.0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            double dx = (double)x - cx;
            double dy = (double)y - cy;
            double d = dx * dx + dy * dy;
            unsigned char *p = px + ((size_t)y * (size_t)w + (size_t)x) * 4u;
            if (d <= r * r) {
                // BGRA prémultiplié, rouge vif.
                p[0] = 36u;
                p[1] = 36u;
                p[2] = 230u;
                p[3] = 255u;
            } else {
                p[0] = 0u;
                p[1] = 0u;
                p[2] = 0u;
                p[3] = 0u;
            }
        }
    }
    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// --- Zone de notification ---

static void plume_tray_fill(NOTIFYICONDATAW *nid) {
    memset(nid, 0, sizeof(*nid));
    nid->cbSize = sizeof(*nid);
    nid->hWnd = g_tray_hwnd;
    nid->uID = TRAY_ICON_ID;
    nid->uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid->uCallbackMessage = WM_PLUME_TRAY;
    nid->hIcon = g_tray_icon;
    wcscpy_s(nid->szTip, sizeof(nid->szTip) / sizeof(nid->szTip[0]), L"Plume");
}

static void plume_tray_add_if_needed(void) {
    if (g_tray_hwnd == NULL || g_tray_added) {
        return;
    }
    if (g_tray_icon == NULL) {
        HINSTANCE inst = GetModuleHandleW(NULL);
        g_tray_icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
        if (g_tray_icon == NULL) {
            g_tray_icon = LoadIconW(NULL, IDI_APPLICATION);
        }
    }
    NOTIFYICONDATAW nid;
    plume_tray_fill(&nid);
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
        g_tray_added = TRUE;
    }
}

static void plume_tray_remove(void) {
    if (g_tray_hwnd == NULL || !g_tray_added) {
        return;
    }
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_tray_hwnd;
    nid.uID = TRAY_ICON_ID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_tray_added = FALSE;
}

static void plume_show_balloon(const char *ident, const char *title, const char *body) {
    plume_locks();
    EnterCriticalSection(&g_lock);
    if (ident != NULL) {
        snprintf(g_balloon_ident, sizeof(g_balloon_ident), "%s", ident);
    } else {
        g_balloon_ident[0] = '\0';
    }
    LeaveCriticalSection(&g_lock);
    if (g_tray_hwnd == NULL) {
        return;
    }
    wchar_t *wt = plume_utf8_to_wide(title != NULL ? title : "Plume");
    wchar_t *wb = plume_utf8_to_wide(body != NULL ? body : "");
    plume_tray_add_if_needed();
    NOTIFYICONDATAW nid;
    plume_tray_fill(&nid);
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    if (wt != NULL) {
        wcsncpy_s(nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(nid.szInfoTitle[0]), wt, _TRUNCATE);
    }
    if (wb != NULL) {
        wcsncpy_s(nid.szInfo, sizeof(nid.szInfo) / sizeof(nid.szInfo[0]), wb, _TRUNCATE);
    }
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    free(wt);
    free(wb);
    if (!g_tray_wanted) {
        SetTimer(g_tray_hwnd, TIMER_TRAY_TEMP, 8000, NULL);
    }
}

static void plume_show_menu(void) {
    BOOL recording = FALSE;
    char duration[64] = "";
    plume_locks();
    EnterCriticalSection(&g_lock);
    recording = g_recording;
    snprintf(duration, sizeof(duration), "%s", g_duration);
    LeaveCriticalSection(&g_lock);

    HMENU menu = CreatePopupMenu();
    if (menu == NULL) {
        return;
    }
    AppendMenuW(menu, MF_STRING, CMD_DICTATE, L"Dicter");
    wchar_t toggle[128];
    if (recording) {
        wchar_t *wdur = plume_utf8_to_wide(duration);
        if (wdur != NULL && wdur[0] != L'\0') {
            _snwprintf_s(toggle, sizeof(toggle) / sizeof(toggle[0]), _TRUNCATE, L"Arrêter la réunion (%s)", wdur);
        } else {
            wcscpy_s(toggle, sizeof(toggle) / sizeof(toggle[0]), L"Arrêter la réunion");
        }
        free(wdur);
    } else {
        wcscpy_s(toggle, sizeof(toggle) / sizeof(toggle[0]), L"Démarrer la réunion");
    }
    AppendMenuW(menu, MF_STRING, CMD_TOGGLE_MEETING, toggle);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, CMD_OPEN_SETTINGS, L"Ouvrir les réglages");
    AppendMenuW(menu, MF_STRING, CMD_QUIT, L"Quitter");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_tray_hwnd);
    int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_tray_hwnd, NULL);
    if (cmd == CMD_DICTATE) {
        plume_push_action("dock:dictate");
    } else if (cmd == CMD_TOGGLE_MEETING) {
        plume_push_action("dock:toggle_meeting");
    } else if (cmd == CMD_OPEN_SETTINGS) {
        plume_push_action("dock:open_settings");
    } else if (cmd == CMD_QUIT) {
        plume_push_action("dock:quit");
    }
    DestroyMenu(menu);
}

// --- Capture du raccourci clavier ---

static unsigned int plume_carbon_keycode(DWORD vk) {
    if (vk >= 'A' && vk <= 'Z') {
        switch (vk) {
            case 'A': return 0; case 'S': return 1; case 'D': return 2; case 'F': return 3;
            case 'H': return 4; case 'G': return 5; case 'Z': return 6; case 'X': return 7;
            case 'C': return 8; case 'V': return 9; case 'B': return 11; case 'Q': return 12;
            case 'W': return 13; case 'E': return 14; case 'R': return 15; case 'Y': return 16;
            case 'T': return 17; case 'O': return 31; case 'U': return 32; case 'I': return 34;
            case 'P': return 35; case 'L': return 37; case 'J': return 38; case 'K': return 40;
            case 'N': return 45; case 'M': return 46;
            default: return 0xFFFFFFFFu;
        }
    }
    if (vk >= '0' && vk <= '9') {
        switch (vk) {
            case '1': return 18; case '2': return 19; case '3': return 20; case '4': return 21;
            case '5': return 23; case '6': return 22; case '7': return 26; case '8': return 28;
            case '9': return 25; case '0': return 29;
            default: return 0xFFFFFFFFu;
        }
    }
    switch (vk) {
        case VK_SPACE: return 49;
        case VK_RETURN: return 36;
        case VK_TAB: return 48;
        case VK_ESCAPE: return 53;
        case VK_BACK: return 51;
        case VK_LEFT: return 123;
        case VK_RIGHT: return 124;
        case VK_DOWN: return 125;
        case VK_UP: return 126;
        case VK_F1: return 122;
        case VK_F2: return 120;
        case VK_F3: return 99;
        case VK_F4: return 118;
        case VK_F5: return 96;
        case VK_F6: return 97;
        case VK_F7: return 98;
        case VK_F8: return 100;
        case VK_F9: return 101;
        case VK_F10: return 109;
        case VK_F11: return 103;
        case VK_F12: return 111;
        default: return 0xFFFFFFFFu;
    }
}

static BOOL plume_is_modifier_vk(DWORD vk) {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU:
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
        case VK_LWIN: case VK_RWIN:
            return TRUE;
        default:
            return FALSE;
    }
}

static LRESULT CALLBACK plume_keyboard_hook(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION && (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN)) {
        if (g_capture) {
            KBDLLHOOKSTRUCT *kb = (KBDLLHOOKSTRUCT *)lparam;
            DWORD vk = kb->vkCode;
            if (plume_is_modifier_vk(vk)) {
                return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
            }
            unsigned int mods = 0;
            if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 || (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0 || (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0) {
                mods |= 4096u;
            }
            if ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0 || (GetAsyncKeyState(VK_LMENU) & 0x8000) != 0 || (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0) {
                mods |= 2048u;
            }
            if ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 || (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0 || (vk == VK_LWIN || vk == VK_RWIN)) {
                mods |= 256u;
            }
            if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 || (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0 || (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0) {
                mods |= 512u;
            }
            if (vk == VK_ESCAPE && mods == 0u) {
                g_capture = FALSE;
                plume_push_action("keycap_cancel");
                return 1;
            }
            if ((mods & (4096u | 2048u | 256u)) == 0u) {
                plume_push_action("keycap_invalid");
                return 1;
            }
            unsigned int carbon = plume_carbon_keycode(vk);
            if (carbon == 0xFFFFFFFFu) {
                plume_push_action("keycap_invalid");
                return 1;
            }
            char action[96];
            snprintf(action, sizeof(action), "keycap:%u:%u", carbon, mods);
            g_capture = FALSE;
            plume_push_action(action);
            return 1;
        }
    }
    return CallNextHookEx(g_keyboard_hook, code, wparam, lparam);
}

// --- Barre des tâches et point rouge ---

static void plume_update_taskbar_overlay(void) {
    if (g_taskbar == NULL) {
        return;
    }
    HWND main = plume_find_main_window();
    if (main == NULL) {
        return;
    }
    if (g_overlay_icon == NULL) {
        g_overlay_icon = plume_make_red_dot_icon();
    }
    BOOL recording = FALSE;
    plume_locks();
    EnterCriticalSection(&g_lock);
    recording = g_recording;
    LeaveCriticalSection(&g_lock);
    g_taskbar->lpVtbl->SetOverlayIcon(g_taskbar, main, recording ? g_overlay_icon : NULL,
                                      recording ? L"Enregistrement en cours" : L"");
}

// --- Taille fixe de la fenêtre principale ---

static LRESULT CALLBACK plume_pin_subclass_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                                UINT_PTR id, DWORD_PTR ref) {
    (void)id;
    (void)ref;
    if (msg == WM_NCHITTEST) {
        LRESULT hit = DefSubclassProc(hwnd, msg, wparam, lparam);
        switch (hit) {
            case HTLEFT:
            case HTRIGHT:
            case HTTOP:
            case HTTOPLEFT:
            case HTTOPRIGHT:
            case HTBOTTOM:
            case HTBOTTOMLEFT:
            case HTBOTTOMRIGHT:
                return HTBORDER;
            case HTSYSMENU:
                return HTCAPTION;
            default:
                return hit;
        }
    }
    if (msg == WM_SYSCOMMAND && (wparam & 0xFFF0u) == SC_SIZE) {
        return 0;
    }
    if (msg == WM_INITMENU) {
        HMENU sysmenu = GetSystemMenu(hwnd, FALSE);
        if (sysmenu != NULL && (HMENU)wparam == sysmenu) {
            EnableMenuItem(sysmenu, SC_SIZE, MF_BYCOMMAND | MF_GRAYED);
        }
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, plume_pin_subclass_proc, PIN_SUBCLASS_ID);
        if (g_pin_subclass_hwnd == hwnd) {
            g_pin_subclass_hwnd = NULL;
        }
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

// SetWindowSubclass doit être appelé depuis le fil qui possède la fenêtre.
static void plume_install_pin_subclass(HWND main) {
    if (main == NULL || g_pin_subclass_hwnd == main) {
        return;
    }
    DWORD pid = 0;
    DWORD owner = GetWindowThreadProcessId(main, &pid);
    if (owner != GetCurrentThreadId()) {
        plume_log_failure(L"SetWindowSubclass hors du fil propriétaire", ERROR_ACCESS_DENIED);
        return;
    }
    if (SetWindowSubclass(main, plume_pin_subclass_proc, PIN_SUBCLASS_ID, 0)) {
        g_pin_subclass_hwnd = main;
    } else {
        plume_log_failure(L"SetWindowSubclass", GetLastError());
    }
}

static void plume_apply_pin(void) {
    if (g_pin_width <= 0 || g_pin_height <= 0) {
        return;
    }
    HWND main = plume_find_main_window();
    if (main == NULL) {
        plume_log_failure(L"plume_find_main_window", ERROR_NOT_FOUND);
        return;
    }
    plume_install_pin_subclass(main);
    UINT dpi = 96;
    typedef UINT(WINAPI *GetDpiForWindowFn)(HWND);
    static GetDpiForWindowFn get_dpi = NULL;
    static BOOL get_dpi_loaded = FALSE;
    if (!get_dpi_loaded) {
        get_dpi_loaded = TRUE;
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32 != NULL) {
            get_dpi = (GetDpiForWindowFn)(void *)GetProcAddress(user32, "GetDpiForWindow");
        }
    }
    if (get_dpi != NULL) {
        UINT value = get_dpi(main);
        if (value >= 72 && value <= 480) {
            dpi = value;
        }
    }
    double scale = (double)dpi / 96.0;
    LONG dw = (LONG)((double)g_pin_width * scale + 0.5);
    LONG dh = (LONG)((double)g_pin_height * scale + 0.5);
    LONG_PTR style = GetWindowLongPtrW(main, GWL_STYLE);
    LONG_PTR new_style = style & ~(LONG_PTR)WS_MAXIMIZEBOX;
    if (new_style != style) {
        SetWindowLongPtrW(main, GWL_STYLE, new_style);
    }
    LONG_PTR ex = GetWindowLongPtrW(main, GWL_EXSTYLE);
    RECT rc;
    rc.left = 0;
    rc.top = 0;
    rc.right = dw;
    rc.bottom = dh;
    AdjustWindowRectEx(&rc, (DWORD)new_style, FALSE, (DWORD)ex);
    RECT current;
    if (!GetWindowRect(main, &current)) {
        current.left = 0;
        current.top = 0;
        current.right = 0;
        current.bottom = 0;
    }
    LONG w = rc.right - rc.left;
    LONG h = rc.bottom - rc.top;
    LONG cur_w = current.right - current.left;
    LONG cur_h = current.bottom - current.top;
    if (new_style != style || cur_w != w || cur_h != h) {
        SetWindowPos(main, NULL, current.left, current.top, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

// --- Fenêtre cachée et boucle de messages ---

static LRESULT CALLBACK plume_tray_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_PLUME_TRAY: {
            UINT event = LOWORD(lparam);
            if (event == WM_LBUTTONUP || event == WM_LBUTTONDBLCLK) {
                HWND main = plume_find_main_window();
                if (main != NULL) {
                    ShowWindow(main, SW_SHOW);
                    if (IsIconic(main)) {
                        ShowWindow(main, SW_RESTORE);
                    }
                    SetForegroundWindow(main);
                }
            } else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
                plume_show_menu();
            } else if (event == NIN_BALLOONUSERCLICK) {
                char ident[256];
                plume_locks();
                EnterCriticalSection(&g_lock);
                snprintf(ident, sizeof(ident), "%s", g_balloon_ident);
                g_balloon_ident[0] = '\0';
                LeaveCriticalSection(&g_lock);
                if (ident[0] != '\0') {
                    char action[300];
                    snprintf(action, sizeof(action), "notif:%s:click", ident);
                    plume_push_action(action);
                }
            }
            return 0;
        }
        case WM_COMMAND: {
            UINT id = LOWORD(wparam);
            if (id == CMD_DICTATE) {
                plume_push_action("dock:dictate");
            } else if (id == CMD_TOGGLE_MEETING) {
                plume_push_action("dock:toggle_meeting");
            } else if (id == CMD_OPEN_SETTINGS) {
                plume_push_action("dock:open_settings");
            } else if (id == CMD_QUIT) {
                plume_push_action("dock:quit");
            }
            return 0;
        }
        case WM_PLUME_TASKBAR:
            plume_update_taskbar_overlay();
            return 0;
        case WM_PLUME_CAPTURE: {
            if (wparam != 0) {
                if (g_keyboard_hook == NULL) {
                    HINSTANCE inst = GetModuleHandleW(NULL);
                    g_keyboard_hook = SetWindowsHookExW(WH_KEYBOARD_LL, plume_keyboard_hook, inst, 0);
                }
                if (g_keyboard_hook == NULL) {
                    g_capture = FALSE;
                    plume_push_action("keycap_unavailable");
                } else {
                    g_capture = TRUE;
                }
            } else {
                g_capture = FALSE;
                if (g_keyboard_hook != NULL) {
                    UnhookWindowsHookEx(g_keyboard_hook);
                    g_keyboard_hook = NULL;
                }
            }
            return 0;
        }
        case WM_TIMER: {
            UINT id = (UINT)wparam;
            if (id == TIMER_TRAY_TEMP) {
                KillTimer(hwnd, TIMER_TRAY_TEMP);
                BOOL wanted = FALSE;
                plume_locks();
                EnterCriticalSection(&g_lock);
                wanted = g_tray_wanted;
                LeaveCriticalSection(&g_lock);
                if (!wanted) {
                    plume_tray_remove();
                }
            }
            return 0;
        }
        case WM_DESTROY:
            plume_tray_remove();
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

static DWORD WINAPI plume_tray_thread(LPVOID param) {
    (void)param;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = plume_tray_proc;
    wc.hInstance = inst;
    wc.lpszClassName = kTrayClass;
    RegisterClassExW(&wc);
    g_tray_hwnd = CreateWindowExW(0, kTrayClass, L"Plume", WS_OVERLAPPED, 0, 0, 0, 0,
                                  NULL, NULL, inst, NULL);
    if (CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3,
                         (void **)&g_taskbar) == S_OK) {
        if (FAILED(g_taskbar->lpVtbl->HrInit(g_taskbar))) {
            g_taskbar->lpVtbl->Release(g_taskbar);
            g_taskbar = NULL;
        }
    }
    if (g_tray_ready != NULL) {
        SetEvent(g_tray_ready);
    }
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_taskbar != NULL) {
        g_taskbar->lpVtbl->Release(g_taskbar);
        g_taskbar = NULL;
    }
    if (g_keyboard_hook != NULL) {
        UnhookWindowsHookEx(g_keyboard_hook);
        g_keyboard_hook = NULL;
    }
    CoUninitialize();
    return 0;
}

static void plume_ensure_tray(void) {
    plume_locks();
    if (g_tray_started) {
        return;
    }
    g_tray_started = TRUE;
    g_tray_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE thread = CreateThread(NULL, 0, plume_tray_thread, NULL, 0, NULL);
    if (thread != NULL) {
        CloseHandle(thread);
    }
    if (g_tray_ready != NULL) {
        WaitForSingleObject(g_tray_ready, 3000);
        CloseHandle(g_tray_ready);
        g_tray_ready = NULL;
    }
}

// --- Sélecteur de fichier ou de dossier ---

static DWORD WINAPI plume_pick_thread(LPVOID param) {
    int mode = (int)(intptr_t)param;
    IDropTarget *unused_target = NULL;
    (void)unused_target;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog *dialog = NULL;
    hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                          (void **)&dialog);
    if (SUCCEEDED(hr) && dialog != NULL) {
        DWORD options = 0;
        dialog->lpVtbl->GetOptions(dialog, &options);
        if (mode == 1) {
            options |= FOS_PICKFOLDERS;
        } else {
            options |= FOS_FILEMUSTEXIST;
        }
        options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        dialog->lpVtbl->SetOptions(dialog, options);
        dialog->lpVtbl->SetTitle(dialog, mode == 1 ? L"Choisir le dossier d'export" : L"Choisir un fichier audio ou vidéo");
        if (SUCCEEDED(dialog->lpVtbl->Show(dialog, NULL))) {
            IShellItem *item = NULL;
            if (SUCCEEDED(dialog->lpVtbl->GetResult(dialog, &item)) && item != NULL) {
                PWSTR path = NULL;
                if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path)) && path != NULL) {
                    char *utf8 = plume_wide_to_utf8(path);
                    if (utf8 != NULL && utf8[0] != '\0') {
                        size_t need = strlen(utf8) + 32u;
                        char *action = (char *)malloc(need);
                        if (action != NULL) {
                            snprintf(action, need, "path:%d:%s", mode, utf8);
                            plume_push_action(action);
                            free(action);
                        }
                    }
                    free(utf8);
                    CoTaskMemFree(path);
                }
                item->lpVtbl->Release(item);
            }
        }
        dialog->lpVtbl->Release(dialog);
    }
    CoUninitialize();
    return 0;
}

// --- Registre (lancement à l'ouverture de session) ---

static int plume_run_value_exists(void) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return 0;
    }
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = RegQueryValueExW(key, L"Plume", NULL, &type, NULL, &size);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS && size > 0 ? 1 : 0;
}

static const char *plume_copy_tls(const char *src, char *buf, size_t cap) {
    if (src == NULL) {
        buf[0] = '\0';
        return buf;
    }
    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1u;
    }
    memcpy(buf, src, len);
    buf[len] = '\0';
    return buf;
}

// --- API C exportée ---

void plume_app_init(void) {
    plume_locks();
    plume_ensure_tray();
}

void plume_app_dock_set_state(int recording, const char *duration_utf8) {
    plume_locks();
    EnterCriticalSection(&g_lock);
    g_recording = recording != 0;
    snprintf(g_duration, sizeof(g_duration), "%s", duration_utf8 != NULL ? duration_utf8 : "");
    LeaveCriticalSection(&g_lock);
    if (g_tray_hwnd != NULL) {
        PostMessageW(g_tray_hwnd, WM_PLUME_TASKBAR, 0, 0);
    }
}

void plume_app_status_set_enabled(int enabled) {
    plume_locks();
    plume_ensure_tray();
    BOOL want = enabled != 0;
    EnterCriticalSection(&g_lock);
    g_tray_wanted = want;
    LeaveCriticalSection(&g_lock);
    if (want) {
        plume_tray_add_if_needed();
        if (g_tray_hwnd != NULL) {
            KillTimer(g_tray_hwnd, TIMER_TRAY_TEMP);
        }
    } else {
        plume_tray_remove();
    }
}

void plume_app_status_set_state(int state) {
    if (state < 0) {
        state = 0;
    } else if (state > 2) {
        state = 2;
    }
    plume_locks();
    EnterCriticalSection(&g_lock);
    g_status_state = state;
    LeaveCriticalSection(&g_lock);
}

int32_t plume_app_notifications_status(void) {
    return g_notif_status;
}

void plume_app_notifications_refresh(void) {
    g_notif_status = 2;
}

void plume_app_notifications_request(void) {
    g_notif_status = 2;
    plume_push_action("notif_auth:2");
}

void plume_app_notify_meeting(const char *ident, const char *title, const char *body) {
    plume_show_balloon(ident, title, body);
}

void plume_app_notify(const char *ident, const char *title, const char *body) {
    plume_show_balloon(ident, title, body);
}

void plume_app_notifications_clear(const char *ident) {
    (void)ident;
}

int64_t plume_app_poll_action(char *out, uint64_t cap) {
    if (out == NULL) {
        return -1;
    }
    plume_locks();
    EnterCriticalSection(&g_queue_lock);
    ActionNode *node = g_actions_head;
    if (node == NULL) {
        LeaveCriticalSection(&g_queue_lock);
        return -1;
    }
    g_actions_head = node->next;
    if (g_actions_head == NULL) {
        g_actions_tail = NULL;
    }
    LeaveCriticalSection(&g_queue_lock);

    size_t full = strlen(node->text);
    if (cap > 0) {
        size_t n = full;
        if (n > (size_t)(cap - 1u)) {
            n = (size_t)(cap - 1u);
        }
        memcpy(out, node->text, n);
        out[n] = '\0';
    }
    free(node->text);
    free(node);
    return (int64_t)full;
}

int32_t plume_app_set_launch_at_login(int enabled) {
    wchar_t exe[MAX_PATH * 4];
    DWORD len = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (len == 0 || len >= sizeof(exe) / sizeof(exe[0])) {
        return -1;
    }
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                        NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return -1;
    }
    LONG rc = ERROR_SUCCESS;
    if (enabled != 0) {
        wchar_t quoted[MAX_PATH * 4 + 4];
        _snwprintf_s(quoted, sizeof(quoted) / sizeof(quoted[0]), _TRUNCATE, L"\"%s\"", exe);
        size_t bytes = (wcslen(quoted) + 1u) * sizeof(wchar_t);
        rc = RegSetValueExW(key, L"Plume", 0, REG_SZ, (const BYTE *)quoted, (DWORD)bytes);
    } else {
        rc = RegDeleteValueW(key, L"Plume");
        if (rc == ERROR_FILE_NOT_FOUND) {
            rc = ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 0 : -1;
}

int32_t plume_app_launch_at_login_status(void) {
    return plume_run_value_exists() != 0 ? 1 : 0;
}

int32_t plume_app_accessibility_trusted(void) {
    return 1;
}

void plume_app_request_accessibility(void) {
}

void plume_app_open_settings(const char *pane) {
    if (pane == NULL) {
        return;
    }
    const wchar_t *uri = NULL;
    if (strcmp(pane, "microphone") == 0) {
        uri = L"ms-settings:privacy-microphone";
    } else if (strcmp(pane, "system_audio") == 0 || strcmp(pane, "screen_capture") == 0) {
        uri = L"ms-settings:sound";
    } else if (strcmp(pane, "accessibility") == 0) {
        uri = L"ms-settings:easeofaccess";
    } else if (strcmp(pane, "notifications") == 0) {
        uri = L"ms-settings:notifications";
    }
    if (uri == NULL) {
        return;
    }
    ShellExecuteW(NULL, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
}

void plume_app_activate(void) {
    HWND main = plume_find_main_window();
    if (main == NULL) {
        return;
    }
    if (IsIconic(main)) {
        ShowWindow(main, SW_RESTORE);
    }
    ShowWindow(main, SW_SHOW);
    SetForegroundWindow(main);
    BringWindowToTop(main);
}

void plume_app_set_dock_visible(int visible) {
    HWND main = plume_find_main_window();
    if (main == NULL) {
        return;
    }
    if (visible != 0) {
        ShowWindow(main, SW_SHOW);
    } else {
        ShowWindow(main, SW_HIDE);
    }
}

void plume_app_capture_hotkey(int enabled) {
    plume_locks();
    plume_ensure_tray();
    if (g_tray_hwnd == NULL) {
        if (enabled != 0) {
            plume_push_action("keycap_unavailable");
        }
        return;
    }
    // Le hook clavier bas niveau doit vivre sur le thread qui pompe les messages
    // (le thread tray), sinon Windows ne délivre jamais les événements clavier.
    PostMessageW(g_tray_hwnd, WM_PLUME_CAPTURE, enabled != 0 ? 1u : 0u, 0);
}

void plume_app_quit(void) {
    plume_push_action("dock:quit");
}

void plume_app_sync_icon(void) {
    if (g_tray_hwnd != NULL) {
        PostMessageW(g_tray_hwnd, WM_PLUME_TASKBAR, 0, 0);
    }
}

const char *plume_app_version(void) {
    return "0.1.0";
}

const char *plume_app_executable_dir(void) {
    static _Thread_local char buf[4096];
    wchar_t exe[MAX_PATH * 4];
    DWORD len = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (len == 0 || len >= sizeof(exe) / sizeof(exe[0])) {
        buf[0] = '\0';
        return buf;
    }
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash == NULL) {
        slash = wcsrchr(exe, L'/');
    }
    if (slash != NULL) {
        *slash = L'\0';
    } else {
        exe[0] = L'\0';
    }
    char *utf8 = plume_wide_to_utf8(exe);
    if (utf8 != NULL) {
        plume_copy_tls(utf8, buf, sizeof(buf));
        free(utf8);
    } else {
        buf[0] = '\0';
    }
    return buf;
}

const char *plume_app_resources_dir(void) {
    static _Thread_local char buf[4096];
    wchar_t exe[MAX_PATH * 4];
    buf[0] = '\0';
    DWORD len = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (len == 0 || len >= sizeof(exe) / sizeof(exe[0])) {
        return buf;
    }
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash == NULL) {
        slash = wcsrchr(exe, L'/');
    }
    if (slash != NULL) {
        *slash = L'\0';
    } else {
        exe[0] = L'\0';
    }
    wchar_t res[MAX_PATH * 4 + 16];
    _snwprintf_s(res, sizeof(res) / sizeof(res[0]), _TRUNCATE, L"%s\\resources", exe);
    DWORD attrs = GetFileAttributesW(res);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return buf;
    }
    char *utf8 = plume_wide_to_utf8(res);
    if (utf8 != NULL) {
        plume_copy_tls(utf8, buf, sizeof(buf));
        free(utf8);
    }
    return buf;
}

int32_t plume_app_system_dark(void) {
    DWORD value = 1;
    DWORD size = sizeof(value);
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        DWORD type = 0;
        if (RegQueryValueExW(key, L"AppsUseLightTheme", NULL, &type, (LPBYTE)&value, &size) != ERROR_SUCCESS) {
            value = 1;
        }
        RegCloseKey(key);
    }
    return value == 0 ? 1 : 0;
}

void plume_app_pin_main_window(int width, int height) {
    if (width <= 0 || height <= 0) {
        return;
    }
    plume_locks();
    plume_ensure_tray();
    g_pin_width = width;
    g_pin_height = height;
    // Cette fonction est appelée depuis le fil Blood qui possède la fenêtre : appliquer le
    // style et la taille tout de suite, avant que Blood ne rende la fenêtre visible.
    plume_apply_pin();
}

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

void plume_app_set_chrome(unsigned int chrome, unsigned int outline, int dark) {
    HWND main = plume_find_main_window();
    if (main == NULL) {
        return;
    }
    plume_install_pin_subclass(main);
    BOOL immersive = dark != 0 ? TRUE : FALSE;
    COLORREF chrome_ref = RGB((chrome >> 16) & 255u, (chrome >> 8) & 255u, chrome & 255u);
    COLORREF outline_ref = RGB((outline >> 16) & 255u, (outline >> 8) & 255u, outline & 255u);
    (void)DwmSetWindowAttribute(main, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
    (void)DwmSetWindowAttribute(main, DWMWA_CAPTION_COLOR, &chrome_ref, sizeof(chrome_ref));
    (void)DwmSetWindowAttribute(main, DWMWA_BORDER_COLOR, &outline_ref, sizeof(outline_ref));
    (void)DwmSetWindowAttribute(main, DWMWA_TEXT_COLOR, &chrome_ref, sizeof(chrome_ref));
    WTA_OPTIONS opts = {0};
    opts.dwFlags = WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON;
    opts.dwMask = opts.dwFlags;
    HRESULT hr = SetWindowThemeAttribute(main, WTA_NONCLIENT, &opts, sizeof(opts));
    if (FAILED(hr)) {
        plume_log_failure(L"SetWindowThemeAttribute", (unsigned long)hr);
    }
}

void plume_app_open_path(const char *path_utf8) {
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        return;
    }
    wchar_t *w = plume_utf8_to_wide(path_utf8);
    if (w == NULL) {
        return;
    }
    ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}

void plume_app_pick_path(int mode) {
    int m = mode == 1 ? 1 : 0;
    HANDLE thread = CreateThread(NULL, 0, plume_pick_thread, (LPVOID)(intptr_t)m, 0, NULL);
    if (thread != NULL) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
}
