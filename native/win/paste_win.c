// paste_win.c : cible active et collage borné sous Windows (presse-papiers, SendInput).
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <tlhelp32.h>

static const size_t kPlumeMaxPasteBytes = (size_t)16u * 1024u * 1024u;
static const ULONG_PTR kPlumeEventMagic = (ULONG_PTR)0x504C4D45u;

// --- Cible au premier plan ---

static void current_process_and_parent(DWORD *self, DWORD *parent) {
    *self = GetCurrentProcessId();
    *parent = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return;
    }
    PROCESSENTRY32W entry;
    memset(&entry, 0, sizeof(entry));
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snap, &entry)) {
        do {
            if (entry.th32ProcessID == *self) {
                *parent = entry.th32ParentProcessID;
                break;
            }
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
}

void paste_target_capture_handle(const JVal *req) {
    HWND hwnd = GetForegroundWindow();
    if (hwnd == NULL) {
        respond_error(req, "no_target", "Aucune application active.");
        return;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) {
        respond_error(req, "no_target", "Aucune application active.");
        return;
    }
    DWORD self = 0;
    DWORD parent = 0;
    current_process_and_parent(&self, &parent);
    if (pid == self || (parent != 0 && pid == parent)) {
        respond_error(req, "no_target", "Aucune application active.");
        return;
    }
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == NULL) {
        respond_error(req, "no_target", "Aucune application active.");
        return;
    }
    wchar_t path[4096];
    DWORD path_len = (DWORD)(sizeof(path) / sizeof(path[0]));
    BOOL queried = QueryFullProcessImageNameW(proc, 0, path, &path_len);
    CloseHandle(proc);
    if (!queried || path_len == 0) {
        respond_error(req, "no_target", "Aucune application active.");
        return;
    }

    const wchar_t *base = wcsrchr(path, L'\\');
    base = base != NULL ? base + 1 : path;
    wchar_t lower[4096];
    wcscpy_s(lower, sizeof(lower) / sizeof(lower[0]), base);
    CharLowerBuffW(lower, (DWORD)wcslen(lower));
    char *bundle_id = wide_to_utf8(lower);
    wchar_t stem[4096];
    wcscpy_s(stem, sizeof(stem) / sizeof(stem[0]), base);
    wchar_t *dot = wcsrchr(stem, L'.');
    if (dot != NULL && dot != stem) {
        *dot = L'\0';
    }
    char *name = wide_to_utf8(stem);
    if (bundle_id == NULL || name == NULL) {
        free(bundle_id);
        free(name);
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }

    char hwnd_text[32];
    snprintf(hwnd_text, sizeof(hwnd_text), "0x%llX", (unsigned long long)(uintptr_t)hwnd);
    Buf target;
    buf_init(&target);
    buf_append_str(&target, "{\"platform\":\"win\"");
    buf_json_kv_u64(&target, "pid", (uint64_t)pid);
    buf_json_kv_str(&target, "bundle_id", bundle_id);
    buf_json_kv_str(&target, "name", name);
    buf_json_kv_str(&target, "hwnd", hwnd_text);
    buf_append_ch(&target, '}');
    free(bundle_id);
    free(name);
    if (target.data == NULL) {
        buf_free(&target);
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    Buf fields;
    buf_init(&fields);
    buf_json_kv_raw(&fields, "target", target.data);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
    buf_free(&target);
}

// --- Presse-papiers ---

static bool clipboard_open_retry(void) {
    for (int i = 0; i < 20; i++) {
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
    if (!EmptyClipboard()) {
        CloseClipboard();
        GlobalFree(mem);
        return false;
    }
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

typedef struct ClipFormats {
    UINT viewer_ignore;
    UINT exclude_monitor;
    UINT transient;
    UINT can_upload;
    UINT can_history;
} ClipFormats;

static ClipFormats g_clip_formats;
static bool g_clip_formats_ready = false;
static SRWLOCK g_paste_lock = SRWLOCK_INIT;

static void ensure_clip_formats(void) {
    if (g_clip_formats_ready) {
        return;
    }
    g_clip_formats.viewer_ignore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
    g_clip_formats.exclude_monitor =
        RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    g_clip_formats.transient = RegisterClipboardFormatW(L"Content Is Transient");
    g_clip_formats.can_upload = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    g_clip_formats.can_history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    g_clip_formats_ready = true;
}

static bool clipboard_format_is_global(UINT fmt) {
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
            return true;
        default:
            return fmt >= 0xC000u && fmt <= 0xFFFFu;
    }
}

// Refuse les marqueurs de contenu protégé et les promesses de rendu différé non satisfaites.
static bool clipboard_is_protected_locked(void) {
    UINT fmt = 0;
    while ((fmt = EnumClipboardFormats(fmt)) != 0) {
        if (fmt == g_clip_formats.viewer_ignore || fmt == g_clip_formats.exclude_monitor ||
            fmt == g_clip_formats.transient) {
            return true;
        }
        HANDLE h = GetClipboardData(fmt);
        if (h == NULL) {
            return true;
        }
        if (fmt == g_clip_formats.can_upload || fmt == g_clip_formats.can_history) {
            SIZE_T size = GlobalSize(h);
            void *p = size >= sizeof(DWORD) ? GlobalLock(h) : NULL;
            if (p == NULL) {
                return true;
            }
            DWORD value = 0;
            memcpy(&value, p, sizeof(DWORD));
            GlobalUnlock(h);
            if (value != 1u) {
                return true;
            }
        }
    }
    return false;
}

static void clip_snapshot_free(ClipSnapshot *snap) {
    for (size_t i = 0; i < snap->len; i++) {
        free(snap->items[i].data);
    }
    free(snap->items);
    snap->items = NULL;
    snap->len = 0;
    snap->cap = 0;
}

static bool clip_snapshot_add(ClipSnapshot *snap, UINT fmt, const void *data, size_t len) {
    if (snap->len == snap->cap) {
        size_t ncap = snap->cap == 0 ? 8u : snap->cap * 2u;
        ClipFmt *ni = (ClipFmt *)realloc(snap->items, ncap * sizeof(ClipFmt));
        if (ni == NULL) {
            return false;
        }
        snap->items = ni;
        snap->cap = ncap;
    }
    unsigned char *copy = (unsigned char *)malloc(len > 0 ? len : 1u);
    if (copy == NULL) {
        return false;
    }
    if (len > 0) {
        memcpy(copy, data, len);
    }
    snap->items[snap->len].format = fmt;
    snap->items[snap->len].data = copy;
    snap->items[snap->len].len = len;
    snap->len++;
    return true;
}

// Sauvegarde les formats globaux du presse-papiers dans la borne de 16 Mio.
static bool clip_snapshot_save_locked(ClipSnapshot *snap, const char **out_reason) {
    if (out_reason != NULL) {
        *out_reason = NULL;
    }
    size_t total = 0;
    UINT fmt = 0;
    while ((fmt = EnumClipboardFormats(fmt)) != 0) {
        if (!clipboard_format_is_global(fmt)) {
            continue;
        }
        HANDLE h = GetClipboardData(fmt);
        if (h == NULL) {
            if (out_reason != NULL) *out_reason = "snapshot_failed";
            return false;
        }
        SIZE_T size = GlobalSize(h);
        if (size == 0) {
            continue;
        }
        if ((size_t)size > kPlumeMaxPasteBytes - total) {
            if (out_reason != NULL) *out_reason = "clipboard_too_large";
            return false;
        }
        void *p = GlobalLock(h);
        if (p == NULL) {
            if (out_reason != NULL) *out_reason = "snapshot_failed";
            return false;
        }
        bool added = clip_snapshot_add(snap, fmt, p, (size_t)size);
        GlobalUnlock(h);
        if (!added) {
            if (out_reason != NULL) *out_reason = "snapshot_failed";
            return false;
        }
        total += (size_t)size;
    }
    return true;
}

static bool clipboard_restore_snapshot(const ClipSnapshot *snap) {
    if (!clipboard_open_retry()) {
        return false;
    }
    bool ok = EmptyClipboard() != FALSE;
    for (size_t i = 0; ok && i < snap->len; i++) {
        size_t len = snap->items[i].len;
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, len > 0 ? len : 1u);
        if (mem == NULL) {
            ok = false;
            break;
        }
        void *dst = GlobalLock(mem);
        if (dst == NULL) {
            GlobalFree(mem);
            ok = false;
            break;
        }
        if (len > 0) {
            memcpy(dst, snap->items[i].data, len);
        }
        GlobalUnlock(mem);
        if (SetClipboardData(snap->items[i].format, mem) == NULL) {
            GlobalFree(mem);
            ok = false;
            break;
        }
    }
    CloseClipboard();
    return ok;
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
        respond_error(req, "clipboard_failed", "Impossible d'écrire dans le presse-papiers");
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

// --- Collage ---

static void respond_paste_result(const JVal *req, bool pasted, const char *reason, bool restored,
                                 bool left_text) {
    Buf fields;
    buf_init(&fields);
    buf_json_kv_bool(&fields, "pasted", pasted);
    buf_json_kv_str(&fields, "reason", reason != NULL ? reason : "");
    buf_json_kv_bool(&fields, "restored", restored);
    buf_json_kv_bool(&fields, "left_text", left_text);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}

static bool parse_hwnd_string(const char *s, HWND *out) {
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    char *end = NULL;
    unsigned long long value = strtoull(s, &end, 16);
    if (end == s || end == NULL || *end != '\0' || value == 0) {
        return false;
    }
    *out = (HWND)(uintptr_t)value;
    return true;
}

// Retrouve la fenêtre de la cible et attend qu'elle soit au premier plan, au plus 500 ms.
static bool paste_target_activate(const JVal *req, const JVal *target) {
    if (target == NULL || target->type == J_NULL) {
        return true;
    }
    if (target->type != J_OBJ) {
        respond_paste_result(req, false, "target_gone", false, false);
        return false;
    }
    const char *hwnd_text = json_obj_str(target, "hwnd");
    HWND hwnd = NULL;
    if (!parse_hwnd_string(hwnd_text, &hwnd) || !IsWindow(hwnd)) {
        respond_paste_result(req, false, "target_gone", false, false);
        return false;
    }
    DWORD window_pid = 0;
    GetWindowThreadProcessId(hwnd, &window_pid);
    double pid_num = json_obj_num(target, "pid", 0.0);
    if (pid_num >= 1.0 && pid_num <= 4294967295.0 && window_pid != 0 &&
        (DWORD)pid_num != window_pid) {
        respond_paste_result(req, false, "target_gone", false, false);
        return false;
    }
    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    SetForegroundWindow(hwnd);
    uint64_t deadline = now_ms() + 500u;
    for (;;) {
        HWND fg = GetForegroundWindow();
        if (fg == hwnd) {
            return true;
        }
        DWORD fg_pid = 0;
        if (fg != NULL) {
            GetWindowThreadProcessId(fg, &fg_pid);
        }
        if (window_pid != 0 && fg_pid == window_pid) {
            return true;
        }
        if (now_ms() >= deadline) {
            respond_paste_result(req, false, "target_gone", false, false);
            return false;
        }
        Sleep(10);
    }
}

static bool clipboard_modifiers_down(void) {
    static const int keys[] = { VK_CONTROL, VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if ((GetAsyncKeyState(keys[i]) & 0x8000) != 0) {
            return true;
        }
    }
    return false;
}

static bool inject_ctrl_v(void) {
    SHORT vk_scan = VkKeyScanW(L'v');
    if (vk_scan == (SHORT)-1) {
        return false;
    }
    BYTE vk = (BYTE)(vk_scan & 0xFF);
    if (vk == 0) {
        return false;
    }
    UINT scan = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    if (scan == 0) {
        return false;
    }
    INPUT in[4];
    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL;
    in[0].ki.dwExtraInfo = kPlumeEventMagic;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wScan = (WORD)scan;
    in[1].ki.dwFlags = KEYEVENTF_SCANCODE;
    in[1].ki.dwExtraInfo = kPlumeEventMagic;
    in[2].type = INPUT_KEYBOARD;
    in[2].ki.wScan = (WORD)scan;
    in[2].ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    in[2].ki.dwExtraInfo = kPlumeEventMagic;
    in[3].type = INPUT_KEYBOARD;
    in[3].ki.wVk = VK_CONTROL;
    in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].ki.dwExtraInfo = kPlumeEventMagic;
    UINT sent = SendInput((UINT)(sizeof(in) / sizeof(in[0])), in, (int)sizeof(INPUT));
    return sent == (UINT)(sizeof(in) / sizeof(in[0]));
}

static void paste_text_locked(const JVal *req) {
    const char *text = json_obj_str(req, "text");
    if (text == NULL) {
        respond_error(req, "bad_request", "text requis");
        return;
    }
    if (text[0] == '\0') {
        respond_paste_result(req, false, "empty", false, false);
        return;
    }
    if (strlen(text) > kPlumeMaxPasteBytes) {
        respond_paste_result(req, false, "too_large", false, false);
        return;
    }

    const JVal *target = json_obj_get(req, "target");
    if (!paste_target_activate(req, target)) {
        return;
    }

    wchar_t *w = utf8_to_wide(text);
    if (w == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    bool want_restore = json_obj_bool(req, "restore", true);

    ClipSnapshot saved;
    memset(&saved, 0, sizeof(saved));
    if (!clipboard_open_retry()) {
        free(w);
        respond_paste_result(req, false, "snapshot_failed", false, false);
        return;
    }
    ensure_clip_formats();
    if (clipboard_is_protected_locked()) {
        CloseClipboard();
        free(w);
        respond_paste_result(req, false, "clipboard_protected", false, false);
        return;
    }
    const char *snapshot_reason = NULL;
    bool snapshot_ok = clip_snapshot_save_locked(&saved, &snapshot_reason);
    CloseClipboard();
    if (!snapshot_ok) {
        clip_snapshot_free(&saved);
        free(w);
        respond_paste_result(req, false,
                             snapshot_reason != NULL ? snapshot_reason : "snapshot_failed", false,
                             false);
        return;
    }

    if (!clipboard_set_unicode_text(w)) {
        bool restored = clipboard_restore_snapshot(&saved);
        clip_snapshot_free(&saved);
        free(w);
        respond_paste_result(req, false, "inject_failed", restored, false);
        return;
    }
    DWORD set_count = GetClipboardSequenceNumber();

    uint64_t mod_deadline = now_ms() + 400u;
    while (clipboard_modifiers_down()) {
        if (now_ms() >= mod_deadline) {
            clip_snapshot_free(&saved);
            free(w);
            respond_paste_result(req, false, "modifiers_held", false, true);
            return;
        }
        Sleep(10);
    }

    if (!inject_ctrl_v()) {
        clip_snapshot_free(&saved);
        free(w);
        respond_paste_result(req, false, "inject_failed", false, true);
        return;
    }

    Sleep(180);
    bool restored = false;
    bool left_text = false;
    const char *reason = "";
    if (!want_restore) {
        left_text = true;
    } else if (GetClipboardSequenceNumber() != set_count) {
        reason = "clipboard_changed";
    } else {
        restored = clipboard_restore_snapshot(&saved);
        if (!restored) {
            reason = "restore_failed";
        }
    }
    clip_snapshot_free(&saved);
    free(w);
    respond_paste_result(req, true, reason, restored, left_text);
}

void ui_paste_text_handle(const JVal *req) {
    AcquireSRWLockExclusive(&g_paste_lock);
    paste_text_locked(req);
    ReleaseSRWLockExclusive(&g_paste_lock);
}
