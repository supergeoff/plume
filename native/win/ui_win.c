// ui_win.c : presse-papiers, collage, raccourcis globaux, Échap, pastille, veille, sons,
// autorisations et panneaux de réglages Windows.
#include "common.h"

#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <mmsystem.h>
#include "../plume_tokens.h"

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

// --- Presse-papiers ---

static bool clipboard_open_retry(void) {
    for (int i = 0; i < 30; i++) {
        if (OpenClipboard(NULL)) {
            return true;
        }
        Sleep(10);
    }
    return false;
}

static bool clipboard_set_unicode_text(const wchar_t *text) {
    size_t len = wcslen(text);
    size_t bytes = (len + 1u) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem == NULL) {
        return false;
    }
    void *dst = GlobalLock(mem);
    if (dst == NULL) {
        GlobalFree(mem);
        return false;
    }
    memcpy(dst, text, bytes);
    GlobalUnlock(mem);
    if (!clipboard_open_retry()) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_UNICODETEXT, mem) != NULL;
    if (!ok) {
        GlobalFree(mem);
    }
    CloseClipboard();
    return ok;
}

typedef struct ClipFmt {
    UINT format;
    unsigned char *data;
    size_t len;
} ClipFmt;

typedef struct ClipSnapshot {
    ClipFmt *items;
    size_t len;
    size_t cap;
} ClipSnapshot;

static void clip_snapshot_free(ClipSnapshot *snap) {
    for (size_t i = 0; i < snap->len; i++) {
        free(snap->items[i].data);
    }
    free(snap->items);
    snap->items = NULL;
    snap->len = 0;
    snap->cap = 0;
}

static void clip_snapshot_add(ClipSnapshot *snap, UINT fmt, const void *data, size_t len) {
    if (snap->len == snap->cap) {
        size_t ncap = snap->cap == 0 ? 8u : snap->cap * 2u;
        ClipFmt *ni = (ClipFmt *)realloc(snap->items, ncap * sizeof(ClipFmt));
        if (ni == NULL) return;
        snap->items = ni;
        snap->cap = ncap;
    }
    unsigned char *copy = (unsigned char *)malloc(len > 0 ? len : 1u);
    if (copy == NULL) return;
    if (len > 0) memcpy(copy, data, len);
    snap->items[snap->len].format = fmt;
    snap->items[snap->len].data = copy;
    snap->items[snap->len].len = len;
    snap->len++;
}

// Sauvegarde les formats globaux du presse-papiers (texte, HTML, DIB, liste de fichiers, etc.).
static void clip_snapshot_save_locked(ClipSnapshot *snap) {
    UINT fmt = 0;
    while ((fmt = EnumClipboardFormats(fmt)) != 0) {
        // Ne garde que les formats stockés dans un bloc mémoire global (HGLOBAL) :
        // les handles GDI (bitmap, palette, métafichier) et les formats privés au
        // propriétaire ne peuvent pas être copiés avec GlobalLock.
        bool global_memory = false;
        switch (fmt) {
            case CF_TEXT:
            case CF_SYLK:
            case CF_DIF:
            case CF_TIFF:
            case CF_OEMTEXT:
            case CF_DIB:
            case CF_PENDATA:
            case CF_RIFF:
            case CF_WAVE:
            case CF_UNICODETEXT:
            case CF_HDROP:
            case CF_LOCALE:
            case CF_DIBV5:
                global_memory = true;
                break;
            default:
                if (fmt >= 0xC000u && fmt <= 0xFFFFu) {
                    global_memory = true;
                }
                break;
        }
        if (!global_memory) {
            continue;
        }
        HANDLE h = GetClipboardData(fmt);
        if (h == NULL) continue;
        SIZE_T size = GlobalSize(h);
        if (size == 0) continue;
        void *p = GlobalLock(h);
        if (p == NULL) continue;
        clip_snapshot_add(snap, fmt, p, (size_t)size);
        GlobalUnlock(h);
    }
}

static bool clip_snapshot_restore_locked(const ClipSnapshot *snap) {
    EmptyClipboard();
    for (size_t i = 0; i < snap->len; i++) {
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, snap->items[i].len);
        if (mem == NULL) continue;
        void *dst = GlobalLock(mem);
        if (dst == NULL) {
            GlobalFree(mem);
            continue;
        }
        memcpy(dst, snap->items[i].data, snap->items[i].len);
        GlobalUnlock(mem);
        if (SetClipboardData(snap->items[i].format, mem) == NULL) {
            GlobalFree(mem);
        }
    }
    return true;
}

