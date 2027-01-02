// http_win.c : http.request via WinHTTP (multipart en fichier temporaire, boucle locale tolérée).
#include "common.h"

#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static bool ascii_equals_ignore_case(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        char ca = *a >= 'A' && *a <= 'Z' ? (char)(*a - 'A' + 'a') : *a;
        char cb = *b >= 'A' && *b <= 'Z' ? (char)(*b - 'A' + 'a') : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool wide_equals_ignore_case(const wchar_t *a, const wchar_t *b) {
    while (*a != L'\0' && *b != L'\0') {
        wchar_t ca = *a >= L'A' && *a <= L'Z' ? (wchar_t)(*a - L'A' + L'a') : *a;
        wchar_t cb = *b >= L'A' && *b <= L'Z' ? (wchar_t)(*b - L'A' + L'a') : *b;
        if (ca != cb) return false;
        a++;
        b++;
    }
    return *a == L'\0' && *b == L'\0';
}

static bool host_is_loopback(const wchar_t *host, size_t host_len) {
    wchar_t buf[256];
    if (host_len >= sizeof(buf) / sizeof(buf[0])) {
        return false;
    }
    memcpy(buf, host, host_len * sizeof(wchar_t));
    buf[host_len] = L'\0';
    if (wide_equals_ignore_case(buf, L"localhost")) return true;
    if (wide_equals_ignore_case(buf, L"127.0.0.1")) return true;
    if (wide_equals_ignore_case(buf, L"::1")) return true;
    if (wide_equals_ignore_case(buf, L"[::1]")) return true;
    if (wcsncmp(buf, L"127.", 4) == 0) return true;
    return false;
}

static void mp_escape_append(Buf *b, const char *s) {
    if (s == NULL) return;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\') {
            buf_append_ch(b, '\\');
            buf_append_ch(b, *p);
        } else if (*p == '\r' || *p == '\n') {
            // Les retours à la ligne dans un nom de champ sont interdits par l'en-tête.
            buf_append_ch(b, ' ');
        } else {
            buf_append_ch(b, *p);
        }
    }
}

static bool write_all_file(HANDLE h, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    while (len > 0) {
        DWORD chunk = len > 0x40000000u ? 0x40000000u : (DWORD)len;
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, NULL) || written == 0) {
            return false;
        }
        p += written;
        len -= written;
    }
    return true;
}

typedef struct BodySource {
    int kind; // 0 vide, 1 mémoire, 2 fichier
    unsigned char *mem;
    size_t mem_len;
    HANDLE file;
    uint64_t file_len;
    wchar_t temp_path[MAX_PATH * 4];
    bool has_temp;
} BodySource;

static void body_source_free(BodySource *src) {
    if (src->mem != NULL) {
        free(src->mem);
        src->mem = NULL;
    }
    if (src->file != NULL && src->file != INVALID_HANDLE_VALUE) {
        CloseHandle(src->file);
        src->file = NULL;
    }
    if (src->has_temp) {
        DeleteFileW(src->temp_path);
        src->has_temp = false;
    }
}

static bool write_to_handle_all(HANDLE h, const char *data, size_t len) {
    return write_all_file(h, data, len);
}

