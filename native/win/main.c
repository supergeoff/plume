// main.c : point d'entrée du helper natif Windows de Plume (plume-native.exe).
// Protocole JSON lines identique à native/plume-native.m.
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

// Handlers des autres modules.
void http_handle_request(const JVal *req);
void http_warm_handle(const JVal *req);
void keychain_handle(const JVal *req, const char *cmd);
void audio_inputs_handle(const JVal *req);
void audio_record_start_handle(const JVal *req);
void audio_record_stop_handle(const JVal *req);
void audio_detect_start_handle(const JVal *req);
void audio_detect_stop_handle(const JVal *req);
void audio_engine_shutdown(const char *reason);
void ui_permissions_status_handle(const JVal *req);
void ui_permissions_request_handle(const JVal *req);
void ui_open_settings_handle(const JVal *req);
void ui_prevent_sleep_handle(const JVal *req);
void ui_sound_play_handle(const JVal *req);
void ui_clipboard_set_handle(const JVal *req);
void ui_clipboard_get_handle(const JVal *req);
void ui_paste_text_handle(const JVal *req);
void paste_target_capture_handle(const JVal *req);
void ui_hotkey_register_handle(const JVal *req);
void ui_hotkey_unregister_handle(const JVal *req);
void ui_escape_monitor_handle(const JVal *req);
void hotkey_shutdown(void);
void ui_pill_show_handle(const JVal *req);
void ui_pill_update_handle(const JVal *req);
void ui_pill_hide_handle(const JVal *req);
void import_audio_handle(const JVal *req);
void ui_helper_init(void);

typedef struct {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} OsVersionLocal;

static char *windows_version_string(void) {
    OsVersionLocal v;
    memset(&v, 0, sizeof(v));
    v.dwOSVersionInfoSize = sizeof(v);
    typedef LONG(WINAPI * RtlGetVersionFn)(OsVersionLocal *);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn fn = ntdll != NULL
                             ? (RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion")
                             : NULL;
    if (fn != NULL) {
        if (fn(&v) == 0) {
            char buf[128];
            snprintf(buf, sizeof(buf), "Windows %lu.%lu.%lu", (unsigned long)v.dwMajorVersion,
                     (unsigned long)v.dwMinorVersion, (unsigned long)v.dwBuildNumber);
            return str_dup_plume(buf);
        }
    }
    return str_dup_plume("Windows");
}

static void handle_ping(const JVal *req) {
    char *ver = windows_version_string();
    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "version", "0.1.0");
    buf_json_kv_str(&fields, "windows", ver != NULL ? ver : "Windows");
    buf_json_kv_str(&fields, "platform", "windows");
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
    free(ver);
}

#define PASTE_QUEUE_MAX 32

typedef struct AsyncJob {
    int kind; // 0 http, 1 import
    const JVal *req;
} AsyncJob;

static DWORD WINAPI async_job_thread(LPVOID param) {
    AsyncJob *job = (AsyncJob *)param;
    if (job == NULL) return 0;
    if (job->kind == 0) {
        http_handle_request(job->req);
    } else if (job->kind == 1) {
        import_audio_handle(job->req);
    }
    json_free((JVal *)job->req);
    free(job);
    return 0;
}

static void spawn_async(int kind, const JVal *req) {
    AsyncJob *job = (AsyncJob *)calloc(1u, sizeof(AsyncJob));
    if (job == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        json_free((JVal *)req);
        return;
    }
    job->kind = kind;
    job->req = req;
    HANDLE t = CreateThread(NULL, 0, async_job_thread, job, 0, NULL);
    if (t == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        json_free((JVal *)req);
        free(job);
        return;
    }
    CloseHandle(t);
}

// File FIFO dédiée au collage : un seul fil traite les commandes dans l'ordre d'arrivée.
typedef struct PasteJob {
    const JVal *req;
    struct PasteJob *next;
} PasteJob;

typedef enum PasteEnqueueResult {
    PASTE_ENQUEUE_OK = 0,
    PASTE_ENQUEUE_FULL,
    PASTE_ENQUEUE_MEMORY,
    PASTE_ENQUEUE_NOT_STARTED
} PasteEnqueueResult;

static CRITICAL_SECTION g_paste_lock;
static CONDITION_VARIABLE g_paste_cv;
static PasteJob *g_paste_head = NULL;
static PasteJob *g_paste_tail = NULL;
static size_t g_paste_count = 0;
static bool g_paste_started = false;
static bool g_paste_stopping = false;
static HANDLE g_paste_thread = NULL;

