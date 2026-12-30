// ui_win.c : raccourcis globaux, Échap, pastille, veille, sons, autorisations et panneaux
// de réglages Windows.
#include "common.h"

#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <mmsystem.h>

// --- Autorisations et réglages ---

void ui_permissions_status_handle(const JVal *req) {
    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "microphone", "authorized");
    buf_json_kv_bool(&fields, "accessibility", true);
    buf_json_kv_str(&fields, "system_audio", "authorized");
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

void ui_permissions_request_handle(const JVal *req) {
    const char *kind = json_obj_str(req, "kind");
    if (kind == NULL) {
        respond_error(req, "bad_request", "kind inconnu");
        return;
    }
    Buf fields;
    buf_init(&fields);
    if (strcmp(kind, "microphone") == 0) {
        buf_json_kv_str(&fields, "microphone", "authorized");
    } else if (strcmp(kind, "accessibility") == 0) {
        buf_json_kv_bool(&fields, "accessibility", true);
    } else if (strcmp(kind, "system_audio") == 0 || strcmp(kind, "screen_capture") == 0) {
        buf_json_kv_str(&fields, "system_audio", "authorized");
    } else {
        buf_free(&fields);
        respond_error(req, "bad_request", "kind inconnu");
        return;
    }
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

void ui_open_settings_handle(const JVal *req) {
    const char *pane = json_obj_str(req, "pane");
    const wchar_t *uri = NULL;
    if (pane == NULL) {
        respond_error(req, "bad_request", "pane inconnu");
        return;
    }
    if (strcmp(pane, "microphone") == 0) {
        uri = L"ms-settings:privacy-microphone";
    } else if (strcmp(pane, "system_audio") == 0 || strcmp(pane, "screen_capture") == 0) {
        uri = L"ms-settings:sound";
    } else if (strcmp(pane, "accessibility") == 0) {
        uri = L"ms-settings:easeofaccess";
    } else if (strcmp(pane, "notifications") == 0) {
        uri = L"ms-settings:notifications";
    } else {
        respond_error(req, "bad_request", "pane inconnu");
        return;
    }
    HINSTANCE r = ShellExecuteW(NULL, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
    bool opened = ((INT_PTR)r > 32);
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "opened", opened);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

// --- Veille et sons ---

void ui_prevent_sleep_handle(const JVal *req) {
    bool enabled = json_obj_bool(req, "enabled", false);
    EXECUTION_STATE r;
    if (enabled) {
        r = SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    } else {
        r = SetThreadExecutionState(ES_CONTINUOUS);
    }
    if (r == 0 && enabled) {
        respond_error(req, "io", "Impossible d'empêcher la veille");
        return;
    }
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "enabled", enabled);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

void ui_sound_play_handle(const JVal *req) {
    const char *kind = json_obj_str(req, "kind");
    const wchar_t *alias = (kind != NULL && strcmp(kind, "stop") == 0) ? L"SystemExclamation"
                                                                      : L"SystemAsterisk";
    BOOL played = PlaySoundW(alias, NULL, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
    if (!played) {
        MessageBeep(MB_OK);
        played = TRUE;
    }
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "played", played != FALSE);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

// --- Pastille ---

#define WM_PLUME_PILL (WM_APP + 52)

typedef struct PillCmd {
    int kind; // 0 show, 1 update, 2 hide
    float level;
    uint64_t duration_ms;
    char *text;
} PillCmd;

typedef struct PillState {
    HWND hwnd;
    float level;
    uint64_t duration_ms;
    wchar_t *text;
    int width;
    int height;
    HFONT dur_font;
    HFONT text_font;
} PillState;

static CRITICAL_SECTION g_pill_init_lock;
static bool g_pill_init_done = false;
static HANDLE g_pill_ready = NULL;
static DWORD g_pill_thread_id = 0;
static HANDLE g_pill_thread = NULL;
static const wchar_t *kPillClass = L"PlumePillWindow";

static void pill_layout(PillState *p) {
    int text_w = 0;
    if (p->text != NULL && p->text[0] != L'\0') {
        HDC dc = GetDC(NULL);
        if (dc != NULL) {
            HGDIOBJ old = SelectObject(dc, p->text_font);
            SIZE sz;
            if (GetTextExtentPoint32W(dc, p->text, (int)wcslen(p->text), &sz)) {
                text_w = sz.cx;
            }
            SelectObject(dc, old);
            ReleaseDC(NULL, dc);
        }
    }
    if (text_w > 0) {
        int w = 20 + 38 + 12 + text_w + 20;
        if (w < 176) w = 176;
        if (w > 360) w = 360;
        p->width = w;
        p->height = 64;
    } else {
        p->width = 150;
        p->height = 56;
    }
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int x = work.left + ((work.right - work.left) - p->width) / 2;
    int y = work.bottom - 80 - p->height;
    if (p->hwnd != NULL) {
        SetWindowPos(p->hwnd, HWND_TOPMOST, x, y, p->width, p->height,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        HRGN rgn = CreateRoundRectRgn(0, 0, p->width + 1, p->height + 1, 22, 22);
        if (rgn != NULL) SetWindowRgn(p->hwnd, rgn, TRUE);
    }
}

static void pill_paint(PillState *p, HDC dc) {
    RECT rc = { 0, 0, p->width, p->height };
    HBRUSH bg = CreateSolidBrush(RGB(20, 20, 23));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    float level = p->level;
    if (!(level >= 0.0f)) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    const int max_bar_h = 24;
    const int min_bar_h = 4;
    const int bar_w = 4;
    const int gap = 4;
    const int bars_x = 20;
    const int bars_total = 5 * bar_w + 4 * gap;
    const int mid_y = (p->text != NULL && p->text[0] != L'\0') ? p->height - 30 : p->height / 2;
    const double pattern[5] = { 0.55, 0.85, 1.0, 0.8, 0.55 };
    for (int i = 0; i < 5; i++) {
        double frac = ((double)level - (double)i * 0.16) / 0.28;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        int h = min_bar_h + (int)(frac * (double)(max_bar_h - min_bar_h) * pattern[i]);
        int bx = bars_x + i * (bar_w + gap);
        int by = mid_y - h / 2;
        COLORREF col = frac > 0.02 ? RGB(242, 242, 242) : RGB(120, 120, 124);
        HBRUSH bar = CreateSolidBrush(col);
        RECT brc = { bx, by, bx + bar_w, by + h };
        FillRect(dc, &brc, bar);
        DeleteObject(bar);
    }

    uint64_t total_sec = p->duration_ms / 1000ULL;
    unsigned long long mm = total_sec / 60ULL;
    unsigned long long ss = total_sec % 60ULL;
    wchar_t dur[64];
    _snwprintf_s(dur, sizeof(dur) / sizeof(dur[0]), _TRUNCATE, L"%02llu:%02llu", mm, ss);
    int dur_x = bars_x + bars_total + 12;
    HGDIOBJ old = SelectObject(dc, p->dur_font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(242, 242, 242));
    SIZE dsz;
    GetTextExtentPoint32W(dc, dur, (int)wcslen(dur), &dsz);
    int dur_y = (p->text != NULL && p->text[0] != L'\0') ? (p->height - 30 - dsz.cy / 2)
                                                          : (p->height - dsz.cy) / 2;
    TextOutW(dc, dur_x, dur_y, dur, (int)wcslen(dur));
    if (p->text != NULL && p->text[0] != L'\0') {
        SelectObject(dc, p->text_font);
        SetTextColor(dc, RGB(175, 175, 178));
        RECT tr = { dur_x, 8, p->width - 16, 26 };
        DrawTextW(dc, p->text, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(dc, old);
}

static LRESULT CALLBACK pill_window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    PillState *p = (PillState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (p != NULL) pill_paint(p, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void pill_handle_cmd(PillState *p, PillCmd *cmd) {
    if (cmd == NULL) return;
    if (cmd->kind == 0) {
        if (p->hwnd == NULL) {
            HINSTANCE inst = GetModuleHandleW(NULL);
            WNDCLASSEXW wc;
            memset(&wc, 0, sizeof(wc));
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = pill_window_proc;
            wc.hInstance = inst;
            wc.lpszClassName = kPillClass;
            wc.hCursor = NULL;
            RegisterClassExW(&wc);
            HWND hwnd = CreateWindowExW(
                WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                    WS_EX_NOACTIVATE,
                kPillClass, L"Plume", WS_POPUP, 0, 0, 150, 56, NULL, NULL, inst, NULL);
            if (hwnd != NULL) {
                p->hwnd = hwnd;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
                SetLayeredWindowAttributes(hwnd, 0, 235, LWA_ALPHA);
            }
        }
        pill_layout(p);
        if (p->hwnd != NULL) {
            ShowWindow(p->hwnd, SW_SHOWNOACTIVATE);
            InvalidateRect(p->hwnd, NULL, TRUE);
            UpdateWindow(p->hwnd);
        }
    } else if (cmd->kind == 1) {
        if (p->hwnd == NULL) {
            // La mise à jour crée la pastille si elle n'existe pas encore.
            PillCmd show;
            memset(&show, 0, sizeof(show));
            show.kind = 0;
            pill_handle_cmd(p, &show);
        }
        p->level = cmd->level;
        p->duration_ms = cmd->duration_ms;
        free(p->text);
        p->text = utf8_to_wide(cmd->text != NULL ? cmd->text : "");
        pill_layout(p);
        if (p->hwnd != NULL) {
            InvalidateRect(p->hwnd, NULL, TRUE);
            UpdateWindow(p->hwnd);
        }
    } else if (cmd->kind == 2) {
        if (p->hwnd != NULL) {
            ShowWindow(p->hwnd, SW_HIDE);
        }
    }
    free(cmd->text);
    free(cmd);
}

static DWORD WINAPI pill_thread_main(LPVOID param) {
    (void)param;
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    PillState state;
    memset(&state, 0, sizeof(state));
    state.dur_font = CreateFontW(-16, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, L"Consolas");
    state.text_font = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    if (g_pill_ready != NULL) SetEvent(g_pill_ready);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_PLUME_PILL) {
            pill_handle_cmd(&state, (PillCmd *)msg.lParam);
        }
    }
    free(state.text);
    if (state.hwnd != NULL) DestroyWindow(state.hwnd);
    if (state.dur_font != NULL) DeleteObject(state.dur_font);
    if (state.text_font != NULL) DeleteObject(state.text_font);
    return 0;
}

static void pill_ensure_thread(void) {
    if (!g_pill_init_done) {
        InitializeCriticalSection(&g_pill_init_lock);
        g_pill_init_done = true;
    }
    EnterCriticalSection(&g_pill_init_lock);
    if (g_pill_thread == NULL) {
        g_pill_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_pill_thread = CreateThread(NULL, 0, pill_thread_main, NULL, 0, &g_pill_thread_id);
        if (g_pill_thread != NULL && g_pill_ready != NULL) {
            WaitForSingleObject(g_pill_ready, 3000);
        }
        if (g_pill_ready != NULL) {
            CloseHandle(g_pill_ready);
            g_pill_ready = NULL;
        }
    }
    LeaveCriticalSection(&g_pill_init_lock);
}

static void pill_post(PillCmd *cmd) {
    pill_ensure_thread();
    if (g_pill_thread_id == 0 || !PostThreadMessageW(g_pill_thread_id, WM_PLUME_PILL, 0, (LPARAM)cmd)) {
        free(cmd->text);
        free(cmd);
    }
}

void ui_pill_show_handle(const JVal *req) {
    PillCmd *cmd = (PillCmd *)calloc(1u, sizeof(PillCmd));
    if (cmd == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    cmd->kind = 0;
    pill_post(cmd);
    respond_ok(req, "");
}

void ui_pill_update_handle(const JVal *req) {
    PillCmd *cmd = (PillCmd *)calloc(1u, sizeof(PillCmd));
    if (cmd == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    cmd->kind = 1;
    double level = json_obj_num(req, "level", 0.0);
    if (!(level >= 0.0)) level = 0.0;
    if (level > 1.0) level = 1.0;
    cmd->level = (float)level;
    double dur = json_obj_num(req, "duration_ms", 0.0);
    if (!(dur >= 0.0)) dur = 0.0;
    cmd->duration_ms = (uint64_t)dur;
    const char *text = json_obj_str(req, "text");
    cmd->text = str_dup_plume(text != NULL ? text : "");
    pill_post(cmd);
    respond_ok(req, "");
}

void ui_pill_hide_handle(const JVal *req) {
    PillCmd *cmd = (PillCmd *)calloc(1u, sizeof(PillCmd));
    if (cmd == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    cmd->kind = 2;
    pill_post(cmd);
    respond_ok(req, "");
}