// Construit le fichier temporaire multipart. Rend true si le fichier est prêt.
static bool build_multipart(const JVal *multipart, Buf *headers_buf, bool *has_content_type,
                            BodySource *src, const char **err_code, const char **err_message) {
    const char *boundary = json_obj_str(multipart, "boundary");
    const JVal *parts = json_obj_get(multipart, "parts");
    if (boundary == NULL || boundary[0] == '\0' || parts == NULL || parts->type != J_ARR) {
        *err_code = "bad_request";
        *err_message = "multipart invalide";
        return false;
    }

    wchar_t temp_dir[MAX_PATH + 1];
    DWORD tlen = GetTempPathW(MAX_PATH, temp_dir);
    if (tlen == 0 || tlen >= MAX_PATH) {
        *err_code = "io";
        *err_message = "Impossible de créer le fichier temporaire";
        return false;
    }
    char hex[65];
    random_hex(hex, 16);
    wchar_t temp_name[128];
    _snwprintf_s(temp_name, sizeof(temp_name) / sizeof(temp_name[0]), _TRUNCATE,
                 L"plume-upload-%S.tmp", hex);
    wchar_t temp_path[MAX_PATH * 4];
    _snwprintf_s(temp_path, sizeof(temp_path) / sizeof(temp_path[0]), _TRUNCATE, L"%s%s",
                 temp_dir, temp_name);
    HANDLE fh = CreateFileW(temp_path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (fh == INVALID_HANDLE_VALUE) {
        *err_code = "io";
        *err_message = "Impossible de créer le fichier temporaire";
        return false;
    }

    bool ok = true;
    Buf piece;
    buf_init(&piece);

    for (size_t i = 0; i < parts->u.arr.len && ok; i++) {
        const JVal *part = parts->u.arr.items[i];
        if (part == NULL || part->type != J_OBJ) {
            continue;
        }
        const char *name = json_obj_str(part, "name");
        if (name == NULL || name[0] == '\0') {
            *err_code = "bad_request";
            *err_message = "Champ multipart sans nom";
            ok = false;
            break;
        }
        const char *path = json_obj_str(part, "path");
        buf_reset(&piece);
        if (path != NULL && path[0] != '\0') {
            const char *filename = json_obj_str(part, "filename");
            if (filename == NULL || filename[0] == '\0') {
                const char *slash = strrchr(path, '\\');
                const char *slash2 = strrchr(path, '/');
                if (slash2 != NULL && (slash == NULL || slash2 > slash)) {
                    slash = slash2;
                }
                filename = slash != NULL ? slash + 1 : path;
            }
            const char *ctype = json_obj_str(part, "content_type");
            if (ctype == NULL || ctype[0] == '\0') {
                ctype = "application/octet-stream";
            }
            buf_append_str(&piece, "--");
            buf_append_str(&piece, boundary);
            buf_append_str(&piece, "\r\nContent-Disposition: form-data; name=\"");
            mp_escape_append(&piece, name);
            buf_append_str(&piece, "\"; filename=\"");
            mp_escape_append(&piece, filename);
            buf_append_str(&piece, "\"\r\nContent-Type: ");
            buf_append_str(&piece, ctype);
            buf_append_str(&piece, "\r\n\r\n");
            if (!write_to_handle_all(fh, piece.data, piece.len)) {
                ok = false;
                *err_code = "io";
                *err_message = "Erreur d'écriture du corps multipart";
                break;
            }
            wchar_t *wpath = utf8_to_wide(path);
            HANDLE srcf = wpath != NULL ? CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL,
                                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL)
                                        : INVALID_HANDLE_VALUE;
            free(wpath);
            if (srcf == INVALID_HANDLE_VALUE) {
                *err_code = "bad_request";
                *err_message = "Fichier multipart introuvable";
                ok = false;
                break;
            }
            unsigned char *chunk = (unsigned char *)malloc(262144u);
            if (chunk == NULL) {
                CloseHandle(srcf);
                *err_code = "io";
                *err_message = "Mémoire insuffisante";
                ok = false;
                break;
            }
            DWORD got = 0;
            while (ReadFile(srcf, chunk, 262144u, &got, NULL) && got > 0) {
                if (!write_all_file(fh, chunk, got)) {
                    ok = false;
                    *err_code = "io";
                    *err_message = "Erreur d'écriture du corps multipart";
                    break;
                }
            }
            free(chunk);
            CloseHandle(srcf);
            if (!ok) break;
            if (!write_to_handle_all(fh, "\r\n", 2u)) {
                ok = false;
                *err_code = "io";
                *err_message = "Erreur d'écriture du corps multipart";
                break;
            }
        } else {
            const JVal *val = json_obj_get(part, "value");
            const char *value = "";
            char numbuf[64];
            if (val != NULL) {
                if (val->type == J_STR) {
                    value = val->u.s;
                } else if (val->type == J_BOOL) {
                    value = val->u.b ? "true" : "false";
                } else if (val->type == J_NUM) {
                    snprintf(numbuf, sizeof(numbuf), "%.15g", val->u.n.num);
                    value = numbuf;
                } else if (val->type == J_NULL) {
                    value = "";
                }
            }
            buf_append_str(&piece, "--");
            buf_append_str(&piece, boundary);
            buf_append_str(&piece, "\r\nContent-Disposition: form-data; name=\"");
            mp_escape_append(&piece, name);
            buf_append_str(&piece, "\"\r\n\r\n");
            buf_append_str(&piece, value);
            buf_append_str(&piece, "\r\n");
            if (!write_to_handle_all(fh, piece.data, piece.len)) {
                ok = false;
                *err_code = "io";
                *err_message = "Erreur d'écriture du corps multipart";
                break;
            }
        }
    }
    if (ok) {
        buf_reset(&piece);
        buf_append_str(&piece, "--");
        buf_append_str(&piece, boundary);
        buf_append_str(&piece, "--\r\n");
        if (!write_to_handle_all(fh, piece.data, piece.len)) {
            ok = false;
            *err_code = "io";
            *err_message = "Erreur d'écriture du corps multipart";
        }
    }
    buf_free(&piece);

    if (!ok) {
        CloseHandle(fh);
        DeleteFileW(temp_path);
        return false;
    }
    if (!*has_content_type) {
        buf_append_str(headers_buf, "Content-Type: multipart/form-data; boundary=");
        buf_append_str(headers_buf, boundary);
        buf_append_str(headers_buf, "\r\n");
        *has_content_type = true;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(fh, &size)) {
        CloseHandle(fh);
        DeleteFileW(temp_path);
        *err_code = "io";
        *err_message = "Erreur d'écriture du corps multipart";
        return false;
    }
    SetFilePointer(fh, 0, NULL, FILE_BEGIN);
    src->kind = 2;
    src->file = fh;
    src->file_len = (uint64_t)size.QuadPart;
    wcscpy_s(src->temp_path, sizeof(src->temp_path) / sizeof(src->temp_path[0]), temp_path);
    src->has_temp = true;
    return true;
}