void ui_clipboard_set_handle(const JVal *req) {
    const char *text = json_obj_str(req, "text");
    if (text == NULL) {
        respond_error(req, "bad_request", "text requis");
        return;
    }
    wchar_t *w = utf8_to_wide(text);
    if (w == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    bool ok = clipboard_set_unicode_text(w);
    free(w);
    if (!ok) {
        respond_error(req, "io", "Presse-papiers indisponible");
        return;
    }
    DWORD seq = GetClipboardSequenceNumber();
    Buf fields;
    buf_init(&fields);
    buf_json_kv_u64(&fields, "change_count", (uint64_t)seq);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

void ui_clipboard_get_handle(const JVal *req) {
    char *utf8 = NULL;
    if (clipboard_open_retry()) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h != NULL) {
            wchar_t *w = (wchar_t *)GlobalLock(h);
            if (w != NULL) {
                utf8 = wide_to_utf8(w);
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    }
    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "text", utf8 != NULL ? utf8 : "");
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
    free(utf8);
}

static void send_ctrl_v(void) {
    INPUT in[4];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = 'V';
    in[2].type = INPUT_KEYBOARD;
    in[2].ki.wVk = 'V';
    in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD;
    in[3].ki.wVk = VK_CONTROL;
    in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
}

void ui_paste_text_handle(const JVal *req) {
    const char *text = json_obj_str(req, "text");
    if (text == NULL) {
        respond_error(req, "bad_request", "text requis");
        return;
    }
    wchar_t *w = utf8_to_wide(text);
    if (w == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    ClipSnapshot saved;
    memset(&saved, 0, sizeof(saved));
    if (clipboard_open_retry()) {
        clip_snapshot_save_locked(&saved);
        CloseClipboard();
    }
    if (!clipboard_set_unicode_text(w)) {
        free(w);
        clip_snapshot_free(&saved);
        Buf fields;
        buf_init(&fields);
        buf_json_kv_bool(&fields, "pasted", false);
        buf_json_kv_bool(&fields, "restored", false);
        buf_json_kv_str(&fields, "reason", "clipboard");
        respond_ok(req, fields.data != NULL ? fields.data : "");
        buf_free(&fields);
        return;
    }
    DWORD our_seq = GetClipboardSequenceNumber();
    send_ctrl_v();
    Sleep(250);
    bool restored = false;
    if (GetClipboardSequenceNumber() == our_seq) {
        if (clipboard_open_retry()) {
            restored = clip_snapshot_restore_locked(&saved);
            CloseClipboard();
        }
    }
    clip_snapshot_free(&saved);
    free(w);
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "pasted", true);
    buf_json_kv_bool(&fields, "restored", restored);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

// --- Raccourcis clavier globaux et surveillance d'Échap ---

#define WM_PLUME_HOTREQ (WM_APP + 41)

typedef struct HotReq {
    int kind; // 1 register, 2 unregister, 3 escape
    const JVal *req;
    HANDLE done;
} HotReq;

typedef struct HotSlot {
    char slot[16];
    bool used;
    UINT vk;
    UINT mods;
    UINT id;
    bool pressed;
    UINT_PTR timer;
} HotSlot;

static CRITICAL_SECTION g_hot_init_lock;
static bool g_hot_init_done = false;
static HANDLE g_hot_ready = NULL;
static DWORD g_hot_thread_id = 0;
static HANDLE g_hot_thread = NULL;
static HotSlot g_slots[2];
static UINT g_next_hot_id = 1;
static HHOOK g_esc_hook = NULL;
static bool g_esc_enabled = false;

static UINT translate_carbon_keycode(uint32_t code) {
    switch (code) {
        case 0: return 'A'; case 1: return 'S'; case 2: return 'D'; case 3: return 'F';
        case 4: return 'H'; case 5: return 'G'; case 6: return 'Z'; case 7: return 'X';
        case 8: return 'C'; case 9: return 'V'; case 11: return 'B'; case 12: return 'Q';
        case 13: return 'W'; case 14: return 'E'; case 15: return 'R'; case 16: return 'Y';
        case 17: return 'T'; case 31: return 'O'; case 32: return 'U'; case 34: return 'I';
        case 35: return 'P'; case 37: return 'L'; case 38: return 'J'; case 40: return 'K';
        case 45: return 'N'; case 46: return 'M';
        case 18: return '1'; case 19: return '2'; case 20: return '3'; case 21: return '4';
        case 23: return '5'; case 22: return '6'; case 26: return '7'; case 28: return '8';
        case 25: return '9'; case 29: return '0';
        case 49: return VK_SPACE;
        case 36: return VK_RETURN;
        case 48: return VK_TAB;
        case 53: return VK_ESCAPE;
        case 51: return VK_BACK;
        case 123: return VK_LEFT;
        case 124: return VK_RIGHT;
        case 125: return VK_DOWN;
        case 126: return VK_UP;
        case 122: return VK_F1; case 120: return VK_F2; case 99: return VK_F3;
        case 118: return VK_F4; case 96: return VK_F5; case 97: return VK_F6;
        case 98: return VK_F7; case 100: return VK_F8; case 101: return VK_F9;
        case 109: return VK_F10; case 103: return VK_F11; case 111: return VK_F12;
        default: return 0;
    }
}

static UINT translate_carbon_modifiers(uint32_t mods) {
    UINT out = 0;
    if (mods & 4096u) out |= MOD_CONTROL;
    if (mods & 2048u) out |= MOD_ALT;
    if (mods & 256u) out |= MOD_WIN;
    if (mods & 512u) out |= MOD_SHIFT;
    return out;
}

static void hot_emit(const char *slot, const char *phase) {
    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "slot", slot);
    buf_json_kv_str(&fields, "phase", phase);
    emit_event("hotkey", fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

static void hot_unregister_slot(HotSlot *s) {
    if (!s->used) return;
    if (s->id != 0) UnregisterHotKey(NULL, s->id);
    if (s->timer != 0) {
        KillTimer(NULL, s->timer);
        s->timer = 0;
    }
    s->used = false;
    s->pressed = false;
    s->vk = 0;
    s->mods = 0;
    s->id = 0;
    s->slot[0] = '\0';
}

static LRESULT CALLBACK esc_hook_proc(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION && (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT *kb = (const KBDLLHOOKSTRUCT *)lparam;
        if (kb != NULL && kb->vkCode == VK_ESCAPE && g_esc_enabled) {
            emit_event("escape", "");
        }
    }
    return CallNextHookEx(g_esc_hook, code, wparam, lparam);
}

static void hot_handle_register(const JVal *req) {
    const char *slot_name = json_obj_str(req, "slot");
    if (slot_name == NULL ||
        (strcmp(slot_name, "dictation") != 0 && strcmp(slot_name, "meeting") != 0)) {
        respond_error(req, "bad_request", "slot invalide");
        return;
    }
    double key_code = json_obj_num(req, "key_code", 0.0);
    double modifiers = json_obj_num(req, "modifiers", 0.0);
    if (key_code < 0.0) key_code = 0.0;
    if (modifiers < 0.0) modifiers = 0.0;
    int slot_index = strcmp(slot_name, "dictation") == 0 ? 0 : 1;
    hot_unregister_slot(&g_slots[slot_index]);
    UINT vk = translate_carbon_keycode((uint32_t)key_code);
    UINT mods = translate_carbon_modifiers((uint32_t)modifiers);
    if (vk == 0) {
        respond_error(req, "hotkey_failed", "Touche non prise en charge");
        return;
    }
    if (mods == 0) {
        respond_error(req, "hotkey_failed", "Un modificateur est requis");
        return;
    }
    UINT id = g_next_hot_id++;
    if (id == 0) id = g_next_hot_id++;
    if (!RegisterHotKey(NULL, id, mods | MOD_NOREPEAT, vk)) {
        DWORD err = GetLastError();
        if (err == ERROR_HOTKEY_ALREADY_REGISTERED) {
            respond_error(req, "hotkey_taken", "Ce raccourci est déjà utilisé par le système");
        } else {
            char msg[160];
            snprintf(msg, sizeof(msg), "Enregistrement du raccourci impossible (code %lu)",
                     (unsigned long)err);
            respond_error(req, "hotkey_failed", msg);
        }
        return;
    }
    HotSlot *s = &g_slots[slot_index];
    s->used = true;
    s->vk = vk;
    s->mods = mods;
    s->id = id;
    s->pressed = false;
    s->timer = 0;
    snprintf(s->slot, sizeof(s->slot), "%s", slot_name);
    respond_ok(req, "");
}

static void hot_handle_unregister(const JVal *req) {
    const char *slot_name = json_obj_str(req, "slot");
    if (slot_name == NULL || slot_name[0] == '\0') {
        respond_error(req, "bad_request", "slot requis");
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (g_slots[i].used && strcmp(g_slots[i].slot, slot_name) == 0) {
            hot_unregister_slot(&g_slots[i]);
        }
    }
    respond_ok(req, "");
}

static void hot_handle_escape(const JVal *req) {
    bool enabled = json_obj_bool(req, "enabled", false);
    if (enabled && !g_esc_enabled) {
        g_esc_enabled = true;
        if (g_esc_hook == NULL) {
            g_esc_hook = SetWindowsHookExW(WH_KEYBOARD_LL, esc_hook_proc, GetModuleHandleW(NULL), 0);
            if (g_esc_hook == NULL) {
                g_esc_enabled = false;
            }
        }
    } else if (!enabled && g_esc_enabled) {
        g_esc_enabled = false;
        if (g_esc_hook != NULL) {
            UnhookWindowsHookEx(g_esc_hook);
            g_esc_hook = NULL;
        }
    }
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "enabled", g_esc_enabled);
    buf_json_kv_bool(&fields, "accessibility", true);
    buf_json_kv_bool(&fields, "global", g_esc_enabled);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

static void hot_handle_request(HotReq *hr) {
    if (hr == NULL) return;
    if (hr->kind == 1) {
        hot_handle_register(hr->req);
    } else if (hr->kind == 2) {
        hot_handle_unregister(hr->req);
    } else if (hr->kind == 3) {
        hot_handle_escape(hr->req);
    }
    if (hr->done != NULL) SetEvent(hr->done);
}

static DWORD WINAPI hot_thread_main(LPVOID param) {
    (void)param;
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    if (g_hot_ready != NULL) SetEvent(g_hot_ready);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_PLUME_HOTREQ) {
            hot_handle_request((HotReq *)msg.lParam);
        } else if (msg.message == WM_HOTKEY) {
            UINT id = (UINT)msg.wParam;
            for (int i = 0; i < 2; i++) {
                HotSlot *s = &g_slots[i];
                if (s->used && s->id == id) {
                    if (!s->pressed) {
                        s->pressed = true;
                        hot_emit(s->slot, "pressed");
                        if (s->timer == 0) {
                            s->timer = SetTimer(NULL, (UINT_PTR)(i + 1), 15, NULL);
                        }
                    }
                    break;
                }
            }
        } else if (msg.message == WM_TIMER) {
            UINT_PTR tid = msg.wParam;
            int idx = (int)tid - 1;
            if (idx >= 0 && idx < 2) {
                HotSlot *s = &g_slots[idx];
                if (s->used && s->pressed) {
                    if ((GetAsyncKeyState((int)s->vk) & 0x8000) == 0) {
                        s->pressed = false;
                        if (s->timer != 0) {
                            KillTimer(NULL, s->timer);
                            s->timer = 0;
                        }
                        hot_emit(s->slot, "released");
                    }
                } else if (s->timer != 0) {
                    KillTimer(NULL, s->timer);
                    s->timer = 0;
                }
            }
        }
    }
    return 0;
}

static void hot_ensure_thread(void) {
    if (!g_hot_init_done) {
        InitializeCriticalSection(&g_hot_init_lock);
        g_hot_init_done = true;
    }
    EnterCriticalSection(&g_hot_init_lock);
    if (g_hot_thread == NULL) {
        g_hot_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
        g_hot_thread = CreateThread(NULL, 0, hot_thread_main, NULL, 0, &g_hot_thread_id);
        if (g_hot_thread != NULL && g_hot_ready != NULL) {
            WaitForSingleObject(g_hot_ready, 3000);
        }
        if (g_hot_ready != NULL) {
            CloseHandle(g_hot_ready);
            g_hot_ready = NULL;
        }
    }
    LeaveCriticalSection(&g_hot_init_lock);
}

static void hot_post_sync(HotReq *hr, const JVal *req) {
    hot_ensure_thread();
    hr->req = req;
    hr->done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_hot_thread_id == 0 || hr->done == NULL ||
        !PostThreadMessageW(g_hot_thread_id, WM_PLUME_HOTREQ, 0, (LPARAM)hr)) {
        if (hr->done != NULL) CloseHandle(hr->done);
        respond_error(req, "hotkey_failed", "Service des raccourcis indisponible");
        return;
    }
    DWORD w = WaitForSingleObject(hr->done, 5000);
    CloseHandle(hr->done);
    if (w != WAIT_OBJECT_0) {
        respond_error(req, "hotkey_failed", "Service des raccourcis indisponible");
    }
}