static DWORD WINAPI paste_worker_thread(LPVOID param) {
    (void)param;
    for (;;) {
        EnterCriticalSection(&g_paste_lock);
        while (g_paste_head == NULL && !g_paste_stopping) {
            SleepConditionVariableCS(&g_paste_cv, &g_paste_lock, INFINITE);
        }
        if (g_paste_stopping) {
            LeaveCriticalSection(&g_paste_lock);
            break;
        }
        PasteJob *job = g_paste_head;
        g_paste_head = job->next;
        if (g_paste_head == NULL) {
            g_paste_tail = NULL;
        }
        g_paste_count--;
        LeaveCriticalSection(&g_paste_lock);
        ui_paste_text_handle(job->req);
        json_free((JVal *)job->req);
        free(job);
    }
    return 0;
}

static void paste_queue_init(void) {
    InitializeCriticalSection(&g_paste_lock);
    InitializeConditionVariable(&g_paste_cv);
}

static PasteEnqueueResult paste_enqueue(const JVal *req) {
    PasteJob *job = (PasteJob *)calloc(1u, sizeof(PasteJob));
    if (job == NULL) {
        return PASTE_ENQUEUE_MEMORY;
    }
    job->req = req;
    EnterCriticalSection(&g_paste_lock);
    if (g_paste_stopping) {
        LeaveCriticalSection(&g_paste_lock);
        free(job);
        return PASTE_ENQUEUE_NOT_STARTED;
    }
    if (g_paste_count >= PASTE_QUEUE_MAX) {
        LeaveCriticalSection(&g_paste_lock);
        free(job);
        return PASTE_ENQUEUE_FULL;
    }
    if (!g_paste_started) {
        HANDLE thread = CreateThread(NULL, 0, paste_worker_thread, NULL, 0, NULL);
        if (thread == NULL) {
            LeaveCriticalSection(&g_paste_lock);
            free(job);
            return PASTE_ENQUEUE_NOT_STARTED;
        }
        g_paste_thread = thread;
        g_paste_started = true;
    }
    if (g_paste_tail == NULL) {
        g_paste_head = job;
        g_paste_tail = job;
    } else {
        g_paste_tail->next = job;
        g_paste_tail = job;
    }
    g_paste_count++;
    WakeConditionVariable(&g_paste_cv);
    LeaveCriticalSection(&g_paste_lock);
    return PASTE_ENQUEUE_OK;
}

static void paste_queue_shutdown(void) {
    EnterCriticalSection(&g_paste_lock);
    g_paste_stopping = true;
    WakeAllConditionVariable(&g_paste_cv);
    LeaveCriticalSection(&g_paste_lock);
    if (g_paste_thread != NULL) {
        WaitForSingleObject(g_paste_thread, INFINITE);
        CloseHandle(g_paste_thread);
        g_paste_thread = NULL;
    }
    g_paste_started = false;
    for (;;) {
        EnterCriticalSection(&g_paste_lock);
        PasteJob *job = g_paste_head;
        if (job != NULL) {
            g_paste_head = job->next;
            if (g_paste_head == NULL) {
                g_paste_tail = NULL;
            }
            g_paste_count--;
        }
        LeaveCriticalSection(&g_paste_lock);
        if (job == NULL) {
            break;
        }
        json_free((JVal *)job->req);
        free(job);
    }
    DeleteCriticalSection(&g_paste_lock);
}