static void parse_response_headers(const char *raw, Buf *json_out) {
    // Ignore la ligne de statut.
    const char *p = strstr(raw, "\r\n");
    if (p != NULL) {
        p += 2;
    } else {
        p = raw;
    }
    Buf keys;
    Buf vals;
    buf_init(&keys);
    buf_init(&vals);

    // Liste simple de paires pour fusionner les en-têtes répétés.
    typedef struct Hdr { char *key; char *val; struct Hdr *next; } Hdr;
    Hdr *head = NULL;
    Hdr *tail = NULL;
    while (p != NULL && *p != '\0') {
        const char *eol = strstr(p, "\r\n");
        size_t line_len = eol != NULL ? (size_t)(eol - p) : strlen(p);
        const char *colon = memchr(p, ':', line_len);
        if (colon != NULL && colon > p) {
            char *key = str_dup_n_plume(p, (size_t)(colon - p));
            const char *v = colon + 1;
            while (v < p + line_len && (*v == ' ' || *v == '\t')) v++;
            char *val = str_dup_n_plume(v, (size_t)((p + line_len) - v));
            if (key != NULL && val != NULL) {
                Hdr *found = NULL;
                for (Hdr *h = head; h != NULL; h = h->next) {
                    if (ascii_equals_ignore_case(h->key, key)) {
                        found = h;
                        break;
                    }
                }
                if (found != NULL) {
                    Buf joined;
                    buf_init(&joined);
                    buf_append_str(&joined, found->val);
                    buf_append_str(&joined, ", ");
                    buf_append_str(&joined, val);
                    free(found->val);
                    found->val = str_dup_plume(joined.data != NULL ? joined.data : val);
                    buf_free(&joined);
                    free(key);
                    free(val);
                } else {
                    Hdr *h = (Hdr *)calloc(1u, sizeof(Hdr));
                    if (h != NULL) {
                        h->key = key;
                        h->val = val;
                        if (tail == NULL) {
                            head = h;
                            tail = h;
                        } else {
                            tail->next = h;
                            tail = h;
                        }
                    } else {
                        free(key);
                        free(val);
                    }
                }
            } else {
                free(key);
                free(val);
            }
        }
        if (eol == NULL) {
            break;
        }
        p = eol + 2;
    }
    buf_append_ch(json_out, '{');
    bool first = true;
    for (Hdr *h = head; h != NULL; h = h->next) {
        if (!first) buf_append_ch(json_out, ',');
        first = false;
        buf_append_json_string(json_out, h->key);
        buf_append_ch(json_out, ':');
        buf_append_json_string(json_out, h->val);
    }
    buf_append_ch(json_out, '}');
    Hdr *h = head;
    while (h != NULL) {
        Hdr *next = h->next;
        free(h->key);
        free(h->val);
        free(h);
        h = next;
    }
    buf_free(&keys);
    buf_free(&vals);
}

