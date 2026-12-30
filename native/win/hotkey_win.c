// hotkey_win.c : raccourcis globaux et surveillance d'Échap par un hook clavier bas niveau unique.
#include "common.h"

#include <stdio.h>
#include <string.h>

#ifndef LLKHF_LOWER_IL_INJECTED
#define LLKHF_LOWER_IL_INJECTED 0x00000002
#endif

static const ULONG_PTR kPlumeEventMagic = (ULONG_PTR)0x504C4D45u;

typedef struct HotSlot {
    bool used;
    uint32_t key_code;
    UINT vk;
    UINT32 carbon_mods;
    UINT mods;
    bool pressed;
    uint32_t pressed_key;
} HotSlot;

static CRITICAL_SECTION g_lock;
static bool g_lock_init = false;
static HotSlot g_slots[2];
static bool g_esc_enabled = false;
static bool g_esc_consumed = false;
static HHOOK g_hook = NULL;
static HANDLE g_hook_thread = NULL;
static DWORD g_hook_thread_id = 0;
static HANDLE g_hook_ready = NULL;
static bool g_hook_installed = false;

static void ensure_lock(void) {
    if (!g_lock_init) {
        InitializeCriticalSection(&g_lock);
        g_lock_init = true;
    }
}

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

// Retrouve le code Carbon à partir du scan code Windows de la disposition active.
static uint32_t carbon_from_scan(UINT scan_code, bool extended) {
    UINT encoded = (scan_code & 0xFFu) | (extended ? 0xE000u : 0u);
    for (uint32_t code = 0; code <= 126u; code++) {
        UINT vk = translate_carbon_keycode(code);
        if (vk == 0) continue;
        UINT mapped = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        if (mapped == 0) continue;
        UINT mapped_encoded = (mapped & 0xFFu) | ((mapped & 0xFF00u) != 0 ? 0xE000u : 0u);
        if (mapped_encoded == encoded) return code;
    }
    return UINT32_MAX;
}

static UINT physical_modifiers(void) {
    UINT mods = 0;
    if ((GetAsyncKeyState(VK_LCONTROL) & 0x8000) || (GetAsyncKeyState(VK_RCONTROL) & 0x8000)) {
        mods |= MOD_CONTROL;
    }
    if ((GetAsyncKeyState(VK_LSHIFT) & 0x8000) || (GetAsyncKeyState(VK_RSHIFT) & 0x8000)) {
        mods |= MOD_SHIFT;
    }
    if ((GetAsyncKeyState(VK_LMENU) & 0x8000) || (GetAsyncKeyState(VK_RMENU) & 0x8000)) {
        mods |= MOD_ALT;
    }
    if ((GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000)) {
        mods |= MOD_WIN;
    }
    return mods;
}