void ui_hotkey_register_handle(const JVal *req) {
    HotReq hr;
    memset(&hr, 0, sizeof(hr));
    hr.kind = 1;
    hot_post_sync(&hr, req);
}

void ui_hotkey_unregister_handle(const JVal *req) {
    HotReq hr;
    memset(&hr, 0, sizeof(hr));
    hr.kind = 2;
    hot_post_sync(&hr, req);
}

void ui_escape_monitor_handle(const JVal *req) {
    HotReq hr;
    memset(&hr, 0, sizeof(hr));
    hr.kind = 3;
    hot_post_sync(&hr, req);
}

// --- Pastille ---

#define WM_PLUME_PILL (WM_APP + 52)

typedef enum PillKind {
    PK_LEGACY = 0,
    PK_LISTENING,
    PK_WORKING,
    PK_DONE,
    PK_COPIED,
    PK_MESSAGE
} PillKind;

static bool g_pill_font_loaded = false;

static void pill_load_font(void) {
    wchar_t exe[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])));
    if (len == 0 || len >= sizeof(exe) / sizeof(exe[0])) {
        return;
    }
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (slash == NULL) {
        return;
    }
    *slash = L'\0';
    wchar_t candidates[4][MAX_PATH];
    _snwprintf_s(candidates[0], MAX_PATH, _TRUNCATE, L"%ls\\resources\\fonts\\Figtree-Medium.ttf", exe);
    _snwprintf_s(candidates[1], MAX_PATH, _TRUNCATE, L"%ls\\..\\resources\\fonts\\Figtree-Medium.ttf", exe);
    _snwprintf_s(candidates[2], MAX_PATH, _TRUNCATE, L"%ls\\..\\design\\plume-fonts\\Figtree-Medium.ttf", exe);
    _snwprintf_s(candidates[3], MAX_PATH, _TRUNCATE, L"design\\plume-fonts\\Figtree-Medium.ttf");
    for (int i = 0; i < 4; i++) {
        if (GetFileAttributesW(candidates[i]) == INVALID_FILE_ATTRIBUTES) {
            continue;
        }
        if (AddFontResourceExW(candidates[i], FR_PRIVATE, NULL) > 0) {
            g_pill_font_loaded = true;
            return;
        }
    }
}

