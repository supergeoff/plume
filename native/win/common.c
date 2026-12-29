// common.c : utilitaires partagés du helper natif Windows de Plume.
#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>

// --- Buffer dynamique ---

void buf_init(Buf *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_reset(Buf *b) {
    b->len = 0;
    if (b->data != NULL) {
        b->data[0] = '\0';
    }
}

void buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra + 1u <= b->cap) {
        return;
    }
    size_t cap = b->cap == 0 ? 256u : b->cap;
    while (cap < b->len + extra + 1u) {
        if (cap > (size_t)1 << 30) {
            return;
        }
        cap *= 2u;
    }
    char *nd = (char *)realloc(b->data, cap);
    if (nd == NULL) {
        return;
    }
    b->data = nd;
    b->cap = cap;
    if (b->len == 0) {
        b->data[0] = '\0';
    }
}

void buf_append(Buf *b, const void *data, size_t len) {
    if (len == 0) {
        return;
    }
    buf_reserve(b, len);
    if (b->cap < b->len + len + 1u) {
        return;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
}

void buf_append_str(Buf *b, const char *s) {
    if (s == NULL) {
        return;
    }
    buf_append(b, s, strlen(s));
}

void buf_append_ch(Buf *b, char c) {
    buf_append(b, &c, 1u);
}

void buf_appendf(Buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return;
    }
    buf_reserve(b, (size_t)need);
    if (b->cap >= b->len + (size_t)need + 1u) {
        vsnprintf(b->data + b->len, (size_t)need + 1u, fmt, ap2);
        b->len += (size_t)need;
    }
    va_end(ap2);
}

void buf_append_json_string(Buf *b, const char *s) {
    buf_append_ch(b, '"');
    if (s == NULL) {
        buf_append_ch(b, '"');
        return;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        unsigned char c = *p;
        switch (c) {
            case '"': buf_append_str(b, "\\\""); break;
            case '\\': buf_append_str(b, "\\\\"); break;
            case '\b': buf_append_str(b, "\\b"); break;
            case '\f': buf_append_str(b, "\\f"); break;
            case '\n': buf_append_str(b, "\\n"); break;
            case '\r': buf_append_str(b, "\\r"); break;
            case '\t': buf_append_str(b, "\\t"); break;
            default:
                if (c < 0x20u) {
                    buf_appendf(b, "\\u%04x", (unsigned)c);
                } else {
                    buf_append_ch(b, (char)c);
                }
                break;
        }
    }
    buf_append_ch(b, '"');
}

static void buf_json_key(Buf *b, const char *key) {
    buf_append_ch(b, ',');
    buf_append_json_string(b, key);
    buf_append_ch(b, ':');
}

void buf_json_kv_str(Buf *b, const char *key, const char *val) {
    buf_json_key(b, key);
    buf_append_json_string(b, val);
}

void buf_json_kv_u64(Buf *b, const char *key, uint64_t val) {
    buf_json_key(b, key);
    buf_appendf(b, "%llu", (unsigned long long)val);
}

void buf_json_kv_i64(Buf *b, const char *key, int64_t val) {
    buf_json_key(b, key);
    buf_appendf(b, "%lld", (long long)val);
}

void buf_json_kv_num(Buf *b, const char *key, double val) {
    buf_json_key(b, key);
    if (!isfinite(val)) {
        val = 0.0;
    }
    size_t start = b->len;
    buf_appendf(b, "%.6f", val);
    // Nettoie les zéros finaux sans casser le JSON.
    char *dot = strchr(b->data + start, '.');
    if (dot != NULL) {
        size_t end = b->len;
        while (end > start && b->data[end - 1u] == '0') {
            end--;
        }
        if (end > start && b->data[end - 1u] == '.') {
            end--;
        }
        if (end == start) {
            buf_append_ch(b, '0');
            end = start + 1u;
        }
        b->len = end;
        b->data[end] = '\0';
    }
}