static void http_fail(const JVal *req, const char *code, const char *message) {
    respond_error(req, code, message);
}

// Session WinHTTP comptée : elle garde ses connexions ouvertes et se ferme avec son dernier usage.
typedef struct HttpSession {
    HINTERNET h;
    LONG refs;
} HttpSession;

// Connexions ouvertes pendant la dictée. Au-delà de ce délai, une connexion a pu mourir sans bruit.
#define PLUME_WARM_MS 300000u
#define PLUME_WARM_TIMEOUT_MS 10000
static SRWLOCK g_warm_lock = SRWLOCK_INIT;
static HttpSession *g_warm = NULL; // protégé par g_warm_lock
static ULONGLONG g_warm_at = 0;

static HttpSession *session_open(void) {
    HttpSession *s = (HttpSession *)calloc(1u, sizeof(HttpSession));
    if (s == NULL) return NULL;
    s->h = WinHttpOpen(L"Plume/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                       WINHTTP_NO_PROXY_BYPASS, 0);
    if (s->h == NULL) {
        s->h = WinHttpOpen(L"Plume/0.1", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                           WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (s->h == NULL) {
        free(s);
        return NULL;
    }
    s->refs = 1;
    return s;
}

static void session_release(HttpSession *s) {
    if (s != NULL && InterlockedDecrement(&s->refs) == 0) {
        WinHttpCloseHandle(s->h);
        free(s);
    }
}

static HttpSession *session_warm(void) {
    HttpSession *s = NULL;
    AcquireSRWLockExclusive(&g_warm_lock);
    if (g_warm != NULL && GetTickCount64() - g_warm_at < PLUME_WARM_MS) {
        s = g_warm;
        InterlockedIncrement(&s->refs);
    }
    ReleaseSRWLockExclusive(&g_warm_lock);
    return s;
}

static HINTERNET request_open(HINTERNET hconnect, const wchar_t *method, const wchar_t *path,
                              bool secure, bool loopback, int timeout_ms, DWORD disabled) {
    DWORD flags = WINHTTP_FLAG_REFRESH | (secure ? WINHTTP_FLAG_SECURE : 0);
    HINTERNET h = WinHttpOpenRequest(hconnect, method, path, NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (h == NULL) return NULL;
    WinHttpSetTimeouts(h, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    // La session est partagée : aucun cookie ne passe d'une requête à l'autre.
    disabled |= WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(h, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled));
    if (secure && loopback) {
        DWORD sec_flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                          SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE |
                          SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                          SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
        WinHttpSetOption(h, WINHTTP_OPTION_SECURITY_FLAGS, &sec_flags, sizeof(sec_flags));
    }
    return h;
}

/// Envoie la requête et reçoit les en-têtes. Rend ERROR_SUCCESS ou le code d'erreur de WinHTTP.
static DWORD request_send(HINTERNET h, const wchar_t *headers, BodySource *body) {
    uint64_t total = body->kind == 1 ? body->mem_len : body->kind == 2 ? body->file_len : 0;
    if (!WinHttpSendRequest(h, headers != NULL ? headers : WINHTTP_NO_ADDITIONAL_HEADERS,
                            headers != NULL ? (DWORD)-1 : 0, WINHTTP_NO_REQUEST_DATA, 0,
                            (DWORD)total, 0)) {
        return GetLastError();
    }
    DWORD written = 0;
    if (body->kind == 1) {
        for (size_t off = 0; off < body->mem_len; off += written) {
            size_t left = body->mem_len - off;
            DWORD chunk = left > 0x100000u ? 0x100000u : (DWORD)left;
            if (!WinHttpWriteData(h, body->mem + off, chunk, &written)) return GetLastError();
            if (written == 0) return ERROR_WRITE_FAULT;
        }
    } else if (body->kind == 2) {
        LARGE_INTEGER start;
        start.QuadPart = 0;
        if (!SetFilePointerEx(body->file, start, NULL, FILE_BEGIN)) return GetLastError();
        unsigned char *chunk = (unsigned char *)malloc(262144u);
        if (chunk == NULL) return ERROR_NOT_ENOUGH_MEMORY;
        DWORD got = 0;
        DWORD err = ERROR_SUCCESS;
        while (err == ERROR_SUCCESS && ReadFile(body->file, chunk, 262144u, &got, NULL) && got > 0) {
            if (!WinHttpWriteData(h, chunk, got, &written)) {
                err = GetLastError();
            } else if (written == 0) {
                err = ERROR_WRITE_FAULT;
            }
        }
        free(chunk);
        if (err != ERROR_SUCCESS) return err;
    }
    return WinHttpReceiveResponse(h, NULL) ? ERROR_SUCCESS : GetLastError();
}

typedef struct WarmJob {
    HttpSession *session;
    wchar_t host[256];
    INTERNET_PORT port;
    bool secure;
    bool loopback;
} WarmJob;

static DWORD WINAPI warm_thread(LPVOID param) {
    WarmJob *job = (WarmJob *)param;
    HINTERNET hconnect = WinHttpConnect(job->session->h, job->host, job->port, 0);
    if (hconnect != NULL) {
        HINTERNET h = request_open(hconnect, L"HEAD", L"/", job->secure, job->loopback,
                                   PLUME_WARM_TIMEOUT_MS, WINHTTP_DISABLE_REDIRECTS);
        if (h != NULL) {
            BodySource none;
            memset(&none, 0, sizeof(none));
            if (request_send(h, NULL, &none) == ERROR_SUCCESS) {
                // Lire jusqu'au bout rend la connexion disponible pour la requête suivante.
                DWORD avail = 0;
                WinHttpQueryDataAvailable(h, &avail);
            }
            WinHttpCloseHandle(h);
        }
        WinHttpCloseHandle(hconnect);
    }
    session_release(job->session);
    free(job);
    return 0;
}

static void warm_start(HttpSession *session, const char *url) {
    wchar_t *wurl = utf8_to_wide(url);
    WarmJob *job = (WarmJob *)calloc(1u, sizeof(WarmJob));
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    if (wurl != NULL && job != NULL && WinHttpCrackUrl(wurl, 0, 0, &uc) &&
        uc.dwHostNameLength > 0 && uc.dwHostNameLength < 256u) {
        memcpy(job->host, uc.lpszHostName, (size_t)uc.dwHostNameLength * sizeof(wchar_t));
        job->port = uc.nPort;
        job->secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
        job->loopback = host_is_loopback(uc.lpszHostName, uc.dwHostNameLength);
        job->session = session;
        InterlockedIncrement(&session->refs);
        HANDLE t = CreateThread(NULL, 0, warm_thread, job, 0, NULL);
        if (t != NULL) {
            CloseHandle(t);
            job = NULL;
        } else {
            session_release(session);
        }
    }
    free(job);
    free(wurl);
}

/// Ouvre d'avance une connexion par serveur, sans clé ni contenu. N'attend aucune réponse.
void http_warm_handle(const JVal *req) {
    const JVal *urls = json_obj_get(req, "urls");
    if (urls == NULL || urls->type != J_ARR) {
        http_fail(req, "bad_request", "urls requis");
        return;
    }
    HttpSession *fresh = session_open();
    if (fresh == NULL) {
        http_fail(req, "network", "Connexion impossible");
        return;
    }
    for (size_t i = 0; i < urls->u.arr.len; i++) {
        const JVal *item = urls->u.arr.items[i];
        if (item != NULL && item->type == J_STR) warm_start(fresh, item->u.s);
    }
    AcquireSRWLockExclusive(&g_warm_lock);
    HttpSession *old = g_warm;
    g_warm = fresh;
    g_warm_at = GetTickCount64();
    ReleaseSRWLockExclusive(&g_warm_lock);
    session_release(old);
    respond_ok(req, "");
}

void http_handle_request(const JVal *req) {
    const char *url_str = json_obj_str(req, "url");
    if (url_str == NULL || url_str[0] == '\0') {
        http_fail(req, "bad_request", "url requis");
        return;
    }
    const char *method_str = json_obj_str(req, "method");
    if (method_str == NULL || method_str[0] == '\0') {
        method_str = "GET";
    }
    double timeout_s = json_obj_num(req, "timeout_s", 120.0);
    if (!(timeout_s > 0.0) || timeout_s > 3600.0) {
        timeout_s = 120.0;
    }
    DWORD timeout_ms = (DWORD)(timeout_s * 1000.0);

    char method_upper[32];
    size_t mi = 0;
    for (; method_str[mi] != '\0' && mi + 1u < sizeof(method_upper); mi++) {
        char c = method_str[mi];
        method_upper[mi] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    method_upper[mi] = '\0';

    wchar_t *wurl = utf8_to_wide(url_str);
    if (wurl == NULL) {
        http_fail(req, "bad_request", "url invalide");
        return;
    }
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc) || uc.dwHostNameLength == 0 ||
        (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS)) {
        free(wurl);
        http_fail(req, "bad_request", "url invalide");
        return;
    }
    bool secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    bool loopback = host_is_loopback(uc.lpszHostName, uc.dwHostNameLength);

    // Chemin + query.
    Buf path_buf;
    buf_init(&path_buf);
    if (uc.lpszUrlPath != NULL) {
        int n = WideCharToMultiByte(CP_UTF8, 0, uc.lpszUrlPath, (int)uc.dwUrlPathLength, NULL, 0,
                                    NULL, NULL);
        if (n > 0) {
            buf_reserve(&path_buf, (size_t)n);
            WideCharToMultiByte(CP_UTF8, 0, uc.lpszUrlPath, (int)uc.dwUrlPathLength,
                                path_buf.data, n, NULL, NULL);
            path_buf.len = (size_t)n;
            path_buf.data[path_buf.len] = '\0';
        }
    }
    if (path_buf.len == 0) {
        buf_append_str(&path_buf, "/");
    }
    if (uc.lpszExtraInfo != NULL && uc.dwExtraInfoLength > 0) {
        int n = WideCharToMultiByte(CP_UTF8, 0, uc.lpszExtraInfo, (int)uc.dwExtraInfoLength, NULL,
                                    0, NULL, NULL);
        if (n > 0) {
            size_t old = path_buf.len;
            buf_reserve(&path_buf, (size_t)n);
            WideCharToMultiByte(CP_UTF8, 0, uc.lpszExtraInfo, (int)uc.dwExtraInfoLength,
                                path_buf.data + old, n, NULL, NULL);
            path_buf.len = old + (size_t)n;
            path_buf.data[path_buf.len] = '\0';
        }
    }
    wchar_t *wpath = utf8_to_wide(path_buf.data != NULL ? path_buf.data : "/");
    wchar_t *host_buf = (wchar_t *)calloc((size_t)uc.dwHostNameLength + 1u, sizeof(wchar_t));
    if (host_buf != NULL) {
        memcpy(host_buf, uc.lpszHostName, (size_t)uc.dwHostNameLength * sizeof(wchar_t));
        host_buf[uc.dwHostNameLength] = L'\0';
    }
    buf_free(&path_buf);
    if (wpath == NULL || host_buf == NULL) {
        free(wpath);
        free(host_buf);
        free(wurl);
        http_fail(req, "io", "Mémoire insuffisante");
        return;
    }

    // En-têtes fournis.
    Buf headers;
    buf_init(&headers);
    bool has_content_type = false;
    const JVal *hdrs = json_obj_get(req, "headers");
    if (hdrs != NULL && hdrs->type == J_OBJ) {
        for (const JMember *m = hdrs->u.obj.head; m != NULL; m = m->next) {
            if (m->key == NULL || m->val == NULL) continue;
            if (ascii_equals_ignore_case(m->key, "Content-Type")) {
                has_content_type = true;
            }
            buf_append_str(&headers, m->key);
            buf_append_str(&headers, ": ");
            if (m->val->type == J_STR) {
                buf_append_str(&headers, m->val->u.s);
            } else if (m->val->type == J_NUM) {
                buf_append_str(&headers, m->val->u.n.raw);
            } else if (m->val->type == J_BOOL) {
                buf_append_str(&headers, m->val->u.b ? "true" : "false");
            } else {
                buf_append_str(&headers, "null");
            }
            buf_append_str(&headers, "\r\n");
        }
    }

    BodySource body;
    memset(&body, 0, sizeof(body));
    const char *err_code = NULL;
    const char *err_message = NULL;
    const JVal *multipart = json_obj_get(req, "multipart");
    const char *body_b64 = json_obj_str(req, "body_base64");
    if (multipart != NULL && multipart->type == J_OBJ) {
        if (!build_multipart(multipart, &headers, &has_content_type, &body, &err_code,
                             &err_message)) {
            buf_free(&headers);
            free(wpath);
            free(host_buf);
            free(wurl);
            http_fail(req, err_code != NULL ? err_code : "bad_request",
                      err_message != NULL ? err_message : "multipart invalide");
            return;
        }
    } else if (body_b64 != NULL && body_b64[0] != '\0') {
        size_t decoded_len = 0;
        unsigned char *decoded = base64_decode(body_b64, strlen(body_b64), &decoded_len);
        if (decoded == NULL) {
            buf_free(&headers);
            free(wpath);
            free(host_buf);
            free(wurl);
            http_fail(req, "bad_request", "body_base64 invalide");
            return;
        }
        body.kind = 1;
        body.mem = decoded;
        body.mem_len = decoded_len;
    }

    wchar_t *wheaders = headers.len > 0 ? utf8_to_wide(headers.data) : NULL;
    buf_free(&headers);

    wchar_t method_w[32];
    for (size_t i = 0; i <= mi; i++) {
        method_w[i] = (wchar_t)(unsigned char)method_upper[i];
    }
    HttpSession *session = session_warm();
    bool warm = session != NULL;
    HINTERNET hconnect = NULL;
    HINTERNET hrequest = NULL;
    DWORD err = ERROR_SUCCESS;
    for (;;) {
        if (session == NULL) session = session_open();
        hconnect = session != NULL ? WinHttpConnect(session->h, host_buf, uc.nPort, 0) : NULL;
        hrequest = hconnect != NULL ? request_open(hconnect, method_w, wpath, secure, loopback,
                                                   (int)timeout_ms, 0)
                                    : NULL;
        err = hrequest != NULL ? request_send(hrequest, wheaders, &body) : GetLastError();
        // Le serveur a pu fermer la connexion ouverte d'avance : un seul nouvel essai, sur une neuve.
        // WinHTTP appelle « réponse invalide » une fermeture propre avant tout octet de réponse.
        if (!warm || (err != ERROR_WINHTTP_CONNECTION_ERROR &&
                      err != ERROR_WINHTTP_INVALID_SERVER_RESPONSE)) {
            break;
        }
        warm = false;
        if (hrequest != NULL) WinHttpCloseHandle(hrequest);
        if (hconnect != NULL) WinHttpCloseHandle(hconnect);
        session_release(session);
        session = NULL;
    }
    free(wurl);
    free(wheaders);
    body_source_free(&body);

    DWORD status = 0;
    DWORD status_size = sizeof(status);
    bool have_status = false;
    if (hrequest != NULL && err == ERROR_SUCCESS) {
        have_status = WinHttpQueryHeaders(
                          hrequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                          WINHTTP_NO_HEADER_INDEX) != 0;
    }
    if (!have_status) {
        const char *msg = "Connexion impossible";
        if (err == ERROR_WINHTTP_TIMEOUT) {
            msg = "Délai dépassé";
        } else if (err == ERROR_WINHTTP_SECURE_FAILURE ||
                   err == ERROR_WINHTTP_SECURE_CERT_DATE_INVALID ||
                   err == ERROR_WINHTTP_SECURE_CERT_CN_INVALID ||
                   err == ERROR_WINHTTP_SECURE_INVALID_CA ||
                   err == ERROR_WINHTTP_SECURE_INVALID_CERT) {
            msg = "Certificat refusé";
        }
        if (hrequest != NULL) WinHttpCloseHandle(hrequest);
        if (hconnect != NULL) WinHttpCloseHandle(hconnect);
        session_release(session);
        free(wpath);
        free(host_buf);
        http_fail(req, "network", msg);
        return;
    }

    // En-têtes bruts.
    Buf headers_json;
    buf_init(&headers_json);
    DWORD hdr_size = 0;
    WinHttpQueryHeaders(hrequest, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                        WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &hdr_size,
                        WINHTTP_NO_HEADER_INDEX);
    if (hdr_size > 0) {
        wchar_t *whdr = (wchar_t *)malloc((size_t)hdr_size + sizeof(wchar_t));
        if (whdr != NULL) {
            if (WinHttpQueryHeaders(hrequest, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                    WINHTTP_HEADER_NAME_BY_INDEX, whdr, &hdr_size,
                                    WINHTTP_NO_HEADER_INDEX)) {
                char *uhdr = wide_to_utf8(whdr);
                if (uhdr != NULL) {
                    parse_response_headers(uhdr, &headers_json);
                    free(uhdr);
                }
            }
            free(whdr);
        }
    }
    if (headers_json.len == 0) {
        buf_append_str(&headers_json, "{}");
    }

    // Corps.
    Buf resp;
    buf_init(&resp);
    bool read_ok = true;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hrequest, &avail)) {
            read_ok = false;
            break;
        }
        if (avail == 0) {
            break;
        }
        unsigned char *chunk = (unsigned char *)malloc(avail);
        if (chunk == NULL) {
            read_ok = false;
            break;
        }
        DWORD got = 0;
        if (!WinHttpReadData(hrequest, chunk, avail, &got)) {
            free(chunk);
            read_ok = false;
            break;
        }
        if (got == 0) {
            free(chunk);
            break;
        }
        buf_append(&resp, chunk, got);
        free(chunk);
    }
    WinHttpCloseHandle(hrequest);
    WinHttpCloseHandle(hconnect);
    session_release(session);
    free(wpath);
    free(host_buf);

    if (!read_ok) {
        buf_free(&resp);
        buf_free(&headers_json);
        http_fail(req, "network", "Lecture de la réponse impossible");
        return;
    }

    if (status > 65535u) status = 65535u;
    bool text_ok = memchr(resp.data != NULL ? resp.data : "", '\0',
                          resp.len > 0 ? resp.len : 0) == NULL &&
                   utf8_valid(resp.data != NULL ? resp.data : "", resp.len);

    Buf fields;
    buf_init(&fields);
    buf_json_kv_u64(&fields, "status", (uint64_t)status);
    buf_append_str(&fields, ",\"headers\":");
    buf_append(&fields, headers_json.data != NULL ? headers_json.data : "{}",
               headers_json.len > 0 ? headers_json.len : 2u);
    if (text_ok) {
        buf_json_kv_str(&fields, "body", resp.data != NULL ? resp.data : "");
    } else {
        char *b64 = base64_encode(resp.data != NULL ? (const unsigned char *)resp.data : (const unsigned char *)"",
                                  resp.len);
        const char *encoded = b64 != NULL ? b64 : "";
        buf_json_kv_str(&fields, "body", encoded);
        buf_json_kv_str(&fields, "body_base64", encoded);
        free(b64);
    }
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
    buf_free(&resp);
    buf_free(&headers_json);
}