void ui_helper_init(void) {
    typedef BOOL(WINAPI * SetProcessDpiAwarenessContextFn)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    bool dpi_ok = false;
    if (user32 != NULL) {
        SetProcessDpiAwarenessContextFn fn =
            (SetProcessDpiAwarenessContextFn)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn != NULL) {
            dpi_ok = fn((HANDLE)(intptr_t)-4) != FALSE;
        }
    }
    if (!dpi_ok) {
        SetProcessDPIAware();
    }
    pill_load_font();
}

typedef struct PillCmd {
    int kind; // 0 show, 1 update, 2 hide
    float level;
    uint64_t duration_ms;
    char *text;
    PillKind state;
} PillCmd;

typedef struct PillState {
    HWND hwnd;
    float level;
    uint64_t duration_ms;
    wchar_t *text;
    PillKind state;
    UINT dpi;
    int width;
    int height;
    int pos_x;
    int pos_y;
} PillState;

static CRITICAL_SECTION g_pill_init_lock;
static bool g_pill_init_done = false;
static HANDLE g_pill_ready = NULL;
static DWORD g_pill_thread_id = 0;
static HANDLE g_pill_thread = NULL;
static const wchar_t *kPillClass = L"PlumePillWindow";

static PillKind pill_kind_from_utf8(const char *s) {
    if (s == NULL || s[0] == '\0') return PK_LEGACY;
    if (strcmp(s, "listening") == 0) return PK_LISTENING;
    if (strcmp(s, "working") == 0) return PK_WORKING;
    if (strcmp(s, "done") == 0) return PK_DONE;
    if (strcmp(s, "copied") == 0) return PK_COPIED;
    if (strcmp(s, "message") == 0) return PK_MESSAGE;
    return PK_LEGACY;
}

static UINT pill_window_dpi(HWND hwnd) {
    if (hwnd != NULL) {
        typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32 != NULL) {
            GetDpiForWindowFn fn = (GetDpiForWindowFn)(void *)GetProcAddress(user32, "GetDpiForWindow");
            if (fn != NULL) {
                UINT d = fn(hwnd);
                if (d >= 48) return d;
            }
        }
    }
    HDC dc = GetDC(NULL);
    if (dc != NULL) {
        int d = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
        if (d >= 48) return (UINT)d;
    }
    return 96u;
}

static HFONT pill_make_font(UINT dpi) {
    int px = (int)((13.0 * (double)dpi * 4.0) / 96.0 + 0.5);
    if (px < 8) px = 8;
    const wchar_t *face = g_pill_font_loaded ? L"Figtree Medium" : L"Segoe UI";
    return CreateFontW(-px, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                       DEFAULT_PITCH | FF_SWISS, face);
}