void buf_json_kv_bool(Buf *b, const char *key, bool val) {
    buf_json_key(b, key);
    buf_append_str(b, val ? "true" : "false");
}

void buf_json_kv_null(Buf *b, const char *key) {
    buf_json_key(b, key);
    buf_append_str(b, "null");
}

void buf_json_kv_raw(Buf *b, const char *key, const char *raw) {
    buf_json_key(b, key);
    buf_append_str(b, raw != NULL ? raw : "null");
}

// --- Conversions et chaînes ---

wchar_t *utf8_to_wide(const char *s) {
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

char *wide_to_utf8(const wchar_t *w) {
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

char *str_dup_plume(const char *s) {
    if (s == NULL) {
        s = "";
    }
    size_t len = strlen(s);
    char *out = (char *)malloc(len + 1u);
    if (out == NULL) {
        return NULL;
    }
    memcpy(out, s, len + 1u);
    return out;
}

char *str_dup_n_plume(const char *s, size_t n) {
    char *out = (char *)malloc(n + 1u);
    if (out == NULL) {
        return NULL;
    }
    if (n > 0 && s != NULL) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
    return out;
}

bool utf8_valid(const char *data, size_t len) {
    if (len == 0) {
        return true;
    }
    if (len > 0x7FFFFFFFu) {
        return false;
    }
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, (int)len, NULL, 0);
    if (n <= 0) {
        return false;
    }
    wchar_t *w = (wchar_t *)malloc(((size_t)n + 1u) * sizeof(wchar_t));
    if (w == NULL) {
        return false;
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, (int)len, w, n) <= 0) {
        free(w);
        return false;
    }
    int m = WideCharToMultiByte(CP_UTF8, 0, w, n, NULL, 0, NULL, NULL);
    if (m != (int)len) {
        free(w);
        return false;
    }
    char *round = (char *)malloc((size_t)m + 1u);
    if (round == NULL) {
        free(w);
        return false;
    }
    WideCharToMultiByte(CP_UTF8, 0, w, n, round, m, NULL, NULL);
    bool ok = (memcmp(round, data, len) == 0);
    free(round);
    free(w);
    return ok;
}

uint64_t now_ms(void) {
    return (uint64_t)GetTickCount64();
}

void sleep_ms(unsigned ms) {
    Sleep(ms);
}

void random_hex(char *out, size_t bytes) {
    static volatile LONG counter = 0;
    LARGE_INTEGER pc;
    QueryPerformanceCounter(&pc);
    uint64_t state = (uint64_t)pc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^
                     ((uint64_t)GetCurrentThreadId() << 16) ^ (uint64_t)GetTickCount64() ^
                     (uint64_t)InterlockedIncrement(&counter);
    for (size_t i = 0; i < bytes; i++) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        unsigned v = (unsigned)(state & 0xFFu);
        static const char hex[] = "0123456789abcdef";
        out[i * 2u] = hex[(v >> 4) & 0xFu];
        out[i * 2u + 1u] = hex[v & 0xFu];
    }
    out[bytes * 2u] = '\0';
}

// --- JSON ---

typedef struct JsonParser {
    const char *s;
    size_t len;
    size_t pos;
    int depth;
} JsonParser;

static void json_skip_ws(JsonParser *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

static JVal *json_new(JType type) {
    JVal *v = (JVal *)calloc(1u, sizeof(JVal));
    if (v != NULL) {
        v->type = type;
    }
    return v;
}

static int json_hex4(const char *s) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        int d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return -1;
        v = (v << 4) | d;
    }
    return v;
}