static void emit_hotkey_event(const char *slot, const char *phase) {
    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "slot", slot);
    buf_json_kv_str(&fields, "phase", phase);
    buf_json_kv_bool(&fields, "repeat", false);
    emit_event("hotkey", fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

static void emit_escape_event(bool pressed) {
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "pressed", pressed);
    buf_json_kv_bool(&fields, "repeat", false);
    emit_event("escape", fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

static LRESULT CALLBACK keyboard_hook_proc(int ncode, WPARAM wparam, LPARAM lparam) {
    if (ncode != HC_ACTION) {
        return CallNextHookEx(g_hook, ncode, wparam, lparam);
    }
    bool keydown = (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN);
    bool keyup = (wparam == WM_KEYUP || wparam == WM_SYSKEYUP);
    if (!keydown && !keyup) {
        return CallNextHookEx(g_hook, ncode, wparam, lparam);
    }
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lparam;
    if (k == NULL) {
        return CallNextHookEx(g_hook, ncode, wparam, lparam);
    }
    if ((k->flags & (LLKHF_INJECTED | LLKHF_LOWER_IL_INJECTED)) != 0) {
        return CallNextHookEx(g_hook, ncode, wparam, lparam);
    }
    if (k->dwExtraInfo == kPlumeEventMagic) {
        return CallNextHookEx(g_hook, ncode, wparam, lparam);
    }

    bool alt_down = (k->flags & LLKHF_ALTDOWN) != 0;
    bool extended = (k->flags & LLKHF_EXTENDED) != 0;
    bool altgr = alt_down && (((k->scanCode == 0x38) && extended) || k->vkCode == VK_RMENU ||
                              (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0);
    UINT mods = physical_modifiers();
    bool consume = false;
    bool emit_escape = false;
    bool escape_pressed = false;
    int hotkey_slot = -1;
    bool hotkey_pressed = false;

    ensure_lock();
    EnterCriticalSection(&g_lock);
    if (k->vkCode == VK_ESCAPE && mods == 0 && !alt_down) {
        if (g_esc_enabled || g_esc_consumed) {
            if (keydown) {
                if (!g_esc_consumed) {
                    g_esc_consumed = true;
                    emit_escape = true;
                    escape_pressed = true;
                }
                consume = true;
            } else if (g_esc_consumed) {
                g_esc_consumed = false;
                // Le relâchement reste consommé, mais aucun événement si le moniteur est inactif.
                if (g_esc_enabled) {
                    emit_escape = true;
                    escape_pressed = false;
                }
                consume = true;
            }
        }
    }
    if (!consume && !altgr) {
        uint32_t carbon = carbon_from_scan(k->scanCode, extended);
        if (carbon != UINT32_MAX) {
            if (keydown) {
                for (int i = 0; i < 2; i++) {
                    HotSlot *s = &g_slots[i];
                    if (!s->used || s->key_code != carbon) continue;
                    if (s->pressed) {
                        consume = true;
                        break;
                    }
                    if (mods == s->mods) {
                        s->pressed = true;
                        s->pressed_key = carbon;
                        hotkey_slot = i;
                        hotkey_pressed = true;
                        consume = true;
                        break;
                    }
                }
            } else {
                for (int i = 0; i < 2; i++) {
                    HotSlot *s = &g_slots[i];
                    if (s->used && s->pressed && s->pressed_key == carbon) {
                        s->pressed = false;
                        hotkey_slot = i;
                        hotkey_pressed = false;
                        consume = true;
                        break;
                    }
                }
            }
        }
    }
    LeaveCriticalSection(&g_lock);

    if (emit_escape) {
        emit_escape_event(escape_pressed);
    }
    if (hotkey_slot >= 0) {
        emit_hotkey_event(hotkey_slot == 0 ? "dictation" : "meeting",
                          hotkey_pressed ? "pressed" : "released");
    }
    if (consume) return 1;
    return CallNextHookEx(g_hook, ncode, wparam, lparam);
}

static DWORD WINAPI hook_thread_main(LPVOID param) {
    (void)param;
    MSG msg;
    PeekMessageW(&msg, NULL, WM_USER, WM_USER, PM_NOREMOVE);
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_hook_proc, GetModuleHandleW(NULL), 0);
    g_hook = hook;
    g_hook_installed = (hook != NULL);
    if (g_hook_ready != NULL) {
        SetEvent(g_hook_ready);
    }
    if (hook == NULL) return 0;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    }
    UnhookWindowsHookEx(hook);
    g_hook = NULL;
    return 0;
}

static bool start_hook(void) {
    ensure_lock();
    if (g_hook_thread != NULL) {
        return g_hook_installed;
    }
    EnterCriticalSection(&g_lock);
    g_slots[0].pressed = false;
    g_slots[1].pressed = false;
    g_esc_consumed = false;
    LeaveCriticalSection(&g_lock);
    g_hook_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_hook_ready == NULL) {
        return false;
    }
    g_hook_installed = false;
    g_hook_thread = CreateThread(NULL, 0, hook_thread_main, NULL, 0, &g_hook_thread_id);
    if (g_hook_thread == NULL) {
        CloseHandle(g_hook_ready);
        g_hook_ready = NULL;
        g_hook_thread_id = 0;
        return false;
    }
    DWORD ready = WaitForSingleObject(g_hook_ready, 3000);
    CloseHandle(g_hook_ready);
    g_hook_ready = NULL;
    if (ready != WAIT_OBJECT_0 || !g_hook_installed) {
        if (ready != WAIT_OBJECT_0 && g_hook_thread_id != 0) {
            PostThreadMessageW(g_hook_thread_id, WM_QUIT, 0, 0);
        }
        WaitForSingleObject(g_hook_thread, 2000);
        CloseHandle(g_hook_thread);
        g_hook_thread = NULL;
        g_hook_thread_id = 0;
        g_hook_installed = false;
        g_hook = NULL;
        return false;
    }
    return true;
}

static void stop_hook(void) {
    ensure_lock();
    HANDLE thread = g_hook_thread;
    if (thread == NULL) return;
    PostThreadMessageW(g_hook_thread_id, WM_QUIT, 0, 0);
    WaitForSingleObject(thread, 3000);
    CloseHandle(thread);
    g_hook_thread = NULL;
    g_hook_thread_id = 0;
    g_hook_installed = false;
    g_hook = NULL;
    EnterCriticalSection(&g_lock);
    g_slots[0].pressed = false;
    g_slots[1].pressed = false;
    g_esc_consumed = false;
    LeaveCriticalSection(&g_lock);
}

static void stop_hook_if_idle(void) {
    ensure_lock();
    EnterCriticalSection(&g_lock);
    bool needed = g_slots[0].used || g_slots[1].used || g_esc_enabled;
    LeaveCriticalSection(&g_lock);
    if (!needed) {
        stop_hook();
    }
}

static bool parse_u32_field(const JVal *req, const char *key, uint32_t *out) {
    const JVal *v = json_obj_get(req, key);
    if (v == NULL || v->type != J_NUM) return false;
    double d = json_obj_num(req, key, -1.0);
    if (!(d >= 0.0) || d > 4294967295.0) return false;
    uint32_t u = (uint32_t)d;
    if ((double)u != d) return false;
    *out = u;
    return true;
}