static int pill_text_width(HDC dc, HFONT font, const wchar_t *s) {
    if (dc == NULL || font == NULL || s == NULL || s[0] == L'\0') return 0;
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz;
    memset(&sz, 0, sizeof(sz));
    int ok = GetTextExtentPoint32W(dc, s, (int)wcslen(s), &sz);
    SelectObject(dc, old);
    return ok ? (int)sz.cx : 0;
}

static int pill_time_width(HDC dc, HFONT font, const wchar_t *s, int *out_cell, int *out_colon) {
    int zero_w = pill_text_width(dc, font, L"0");
    int colon_w = pill_text_width(dc, font, L":");
    if (zero_w < 1) zero_w = 1;
    if (colon_w < 1) colon_w = 1;
    int cell = (zero_w * 626 + 321) / 643;
    if (cell < 1) cell = zero_w;
    if (out_cell != NULL) *out_cell = cell;
    if (out_colon != NULL) *out_colon = colon_w;
    int total = 0;
    for (size_t i = 0; s != NULL && s[i] != L'\0'; i++) {
        if (s[i] >= L'0' && s[i] <= L'9') {
            total += cell;
        } else {
            total += colon_w;
        }
    }
    return total;
}

static void pill_time_string(uint64_t duration_ms, wchar_t *buf, size_t cap) {
    uint64_t total_sec = duration_ms / 1000ULL;
    unsigned long long mm = total_sec / 60ULL;
    unsigned long long ss = total_sec % 60ULL;
    _snwprintf_s(buf, cap, _TRUNCATE, L"%llu:%02llu", mm, ss);
}

typedef struct PillMetrics {
    PillKind kind;
    const wchar_t *label;
    wchar_t time_buf[64];
    BOOL show_time;
    int icon_pt;
    int time_w;
    int label_w;
    int content_w;
    int width4;
    int height4;
    int height_px;
    double scale;
    int width_px;
} PillMetrics;

static void pill_compute_metrics(PillState *p, HDC dc, HFONT font, UINT dpi, PillMetrics *m) {
    memset(m, 0, sizeof(*m));
    double dpi_scale = (double)dpi / 96.0;
    m->height_px = (int)(40.0 * dpi_scale + 0.5);
    if (m->height_px < 1) m->height_px = 1;
    m->height4 = m->height_px * 4;
    m->scale = (double)m->height4 / 40.0;
    double S = m->scale;
    m->kind = p->state;
    const wchar_t *text = p->text != NULL ? p->text : L"";
    m->label = text;
    m->icon_pt = 0;
    switch (p->state) {
        case PK_LISTENING:
            m->label = L"";
            m->show_time = TRUE;
            m->icon_pt = 27;
            break;
        case PK_LEGACY:
            m->label = text;
            m->show_time = TRUE;
            m->icon_pt = 27;
            break;
        case PK_WORKING:
            if (text[0] == L'\0') m->label = L"Transcription";
            m->icon_pt = 23;
            break;
        case PK_DONE:
            if (text[0] == L'\0') m->label = L"Texte coll\u00e9";
            m->icon_pt = 16;
            break;
        case PK_COPIED:
            if (text[0] == L'\0') m->label = L"Texte copi\u00e9";
            m->icon_pt = 16;
            break;
        case PK_MESSAGE:
            m->label = text;
            m->icon_pt = 0;
            break;
    }
    if (m->show_time) {
        pill_time_string(p->duration_ms, m->time_buf, sizeof(m->time_buf) / sizeof(m->time_buf[0]));
        m->time_w = pill_time_width(dc, font, m->time_buf, NULL, NULL);
    }
    int icon_w = (int)((double)m->icon_pt * S + 0.5);
    int gap = (int)(10.0 * S + 0.5);
    m->label_w = pill_text_width(dc, font, m->label);
    int content = icon_w;
    if (m->time_w > 0) {
        if (content > 0) content += gap;
        content += m->time_w;
    }
    if (m->label_w > 0) {
        if (content > 0) content += gap;
        content += m->label_w;
    }
    m->content_w = content;
    int border_and_padding = (int)(34.0 * S + 0.5);
    int total4 = border_and_padding + content;
    m->width4 = ((total4 + 3) / 4) * 4;
    m->width_px = m->width4 / 4;
}

static void pill_fill_round_rect(HDC dc, int x, int y, int w, int h, int ellipse_d, COLORREF color) {
    if (w <= 0 || h <= 0) return;
    if (ellipse_d > w) ellipse_d = w;
    if (ellipse_d > h) ellipse_d = h;
    if (ellipse_d < 1) ellipse_d = 1;
    HBRUSH brush = CreateSolidBrush(color);
    if (brush == NULL) return;
    HGDIOBJ old_brush = SelectObject(dc, brush);
    HGDIOBJ old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, x, y, x + w, y + h, ellipse_d, ellipse_d);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(brush);
}