static void append_utf8_cp(Buf *b, unsigned cp) {
    if (cp <= 0x7Fu) {
        buf_append_ch(b, (char)cp);
    } else if (cp <= 0x7FFu) {
        buf_append_ch(b, (char)(0xC0u | (cp >> 6)));
        buf_append_ch(b, (char)(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        buf_append_ch(b, (char)(0xE0u | (cp >> 12)));
        buf_append_ch(b, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        buf_append_ch(b, (char)(0x80u | (cp & 0x3Fu)));
    } else {
        buf_append_ch(b, (char)(0xF0u | (cp >> 18)));
        buf_append_ch(b, (char)(0x80u | ((cp >> 12) & 0x3Fu)));
        buf_append_ch(b, (char)(0x80u | ((cp >> 6) & 0x3Fu)));
        buf_append_ch(b, (char)(0x80u | (cp & 0x3Fu)));
    }
}

static char *json_parse_string_raw(JsonParser *p) {
    if (p->pos >= p->len || p->s[p->pos] != '"') {
        return NULL;
    }
    p->pos++;
    Buf out;
    buf_init(&out);
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            if (out.data == NULL) {
                return str_dup_plume("");
            }
            return out.data;
        }
        if (c == '\\') {
            if (p->pos >= p->len) {
                buf_free(&out);
                return NULL;
            }
            char e = p->s[p->pos++];
            switch (e) {
                case '"': buf_append_ch(&out, '"'); break;
                case '\\': buf_append_ch(&out, '\\'); break;
                case '/': buf_append_ch(&out, '/'); break;
                case 'b': buf_append_ch(&out, '\b'); break;
                case 'f': buf_append_ch(&out, '\f'); break;
                case 'n': buf_append_ch(&out, '\n'); break;
                case 'r': buf_append_ch(&out, '\r'); break;
                case 't': buf_append_ch(&out, '\t'); break;
                case 'u': {
                    if (p->pos + 4u > p->len) {
                        buf_free(&out);
                        return NULL;
                    }
                    int cp = json_hex4(p->s + p->pos);
                    if (cp < 0) {
                        buf_free(&out);
                        return NULL;
                    }
                    p->pos += 4u;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (p->pos + 6u <= p->len && p->s[p->pos] == '\\' && p->s[p->pos + 1u] == 'u') {
                            int lo = json_hex4(p->s + p->pos + 2u);
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                p->pos += 6u;
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            }
                        }
                    }
                    append_utf8_cp(&out, (unsigned)cp);
                    break;
                }
                default:
                    buf_free(&out);
                    return NULL;
            }
        } else if (c < 0x20u) {
            buf_free(&out);
            return NULL;
        } else {
            buf_append_ch(&out, (char)c);
        }
    }
    buf_free(&out);
    return NULL;
}

static JVal *json_parse_value(JsonParser *p);

static JVal *json_parse_array(JsonParser *p) {
    JVal *v = json_new(J_ARR);
    if (v == NULL) return NULL;
    p->pos++; // [
    json_skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        return v;
    }
    for (;;) {
        json_skip_ws(p);
        JVal *item = json_parse_value(p);
        if (item == NULL) {
            json_free(v);
            return NULL;
        }
        if (v->u.arr.len == v->u.arr.cap) {
            size_t cap = v->u.arr.cap == 0 ? 8u : v->u.arr.cap * 2u;
            JVal **ni = (JVal **)realloc(v->u.arr.items, cap * sizeof(JVal *));
            if (ni == NULL) {
                json_free(item);
                json_free(v);
                return NULL;
            }
            v->u.arr.items = ni;
            v->u.arr.cap = cap;
        }
        v->u.arr.items[v->u.arr.len++] = item;
        json_skip_ws(p);
        if (p->pos >= p->len) {
            json_free(v);
            return NULL;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == ']') {
            p->pos++;
            return v;
        }
        json_free(v);
        return NULL;
    }
}