// Traite une requête. Rend true si le DOM de la requête a été transféré à un thread
// (qui le libérera), false si l'appelant doit le libérer.
static bool dispatch_command(JVal *req) {
    if (req == NULL || req->type != J_OBJ) {
        respond_error_raw("null", "bad_request", "JSON invalide");
        return false;
    }
    const char *cmd = json_obj_str(req, "cmd");
    if (cmd == NULL || cmd[0] == '\0') {
        respond_error(req, "bad_request", "cmd requis");
        return false;
    }
    if (strcmp(cmd, "ping") == 0) {
        handle_ping(req);
        return false;
    }
    if (strcmp(cmd, "permissions.status") == 0) {
        ui_permissions_status_handle(req);
        return false;
    }
    if (strcmp(cmd, "permissions.request") == 0) {
        ui_permissions_request_handle(req);
        return false;
    }
    if (strcmp(cmd, "open_settings") == 0) {
        ui_open_settings_handle(req);
        return false;
    }
    if (strcmp(cmd, "keychain.set") == 0 || strcmp(cmd, "keychain.get") == 0 ||
        strcmp(cmd, "keychain.delete") == 0) {
        keychain_handle(req, cmd);
        return false;
    }
    if (strcmp(cmd, "audio.inputs") == 0) {
        audio_inputs_handle(req);
        return false;
    }
    if (strcmp(cmd, "record.start") == 0) {
        audio_record_start_handle(req);
        return false;
    }
    if (strcmp(cmd, "record.stop") == 0) {
        audio_record_stop_handle(req);
        return false;
    }
    if (strcmp(cmd, "detect.start") == 0) {
        audio_detect_start_handle(req);
        return false;
    }
    if (strcmp(cmd, "detect.stop") == 0) {
        audio_detect_stop_handle(req);
        return false;
    }
    if (strcmp(cmd, "hotkey.register") == 0) {
        ui_hotkey_register_handle(req);
        return false;
    }
    if (strcmp(cmd, "hotkey.unregister") == 0) {
        ui_hotkey_unregister_handle(req);
        return false;
    }
    if (strcmp(cmd, "escape.monitor") == 0) {
        ui_escape_monitor_handle(req);
        return false;
    }
    if (strcmp(cmd, "sound.play") == 0) {
        ui_sound_play_handle(req);
        return false;
    }
    if (strcmp(cmd, "prevent_sleep") == 0) {
        ui_prevent_sleep_handle(req);
        return false;
    }
    if (strcmp(cmd, "clipboard.set_text") == 0) {
        ui_clipboard_set_handle(req);
        return false;
    }
    if (strcmp(cmd, "clipboard.get_text") == 0) {
        ui_clipboard_get_handle(req);
        return false;
    }
    if (strcmp(cmd, "target.capture") == 0) {
        paste_target_capture_handle(req);
        return false;
    }
    if (strcmp(cmd, "pill.show") == 0) {
        ui_pill_show_handle(req);
        return false;
    }
    if (strcmp(cmd, "pill.update") == 0) {
        ui_pill_update_handle(req);
        return false;
    }
    if (strcmp(cmd, "pill.hide") == 0) {
        ui_pill_hide_handle(req);
        return false;
    }
    if (strcmp(cmd, "paste.text") == 0) {
        PasteEnqueueResult res = paste_enqueue(req);
        if (res == PASTE_ENQUEUE_OK) {
            return true;
        }
        if (res == PASTE_ENQUEUE_FULL) {
            respond_error(req, "busy", "Trop de collages en attente");
        } else if (res == PASTE_ENQUEUE_MEMORY) {
            respond_error(req, "io", "Mémoire insuffisante");
        } else {
            respond_error(req, "io", "Fil de collage indisponible");
        }
        return false;
    }
    // Traité dans l'ordre des lignes : la requête suivante doit trouver la session ouverte d'avance.
    if (strcmp(cmd, "http.warm") == 0) {
        http_warm_handle(req);
        return false;
    }
    if (strcmp(cmd, "http.request") == 0) {
        spawn_async(0, req);
        return true;
    }
    if (strcmp(cmd, "import_audio") == 0) {
        spawn_async(1, req);
        return true;
    }
    respond_error(req, "unknown_command", "Commande inconnue");
    return false;
}

static void handle_line(const char *line, size_t len) {
    JVal *req = json_parse(line, len);
    if (req == NULL) {
        respond_error_raw("null", "bad_request", "JSON invalide");
        return;
    }
    bool transferred = dispatch_command(req);
    if (!transferred) {
        json_free(req);
    }
}

int main(void) {
    ui_helper_init();
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    plume_output_init();

    paste_queue_init();
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    Buf buf;
    buf_init(&buf);
    char chunk[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(hin, chunk, (DWORD)sizeof(chunk), &got, NULL) || got == 0) {
            break;
        }
        buf_append(&buf, chunk, got);
        for (;;) {
            if (buf.data == NULL || buf.len == 0) break;
            char *nl = (char *)memchr(buf.data, '\n', buf.len);
            if (nl == NULL) break;
            size_t line_len = (size_t)(nl - buf.data);
            size_t consume = line_len + 1u;
            if (line_len > 0 && buf.data[line_len - 1u] == '\r') {
                line_len--;
            }
            if (line_len > 0) {
                char *line = str_dup_n_plume(buf.data, line_len);
                if (line != NULL) {
                    handle_line(line, line_len);
                    free(line);
                }
            }
            size_t remain = buf.len - consume;
            if (remain > 0) {
                memmove(buf.data, buf.data + consume, remain);
            }
            buf.len = remain;
            if (buf.data != NULL) {
                buf.data[buf.len] = '\0';
            }
        }
    }
    buf_free(&buf);
    paste_queue_shutdown();
    audio_engine_shutdown("exit");
    hotkey_shutdown();
    ExitProcess(0);
    return 0;
}
