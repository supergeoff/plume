// common.h : utilitaires partagés du helper natif Windows de Plume.
#ifndef PLUME_HELPER_COMMON_H
#define PLUME_HELPER_COMMON_H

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
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <wchar.h>

// --- Buffer dynamique ---

typedef struct Buf {
    char *data;
    size_t len;
    size_t cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_reset(Buf *b);
void buf_reserve(Buf *b, size_t extra);
void buf_append(Buf *b, const void *data, size_t len);
void buf_append_str(Buf *b, const char *s);
void buf_append_ch(Buf *b, char c);
void buf_appendf(Buf *b, const char *fmt, ...);
void buf_append_json_string(Buf *b, const char *s);
void buf_json_kv_str(Buf *b, const char *key, const char *val);
void buf_json_kv_u64(Buf *b, const char *key, uint64_t val);
void buf_json_kv_i64(Buf *b, const char *key, int64_t val);
void buf_json_kv_num(Buf *b, const char *key, double val);
void buf_json_kv_bool(Buf *b, const char *key, bool val);
void buf_json_kv_null(Buf *b, const char *key);
void buf_json_kv_raw(Buf *b, const char *key, const char *raw);

// --- Conversions et chaînes ---

wchar_t *utf8_to_wide(const char *s);
char *wide_to_utf8(const wchar_t *w);
char *str_dup_plume(const char *s);
char *str_dup_n_plume(const char *s, size_t n);
bool utf8_valid(const char *data, size_t len);
uint64_t now_ms(void);
void sleep_ms(unsigned ms);
void random_hex(char *out, size_t bytes);

// --- JSON minimal ---

typedef enum JType {
    J_NULL,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ
} JType;

typedef struct JVal JVal;
typedef struct JMember {
    char *key;
    JVal *val;
    struct JMember *next;
} JMember;

struct JVal {
    JType type;
    union {
        bool b;
        struct {
            char *raw;
            double num;
        } n;
        char *s;
        struct {
            JVal **items;
            size_t len;
            size_t cap;
        } arr;
        struct {
            JMember *head;
            JMember *tail;
        } obj;
    } u;
};

JVal *json_parse(const char *text, size_t len);
void json_free(JVal *v);
const JVal *json_obj_get(const JVal *obj, const char *key);
const char *json_obj_str(const JVal *obj, const char *key);
double json_obj_num(const JVal *obj, const char *key, double def);
bool json_obj_bool(const JVal *obj, const char *key, bool def);
char *json_id_text(const JVal *root);

// --- Base64 ---

char *base64_encode(const unsigned char *data, size_t len);
unsigned char *base64_decode(const char *s, size_t len, size_t *out_len);

// --- Sortie JSON lines ---

void plume_output_init(void);
void respond_ok_raw(const char *id_json, const char *fields_json);
void respond_ok(const JVal *root, const char *fields_json);
void respond_error_raw(const char *id_json, const char *code, const char *message);
void respond_error(const JVal *root, const char *code, const char *message);
void emit_event(const char *name, const char *fields_json);
void send_line(const char *line);

#endif