static void pill_draw_content_mask(HDC dc, PillState *p, const PillMetrics *m, HFONT font) {
    double S = m->scale;
    int W4 = m->width4;
    int H4 = m->height4;
    int x_icon = (int)(17.0 * S + 0.5);
    int center_y = H4 / 2;
    if (m->kind == PK_LISTENING || m->kind == PK_LEGACY) {
        float lv = p->level;
        if (!(lv >= 0.0f)) lv = 0.0f;
        if (lv > 1.0f) lv = 1.0f;
        const double pattern[5] = { 0.55, 0.85, 1.0, 0.8, 0.55 };
        int bar_w_pt = 3;
        int bar_w = (int)(bar_w_pt * S + 0.5);
        if (bar_w < 1) bar_w = 1;
        for (int i = 0; i < 5; i++) {
            double frac = ((double)lv - (double)i * 0.16) / 0.28;
            if (frac < 0.0) frac = 0.0;
            if (frac > 1.0) frac = 1.0;
            double h_pt = 6.0 + frac * 12.0 * pattern[i];
            int bar_h = (int)(h_pt * S + 0.5);
            if (bar_h < 1) bar_h = 1;
            int bx = x_icon + (int)((double)(i * 6) * S + 0.5);
            int by = center_y - bar_h / 2;
            pill_fill_round_rect(dc, bx, by, bar_w, bar_h, bar_w, RGB(255, 255, 255));
        }
    } else if (m->kind == PK_WORKING) {
        // Les trois points sont composés avec leur couleur exacte dans la boucle finale.
    } else if (m->kind == PK_DONE) {
        const double u = 16.0 / 24.0;
        int pen_w = (int)(1.6 * u * S + 0.5);
        if (pen_w < 1) pen_w = 1;
        LOGBRUSH lb;
        memset(&lb, 0, sizeof(lb));
        lb.lbStyle = BS_SOLID;
        lb.lbColor = RGB(255, 255, 255);
        HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                                (DWORD)pen_w, &lb, 0, NULL);
        if (pen != NULL) {
            HGDIOBJ old = SelectObject(dc, pen);
            POINT pts[3];
            pts[0].x = x_icon + (int)(5.0 * u * S + 0.5);
            pts[0].y = (int)((12.0 + 12.5 * u) * S + 0.5);
            pts[1].x = x_icon + (int)(9.5 * u * S + 0.5);
            pts[1].y = (int)((12.0 + 17.0 * u) * S + 0.5);
            pts[2].x = x_icon + (int)(19.0 * u * S + 0.5);
            pts[2].y = (int)((12.0 + 7.5 * u) * S + 0.5);
            Polyline(dc, pts, 3);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    } else if (m->kind == PK_COPIED) {
        const double u = 16.0 / 24.0;
        int pen_w = (int)(1.6 * u * S + 0.5);
        if (pen_w < 1) pen_w = 1;
        LOGBRUSH lb;
        memset(&lb, 0, sizeof(lb));
        lb.lbStyle = BS_SOLID;
        lb.lbColor = RGB(255, 255, 255);
        HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                                (DWORD)pen_w, &lb, 0, NULL);
        if (pen != NULL) {
            HGDIOBJ old_pen = SelectObject(dc, pen);
            HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            POINT back[5];
            back[0].x = x_icon + (int)(5.0 * u * S + 0.5);
            back[0].y = (int)((12.0 + 15.0 * u) * S + 0.5);
            back[1].x = x_icon + (int)(4.0 * u * S + 0.5);
            back[1].y = (int)((12.0 + 15.0 * u) * S + 0.5);
            back[2].x = x_icon + (int)(4.0 * u * S + 0.5);
            back[2].y = (int)((12.0 + 4.0 * u) * S + 0.5);
            back[3].x = x_icon + (int)(15.0 * u * S + 0.5);
            back[3].y = (int)((12.0 + 4.0 * u) * S + 0.5);
            back[4].x = x_icon + (int)(15.0 * u * S + 0.5);
            back[4].y = (int)((12.0 + 5.0 * u) * S + 0.5);
            Polyline(dc, back, 5);
            int fx = x_icon + (int)(9.0 * u * S + 0.5);
            int fy = (int)((12.0 + 9.0 * u) * S + 0.5);
            int fw = (int)(11.0 * u * S + 0.5);
            int fh = (int)(11.0 * u * S + 0.5);
            int rad = (int)(4.0 * u * S + 0.5);
            RoundRect(dc, fx, fy, fx + fw, fy + fh, rad, rad);
            SelectObject(dc, old_brush);
            SelectObject(dc, old_pen);
            DeleteObject(pen);
        }
    }
    (void)W4;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    HGDIOBJ old_font = SelectObject(dc, font);
    int text_shift = (int)(1.0 * S + 0.5);
    int cursor_x = (int)((34.0 / 2.0) * S + 0.5);
    if (m->kind == PK_LISTENING || m->kind == PK_LEGACY) {
        int icon_w = (int)((double)m->icon_pt * S + 0.5);
        int gap = (int)(10.0 * S + 0.5);
        cursor_x = x_icon + icon_w + gap;
        int cell = 0, colon = 0;
        pill_time_width(dc, font, m->time_buf, &cell, &colon);
        for (size_t i = 0; m->time_buf[i] != L'\0'; i++) {
            int cw = (m->time_buf[i] >= L'0' && m->time_buf[i] <= L'9') ? cell : colon;
            RECT chr;
            chr.left = cursor_x;
            chr.top = -text_shift;
            chr.right = cursor_x + cw;
            chr.bottom = H4 - text_shift;
            wchar_t one[2] = { m->time_buf[i], L'\0' };
            DrawTextW(dc, one, 1, &chr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            cursor_x += cw;
        }
        if (m->label_w > 0) {
            cursor_x += gap;
            RECT lr;
            lr.left = cursor_x;
            lr.top = -text_shift;
            lr.right = W4;
            lr.bottom = H4 - text_shift;
            DrawTextW(dc, m->label, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    } else {
        if (m->icon_pt > 0) {
            int icon_w = (int)((double)m->icon_pt * S + 0.5);
            int gap = (int)(10.0 * S + 0.5);
            cursor_x = x_icon + icon_w + gap;
        } else {
            cursor_x = (int)(17.0 * S + 0.5);
        }
        if (m->label_w > 0) {
            RECT lr;
            lr.left = cursor_x;
            lr.top = -text_shift;
            lr.right = W4;
            lr.bottom = H4 - text_shift;
            DrawTextW(dc, m->label, -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    }
    SelectObject(dc, old_font);
}

static void pill_render_and_show(PillState *p) {
    if (p->hwnd == NULL) return;
    int Wpx = p->width;
    int Hpx = p->height;
    if (Wpx < 1 || Hpx < 1) return;
    int W4 = Wpx * 4;
    int H4 = Hpx * 4;

    HDC screen = GetDC(NULL);
    HDC mask_dc = CreateCompatibleDC(screen);
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W4;
    bmi.bmiHeader.biHeight = -H4;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *mask_bits = NULL;
    HBITMAP mask_bmp = CreateDIBSection(mask_dc, &bmi, DIB_RGB_COLORS, &mask_bits, NULL, 0);
    if (mask_bmp == NULL || mask_bits == NULL) {
        if (mask_bmp != NULL) DeleteObject(mask_bmp);
        DeleteDC(mask_dc);
        ReleaseDC(NULL, screen);
        return;
    }
    HGDIOBJ old_mask_bmp = SelectObject(mask_dc, mask_bmp);
    size_t mask_count = (size_t)W4 * (size_t)H4;
    unsigned char *outer = (unsigned char *)malloc(mask_count);
    unsigned char *inner = (unsigned char *)malloc(mask_count);
    unsigned char *content = (unsigned char *)malloc(mask_count);
    if (outer == NULL || inner == NULL || content == NULL) {
        free(outer);
        free(inner);
        free(content);
        SelectObject(mask_dc, old_mask_bmp);
        DeleteObject(mask_bmp);
        DeleteDC(mask_dc);
        ReleaseDC(NULL, screen);
        return;
    }
    unsigned char *mb = (unsigned char *)mask_bits;

    UINT dpi = pill_window_dpi(p->hwnd);
    HFONT font = pill_make_font(dpi);
    PillMetrics m;
    pill_compute_metrics(p, mask_dc, font, dpi, &m);
    double S = m.scale;
    int border = (int)(1.0 * S + 0.5);
    if (border < 1) border = 1;

    // Masque extérieur de la capsule.
    PatBlt(mask_dc, 0, 0, W4, H4, BLACKNESS);
    pill_fill_round_rect(mask_dc, 0, 0, W4, H4, H4, RGB(255, 255, 255));
    GdiFlush();
    for (size_t i = 0; i < mask_count; i++) outer[i] = mb[i * 4];

    // Masque intérieur (sous la bordure).
    PatBlt(mask_dc, 0, 0, W4, H4, BLACKNESS);
    pill_fill_round_rect(mask_dc, border, border, W4 - 2 * border, H4 - 2 * border,
                         H4 - 2 * border, RGB(255, 255, 255));
    GdiFlush();
    for (size_t i = 0; i < mask_count; i++) inner[i] = mb[i * 4];

    // Masque du contenu.
    PatBlt(mask_dc, 0, 0, W4, H4, BLACKNESS);
    pill_draw_content_mask(mask_dc, p, &m, font);
    GdiFlush();
    for (size_t i = 0; i < mask_count; i++) content[i] = mb[i * 4];

    HDC final_dc = CreateCompatibleDC(screen);
    void *final_bits = NULL;
    HBITMAP final_bmp = CreateDIBSection(final_dc, &bmi, DIB_RGB_COLORS, &final_bits, NULL, 0);
    if (final_bmp != NULL && final_bits != NULL) {
        unsigned char *fb = (unsigned char *)final_bits;
        double bgR = (double)((PLUME_PILL_BG >> 16) & 255u);
        double bgG = (double)((PLUME_PILL_BG >> 8) & 255u);
        double bgB = (double)(PLUME_PILL_BG & 255u);
        double boR = (double)((PLUME_PILL_BORDER >> 16) & 255u);
        double boG = (double)((PLUME_PILL_BORDER >> 8) & 255u);
        double boB = (double)(PLUME_PILL_BORDER & 255u);
        double coR = (double)((PLUME_PILL_CONTENT >> 16) & 255u);
        double coG = (double)((PLUME_PILL_CONTENT >> 8) & 255u);
        double coB = (double)(PLUME_PILL_CONTENT & 255u);
        for (int y = 0; y < Hpx; y++) {
            for (int x = 0; x < Wpx; x++) {
                unsigned int so = 0, si = 0, sc = 0;
                for (int dy = 0; dy < 4; dy++) {
                    size_t row = (size_t)(y * 4 + dy) * (size_t)W4 + (size_t)(x * 4);
                    for (int dx = 0; dx < 4; dx++) {
                        so += outer[row + (size_t)dx];
                        si += inner[row + (size_t)dx];
                        sc += content[row + (size_t)dx];
                    }
                }
                double o = (double)so / (255.0 * 16.0);
                double in = (double)si / (255.0 * 16.0);
                double c = (double)sc / (255.0 * 16.0);
                double r = 0.0, g = 0.0, b = 0.0;
                if (o > 1e-6) {
                    double fw = in / o;
                    if (fw < 0.0) fw = 0.0;
                    if (fw > 1.0) fw = 1.0;
                    double bw = 1.0 - fw;
                    double baseR = bgR * fw + boR * bw;
                    double baseG = bgG * fw + boG * bw;
                    double baseB = bgB * fw + boB * bw;
                    r = baseR * (1.0 - c) + coR * c;
                    g = baseG * (1.0 - c) + coG * c;
                    b = baseB * (1.0 - c) + coB * c;
                }
                if (p->state == PK_WORKING && o > 1e-6) {
                    const double dot_colors[3] = { 236.0, 138.0, 92.0 };
                    for (int di = 0; di < 3; di++) {
                        double cov = 0.0;
                        double dcy = 19.5 + (double)di * 9.0;
                        for (int sy = 0; sy < 4; sy++) {
                            for (int sx = 0; sx < 4; sx++) {
                                double lx = ((double)(x * 4 + sx) + 0.5) / S;
                                double ly = ((double)(y * 4 + sy) + 0.5) / S;
                                double ddx = lx - dcy;
                                double ddy = ly - 20.0;
                                if (ddx * ddx + ddy * ddy <= 6.25) {
                                    cov += 1.0;
                                }
                            }
                        }
                        if (cov <= 0.0) continue;
                        cov /= 16.0;
                        double dc = dot_colors[di] / 255.0;
                        r = r * (1.0 - cov) + dc * cov;
                        g = g * (1.0 - cov) + dc * cov;
                        b = b * (1.0 - cov) + dc * cov;
                    }
                }
                double a = o;
                double pr = r * a + 0.5;
                double pg = g * a + 0.5;
                double pb = b * a + 0.5;
                if (pr > 255.0) pr = 255.0;
                if (pg > 255.0) pg = 255.0;
                if (pb > 255.0) pb = 255.0;
                unsigned char *dst = fb + ((size_t)y * (size_t)Wpx + (size_t)x) * 4u;
                dst[0] = (unsigned char)pb;
                dst[1] = (unsigned char)pg;
                dst[2] = (unsigned char)pr;
                dst[3] = (unsigned char)(a * 255.0 + 0.5);
            }
        }
        HGDIOBJ old_final_bmp = SelectObject(final_dc, final_bmp);
        POINT pt_dst;
        pt_dst.x = p->pos_x;
        pt_dst.y = p->pos_y;
        POINT pt_src;
        pt_src.x = 0;
        pt_src.y = 0;
        SIZE size;
        size.cx = Wpx;
        size.cy = Hpx;
        BLENDFUNCTION blend;
        blend.BlendOp = AC_SRC_OVER;
        blend.BlendFlags = 0;
        blend.SourceConstantAlpha = 255;
        blend.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(p->hwnd, screen, &pt_dst, &size, final_dc, &pt_src, 0, &blend, ULW_ALPHA);
        SelectObject(final_dc, old_final_bmp);
    }
    if (final_bmp != NULL) DeleteObject(final_bmp);
    if (font != NULL) DeleteObject(font);
    free(outer);
    free(inner);
    free(content);
    SelectObject(mask_dc, old_mask_bmp);
    DeleteObject(mask_bmp);
    DeleteDC(mask_dc);
    DeleteDC(final_dc);
    ReleaseDC(NULL, screen);
}

static void pill_layout(PillState *p) {
    UINT dpi = pill_window_dpi(p->hwnd);
    p->dpi = dpi;
    double dpi_scale = (double)dpi / 96.0;
    HDC dc = GetDC(NULL);
    HFONT font = pill_make_font(dpi);
    PillMetrics m;
    pill_compute_metrics(p, dc, font, dpi, &m);
    if (font != NULL) DeleteObject(font);
    if (dc != NULL) ReleaseDC(NULL, dc);
    p->width = m.width_px;
    p->height = m.height_px;
    MONITORINFO mi;
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    POINT origin;
    origin.x = 0;
    origin.y = 0;
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    RECT work;
    if (mon != NULL && GetMonitorInfoW(mon, &mi)) {
        work = mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    }
    int bottom_gap = (int)(80.0 * dpi_scale + 0.5);
    p->pos_x = work.left + ((work.right - work.left) - p->width) / 2;
    p->pos_y = work.bottom - bottom_gap - p->height;
    if (p->hwnd != NULL) {
        SetWindowPos(p->hwnd, HWND_TOPMOST, p->pos_x, p->pos_y, p->width, p->height,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
}

static LRESULT CALLBACK pill_window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    PillState *p = (PillState *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_DPICHANGED && p != NULL) {
        p->dpi = (UINT)HIWORD(wparam);
        pill_layout(p);
        pill_render_and_show(p);
        return 0;
    }
    if (msg == WM_DISPLAYCHANGE && p != NULL) {
        pill_layout(p);
        pill_render_and_show(p);
        return 0;
    }
    (void)wparam;
    (void)lparam;
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void pill_create_window(PillState *p) {
    if (p->hwnd != NULL) return;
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
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kPillClass, L"Plume", WS_POPUP, 0, 0, 100, 40, NULL, NULL, inst, NULL);
    if (hwnd != NULL) {
        p->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
    }
}

static void pill_handle_cmd(PillState *p, PillCmd *cmd) {
    if (cmd == NULL) return;
    if (cmd->kind == 0) {
        pill_create_window(p);
        p->level = 0.0f;
        p->duration_ms = 0;
        free(p->text);
        p->text = utf8_to_wide("");
        p->state = PK_LEGACY;
        pill_layout(p);
        pill_render_and_show(p);
        if (p->hwnd != NULL) {
            ShowWindow(p->hwnd, SW_SHOWNOACTIVATE);
            pill_render_and_show(p);
        }
    } else if (cmd->kind == 1) {
        if (p->hwnd == NULL) {
            PillCmd show;
            memset(&show, 0, sizeof(show));
            show.kind = 0;
            pill_handle_cmd(p, &show);
        }
        p->level = cmd->level;
        p->duration_ms = cmd->duration_ms;
        free(p->text);
        p->text = utf8_to_wide(cmd->text != NULL ? cmd->text : "");
        p->state = cmd->state;
        pill_layout(p);
        pill_render_and_show(p);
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
    if (g_pill_ready != NULL) SetEvent(g_pill_ready);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_PLUME_PILL) {
            pill_handle_cmd(&state, (PillCmd *)msg.lParam);
        }
    }
    free(state.text);
    if (state.hwnd != NULL) DestroyWindow(state.hwnd);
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
    cmd->state = pill_kind_from_utf8(json_obj_str(req, "state"));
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