void ui_hotkey_register_handle(const JVal *req) {
    const char *slot_name = json_obj_str(req, "slot");
    if (slot_name == NULL ||
        (strcmp(slot_name, "dictation") != 0 && strcmp(slot_name, "meeting") != 0)) {
        respond_error(req, "bad_request", "slot invalide");
        return;
    }
    int idx = strcmp(slot_name, "dictation") == 0 ? 0 : 1;
    uint32_t key_code = 0;
    uint32_t raw_mods = 0;
    if (!parse_u32_field(req, "key_code", &key_code)) {
        respond_error(req, "hotkey_failed", "Touche non prise en charge");
        return;
    }
    UINT vk = translate_carbon_keycode(key_code);
    if (vk == 0) {
        respond_error(req, "hotkey_failed", "Touche non prise en charge");
        return;
    }
    if (!parse_u32_field(req, "modifiers", &raw_mods)) {
        respond_error(req, "hotkey_failed", "Un modificateur est requis");
        return;
    }
    uint32_t carbon_mods = raw_mods & (256u | 512u | 2048u | 4096u);
    UINT win_mods = translate_carbon_modifiers(carbon_mods);
    if (carbon_mods == 0 || win_mods == 0) {
        respond_error(req, "hotkey_failed", "Un modificateur est requis");
        return;
    }

    ensure_lock();
    int other = idx == 0 ? 1 : 0;
    EnterCriticalSection(&g_lock);
    bool conflict = g_slots[other].used && g_slots[other].key_code == key_code &&
                    g_slots[other].carbon_mods == carbon_mods;
    LeaveCriticalSection(&g_lock);
    if (conflict) {
        const char *other_name = other == 0 ? "la dictée" : "les réunions";
        char message[128];
        snprintf(message, sizeof(message), "Ce raccourci est déjà utilisé pour %s.", other_name);
        respond_error(req, "hotkey_conflict", message);
        return;
    }

    UINT test_id = 0xF000u + (UINT)idx;
    if (!RegisterHotKey(NULL, test_id, win_mods | MOD_NOREPEAT, vk)) {
        respond_error(req, "hotkey_taken", "Ce raccourci est déjà utilisé par le système.");
        return;
    }
    UnregisterHotKey(NULL, test_id);

    if (!start_hook()) {
        respond_error(req, "hotkey_failed", "Service des raccourcis indisponible");
        return;
    }

    EnterCriticalSection(&g_lock);
    HotSlot *s = &g_slots[idx];
    s->used = true;
    s->key_code = key_code;
    s->vk = vk;
    s->carbon_mods = carbon_mods;
    s->mods = win_mods;
    s->pressed = false;
    s->pressed_key = 0;
    LeaveCriticalSection(&g_lock);

    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "slot", slot_name);
    buf_json_kv_u64(&fields, "key_code", (uint64_t)key_code);
    buf_json_kv_u64(&fields, "modifiers", (uint64_t)carbon_mods);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

void ui_hotkey_unregister_handle(const JVal *req) {
    const char *slot_name = json_obj_str(req, "slot");
    if (slot_name == NULL || slot_name[0] == '\0') {
        respond_error(req, "bad_request", "slot requis");
        return;
    }
    ensure_lock();
    if (strcmp(slot_name, "dictation") == 0 || strcmp(slot_name, "meeting") == 0) {
        int idx = strcmp(slot_name, "dictation") == 0 ? 0 : 1;
        EnterCriticalSection(&g_lock);
        HotSlot *s = &g_slots[idx];
        s->used = false;
        s->key_code = 0;
        s->vk = 0;
        s->carbon_mods = 0;
        s->mods = 0;
        s->pressed = false;
        s->pressed_key = 0;
        LeaveCriticalSection(&g_lock);
    }
    stop_hook_if_idle();
    respond_ok(req, "");
}

void ui_escape_monitor_handle(const JVal *req) {
    bool enabled = json_obj_bool(req, "enabled", false);
    ensure_lock();
    if (enabled) {
        if (!start_hook()) {
            EnterCriticalSection(&g_lock);
            g_esc_enabled = false;
            LeaveCriticalSection(&g_lock);
            stop_hook_if_idle();
            respond_error(req, "hotkey_failed", "Service des raccourcis indisponible");
            return;
        }
        EnterCriticalSection(&g_lock);
        g_esc_enabled = true;
        LeaveCriticalSection(&g_lock);
    } else {
        EnterCriticalSection(&g_lock);
        g_esc_enabled = false;
        LeaveCriticalSection(&g_lock);
        stop_hook_if_idle();
    }
    bool active;
    bool running;
    EnterCriticalSection(&g_lock);
    active = g_esc_enabled;
    LeaveCriticalSection(&g_lock);
    running = g_hook_installed;
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "enabled", active);
    buf_json_kv_bool(&fields, "accessibility", true);
    buf_json_kv_bool(&fields, "global", active && running);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

void hotkey_shutdown(void) {
    ensure_lock();
    stop_hook();
    EnterCriticalSection(&g_lock);
    memset(g_slots, 0, sizeof(g_slots));
    g_esc_enabled = false;
    LeaveCriticalSection(&g_lock);
}