static JVal *json_parse_object(JsonParser *p) {
    JVal *v = json_new(J_OBJ);
    if (v == NULL) return NULL;
    p->pos++; // {
    json_skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        return v;
    }
    for (;;) {
        json_skip_ws(p);
        char *key = json_parse_string_raw(p);
        if (key == NULL) {
            json_free(v);
            return NULL;
        }
        json_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') {
            free(key);
            json_free(v);
            return NULL;
        }
        p->pos++;
        json_skip_ws(p);
        JVal *val = json_parse_value(p);
        if (val == NULL) {
            free(key);
            json_free(v);
            return NULL;
        }
        JMember *m = (JMember *)calloc(1u, sizeof(JMember));
        if (m == NULL) {
            free(key);
            json_free(val);
            json_free(v);
            return NULL;
        }
        m->key = key;
        m->val = val;
        if (v->u.obj.tail == NULL) {
            v->u.obj.head = m;
            v->u.obj.tail = m;
        } else {
            v->u.obj.tail->next = m;
            v->u.obj.tail = m;
        }
        json_skip_ws(p);
        if (p->pos >= p->len) {
            json_free(v);
            return NULL;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == '}') {
            p->pos++;
            return v;
        }
        json_free(v);
        return NULL;
    }
}

static JVal *json_parse_value(JsonParser *p) {
    if (p->depth > 64) {
        return NULL;
    }
    json_skip_ws(p);
    if (p->pos >= p->len) {
        return NULL;
    }
    char c = p->s[p->pos];
    if (c == '"') {
        char *str = json_parse_string_raw(p);
        if (str == NULL) return NULL;
        JVal *v = json_new(J_STR);
        if (v == NULL) { free(str); return NULL; }
        v->u.s = str;
        return v;
    }
    if (c == '{') {
        p->depth++;
        JVal *v = json_parse_object(p);
        p->depth--;
        return v;
    }
    if (c == '[') {
        p->depth++;
        JVal *v = json_parse_array(p);
        p->depth--;
        return v;
    }
    if (c == 't' && p->pos + 4u <= p->len && memcmp(p->s + p->pos, "true", 4u) == 0) {
        p->pos += 4u;
        JVal *v = json_new(J_BOOL);
        if (v != NULL) v->u.b = true;
        return v;
    }
    if (c == 'f' && p->pos + 5u <= p->len && memcmp(p->s + p->pos, "false", 5u) == 0) {
        p->pos += 5u;
        JVal *v = json_new(J_BOOL);
        if (v != NULL) v->u.b = false;
        return v;
    }
    if (c == 'n' && p->pos + 4u <= p->len && memcmp(p->s + p->pos, "null", 4u) == 0) {
        p->pos += 4u;
        return json_new(J_NULL);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        size_t start = p->pos;
        if (p->s[p->pos] == '-') p->pos++;
        while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
        if (p->pos < p->len && p->s[p->pos] == '.') {
            p->pos++;
            while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
        }
        if (p->pos < p->len && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
            p->pos++;
            if (p->pos < p->len && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
            while (p->pos < p->len && isdigit((unsigned char)p->s[p->pos])) p->pos++;
        }
        JVal *v = json_new(J_NUM);
        if (v == NULL) return NULL;
        v->u.n.raw = str_dup_n_plume(p->s + start, p->pos - start);
        if (v->u.n.raw == NULL) { free(v); return NULL; }
        v->u.n.num = strtod(v->u.n.raw, NULL);
        return v;
    }
    return NULL;
}

JVal *json_parse(const char *text, size_t len) {
    if (text == NULL) {
        return NULL;
    }
    JsonParser p;
    p.s = text;
    p.len = len;
    p.pos = 0;
    p.depth = 0;
    json_skip_ws(&p);
    JVal *v = json_parse_value(&p);
    if (v == NULL) {
        return NULL;
    }
    json_skip_ws(&p);
    if (p.pos != p.len) {
        json_free(v);
        return NULL;
    }
    return v;
}

void json_free(JVal *v) {
    if (v == NULL) {
        return;
    }
    switch (v->type) {
        case J_STR:
            free(v->u.s);
            break;
        case J_NUM:
            free(v->u.n.raw);
            break;
        case J_ARR:
            for (size_t i = 0; i < v->u.arr.len; i++) {
                json_free(v->u.arr.items[i]);
            }
            free(v->u.arr.items);
            break;
        case J_OBJ: {
            JMember *m = v->u.obj.head;
            while (m != NULL) {
                JMember *next = m->next;
                free(m->key);
                json_free(m->val);
                free(m);
                m = next;
            }
            break;
        }
        default:
            break;
    }
    free(v);
}

const JVal *json_obj_get(const JVal *obj, const char *key) {
    if (obj == NULL || obj->type != J_OBJ || key == NULL) {
        return NULL;
    }
    for (const JMember *m = obj->u.obj.head; m != NULL; m = m->next) {
        if (strcmp(m->key, key) == 0) {
            return m->val;
        }
    }
    return NULL;
}

const char *json_obj_str(const JVal *obj, const char *key) {
    const JVal *v = json_obj_get(obj, key);
    if (v == NULL || v->type != J_STR) {
        return NULL;
    }
    return v->u.s;
}

double json_obj_num(const JVal *obj, const char *key, double def) {
    const JVal *v = json_obj_get(obj, key);
    if (v == NULL || v->type != J_NUM) {
        return def;
    }
    return v->u.n.num;
}

bool json_obj_bool(const JVal *obj, const char *key, bool def) {
    const JVal *v = json_obj_get(obj, key);
    if (v == NULL) {
        return def;
    }
    if (v->type == J_BOOL) {
        return v->u.b;
    }
    if (v->type == J_NUM) {
        return v->u.n.num != 0.0;
    }
    return def;
}

char *json_id_text(const JVal *root) {
    const JVal *id = json_obj_get(root, "id");
    if (id == NULL || id->type == J_NULL) {
        return str_dup_plume("null");
    }
    if (id->type == J_NUM) {
        return str_dup_plume(id->u.n.raw);
    }
    Buf b;
    buf_init(&b);
    if (id->type == J_STR) {
        buf_append_json_string(&b, id->u.s);
    } else if (id->type == J_BOOL) {
        buf_append_str(&b, id->u.b ? "true" : "false");
    } else {
        buf_append_str(&b, "null");
    }
    if (b.data == NULL) {
        return str_dup_plume("null");
    }
    return b.data;
}

// --- Base64 ---

char *base64_encode(const unsigned char *data, size_t len) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t out_len = ((len + 2u) / 3u) * 4u;
    char *out = (char *)malloc(out_len + 1u);
    if (out == NULL) {
        return NULL;
    }
    size_t i = 0;
    size_t o = 0;
    while (i + 3u <= len) {
        unsigned b0 = data[i];
        unsigned b1 = data[i + 1u];
        unsigned b2 = data[i + 2u];
        out[o++] = alphabet[(b0 >> 2) & 63u];
        out[o++] = alphabet[((b0 & 3u) << 4) | ((b1 >> 4) & 15u)];
        out[o++] = alphabet[((b1 & 15u) << 2) | ((b2 >> 6) & 3u)];
        out[o++] = alphabet[b2 & 63u];
        i += 3u;
    }
    size_t rest = len - i;
    if (rest == 1u) {
        unsigned b0 = data[i];
        out[o++] = alphabet[(b0 >> 2) & 63u];
        out[o++] = alphabet[(b0 & 3u) << 4];
        out[o++] = '=';
        out[o++] = '=';
    } else if (rest == 2u) {
        unsigned b0 = data[i];
        unsigned b1 = data[i + 1u];
        out[o++] = alphabet[(b0 >> 2) & 63u];
        out[o++] = alphabet[((b0 & 3u) << 4) | ((b1 >> 4) & 15u)];
        out[o++] = alphabet[(b1 & 15u) << 2];
        out[o++] = '=';
    }
    out[o] = '\0';
    return out;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

unsigned char *base64_decode(const char *s, size_t len, size_t *out_len) {
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (s == NULL || len == 0) {
        return (unsigned char *)calloc(1u, 1u);
    }
    if ((len % 4u) != 0u) {
        return NULL;
    }
    unsigned char *out = (unsigned char *)malloc((len / 4u) * 3u + 1u);
    if (out == NULL) {
        return NULL;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; i += 4u) {
        int v0 = b64_val(s[i]);
        int v1 = b64_val(s[i + 1u]);
        if (v0 < 0 || v1 < 0) {
            free(out);
            return NULL;
        }
        char c2 = s[i + 2u];
        char c3 = s[i + 3u];
        if (c2 == '=' && c3 == '=') {
            if (i + 4u != len) {
                free(out);
                return NULL;
            }
            out[o++] = (unsigned char)((v0 << 2) | (v1 >> 4));
            break;
        }
        int v2 = b64_val(c2);
        if (v2 < 0) {
            free(out);
            return NULL;
        }
        if (c3 == '=') {
            if (i + 4u != len) {
                free(out);
                return NULL;
            }
            out[o++] = (unsigned char)((v0 << 2) | (v1 >> 4));
            out[o++] = (unsigned char)(((v1 & 15) << 4) | (v2 >> 2));
            break;
        }
        int v3 = b64_val(c3);
        if (v3 < 0) {
            free(out);
            return NULL;
        }
        out[o++] = (unsigned char)((v0 << 2) | (v1 >> 4));
        out[o++] = (unsigned char)(((v1 & 15) << 4) | (v2 >> 2));
        out[o++] = (unsigned char)(((v2 & 3) << 6) | v3);
    }
    if (out_len != NULL) {
        *out_len = o;
    }
    return out;
}

// --- Sortie JSON lines ---

static CRITICAL_SECTION g_out_lock;
static bool g_out_ready = false;

void plume_output_init(void) {
    if (!g_out_ready) {
        InitializeCriticalSection(&g_out_lock);
        g_out_ready = true;
    }
}

void send_line(const char *line) {
    plume_output_init();
    EnterCriticalSection(&g_out_lock);
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    LeaveCriticalSection(&g_out_lock);
}

void respond_ok_raw(const char *id_json, const char *fields_json) {
    Buf b;
    buf_init(&b);
    buf_append_str(&b, "{\"id\":");
    buf_append_str(&b, id_json != NULL ? id_json : "null");
    buf_append_str(&b, ",\"ok\":true");
    if (fields_json != NULL) {
        buf_append_str(&b, fields_json);
    }
    buf_append_ch(&b, '}');
    if (b.data != NULL) {
        send_line(b.data);
    }
    buf_free(&b);
}

void respond_ok(const JVal *root, const char *fields_json) {
    char *id = json_id_text(root);
    respond_ok_raw(id != NULL ? id : "null", fields_json);
    free(id);
}

void respond_error_raw(const char *id_json, const char *code, const char *message) {
    Buf b;
    buf_init(&b);
    buf_append_str(&b, "{\"id\":");
    buf_append_str(&b, id_json != NULL ? id_json : "null");
    buf_append_str(&b, ",\"ok\":false,\"error\":");
    buf_append_json_string(&b, code != NULL ? code : "error");
    buf_append_str(&b, ",\"message\":");
    buf_append_json_string(&b, message != NULL ? message : "");
    buf_append_ch(&b, '}');
    if (b.data != NULL) {
        send_line(b.data);
    }
    buf_free(&b);
}

void respond_error(const JVal *root, const char *code, const char *message) {
    char *id = json_id_text(root);
    respond_error_raw(id != NULL ? id : "null", code, message);
    free(id);
}

void emit_event(const char *name, const char *fields_json) {
    Buf b;
    buf_init(&b);
    buf_append_str(&b, "{\"event\":");
    buf_append_json_string(&b, name != NULL ? name : "");
    if (fields_json != NULL) {
        buf_append_str(&b, fields_json);
    }
    buf_append_ch(&b, '}');
    if (b.data != NULL) {
        send_line(b.data);
    }
    buf_free(&b);
}
