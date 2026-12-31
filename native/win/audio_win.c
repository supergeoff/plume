// audio_win.c : WASAPI (micro et boucle locale), moteur audio multi-sessions aligné
// sur QPC, conversion PCM 16 kHz mono s16le et détection des applications audio.
#include "common.h"
#include "capture_time.h"

#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmreg.h>
#include <propvarutil.h>
#include <powrprof.h>
#include <tlhelp32.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <wchar.h>

static const PROPERTYKEY kPkeyDeviceFriendlyName = {
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14
};

// GUID Core Audio définis localement : les en-têtes les déclarent seulement en externe.
static const GUID kClsidMMDeviceEnumerator = {
    0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e }
};
static const GUID kIidIMMDeviceEnumerator = {
    0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 }
};
static const GUID kIidIAudioClient = {
    0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 }
};
static const GUID kIidIAudioCaptureClient = {
    0xc8adbd64, 0xe71e, 0x48a0, { 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17 }
};
static const GUID kIidIAudioSessionManager2 = {
    0x77aa99a0, 0x1bd6, 0x484f, { 0x8b, 0xc7, 0x2c, 0x65, 0x4c, 0x9a, 0x9b, 0x6f }
};
static const GUID kIidIAudioSessionControl2 = {
    0xbfb7ff88, 0x7239, 0x4fc9, { 0x8f, 0xa2, 0x07, 0xc9, 0x50, 0xbe, 0x9c, 0x6d }
};
static const GUID kIidIMMNotificationClient = {
    0x7991eec9, 0x7e89, 0x4d85, { 0x83, 0x90, 0x6c, 0x70, 0x3c, 0xec, 0x60, 0xc0 }
};
static const GUID kIidIUnknown = {
    0x00000000, 0x0000, 0x0000, { 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};
static const GUID kIidIAgileObject = {
    0x94ea2b94, 0xe9cc, 0x49e0, { 0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90 }
};
static const GUID kIidIActivateAudioInterfaceCompletionHandler = {
    0x41d949ab, 0x9862, 0x444a, { 0x80, 0xf6, 0xc2, 0x61, 0x33, 0x4d, 0xa5, 0xeb }
};

static const uint32_t kPlumeSampleRate = 16000;

// Membres d'objet JSON sans virgule initiale (contrairement aux champs ajoutés à une réponse).
static void obj_kv_str(Buf *b, const char *key, const char *val) {
    buf_append_json_string(b, key);
    buf_append_ch(b, ':');
    buf_append_json_string(b, val != NULL ? val : "");
}

static void obj_kv_bool(Buf *b, const char *key, bool val) {
    buf_append_json_string(b, key);
    buf_append_ch(b, ':');
    buf_append_str(b, val ? "true" : "false");
}

static void obj_kv_u64(Buf *b, const char *key, uint64_t val) {
    buf_append_json_string(b, key);
    buf_append_ch(b, ':');
    buf_appendf(b, "%llu", (unsigned long long)val);
}

// --- Utilitaires COM / périphériques ---

static bool com_init_thread(void) {
    return SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
}

static void com_uninit_thread(bool initialized) {
    if (initialized) CoUninitialize();
}

static IMMDeviceEnumerator *create_enumerator(void) {
    IMMDeviceEnumerator *en = NULL;
    HRESULT hr = CoCreateInstance(&kClsidMMDeviceEnumerator, NULL, CLSCTX_ALL,
                                  &kIidIMMDeviceEnumerator, (void **)&en);
    if (FAILED(hr)) {
        return NULL;
    }
    return en;
}

static char *device_id_utf8(IMMDevice *dev) {
    LPWSTR id = NULL;
    if (dev == NULL || dev->lpVtbl->GetId(dev, &id) != S_OK || id == NULL) {
        return NULL;
    }
    char *out = wide_to_utf8(id);
    CoTaskMemFree(id);
    return out;
}

static char *device_name_utf8(IMMDevice *dev, const char *fallback) {
    char *name = NULL;
    IPropertyStore *store = NULL;
    if (dev != NULL && dev->lpVtbl->OpenPropertyStore(dev, STGM_READ, &store) == S_OK &&
        store != NULL) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (store->lpVtbl->GetValue(store, &kPkeyDeviceFriendlyName, &pv) == S_OK &&
            pv.vt == VT_LPWSTR && pv.pwszVal != NULL) {
            name = wide_to_utf8(pv.pwszVal);
        }
        PropVariantClear(&pv);
        store->lpVtbl->Release(store);
    }
    if (name == NULL || name[0] == '\0') {
        free(name);
        name = str_dup_plume(fallback != NULL ? fallback : "");
    }
    return name;
}

static IMMDevice *default_endpoint(IMMDeviceEnumerator *en, EDataFlow flow) {
    IMMDevice *dev = NULL;
    if (en == NULL) return NULL;
    if (en->lpVtbl->GetDefaultAudioEndpoint(en, flow, eConsole, &dev) != S_OK) {
        return NULL;
    }
    return dev;
}

static IMMDevice *find_capture_by_uid(IMMDeviceEnumerator *en, const char *uid) {
    if (en == NULL || uid == NULL || uid[0] == '\0') return NULL;
    IMMDeviceCollection *coll = NULL;
    if (en->lpVtbl->EnumAudioEndpoints(en, eCapture, DEVICE_STATE_ACTIVE, &coll) != S_OK ||
        coll == NULL) {
        return NULL;
    }
    IMMDevice *found = NULL;
    UINT count = 0;
    coll->lpVtbl->GetCount(coll, &count);
    for (UINT i = 0; i < count; i++) {
        IMMDevice *dev = NULL;
        if (coll->lpVtbl->Item(coll, i, &dev) == S_OK && dev != NULL) {
            char *id = device_id_utf8(dev);
            if (id != NULL && strcmp(id, uid) == 0) {
                found = dev;
                dev = NULL;
            }
            free(id);
            if (dev != NULL) dev->lpVtbl->Release(dev);
            if (found != NULL) break;
        }
    }
    coll->lpVtbl->Release(coll);
    return found;
}

static bool build_devices_json(Buf *arr) {
    IMMDeviceEnumerator *en = create_enumerator();
    if (en == NULL) {
        return false;
    }
    IMMDevice *def = default_endpoint(en, eCapture);
    char *def_id = def != NULL ? device_id_utf8(def) : NULL;
    if (def != NULL) def->lpVtbl->Release(def);

    IMMDeviceCollection *coll = NULL;
    bool ok = false;
    if (en->lpVtbl->EnumAudioEndpoints(en, eCapture, DEVICE_STATE_ACTIVE, &coll) == S_OK &&
        coll != NULL) {
        UINT count = 0;
        coll->lpVtbl->GetCount(coll, &count);
        bool first = true;
        for (UINT i = 0; i < count; i++) {
            IMMDevice *dev = NULL;
            if (coll->lpVtbl->Item(coll, i, &dev) != S_OK || dev == NULL) continue;
            char *uid = device_id_utf8(dev);
            if (uid != NULL && uid[0] != '\0') {
                char *name = device_name_utf8(dev, uid);
                bool is_default = def_id != NULL && strcmp(def_id, uid) == 0;
                if (!first) buf_append_ch(arr, ',');
                first = false;
                buf_append_ch(arr, '{');
                obj_kv_str(arr, "uid", uid);
                buf_append_ch(arr, ',');
                obj_kv_str(arr, "name", name != NULL ? name : uid);
                buf_append_ch(arr, ',');
                obj_kv_bool(arr, "is_default", is_default);
                buf_append_ch(arr, '}');
                free(name);
            }
            free(uid);
            dev->lpVtbl->Release(dev);
        }
        coll->lpVtbl->Release(coll);
        ok = true;
    }
    free(def_id);
    en->lpVtbl->Release(en);
    return ok;
}

void audio_inputs_handle(const JVal *req) {
    bool com_ok = com_init_thread();
    Buf arr;
    buf_init(&arr);
    buf_append_ch(&arr, '[');
    build_devices_json(&arr);
    buf_append_ch(&arr, ']');
    Buf fields;
    buf_init(&fields);
    buf_append_str(&fields, ",\"devices\":");
    buf_append(&fields, arr.data != NULL ? arr.data : "[]", arr.len > 0 ? arr.len : 2u);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
    buf_free(&arr);
    com_uninit_thread(com_ok);
}

// --- Moteur audio multi-sessions ---

#define PLUME_RING_CAPACITY (1u << 20) // octets de PCM brut
#define PLUME_META_CAPACITY 1024u
#define PLUME_MAX_SUBSCRIBERS 8
#define PLUME_MAX_SESSIONS_ARCHIVE 16

// 100 ms. Les dates des blocs varient de plusieurs millisecondes d'un bloc à l'autre : avec un seuil
// plus serré, Plume insérait du silence entre des blocs qui se suivent et hachait la voix.
static const uint64_t kPlumeGapToleranceSamples = 1600;
static const uint64_t kPlumeSparseGapSamples = 2ULL * kPlumeSampleRate; // 2 s

static const char *kMsgMicFallback = "Le micro choisi n'est plus disponible, le micro du système prend le relais.";
static const char *kMsgMicUnavailable = "Le micro n'est pas accessible.";
static const char *kMsgSystemUnavailable = "Le son du système n'est pas accessible.";
static const char *kMsgWriteAudio = "L'écriture audio a échoué.";
static const char *kMsgWriteManifest = "L'écriture du manifeste a échoué.";

static int64_t g_qpc_freq = 0;

static uint64_t qpc_now(void) {
    LARGE_INTEGER li;
    QueryPerformanceCounter(&li);
    return (uint64_t)li.QuadPart;
}

static uint64_t qpc_delta_to_ns(uint64_t delta) {
    uint64_t freq = (uint64_t)(g_qpc_freq > 0 ? g_qpc_freq : 10000000);
    return (delta / freq) * 1000000000ULL + ((delta % freq) * 1000000000ULL) / freq;
}

static uint64_t ns_to_qpc_delta(uint64_t ns) {
    uint64_t freq = (uint64_t)(g_qpc_freq > 0 ? g_qpc_freq : 10000000);
    return (ns / 1000000000ULL) * freq + ((ns % 1000000000ULL) * freq) / 1000000000ULL;
}

static uint64_t ns_to_plume_samples(uint64_t ns) {
    return (ns / 1000000000ULL) * (uint64_t)kPlumeSampleRate +
           ((ns % 1000000000ULL) * (uint64_t)kPlumeSampleRate) / 1000000000ULL;
}

static uint64_t frames_to_ns(uint64_t frames, uint32_t rate) {
    if (rate == 0) return 0;
    return (frames / (uint64_t)rate) * 1000000000ULL +
           ((frames % (uint64_t)rate) * 1000000000ULL) / (uint64_t)rate;
}

static uint64_t ns_to_frames(uint64_t ns, uint32_t rate) {
    if (rate == 0) return 0;
    return (ns / 1000000000ULL) * (uint64_t)rate +
           ((ns % 1000000000ULL) * (uint64_t)rate) / 1000000000ULL;
}

static uint64_t sample_position_at(uint64_t time_qpc, uint64_t origin_qpc) {
    if (time_qpc <= origin_qpc) return 0;
    return ns_to_plume_samples(qpc_delta_to_ns(time_qpc - origin_qpc));
}

// --- Anneaux SPSC sans verrou ---

typedef struct AudioBlockMeta {
    uint32_t frames;
    uint32_t byte_len;
    uint32_t sample_rate;
    uint16_t channels;
    uint8_t bits;
    uint8_t is_float;
    uint8_t silent;
    uint8_t pad[3];
    uint64_t qpc;
} AudioBlockMeta;

typedef struct AudioRing {
    uint8_t *bytes;
    AudioBlockMeta *metas;
    uint32_t capacity;
    uint32_t meta_capacity;
    _Atomic uint64_t head;
    _Atomic uint64_t tail;
    _Atomic uint64_t meta_head;
    _Atomic uint64_t meta_tail;
    _Atomic uint64_t overflows;
    _Atomic bool accepting;
    _Atomic uint32_t producers;
} AudioRing;

static bool ring_init(AudioRing *ring, uint32_t capacity, uint32_t meta_capacity) {
    memset(ring, 0, sizeof(*ring));
    ring->bytes = (uint8_t *)malloc((size_t)capacity);
    ring->metas = (AudioBlockMeta *)malloc((size_t)meta_capacity * sizeof(AudioBlockMeta));
    if (ring->bytes == NULL || ring->metas == NULL) {
        free(ring->bytes);
        free(ring->metas);
        memset(ring, 0, sizeof(*ring));
        return false;
    }
    ring->capacity = capacity;
    ring->meta_capacity = meta_capacity;
    atomic_init(&ring->head, 0);
    atomic_init(&ring->tail, 0);
    atomic_init(&ring->meta_head, 0);
    atomic_init(&ring->meta_tail, 0);
    atomic_init(&ring->overflows, 0);
    atomic_init(&ring->accepting, true);
    atomic_init(&ring->producers, 0);
    return true;
}

static void ring_free(AudioRing *ring) {
    if (ring == NULL) return;
    free(ring->bytes);
    free(ring->metas);
    ring->bytes = NULL;
    ring->metas = NULL;
    ring->capacity = 0;
    ring->meta_capacity = 0;
}

static bool ring_push(AudioRing *ring, const AudioBlockMeta *meta, const uint8_t *data) {
    if (ring == NULL || meta == NULL || meta->frames == 0) return false;
    atomic_fetch_add_explicit(&ring->producers, 1, memory_order_acq_rel);
    if (!atomic_load_explicit(&ring->accepting, memory_order_acquire)) {
        atomic_fetch_sub_explicit(&ring->producers, 1, memory_order_release);
        return false;
    }
    uint64_t mh = atomic_load_explicit(&ring->meta_head, memory_order_relaxed);
    uint64_t mt = atomic_load_explicit(&ring->meta_tail, memory_order_acquire);
    bool ok = false;
    if (mh - mt < (uint64_t)ring->meta_capacity) {
        uint64_t h = atomic_load_explicit(&ring->head, memory_order_relaxed);
        uint64_t t = atomic_load_explicit(&ring->tail, memory_order_acquire);
        if (h - t + (uint64_t)meta->byte_len <= (uint64_t)ring->capacity) {
            uint32_t idx = (uint32_t)(h & (uint64_t)(ring->capacity - 1u));
            uint32_t first = ring->capacity - idx;
            if (first > meta->byte_len) first = meta->byte_len;
            if (first > 0 && data != NULL) {
                memcpy(ring->bytes + idx, data, (size_t)first);
            }
            if (first < meta->byte_len && data != NULL) {
                memcpy(ring->bytes, data + first, (size_t)(meta->byte_len - first));
            }
            ring->metas[mh & (uint64_t)(ring->meta_capacity - 1u)] = *meta;
            atomic_store_explicit(&ring->head, h + (uint64_t)meta->byte_len, memory_order_release);
            atomic_store_explicit(&ring->meta_head, mh + 1, memory_order_release);
            ok = true;
        }
    }
    if (!ok) atomic_fetch_add_explicit(&ring->overflows, 1, memory_order_relaxed);
    atomic_fetch_sub_explicit(&ring->producers, 1, memory_order_release);
    return ok;
}

static bool ring_pop_meta(AudioRing *ring, AudioBlockMeta *out) {
    uint64_t mh = atomic_load_explicit(&ring->meta_head, memory_order_acquire);
    uint64_t mt = atomic_load_explicit(&ring->meta_tail, memory_order_relaxed);
    if (mt == mh) return false;
    *out = ring->metas[mt & (uint64_t)(ring->meta_capacity - 1u)];
    atomic_store_explicit(&ring->meta_tail, mt + 1, memory_order_release);
    return true;
}

static void ring_read(AudioRing *ring, uint8_t *dst, uint32_t len) {
    if (len == 0) return;
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    uint32_t idx = (uint32_t)(t & (uint64_t)(ring->capacity - 1u));
    uint32_t first = ring->capacity - idx;
    if (first > len) first = len;
    memcpy(dst, ring->bytes + idx, (size_t)first);
    if (first < len) memcpy(dst + first, ring->bytes, (size_t)(len - first));
    atomic_store_explicit(&ring->tail, t + (uint64_t)len, memory_order_release);
}

static void ring_discard(AudioRing *ring, uint32_t len) {
    if (len == 0) return;
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, t + (uint64_t)len, memory_order_release);
}

static void ring_close(AudioRing *ring) {
    atomic_store_explicit(&ring->accepting, false, memory_order_release);
}

static void ring_wait_idle(AudioRing *ring) {
    while (atomic_load_explicit(&ring->producers, memory_order_acquire) > 0) {
        SwitchToThread();
    }
}

typedef struct RingSlot {
    _Atomic(AudioRing *) ring;
    _Atomic bool active;
    _Atomic uint32_t users;
} RingSlot;

static bool slots_subscribe(RingSlot *slots, AudioRing *ring) {
    for (int i = 0; i < PLUME_MAX_SUBSCRIBERS; i++) {
        if (!atomic_load_explicit(&slots[i].active, memory_order_seq_cst)) {
            atomic_store_explicit(&slots[i].ring, ring, memory_order_seq_cst);
            atomic_store_explicit(&slots[i].active, true, memory_order_seq_cst);
            return true;
        }
    }
    return false;
}

static void slots_unsubscribe(RingSlot *slots, AudioRing *ring) {
    for (int i = 0; i < PLUME_MAX_SUBSCRIBERS; i++) {
        if (atomic_load_explicit(&slots[i].active, memory_order_seq_cst)) {
            AudioRing *current = atomic_load_explicit(&slots[i].ring, memory_order_seq_cst);
            if (current != ring) continue;
            atomic_store_explicit(&slots[i].active, false, memory_order_seq_cst);
            while (atomic_load_explicit(&slots[i].users, memory_order_seq_cst) > 0) {
                SwitchToThread();
            }
            atomic_store_explicit(&slots[i].ring, NULL, memory_order_seq_cst);
        }
    }
}

static void slots_broadcast(RingSlot *slots, const AudioBlockMeta *meta, const uint8_t *data) {
    for (int i = 0; i < PLUME_MAX_SUBSCRIBERS; i++) {
        atomic_fetch_add_explicit(&slots[i].users, 1, memory_order_seq_cst);
        if (atomic_load_explicit(&slots[i].active, memory_order_seq_cst)) {
            AudioRing *ring = atomic_load_explicit(&slots[i].ring, memory_order_seq_cst);
            if (ring != NULL) ring_push(ring, meta, data);
        }
        atomic_fetch_sub_explicit(&slots[i].users, 1, memory_order_seq_cst);
    }
}

// --- Sessions ---

typedef struct MicSource MicSource;
typedef struct SystemSource SystemSource;
typedef struct AudioSession AudioSession;

typedef struct Track {
    HANDLE file;
    bool enabled;
    bool aligned;
    bool failed;
    uint64_t written_samples;
    uint64_t trim;
    bool r_init;
    uint32_t r_rate;
    double r_phase;
    int32_t r_prev;
    double level_sum_sq;
    uint64_t level_count;
    uint64_t seen_overflows;
} Track;

typedef struct SessionGap {
    int track; // 0 micro, 1 système
    uint64_t start_sample;
    uint64_t end_sample;
} SessionGap;

typedef struct SessionWarning {
    char *kind;
    char *message;
} SessionWarning;

struct AudioSession {
    char *session_id;
    wchar_t *dir_path;
    wchar_t *mic_path;
    wchar_t *sys_path;
    wchar_t *manifest_path;
    wchar_t *manifest_tmp_path;
    bool mic_enabled;
    bool system_enabled;
    char *mic_uid;
    uint64_t origin_qpc;
    uint64_t started_at;
    CRITICAL_SECTION meta_lock;
    char state[16];
    char *reason;
    uint64_t elapsed_ms;
    uint64_t duration_ms;
    uint64_t mic_samples;
    uint64_t mic_bytes;
    uint64_t sys_samples;
    uint64_t sys_bytes;
    uint64_t mic_overflows;
    uint64_t sys_overflows;
    uint64_t mic_device_changes;
    uint64_t sys_device_changes;
    SessionGap *gaps;
    size_t gaps_len;
    size_t gaps_cap;
    SessionWarning *warnings;
    size_t warnings_len;
    size_t warnings_cap;
    bool warned_mic_fallback;
    bool warned_mic_unavailable;
    bool warned_system_unavailable;
    bool warned_overflow;
    bool warned_io_error;
    bool io_failed;
    char *io_error_message;
    char pending_state[16];
    char *pending_reason;
    Track mic_track;
    Track sys_track;
    AudioRing mic_ring;
    AudioRing sys_ring;
    bool rings_initialized;
    _Atomic bool stop_requested;
    _Atomic uint64_t stop_time_qpc;
    HANDLE writer_thread;
    HANDLE done_event;
    MicSource *mic_source;
    SystemSource *system_source;
    AudioSession *next;
    AudioSession *arch_next;
};

struct AudioEngine {
    CRITICAL_SECTION lock;
    bool lock_init;
    bool initialized;
    AudioSession *sessions;
    AudioSession *archive_head;
    AudioSession *archive_tail;
    size_t archive_count;
    MicSource *mic_sources;
    SystemSource *system_source;
    HANDLE shutdown_event;
    HANDLE suspend_event;
    HANDLE control_thread;
    HPOWERNOTIFY power_handle;
    bool power_registered;
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS power_params;
};

static struct AudioEngine g_engine;

static char *dup_str(const char *s) {
    return str_dup_plume(s != NULL ? s : "");
}

static void replace_str(char **dst, const char *val) {
    char *n = dup_str(val);
    free(*dst);
    *dst = n;
}

static wchar_t *wide_join(const wchar_t *dir, const wchar_t *name) {
    if (dir == NULL) dir = L"";
    if (name == NULL) name = L"";
    size_t dl = wcslen(dir);
    size_t nl = wcslen(name);
    bool sep = dl > 0 && dir[dl - 1] != L'\\' && dir[dl - 1] != L'/';
    wchar_t *out = (wchar_t *)calloc(dl + (sep ? 1u : 0u) + nl + 1u, sizeof(wchar_t));
    if (out == NULL) return NULL;
    wcscpy(out, dir);
    if (sep) wcscat(out, L"\\");
    wcscat(out, name);
    return out;
}

static wchar_t *wide_concat(const wchar_t *a, const wchar_t *b) {
    if (a == NULL) a = L"";
    if (b == NULL) b = L"";
    size_t al = wcslen(a);
    size_t bl = wcslen(b);
    wchar_t *out = (wchar_t *)calloc(al + bl + 1u, sizeof(wchar_t));
    if (out == NULL) return NULL;
    wcscpy(out, a);
    wcscat(out, b);
    return out;
}

static bool write_all_bytes(HANDLE h, const void *data, size_t len) {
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

static void session_mirror_track_locked(AudioSession *s, Track *t, bool is_mic) {
    if (is_mic) {
        s->mic_samples = t->written_samples;
        s->mic_bytes = t->written_samples * 2ULL;
    } else {
        s->sys_samples = t->written_samples;
        s->sys_bytes = t->written_samples * 2ULL;
    }
}

static void session_mirror_track(AudioSession *s, Track *t, bool is_mic) {
    EnterCriticalSection(&s->meta_lock);
    session_mirror_track_locked(s, t, is_mic);
    LeaveCriticalSection(&s->meta_lock);
}

static void session_add_gap(AudioSession *s, const char *track_name, uint64_t start_sample,
                            uint64_t end_sample) {
    int track = (track_name != NULL && strcmp(track_name, "system") == 0) ? 1 : 0;
    EnterCriticalSection(&s->meta_lock);
    if (s->gaps_len == s->gaps_cap) {
        size_t ncap = s->gaps_cap == 0 ? 8u : s->gaps_cap * 2u;
        SessionGap *ng = (SessionGap *)realloc(s->gaps, ncap * sizeof(SessionGap));
        if (ng != NULL) {
            s->gaps = ng;
            s->gaps_cap = ncap;
        }
    }
    if (s->gaps_len < s->gaps_cap) {
        s->gaps[s->gaps_len].track = track;
        s->gaps[s->gaps_len].start_sample = start_sample;
        s->gaps[s->gaps_len].end_sample = end_sample;
        s->gaps_len++;
    }
    LeaveCriticalSection(&s->meta_lock);
}

static void session_add_warning_locked(AudioSession *s, const char *kind, const char *message) {
    if (s->warnings_len == s->warnings_cap) {
        size_t ncap = s->warnings_cap == 0 ? 8u : s->warnings_cap * 2u;
        SessionWarning *nw = (SessionWarning *)realloc(s->warnings, ncap * sizeof(SessionWarning));
        if (nw != NULL) {
            s->warnings = nw;
            s->warnings_cap = ncap;
        }
    }
    if (s->warnings_len < s->warnings_cap) {
        s->warnings[s->warnings_len].kind = dup_str(kind);
        s->warnings[s->warnings_len].message = dup_str(message);
        s->warnings_len++;
    }
}

static bool session_record_io_failure_locked(AudioSession *s, const char *message) {
    const char *msg = message != NULL ? message : kMsgWriteAudio;
    if (!s->io_failed) {
        s->io_failed = true;
        replace_str(&s->io_error_message, msg);
        snprintf(s->state, sizeof(s->state), "%s", "failed");
        replace_str(&s->reason, msg);
    }
    if (!s->warned_io_error) {
        s->warned_io_error = true;
        session_add_warning_locked(s, "io_error", msg);
        return true;
    }
    return false;
}

static void session_add_track_json(Buf *b, const char *name, uint64_t bytes, uint64_t samples,
                                   uint64_t overflows, uint64_t device_changes) {
    buf_append_json_string(b, name);
    buf_append_str(b, ":{\"bytes\":");
    buf_appendf(b, "%llu", (unsigned long long)bytes);
    buf_append_str(b, ",\"samples\":");
    buf_appendf(b, "%llu", (unsigned long long)samples);
    buf_append_str(b, ",\"overflows\":");
    buf_appendf(b, "%llu", (unsigned long long)overflows);
    buf_append_str(b, ",\"device_changes\":");
    buf_appendf(b, "%llu", (unsigned long long)device_changes);
    buf_append_ch(b, '}');
}

// Écrit session.json atomiquement : session.json.tmp, FlushFileBuffers, MoveFileExW.
static bool session_write_manifest_locked(AudioSession *s) {
    if (s->manifest_path == NULL || s->manifest_tmp_path == NULL) return false;
    Buf b;
    buf_init(&b);
    buf_append_str(&b, "{\"version\":1");
    buf_json_kv_str(&b, "session_id", s->session_id != NULL ? s->session_id : "");
    buf_json_kv_str(&b, "state", s->state[0] != '\0' ? s->state : "recording");
    buf_json_kv_str(&b, "reason", s->reason != NULL ? s->reason : "");
    buf_json_kv_u64(&b, "started_at", s->started_at);
    buf_json_kv_u64(&b, "elapsed_ms", s->elapsed_ms);
    buf_json_kv_u64(&b, "duration_ms", s->duration_ms);
    buf_json_kv_u64(&b, "sample_rate", kPlumeSampleRate);
    buf_json_kv_u64(&b, "channels", 1);
    buf_json_kv_str(&b, "format", "s16le");
    buf_json_kv_bool(&b, "mic_enabled", s->mic_enabled);
    buf_json_kv_bool(&b, "system_enabled", s->system_enabled);
    buf_json_kv_str(&b, "mic_uid", s->mic_uid != NULL ? s->mic_uid : "");
    buf_append_str(&b, ",\"tracks\":{");
    session_add_track_json(&b, "mic", s->mic_bytes, s->mic_samples, s->mic_overflows,
                           s->mic_device_changes);
    buf_append_ch(&b, ',');
    session_add_track_json(&b, "system", s->sys_bytes, s->sys_samples, s->sys_overflows,
                           s->sys_device_changes);
    buf_append_str(&b, "},\"gaps\":[");
    for (size_t i = 0; i < s->gaps_len; i++) {
        if (i > 0) buf_append_ch(&b, ',');
        buf_append_str(&b, "{\"track\":");
        buf_append_json_string(&b, s->gaps[i].track == 1 ? "system" : "mic");
        buf_append_str(&b, ",\"start_sample\":");
        buf_appendf(&b, "%llu", (unsigned long long)s->gaps[i].start_sample);
        buf_append_str(&b, ",\"end_sample\":");
        buf_appendf(&b, "%llu", (unsigned long long)s->gaps[i].end_sample);
        buf_append_ch(&b, '}');
    }
    buf_append_str(&b, "],\"warnings\":[");
    for (size_t i = 0; i < s->warnings_len; i++) {
        if (i > 0) buf_append_ch(&b, ',');
        buf_append_ch(&b, '{');
        obj_kv_str(&b, "kind", s->warnings[i].kind != NULL ? s->warnings[i].kind : "");
        buf_append_ch(&b, ',');
        obj_kv_str(&b, "message", s->warnings[i].message != NULL ? s->warnings[i].message : "");
        buf_append_ch(&b, '}');
    }
    buf_append_str(&b, "]}");

    HANDLE h = CreateFileW(s->manifest_tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        buf_free(&b);
        return false;
    }
    bool ok = write_all_bytes(h, b.data, b.len);
    if (ok && !FlushFileBuffers(h)) ok = false;
    if (!CloseHandle(h)) ok = false;
    buf_free(&b);
    if (!ok) {
        DeleteFileW(s->manifest_tmp_path);
        return false;
    }
    if (!MoveFileExW(s->manifest_tmp_path, s->manifest_path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(s->manifest_tmp_path);
        return false;
    }
    return true;
}

static void session_emit_warning_event(AudioSession *s, const char *kind, const char *message) {
    Buf f;
    buf_init(&f);
    buf_json_kv_str(&f, "session_id", s->session_id != NULL ? s->session_id : "");
    buf_json_kv_str(&f, "kind", kind != NULL ? kind : "");
    buf_json_kv_str(&f, "message", message != NULL ? message : "");
    emit_event("record_warning", f.data != NULL ? f.data : "");
    buf_free(&f);
}

static void session_emit_io_warning(AudioSession *s) {
    char *msg = NULL;
    char *sid = NULL;
    EnterCriticalSection(&s->meta_lock);
    msg = dup_str(s->io_error_message != NULL ? s->io_error_message : kMsgWriteAudio);
    sid = dup_str(s->session_id != NULL ? s->session_id : "");
    LeaveCriticalSection(&s->meta_lock);
    Buf f;
    buf_init(&f);
    buf_json_kv_str(&f, "session_id", sid != NULL ? sid : "");
    buf_json_kv_str(&f, "kind", "io_error");
    buf_json_kv_str(&f, "message", msg != NULL ? msg : kMsgWriteAudio);
    emit_event("record_warning", f.data != NULL ? f.data : "");
    buf_free(&f);
    free(msg);
    free(sid);
}

static void session_mark_io_error(AudioSession *s, const char *message, bool persist) {
    bool emit = false;
    EnterCriticalSection(&s->meta_lock);
    emit = session_record_io_failure_locked(s, message);
    if (persist) session_write_manifest_locked(s);
    LeaveCriticalSection(&s->meta_lock);
    if (emit) session_emit_io_warning(s);
}

enum {
    kWarnMicFallback = 0,
    kWarnMicUnavailable = 1,
    kWarnSystemUnavailable = 2,
    kWarnOverflow = 3
};

static bool *session_warning_flag_locked(AudioSession *s, int which) {
    switch (which) {
        case kWarnMicFallback: return &s->warned_mic_fallback;
        case kWarnMicUnavailable: return &s->warned_mic_unavailable;
        case kWarnSystemUnavailable: return &s->warned_system_unavailable;
        case kWarnOverflow: return &s->warned_overflow;
        default: return NULL;
    }
}

static void session_add_warning_once(AudioSession *s, const char *kind, const char *message,
                                     int which) {
    bool emit = false;
    bool manifest_error = false;
    EnterCriticalSection(&s->meta_lock);
    bool *flag = session_warning_flag_locked(s, which);
    if (flag == NULL || !*flag) {
        if (flag != NULL) *flag = true;
        session_add_warning_locked(s, kind, message);
        emit = true;
        if (!session_write_manifest_locked(s)) {
            manifest_error = session_record_io_failure_locked(s, kMsgWriteManifest);
        }
    }
    LeaveCriticalSection(&s->meta_lock);
    if (emit) session_emit_warning_event(s, kind, message);
    if (manifest_error) session_emit_io_warning(s);
}

static void session_note_mic_fallback(AudioSession *s) {
    bool emit = false;
    bool manifest_error = false;
    EnterCriticalSection(&s->meta_lock);
    if (!s->warned_mic_fallback) {
        s->warned_mic_fallback = true;
        s->mic_device_changes += 1;
        session_add_warning_locked(s, "mic_fallback", kMsgMicFallback);
        emit = true;
        if (!session_write_manifest_locked(s)) {
            manifest_error = session_record_io_failure_locked(s, kMsgWriteManifest);
        }
    }
    LeaveCriticalSection(&s->meta_lock);
    if (emit) session_emit_warning_event(s, "mic_fallback", kMsgMicFallback);
    if (manifest_error) session_emit_io_warning(s);
}

static void session_note_device_change(AudioSession *s, bool is_mic) {
    bool manifest_error = false;
    EnterCriticalSection(&s->meta_lock);
    if (is_mic) s->mic_device_changes += 1;
    else s->sys_device_changes += 1;
    if (!session_write_manifest_locked(s)) {
        manifest_error = session_record_io_failure_locked(s, kMsgWriteManifest);
    }
    LeaveCriticalSection(&s->meta_lock);
    if (manifest_error) session_emit_io_warning(s);
}

static void session_note_overflow(AudioSession *s, bool is_mic, uint64_t overflows) {
    const char *msg = is_mic ? "Des échantillons audio ont été perdus (micro)."
                             : "Des échantillons audio ont été perdus (son du système).";
    bool emit = false;
    bool manifest_error = false;
    EnterCriticalSection(&s->meta_lock);
    if (is_mic) s->mic_overflows = overflows;
    else s->sys_overflows = overflows;
    if (!s->warned_overflow) {
        s->warned_overflow = true;
        session_add_warning_locked(s, "audio_overflow", msg);
        emit = true;
    }
    if (!session_write_manifest_locked(s)) {
        manifest_error = session_record_io_failure_locked(s, kMsgWriteManifest);
    }
    LeaveCriticalSection(&s->meta_lock);
    if (emit) session_emit_warning_event(s, "audio_overflow", msg);
    if (manifest_error) session_emit_io_warning(s);
}

// --- Conversion et écriture des pistes (fil d'écriture) ---

static double decode_raw_sample(const unsigned char *p, int bits, bool is_float) {
    if (is_float) {
        if (bits == 32) {
            float f;
            memcpy(&f, p, sizeof(f));
            return (double)f;
        }
        if (bits == 64) {
            double d;
            memcpy(&d, p, sizeof(d));
            return d;
        }
        return 0.0;
    }
    if (bits == 16) {
        int16_t v;
        memcpy(&v, p, sizeof(v));
        return (double)v / 32768.0;
    }
    if (bits == 24) {
        int32_t v = (int32_t)p[0] | ((int32_t)p[1] << 8) | ((int32_t)(int8_t)p[2] << 16);
        return (double)v / 8388608.0;
    }
    if (bits == 32) {
        int32_t v;
        memcpy(&v, p, sizeof(v));
        return (double)v / 2147483648.0;
    }
    if (bits == 8) {
        return ((double)p[0] - 128.0) / 128.0;
    }
    return 0.0;
}

static int16_t clamp_sample(double v) {
    if (!isfinite(v)) return 0;
    long iv = lrint(v * 32767.0);
    if (iv > 32767) iv = 32767;
    else if (iv < -32768) iv = -32768;
    return (int16_t)iv;
}

static void decode_block_to_mono(const uint8_t *raw, uint32_t frames,
                                 const AudioBlockMeta *meta, int16_t *out) {
    uint32_t channels = meta->channels > 0 ? meta->channels : 1u;
    int bits = meta->bits > 0 ? meta->bits : 16;
    uint32_t bytes_per_sample = (uint32_t)bits / 8u;
    uint32_t frame_size = bytes_per_sample * channels;
    if (raw == NULL || frame_size == 0 || meta->silent) {
        memset(out, 0, (size_t)frames * sizeof(int16_t));
        return;
    }
    for (uint32_t i = 0; i < frames; i++) {
        const unsigned char *frame = raw + (size_t)i * frame_size;
        double sum = 0.0;
        for (uint32_t c = 0; c < channels; c++) {
            sum += decode_raw_sample(frame + (size_t)c * bytes_per_sample, bits,
                                     meta->is_float != 0);
        }
        out[i] = clamp_sample(sum / (double)channels);
    }
}

static void mark_track_error(AudioSession *s, Track *t, bool is_mic);

static void write_track_samples(AudioSession *s, Track *t, bool is_mic, const int16_t *buf,
                                uint32_t n) {
    if (!t->enabled || t->file == INVALID_HANDLE_VALUE || n == 0 || t->failed) return;
    if (t->trim > 0) {
        uint64_t skip = t->trim > n ? n : t->trim;
        t->trim -= skip;
        buf += skip;
        n -= (uint32_t)skip;
        if (n == 0) return;
    }
    if (!write_all_bytes(t->file, buf, (size_t)n * sizeof(int16_t))) {
        mark_track_error(s, t, is_mic);
        return;
    }
    t->written_samples += n;
    double sum = 0.0;
    for (uint32_t i = 0; i < n; i++) {
        double f = (double)buf[i] / 32768.0;
        sum += f * f;
    }
    t->level_sum_sq += sum;
    t->level_count += n;
    session_mirror_track(s, t, is_mic);
}

static void process_track_input(AudioSession *s, Track *t, bool is_mic, const int16_t *in,
                                uint32_t frames, uint32_t rate) {
    if (frames == 0 || t->failed) return;
    if (rate == kPlumeSampleRate) {
        write_track_samples(s, t, is_mic, in, frames);
        return;
    }
    if (!t->r_init || t->r_rate != rate) {
        t->r_init = true;
        t->r_rate = rate;
        t->r_phase = 0.0;
        t->r_prev = in[0];
    }
    double step = (double)rate / (double)kPlumeSampleRate;
    double p = t->r_phase;
    double limit = (double)(frames - 1);
    int16_t out_buf[2048];
    uint32_t out_n = 0;
    while (p < limit && !t->failed) {
        long i0 = (long)floor(p);
        double frac = p - (double)i0;
        int32_t s0 = (i0 < 0) ? t->r_prev : (i0 < (long)frames ? in[i0] : in[frames - 1]);
        int32_t s1 = (i0 + 1 >= 0 && i0 + 1 < (long)frames) ? in[i0 + 1] : in[frames - 1];
        double v = (double)s0 + ((double)(s1 - s0) * frac);
        long iv = lrint(v);
        if (iv > 32767) iv = 32767;
        else if (iv < -32768) iv = -32768;
        out_buf[out_n++] = (int16_t)iv;
        if (out_n == 2048) {
            write_track_samples(s, t, is_mic, out_buf, out_n);
            out_n = 0;
        }
        p += step;
    }
    if (out_n > 0 && !t->failed) write_track_samples(s, t, is_mic, out_buf, out_n);
    t->r_phase = p - (double)frames;
    t->r_prev = in[frames - 1];
}

static void mark_track_error(AudioSession *s, Track *t, bool is_mic) {
    if (!t->failed) {
        t->failed = true;
        if (t->file != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz;
            if (GetFileSizeEx(t->file, &sz) && sz.QuadPart >= 0) {
                t->written_samples = (uint64_t)sz.QuadPart / 2ULL;
            }
        }
        session_mirror_track(s, t, is_mic);
    }
    session_mark_io_error(s, kMsgWriteAudio, true);
}

static bool fill_gap_to(AudioSession *s, int track_index, Track *t, bool is_mic,
                        uint64_t target_sample) {
    if (target_sample <= t->written_samples) return true;
    if (t->file == INVALID_HANDLE_VALUE || t->failed) return false;
    uint64_t gap = target_sample - t->written_samples;
    if (gap > kPlumeSparseGapSamples) {
        LARGE_INTEGER off;
        off.QuadPart = (LONGLONG)(target_sample * 2ULL);
        if (!SetFilePointerEx(t->file, off, NULL, FILE_BEGIN) || !SetEndOfFile(t->file)) {
            mark_track_error(s, t, is_mic);
            return false;
        }
        session_add_gap(s, track_index == 1 ? "system" : "mic", t->written_samples, target_sample);
    } else {
        static const int16_t zeros[4096];
        uint64_t left = gap;
        while (left > 0) {
            uint32_t n = (uint32_t)(left > 4096u ? 4096u : left);
            if (!write_all_bytes(t->file, zeros, (size_t)n * sizeof(int16_t))) {
                mark_track_error(s, t, is_mic);
                return false;
            }
            left -= n;
        }
    }
    t->written_samples = target_sample;
    session_mirror_track(s, t, is_mic);
    return true;
}

static void complete_track(AudioSession *s, int track_index, Track *t, bool is_mic,
                           uint64_t final_samples) {
    if (!t->enabled || t->file == INVALID_HANDLE_VALUE || t->failed) return;
    if (t->written_samples > final_samples) {
        LARGE_INTEGER off;
        off.QuadPart = (LONGLONG)(final_samples * 2ULL);
        if (!SetFilePointerEx(t->file, off, NULL, FILE_BEGIN) || !SetEndOfFile(t->file)) {
            mark_track_error(s, t, is_mic);
            return;
        }
        t->written_samples = final_samples;
        session_mirror_track(s, t, is_mic);
    } else if (t->written_samples < final_samples) {
        fill_gap_to(s, track_index, t, is_mic, final_samples);
    }
}

static void drain_track(AudioSession *s, int track_index, Track *t, bool is_mic, AudioRing *ring) {
    AudioBlockMeta meta;
    uint8_t raw_buf[4096];
    int16_t mono_buf[1024];
    while (ring_pop_meta(ring, &meta)) {
        if (!t->enabled || t->file == INVALID_HANDLE_VALUE || t->failed) {
            ring_discard(ring, meta.byte_len);
            continue;
        }
        uint64_t block_pos = sample_position_at(meta.qpc, s->origin_qpc);
        if (!t->aligned) {
            if (block_pos > t->written_samples) {
                fill_gap_to(s, track_index, t, is_mic, block_pos);
            }
            t->aligned = true;
            t->r_init = false;
        } else if (block_pos > t->written_samples + kPlumeGapToleranceSamples) {
            fill_gap_to(s, track_index, t, is_mic, block_pos);
            t->r_init = false;
        } else if (t->written_samples > block_pos + kPlumeGapToleranceSamples) {
            t->trim += t->written_samples - block_pos;
            t->r_init = false;
        }
        uint32_t rate = meta.sample_rate > 0 ? meta.sample_rate : kPlumeSampleRate;
        if (meta.byte_len == 0) {
            if (meta.silent) {
                uint32_t left = meta.frames;
                while (left > 0) {
                    uint32_t n = left > 1024u ? 1024u : left;
                    memset(mono_buf, 0, (size_t)n * sizeof(int16_t));
                    if (!t->failed) process_track_input(s, t, is_mic, mono_buf, n, rate);
                    left -= n;
                }
            }
        } else {
            uint32_t channels = meta.channels > 0 ? meta.channels : 1u;
            int bits = meta.bits > 0 ? meta.bits : 16;
            uint32_t bytes_per_sample = (uint32_t)bits / 8u;
            uint32_t frame_size = bytes_per_sample * channels;
            if (frame_size == 0) {
                ring_discard(ring, meta.byte_len);
                continue;
            }
            uint32_t frames = meta.byte_len / frame_size;
            if (frames > meta.frames) frames = meta.frames;
            uint8_t *large_frame = NULL;
            uint8_t *raw = raw_buf;
            if (frame_size > (uint32_t)sizeof(raw_buf)) {
                large_frame = (uint8_t *)malloc((size_t)frame_size);
                if (large_frame == NULL) {
                    ring_discard(ring, meta.byte_len);
                    continue;
                }
                raw = large_frame;
            }
            uint32_t consumed_frames = 0;
            while (consumed_frames < frames) {
                uint32_t n = frames - consumed_frames;
                uint32_t max_by_raw = (uint32_t)(sizeof(raw_buf) / frame_size);
                if (max_by_raw == 0) max_by_raw = 1;
                if (n > max_by_raw) n = max_by_raw;
                if (n > 1024u) n = 1024u;
                uint32_t need = n * frame_size;
                ring_read(ring, raw, need);
                if (!t->failed) {
                    decode_block_to_mono(raw, n, &meta, mono_buf);
                    process_track_input(s, t, is_mic, mono_buf, n, rate);
                }
                consumed_frames += n;
            }
            free(large_frame);
            size_t leftover = (size_t)meta.byte_len - (size_t)frames * (size_t)frame_size;
            if (leftover > 0) ring_discard(ring, (uint32_t)leftover);
        }
        session_mirror_track(s, t, is_mic);
    }
}

static void check_overflows(AudioSession *s, Track *t, bool is_mic, AudioRing *ring) {
    uint64_t ov = atomic_load_explicit(&ring->overflows, memory_order_relaxed);
    if (ov == t->seen_overflows) return;
    t->seen_overflows = ov;
    session_note_overflow(s, is_mic, ov);
}

static void session_emit_levels(AudioSession *s, uint64_t now_qpc) {
    double mic_level = s->mic_track.level_count > 0
                           ? sqrt(s->mic_track.level_sum_sq / (double)s->mic_track.level_count)
                           : 0.0;
    double sys_level = s->sys_track.level_count > 0
                           ? sqrt(s->sys_track.level_sum_sq / (double)s->sys_track.level_count)
                           : 0.0;
    s->mic_track.level_sum_sq = 0.0;
    s->mic_track.level_count = 0;
    s->sys_track.level_sum_sq = 0.0;
    s->sys_track.level_count = 0;
    if (!isfinite(mic_level) || mic_level < 0.0) mic_level = 0.0;
    if (mic_level > 1.0) mic_level = 1.0;
    if (!isfinite(sys_level) || sys_level < 0.0) sys_level = 0.0;
    if (sys_level > 1.0) sys_level = 1.0;
    uint64_t elapsed_ms = now_qpc > s->origin_qpc
                              ? qpc_delta_to_ns(now_qpc - s->origin_qpc) / 1000000ULL
                              : 0;
    EnterCriticalSection(&s->meta_lock);
    s->elapsed_ms = elapsed_ms;
    s->duration_ms = elapsed_ms;
    LeaveCriticalSection(&s->meta_lock);
    Buf f;
    buf_init(&f);
    buf_json_kv_str(&f, "session_id", s->session_id != NULL ? s->session_id : "");
    buf_json_kv_u64(&f, "elapsed_ms", elapsed_ms);
    buf_json_kv_num(&f, "mic_level", mic_level);
    buf_json_kv_num(&f, "system_level", sys_level);
    emit_event("record_levels", f.data != NULL ? f.data : "");
    buf_free(&f);
}

static void session_maintenance(AudioSession *s, uint64_t now_qpc) {
    if (s->mic_track.file != INVALID_HANDLE_VALUE &&
        !FlushFileBuffers(s->mic_track.file)) {
        mark_track_error(s, &s->mic_track, true);
    }
    if (s->sys_track.file != INVALID_HANDLE_VALUE &&
        !FlushFileBuffers(s->sys_track.file)) {
        mark_track_error(s, &s->sys_track, false);
    }
    uint64_t elapsed_ms = now_qpc > s->origin_qpc
                              ? qpc_delta_to_ns(now_qpc - s->origin_qpc) / 1000000ULL
                              : 0;
    bool manifest_error = false;
    EnterCriticalSection(&s->meta_lock);
    s->elapsed_ms = elapsed_ms;
    s->duration_ms = elapsed_ms;
    if (!session_write_manifest_locked(s)) {
        manifest_error = session_record_io_failure_locked(s, kMsgWriteManifest);
    }
    LeaveCriticalSection(&s->meta_lock);
    if (manifest_error) session_emit_io_warning(s);
}

static DWORD WINAPI session_writer_thread(LPVOID param) {
    AudioSession *s = (AudioSession *)param;
    if (s == NULL) return 0;
    uint64_t last_level_qpc = qpc_now();
    uint64_t last_maint_qpc = last_level_qpc;
    while (!atomic_load_explicit(&s->stop_requested, memory_order_acquire)) {
        drain_track(s, 0, &s->mic_track, true, &s->mic_ring);
        drain_track(s, 1, &s->sys_track, false, &s->sys_ring);
        check_overflows(s, &s->mic_track, true, &s->mic_ring);
        check_overflows(s, &s->sys_track, false, &s->sys_ring);
        uint64_t now = qpc_now();
        if (qpc_delta_to_ns(now - last_level_qpc) >= 100000000ULL) {
            session_emit_levels(s, now);
            last_level_qpc = now;
        }
        if (qpc_delta_to_ns(now - last_maint_qpc) >= 500000000ULL) {
            session_maintenance(s, now);
            last_maint_qpc = now;
        }
        Sleep(15);
    }
    ring_close(&s->mic_ring);
    ring_close(&s->sys_ring);
    ring_wait_idle(&s->mic_ring);
    ring_wait_idle(&s->sys_ring);
    drain_track(s, 0, &s->mic_track, true, &s->mic_ring);
    drain_track(s, 1, &s->sys_track, false, &s->sys_ring);
    check_overflows(s, &s->mic_track, true, &s->mic_ring);
    check_overflows(s, &s->sys_track, false, &s->sys_ring);
    uint64_t stop_qpc = atomic_load_explicit(&s->stop_time_qpc, memory_order_acquire);
    uint64_t elapsed_ms = stop_qpc > s->origin_qpc
                              ? qpc_delta_to_ns(stop_qpc - s->origin_qpc) / 1000000ULL
                              : 0;
    uint64_t final_samples = elapsed_ms * (uint64_t)(kPlumeSampleRate / 1000u);
    complete_track(s, 0, &s->mic_track, true, final_samples);
    complete_track(s, 1, &s->sys_track, false, final_samples);
    if (s->mic_track.file != INVALID_HANDLE_VALUE) {
        if (!FlushFileBuffers(s->mic_track.file)) mark_track_error(s, &s->mic_track, true);
        if (!CloseHandle(s->mic_track.file)) {
            session_mark_io_error(s, kMsgWriteAudio, false);
        }
        s->mic_track.file = INVALID_HANDLE_VALUE;
    }
    if (s->sys_track.file != INVALID_HANDLE_VALUE) {
        if (!FlushFileBuffers(s->sys_track.file)) mark_track_error(s, &s->sys_track, false);
        if (!CloseHandle(s->sys_track.file)) {
            session_mark_io_error(s, kMsgWriteAudio, false);
        }
        s->sys_track.file = INVALID_HANDLE_VALUE;
    }
    bool manifest_error = false;
    EnterCriticalSection(&s->meta_lock);
    bool failed = s->io_failed || s->mic_track.failed || s->sys_track.failed;
    const char *final_state = failed ? "failed" : (s->pending_state[0] ? s->pending_state : "stopped");
    const char *final_reason = failed
                                   ? (s->io_error_message != NULL ? s->io_error_message : kMsgWriteAudio)
                                   : (s->pending_reason != NULL ? s->pending_reason : "");
    snprintf(s->state, sizeof(s->state), "%s", final_state);
    replace_str(&s->reason, final_reason);
    s->elapsed_ms = elapsed_ms;
    s->duration_ms = elapsed_ms;
    s->mic_samples = s->mic_track.enabled ? s->mic_track.written_samples : 0;
    s->mic_bytes = s->mic_samples * 2ULL;
    s->sys_samples = s->sys_track.enabled ? s->sys_track.written_samples : 0;
    s->sys_bytes = s->sys_samples * 2ULL;
    s->mic_overflows = atomic_load_explicit(&s->mic_ring.overflows, memory_order_relaxed);
    s->sys_overflows = atomic_load_explicit(&s->sys_ring.overflows, memory_order_relaxed);
    if (!session_write_manifest_locked(s)) {
        manifest_error = session_record_io_failure_locked(s, kMsgWriteManifest);
        snprintf(s->state, sizeof(s->state), "%s", "failed");
        replace_str(&s->reason, s->io_error_message != NULL ? s->io_error_message : kMsgWriteManifest);
    }
    LeaveCriticalSection(&s->meta_lock);
    if (manifest_error) session_emit_io_warning(s);
    if (s->done_event != NULL) SetEvent(s->done_event);
    return 0;
}

// --- Sources audio partagées ---

struct MicSource {
    char *requested_uid;
    RingSlot slots[PLUME_MAX_SUBSCRIBERS];
    CRITICAL_SECTION subs_lock;
    AudioSession *subs[PLUME_MAX_SUBSCRIBERS];
    size_t nsubs;
    _Atomic bool using_fallback;
    bool started_once;
    char *last_device_id;
    HANDLE stop_event;
    HANDLE thread;
    MicSource *next;
};

struct SystemSource {
    RingSlot slots[PLUME_MAX_SUBSCRIBERS];
    CRITICAL_SECTION subs_lock;
    AudioSession *subs[PLUME_MAX_SUBSCRIBERS];
    size_t nsubs;
    bool started_once;
    HANDLE stop_event;
    HANDLE thread;
};

static void mic_source_notify_fallback(MicSource *src) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        session_note_mic_fallback(src->subs[i]);
    }
    LeaveCriticalSection(&src->subs_lock);
}

static void mic_source_notify_unavailable(MicSource *src) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        session_add_warning_once(src->subs[i], "mic_unavailable", kMsgMicUnavailable,
                                 kWarnMicUnavailable);
    }
    LeaveCriticalSection(&src->subs_lock);
}

static void mic_source_notify_device_change(MicSource *src) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        session_note_device_change(src->subs[i], true);
    }
    LeaveCriticalSection(&src->subs_lock);
}

static void system_source_notify_unavailable(SystemSource *src) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        session_add_warning_once(src->subs[i], "system_unavailable", kMsgSystemUnavailable,
                                 kWarnSystemUnavailable);
    }
    LeaveCriticalSection(&src->subs_lock);
}

static void system_source_notify_device_change(SystemSource *src) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        session_note_device_change(src->subs[i], false);
    }
    LeaveCriticalSection(&src->subs_lock);
}

// --- Capture WASAPI ---

typedef struct CaptureStream {
    IAudioClient *client;
    IAudioCaptureClient *capture;
    HANDLE event;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bits;
    uint32_t frame_size;
    bool is_float;
    bool event_mode;
} CaptureStream;

static void capture_stream_close(CaptureStream *cs) {
    if (cs == NULL) return;
    if (cs->client != NULL) cs->client->lpVtbl->Stop(cs->client);
    if (cs->capture != NULL) cs->capture->lpVtbl->Release(cs->capture);
    if (cs->client != NULL) cs->client->lpVtbl->Release(cs->client);
    if (cs->event != NULL) CloseHandle(cs->event);
    memset(cs, 0, sizeof(*cs));
}

static bool waveform_is_float(const WAVEFORMATEX *wfx) {
    if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)wfx;
        if (ext->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT) return true;
        if (ext->SubFormat.Data1 == WAVE_FORMAT_PCM) return false;
    }
    return false;
}

static void capture_stream_set_format(CaptureStream *cs, const WAVEFORMATEX *wfx) {
    cs->sample_rate = wfx->nSamplesPerSec > 0 ? (uint32_t)wfx->nSamplesPerSec : 48000u;
    cs->channels = wfx->nChannels > 0 ? (uint32_t)wfx->nChannels : 1u;
    cs->bits = wfx->wBitsPerSample > 0 ? (uint32_t)wfx->wBitsPerSample : 32u;
    cs->is_float = waveform_is_float(wfx);
    cs->frame_size = wfx->nBlockAlign > 0
                         ? (uint32_t)wfx->nBlockAlign
                         : cs->channels * (cs->bits / 8u);
}

static bool open_device_capture(IMMDevice *dev, bool loopback, CaptureStream *cs) {
    memset(cs, 0, sizeof(*cs));
    IAudioClient *client = NULL;
    if (dev == NULL) return false;
    if (dev->lpVtbl->Activate(dev, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&client) != S_OK ||
        client == NULL) {
        return false;
    }
    WAVEFORMATEX *mix = NULL;
    if (client->lpVtbl->GetMixFormat(client, &mix) != S_OK || mix == NULL) {
        client->lpVtbl->Release(client);
        return false;
    }
    capture_stream_set_format(cs, mix);
    DWORD base_flags = loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
    DWORD flags = base_flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    HRESULT hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, flags, 1000000,
                                            0, mix, NULL);
    bool event_mode = true;
    if (FAILED(hr) && loopback) {
        flags = base_flags;
        event_mode = false;
        hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0,
                                        mix, NULL);
    }
    CoTaskMemFree(mix);
    if (FAILED(hr)) {
        client->lpVtbl->Release(client);
        return false;
    }
    if (event_mode) {
        cs->event = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (cs->event == NULL) {
            client->lpVtbl->Release(client);
            return false;
        }
        hr = client->lpVtbl->SetEventHandle(client, cs->event);
        if (FAILED(hr)) {
            CloseHandle(cs->event);
            client->lpVtbl->Release(client);
            return false;
        }
    }
    IAudioCaptureClient *capture = NULL;
    hr = client->lpVtbl->GetService(client, &kIidIAudioCaptureClient, (void **)&capture);
    if (FAILED(hr) || capture == NULL) {
        if (cs->event != NULL) CloseHandle(cs->event);
        client->lpVtbl->Release(client);
        memset(cs, 0, sizeof(*cs));
        return false;
    }
    hr = client->lpVtbl->Start(client);
    if (FAILED(hr)) {
        capture->lpVtbl->Release(capture);
        if (cs->event != NULL) CloseHandle(cs->event);
        client->lpVtbl->Release(client);
        memset(cs, 0, sizeof(*cs));
        return false;
    }
    cs->client = client;
    cs->capture = capture;
    cs->event_mode = event_mode;
    return true;
}

// --- Boucle locale par processus (Windows 11 20348 et plus) ---

typedef struct PlumeProcessLoopbackParams {
    DWORD target_process_id;
    int process_loopback_mode;
} PlumeProcessLoopbackParams;

typedef struct PlumeActivationParams {
    int activation_type;
    union {
        PlumeProcessLoopbackParams process_loopback_params;
    } u;
} PlumeActivationParams;

typedef struct PlumeAsyncOp PlumeAsyncOp;
typedef struct PlumeAsyncOpVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(PlumeAsyncOp *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(PlumeAsyncOp *);
    ULONG (STDMETHODCALLTYPE *Release)(PlumeAsyncOp *);
    HRESULT (STDMETHODCALLTYPE *GetActivateResult)(PlumeAsyncOp *, HRESULT *, IUnknown **);
} PlumeAsyncOpVtbl;
struct PlumeAsyncOp {
    const PlumeAsyncOpVtbl *lpVtbl;
};

typedef struct PlumeActivateHandler PlumeActivateHandler;
typedef struct PlumeActivateHandlerVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(PlumeActivateHandler *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(PlumeActivateHandler *);
    ULONG (STDMETHODCALLTYPE *Release)(PlumeActivateHandler *);
    HRESULT (STDMETHODCALLTYPE *ActivateCompleted)(PlumeActivateHandler *, PlumeAsyncOp *);
} PlumeActivateHandlerVtbl;
struct PlumeActivateHandler {
    const PlumeActivateHandlerVtbl *lpVtbl;
    volatile LONG refs;
    HANDLE done_event;
    HRESULT result;
    IAudioClient *client;
};

typedef HRESULT (STDAPICALLTYPE *ActivateAudioInterfaceAsyncFn)(LPCWSTR, REFIID, PROPVARIANT *,
                                                               void *, void **);

static HRESULT STDMETHODCALLTYPE activate_handler_QueryInterface(PlumeActivateHandler *self,
                                                                 REFIID riid, void **ppv) {
    if (ppv == NULL) return E_POINTER;
    if (IsEqualIID(riid, &kIidIUnknown) || IsEqualIID(riid, &kIidIAgileObject) ||
        IsEqualIID(riid, &kIidIActivateAudioInterfaceCompletionHandler)) {
        *ppv = self;
        InterlockedIncrement(&self->refs);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE activate_handler_AddRef(PlumeActivateHandler *self) {
    return (ULONG)InterlockedIncrement(&self->refs);
}

static ULONG STDMETHODCALLTYPE activate_handler_Release(PlumeActivateHandler *self) {
    LONG refs = InterlockedDecrement(&self->refs);
    if (refs == 0) {
        if (self->done_event != NULL) CloseHandle(self->done_event);
        free(self);
        return 0;
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE activate_handler_ActivateCompleted(PlumeActivateHandler *self,
                                                                    PlumeAsyncOp *operation) {
    HRESULT activate_hr = E_UNEXPECTED;
    IUnknown *unk = NULL;
    if (operation != NULL && operation->lpVtbl != NULL) {
        HRESULT op_hr = operation->lpVtbl->GetActivateResult(operation, &activate_hr, &unk);
        if (FAILED(op_hr)) activate_hr = op_hr;
    }
    if (SUCCEEDED(activate_hr) && unk != NULL) {
        IAudioClient *client = NULL;
        HRESULT qi_hr = unk->lpVtbl->QueryInterface(unk, &kIidIAudioClient, (void **)&client);
        if (SUCCEEDED(qi_hr) && client != NULL) {
            self->client = client;
            self->result = S_OK;
        } else {
            self->result = FAILED(qi_hr) ? qi_hr : E_NOINTERFACE;
        }
        unk->lpVtbl->Release(unk);
    } else {
        if (unk != NULL) unk->lpVtbl->Release(unk);
        self->result = FAILED(activate_hr) ? activate_hr : E_UNEXPECTED;
    }
    if (self->done_event != NULL) SetEvent(self->done_event);
    return S_OK;
}

static const PlumeActivateHandlerVtbl kActivateHandlerVtbl = {
    activate_handler_QueryInterface,
    activate_handler_AddRef,
    activate_handler_Release,
    activate_handler_ActivateCompleted
};

static DWORD windows_build_number(void) {
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW *);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn fn = ntdll != NULL
                             ? (RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion")
                             : NULL;
    if (fn != NULL) {
        OSVERSIONINFOW v;
        memset(&v, 0, sizeof(v));
        v.dwOSVersionInfoSize = sizeof(v);
        if (fn(&v) == 0) return (DWORD)v.dwBuildNumber;
    }
    return 0;
}

static INIT_ONCE g_mmdevapi_once = INIT_ONCE_STATIC_INIT;
static ActivateAudioInterfaceAsyncFn g_activate_async = NULL;

static BOOL CALLBACK load_mmdevapi_once(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once;
    (void)param;
    (void)context;
    HMODULE mod = LoadLibraryW(L"mmdevapi.dll");
    if (mod != NULL) {
        FARPROC fn = GetProcAddress(mod, "ActivateAudioInterfaceAsync");
        if (fn != NULL) {
            g_activate_async = (ActivateAudioInterfaceAsyncFn)(void *)fn;
        } else {
            FreeLibrary(mod);
        }
    }
    return TRUE;
}

static ActivateAudioInterfaceAsyncFn activate_audio_interface_async_proc(void) {
    InitOnceExecuteOnce(&g_mmdevapi_once, load_mmdevapi_once, NULL, NULL);
    return g_activate_async;
}

static DWORD plume_tree_root_pid(void) {
    DWORD me = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return me;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    DWORD parent = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == me) {
                parent = pe.th32ParentProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (parent == 0 || parent == me) return me;
    return parent;
}

static bool process_loopback_available(void) {
    return windows_build_number() >= 20348u && activate_audio_interface_async_proc() != NULL;
}

static bool open_process_loopback_capture(CaptureStream *cs) {
    memset(cs, 0, sizeof(*cs));
    ActivateAudioInterfaceAsyncFn activate = activate_audio_interface_async_proc();
    if (activate == NULL || windows_build_number() < 20348u) return false;
    PlumeActivationParams params;
    memset(&params, 0, sizeof(params));
    params.activation_type = 1; // AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK
    params.u.process_loopback_params.target_process_id = plume_tree_root_pid();
    params.u.process_loopback_params.process_loopback_mode = 1; // EXCLUDE_TARGET_PROCESS_TREE
    PROPVARIANT prop;
    memset(&prop, 0, sizeof(prop));
    prop.vt = VT_BLOB;
    prop.blob.cbSize = (ULONG)sizeof(params);
    prop.blob.pBlobData = (BYTE *)&params;

    PlumeActivateHandler *handler = (PlumeActivateHandler *)calloc(1, sizeof(PlumeActivateHandler));
    if (handler == NULL) return false;
    handler->lpVtbl = &kActivateHandlerVtbl;
    handler->refs = 1;
    handler->result = E_UNEXPECTED;
    handler->done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (handler->done_event == NULL) {
        free(handler);
        return false;
    }
    PlumeAsyncOp *op = NULL;
    HRESULT hr = activate(L"VAD\\Process_Loopback", &kIidIAudioClient, &prop, handler, (void **)&op);
    if (FAILED(hr)) {
        handler->lpVtbl->Release(handler);
        return false;
    }
    DWORD w = WaitForSingleObject(handler->done_event, 10000);
    if (w != WAIT_OBJECT_0) {
        // COM peut encore rappeler le handler : ne libérer ni le handler ni l'opération.
        return false;
    }
    if (op != NULL) op->lpVtbl->Release(op);
    IAudioClient *client = handler->client;
    handler->client = NULL;
    HRESULT act_hr = handler->result;
    handler->lpVtbl->Release(handler);
    if (FAILED(act_hr) || client == NULL) {
        if (client != NULL) client->lpVtbl->Release(client);
        return false;
    }
    WAVEFORMATEX fx;
    memset(&fx, 0, sizeof(fx));
    fx.wFormatTag = WAVE_FORMAT_PCM;
    fx.nChannels = 2;
    fx.nSamplesPerSec = 44100;
    fx.wBitsPerSample = 16;
    fx.nBlockAlign = 4;
    fx.nAvgBytesPerSec = 44100u * 4u;
    fx.cbSize = 0;
    DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                  AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
    hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, &fx, NULL);
    if (FAILED(hr)) {
        client->lpVtbl->Release(client);
        return false;
    }
    cs->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (cs->event == NULL) {
        client->lpVtbl->Release(client);
        return false;
    }
    hr = client->lpVtbl->SetEventHandle(client, cs->event);
    if (FAILED(hr)) {
        CloseHandle(cs->event);
        client->lpVtbl->Release(client);
        memset(cs, 0, sizeof(*cs));
        return false;
    }
    IAudioCaptureClient *capture = NULL;
    hr = client->lpVtbl->GetService(client, &kIidIAudioCaptureClient, (void **)&capture);
    if (FAILED(hr) || capture == NULL) {
        CloseHandle(cs->event);
        client->lpVtbl->Release(client);
        memset(cs, 0, sizeof(*cs));
        return false;
    }
    hr = client->lpVtbl->Start(client);
    if (FAILED(hr)) {
        capture->lpVtbl->Release(capture);
        CloseHandle(cs->event);
        client->lpVtbl->Release(client);
        memset(cs, 0, sizeof(*cs));
        return false;
    }
    capture_stream_set_format(cs, &fx);
    cs->client = client;
    cs->capture = capture;
    cs->event_mode = true;
    return true;
}

// --- IMMNotificationClient pour le débranchement du micro ---

typedef struct MicNotify {
    IMMNotificationClient iface;
    volatile LONG refs;
    HANDLE event;
} MicNotify;

static HRESULT STDMETHODCALLTYPE mic_notify_QueryInterface(IMMNotificationClient *self, REFIID riid,
                                                           void **ppv) {
    if (ppv == NULL) return E_POINTER;
    if (IsEqualIID(riid, &kIidIUnknown) || IsEqualIID(riid, &kIidIMMNotificationClient)) {
        *ppv = self;
        MicNotify *n = (MicNotify *)self;
        InterlockedIncrement(&n->refs);
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE mic_notify_AddRef(IMMNotificationClient *self) {
    MicNotify *n = (MicNotify *)self;
    return (ULONG)InterlockedIncrement(&n->refs);
}

static ULONG STDMETHODCALLTYPE mic_notify_Release(IMMNotificationClient *self) {
    MicNotify *n = (MicNotify *)self;
    LONG refs = InterlockedDecrement(&n->refs);
    if (refs == 0) {
        if (n->event != NULL) CloseHandle(n->event);
        free(n);
        return 0;
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE mic_notify_OnDeviceStateChanged(IMMNotificationClient *self,
                                                                 LPCWSTR device_id,
                                                                 DWORD new_state) {
    (void)device_id;
    (void)new_state;
    MicNotify *n = (MicNotify *)self;
    if (n->event != NULL) SetEvent(n->event);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mic_notify_OnDeviceAdded(IMMNotificationClient *self,
                                                          LPCWSTR device_id) {
    (void)device_id;
    MicNotify *n = (MicNotify *)self;
    if (n->event != NULL) SetEvent(n->event);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mic_notify_OnDeviceRemoved(IMMNotificationClient *self,
                                                            LPCWSTR device_id) {
    (void)device_id;
    MicNotify *n = (MicNotify *)self;
    if (n->event != NULL) SetEvent(n->event);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mic_notify_OnDefaultDeviceChanged(IMMNotificationClient *self,
                                                                   EDataFlow flow, ERole role,
                                                                   LPCWSTR default_device_id) {
    (void)role;
    (void)default_device_id;
    if (flow == eCapture) {
        MicNotify *n = (MicNotify *)self;
        if (n->event != NULL) SetEvent(n->event);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE mic_notify_OnPropertyValueChanged(IMMNotificationClient *self,
                                                                   LPCWSTR device_id,
                                                                   const PROPERTYKEY key) {
    (void)self;
    (void)device_id;
    (void)key;
    return S_OK;
}

static const IMMNotificationClientVtbl kMicNotifyVtbl = {
    mic_notify_QueryInterface,
    mic_notify_AddRef,
    mic_notify_Release,
    mic_notify_OnDeviceStateChanged,
    mic_notify_OnDeviceAdded,
    mic_notify_OnDeviceRemoved,
    mic_notify_OnDefaultDeviceChanged,
    mic_notify_OnPropertyValueChanged
};

static MicNotify *mic_notify_create(void) {
    MicNotify *n = (MicNotify *)calloc(1, sizeof(MicNotify));
    if (n == NULL) return NULL;
    n->iface.lpVtbl = &kMicNotifyVtbl;
    n->refs = 1;
    n->event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (n->event == NULL) {
        free(n);
        return NULL;
    }
    return n;
}

static void mic_notify_release(MicNotify *n) {
    if (n != NULL) n->iface.lpVtbl->Release(&n->iface);
}

// --- Boucles de capture ---

static bool capture_read_packets(CaptureStream *cs, RingSlot *slots, bool *got_packet,
                                 bool *invalidated) {
    if (got_packet != NULL) *got_packet = false;
    UINT32 packet = 0;
    HRESULT hr = cs->capture->lpVtbl->GetNextPacketSize(cs->capture, &packet);
    if (FAILED(hr)) {
        if (invalidated != NULL) *invalidated = true;
        return false;
    }
    while (packet > 0) {
        BYTE *data = NULL;
        UINT32 frames = 0;
        DWORD flags = 0;
        UINT64 dev_pos = 0;
        UINT64 qpc_pos = 0;
        hr = cs->capture->lpVtbl->GetBuffer(cs->capture, &data, &frames, &flags, &dev_pos,
                                            &qpc_pos);
        (void)dev_pos;
        if (FAILED(hr)) {
            if (invalidated != NULL) *invalidated = true;
            return false;
        }
        if (frames > 0) {
            AudioBlockMeta meta;
            memset(&meta, 0, sizeof(meta));
            meta.frames = frames;
            meta.sample_rate = cs->sample_rate;
            meta.channels = (uint16_t)cs->channels;
            meta.bits = (uint8_t)cs->bits;
            meta.is_float = cs->is_float ? 1u : 0u;
            meta.qpc = capture_time_to_qpc(qpc_pos, (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) == 0,
                                           qpc_now(), frames, cs->sample_rate,
                                           (uint64_t)(g_qpc_freq > 0 ? g_qpc_freq : 10000000));
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == NULL) {
                meta.silent = 1;
                meta.byte_len = 0;
                slots_broadcast(slots, &meta, NULL);
            } else {
                uint64_t blen = (uint64_t)frames * (uint64_t)cs->frame_size;
                if (blen > 0xFFFFFFFFULL) blen = 0xFFFFFFFFULL;
                meta.byte_len = (uint32_t)blen;
                meta.silent = 0;
                slots_broadcast(slots, &meta, data);
            }
            if (got_packet != NULL) *got_packet = true;
        }
        hr = cs->capture->lpVtbl->ReleaseBuffer(cs->capture, frames);
        if (FAILED(hr)) {
            if (invalidated != NULL) *invalidated = true;
            return false;
        }
        hr = cs->capture->lpVtbl->GetNextPacketSize(cs->capture, &packet);
        if (FAILED(hr)) {
            if (invalidated != NULL) *invalidated = true;
            return false;
        }
    }
    return true;
}

static DWORD WINAPI mic_source_thread(LPVOID param) {
    MicSource *src = (MicSource *)param;
    if (src == NULL) return 0;
    bool com_ok = com_init_thread();
    IMMDeviceEnumerator *en = com_ok ? create_enumerator() : NULL;
    MicNotify *notify = mic_notify_create();
    bool notify_registered = false;
    if (en != NULL && notify != NULL) {
        if (SUCCEEDED(en->lpVtbl->RegisterEndpointNotificationCallback(en, &notify->iface))) {
            notify_registered = true;
        }
    }
    while (WaitForSingleObject(src->stop_event, 0) != WAIT_OBJECT_0) {
        bool requested = src->requested_uid != NULL && src->requested_uid[0] != '\0';
        bool fallback = atomic_load_explicit(&src->using_fallback, memory_order_acquire);
        IMMDevice *dev = NULL;
        bool tried_requested = false;
        if (en != NULL && requested && !fallback) {
            tried_requested = true;
            dev = find_capture_by_uid(en, src->requested_uid);
        }
        bool using_default = (dev == NULL);
        if (dev == NULL && en != NULL) dev = default_endpoint(en, eCapture);
        if (dev == NULL) {
            mic_source_notify_unavailable(src);
            if (WaitForSingleObject(src->stop_event, 500u) == WAIT_OBJECT_0) break;
            continue;
        }
        char *dev_id = device_id_utf8(dev);
        CaptureStream cs;
        bool opened = open_device_capture(dev, false, &cs);
        if (!opened && tried_requested && en != NULL) {
            // Le périphérique choisi existe mais ne s'ouvre pas : bascule sur le défaut.
            free(dev_id);
            dev->lpVtbl->Release(dev);
            dev = default_endpoint(en, eCapture);
            using_default = true;
            if (dev != NULL) {
                dev_id = device_id_utf8(dev);
                opened = open_device_capture(dev, false, &cs);
            } else {
                dev_id = NULL;
                opened = false;
            }
        }
        if (!opened) {
            free(dev_id);
            if (dev != NULL) dev->lpVtbl->Release(dev);
            mic_source_notify_unavailable(src);
            if (WaitForSingleObject(src->stop_event, 500u) == WAIT_OBJECT_0) break;
            continue;
        }
        bool fell_back_now = false;
        if (requested && using_default &&
            !atomic_load_explicit(&src->using_fallback, memory_order_acquire)) {
            atomic_store_explicit(&src->using_fallback, true, memory_order_release);
            fell_back_now = true;
            mic_source_notify_fallback(src);
        }
        if (src->started_once && !fell_back_now && src->last_device_id != NULL &&
            dev_id != NULL && strcmp(src->last_device_id, dev_id) != 0) {
            mic_source_notify_device_change(src);
        }
        src->started_once = true;
        free(src->last_device_id);
        src->last_device_id = dev_id;
        dev_id = NULL;
        bool stop = false;
        bool lost = false;
        for (;;) {
            HANDLE waits[3];
            DWORD nwait = 0;
            waits[nwait++] = src->stop_event;
            if (cs.event != NULL) waits[nwait++] = cs.event;
            bool has_notify = notify != NULL && notify->event != NULL;
            DWORD notify_index = (DWORD)-1;
            if (has_notify) {
                notify_index = nwait;
                waits[nwait++] = notify->event;
            }
            DWORD wait_ms = cs.event_mode ? 100u : 20u;
            DWORD wr = WaitForMultipleObjects(nwait, waits, FALSE, wait_ms);
            if (wr == WAIT_OBJECT_0) {
                stop = true;
                break;
            }
            if (has_notify && wr == notify_index) {
                bool relevant = false;
                if (requested && !using_default) {
                    DWORD state = 0;
                    if (FAILED(dev->lpVtbl->GetState(dev, &state)) ||
                        state != DEVICE_STATE_ACTIVE) {
                        relevant = true;
                    }
                } else {
                    IMMDevice *def = en != NULL ? default_endpoint(en, eCapture) : NULL;
                    if (def == NULL) {
                        relevant = true;
                    } else {
                        char *def_id = device_id_utf8(def);
                        if (def_id == NULL || src->last_device_id == NULL ||
                            strcmp(def_id, src->last_device_id) != 0) {
                            relevant = true;
                        }
                        free(def_id);
                        def->lpVtbl->Release(def);
                    }
                }
                if (relevant) {
                    lost = true;
                    break;
                }
            }
            bool invalidated = false;
            bool got = false;
            capture_read_packets(&cs, src->slots, &got, &invalidated);
            if (invalidated) {
                lost = true;
                break;
            }
        }
        capture_stream_close(&cs);
        dev->lpVtbl->Release(dev);
        free(dev_id);
        if (stop) break;
        if (lost) {
            if (WaitForSingleObject(src->stop_event, 200u) == WAIT_OBJECT_0) break;
        } else {
            if (WaitForSingleObject(src->stop_event, 20u) == WAIT_OBJECT_0) break;
        }
    }
    if (notify_registered && en != NULL && notify != NULL) {
        en->lpVtbl->UnregisterEndpointNotificationCallback(en, &notify->iface);
    }
    if (notify != NULL) mic_notify_release(notify);
    if (en != NULL) en->lpVtbl->Release(en);
    com_uninit_thread(com_ok);
    return 0;
}

typedef struct SystemSynth {
    uint64_t last_end_qpc;
    uint64_t synthetic_ns;
} SystemSynth;

static void system_synthesize_silence(SystemSource *src, CaptureStream *cs, SystemSynth *syn) {
    const uint64_t kMaxSyntheticNs = 30ULL * 1000000000ULL;
    uint64_t now = qpc_now();
    if (now <= syn->last_end_qpc) return;
    if (syn->synthetic_ns >= kMaxSyntheticNs) return;
    uint64_t elapsed_ns = qpc_delta_to_ns(now - syn->last_end_qpc);
    uint64_t budget_ns = kMaxSyntheticNs - syn->synthetic_ns;
    uint64_t push_ns = elapsed_ns < budget_ns ? elapsed_ns : budget_ns;
    uint32_t rate = cs->sample_rate > 0 ? cs->sample_rate : 48000u;
    uint64_t frames_total = ns_to_frames(push_ns, rate);
    if (frames_total == 0) return;
    uint64_t base_qpc = syn->last_end_qpc;
    uint64_t pushed = 0;
    while (pushed < frames_total) {
        uint64_t chunk = frames_total - pushed;
        if (chunk > 1920u) chunk = 1920u;
        AudioBlockMeta meta;
        memset(&meta, 0, sizeof(meta));
        meta.frames = (uint32_t)chunk;
        meta.sample_rate = rate;
        meta.channels = (uint16_t)(cs->channels > 0 ? cs->channels : 1u);
        meta.bits = (uint8_t)(cs->bits > 0 ? cs->bits : 16u);
        meta.is_float = cs->is_float ? 1u : 0u;
        meta.silent = 1;
        meta.byte_len = 0;
        meta.qpc = base_qpc + ns_to_qpc_delta(frames_to_ns(pushed, rate));
        slots_broadcast(src->slots, &meta, NULL);
        pushed += chunk;
    }
    uint64_t pushed_ns = frames_to_ns(frames_total, rate);
    syn->last_end_qpc = base_qpc + ns_to_qpc_delta(pushed_ns);
    syn->synthetic_ns += pushed_ns;
}

static DWORD WINAPI system_source_thread(LPVOID param) {
    SystemSource *src = (SystemSource *)param;
    if (src == NULL) return 0;
    bool com_ok = com_init_thread();
    while (WaitForSingleObject(src->stop_event, 0) != WAIT_OBJECT_0) {
        CaptureStream cs;
        bool opened = false;
        if (process_loopback_available()) {
            opened = open_process_loopback_capture(&cs);
        }
        if (!opened) {
            IMMDeviceEnumerator *en = create_enumerator();
            if (en != NULL) {
                IMMDevice *dev = default_endpoint(en, eRender);
                if (dev != NULL) {
                    opened = open_device_capture(dev, true, &cs);
                    dev->lpVtbl->Release(dev);
                }
                en->lpVtbl->Release(en);
            }
        }
        if (!opened) {
            system_source_notify_unavailable(src);
            if (WaitForSingleObject(src->stop_event, 500u) == WAIT_OBJECT_0) break;
            continue;
        }
        if (src->started_once) system_source_notify_device_change(src);
        src->started_once = true;
        SystemSynth syn;
        syn.last_end_qpc = qpc_now();
        syn.synthetic_ns = 0;
        bool stop = false;
        for (;;) {
            HANDLE waits[2];
            DWORD nwait = 0;
            waits[nwait++] = src->stop_event;
            if (cs.event != NULL) waits[nwait++] = cs.event;
            DWORD wr = WaitForMultipleObjects(nwait, waits, FALSE, 20u);
            if (wr == WAIT_OBJECT_0) {
                stop = true;
                break;
            }
            bool got = false;
            bool invalidated = false;
            capture_read_packets(&cs, src->slots, &got, &invalidated);
            // Un paquet réel (même silencieux) rétablit le compte de silence synthétique.
            if (got) {
                syn.synthetic_ns = 0;
                uint32_t rate = cs.sample_rate > 0 ? cs.sample_rate : 48000u;
                uint64_t now = qpc_now();
                if (now > syn.last_end_qpc) syn.last_end_qpc = now;
                (void)rate;
            } else if (!invalidated) {
                system_synthesize_silence(src, &cs, &syn);
            }
            if (invalidated) break;
        }
        capture_stream_close(&cs);
        if (stop) break;
        if (WaitForSingleObject(src->stop_event, 200u) == WAIT_OBJECT_0) break;
    }
    com_uninit_thread(com_ok);
    return 0;
}

// --- Gestion des sources et du moteur ---

static void mic_source_free(MicSource *src) {
    if (src == NULL) return;
    if (src->stop_event != NULL) CloseHandle(src->stop_event);
    if (src->thread != NULL) CloseHandle(src->thread);
    DeleteCriticalSection(&src->subs_lock);
    free(src->requested_uid);
    free(src->last_device_id);
    free(src);
}

static void system_source_free(SystemSource *src) {
    if (src == NULL) return;
    if (src->stop_event != NULL) CloseHandle(src->stop_event);
    if (src->thread != NULL) CloseHandle(src->thread);
    DeleteCriticalSection(&src->subs_lock);
    free(src);
}

static void stop_mic_source(MicSource *src) {
    if (src == NULL) return;
    SetEvent(src->stop_event);
    if (src->thread != NULL) WaitForSingleObject(src->thread, INFINITE);
    mic_source_free(src);
}

static void stop_system_source(SystemSource *src) {
    if (src == NULL) return;
    SetEvent(src->stop_event);
    if (src->thread != NULL) WaitForSingleObject(src->thread, INFINITE);
    system_source_free(src);
}

static MicSource *mic_source_create(char *requested_uid) {
    MicSource *src = (MicSource *)calloc(1, sizeof(MicSource));
    if (src == NULL) return NULL;
    for (int i = 0; i < PLUME_MAX_SUBSCRIBERS; i++) {
        atomic_init(&src->slots[i].ring, NULL);
        atomic_init(&src->slots[i].active, false);
        atomic_init(&src->slots[i].users, 0);
    }
    InitializeCriticalSection(&src->subs_lock);
    atomic_init(&src->using_fallback, false);
    src->requested_uid = requested_uid;
    src->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (src->stop_event == NULL) {
        DeleteCriticalSection(&src->subs_lock);
        free(src);
        return NULL;
    }
    src->thread = CreateThread(NULL, 0, mic_source_thread, src, 0, NULL);
    if (src->thread == NULL) {
        CloseHandle(src->stop_event);
        DeleteCriticalSection(&src->subs_lock);
        free(src);
        return NULL;
    }
    return src;
}

static SystemSource *system_source_create(void) {
    SystemSource *src = (SystemSource *)calloc(1, sizeof(SystemSource));
    if (src == NULL) return NULL;
    for (int i = 0; i < PLUME_MAX_SUBSCRIBERS; i++) {
        atomic_init(&src->slots[i].ring, NULL);
        atomic_init(&src->slots[i].active, false);
        atomic_init(&src->slots[i].users, 0);
    }
    InitializeCriticalSection(&src->subs_lock);
    src->stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (src->stop_event == NULL) {
        DeleteCriticalSection(&src->subs_lock);
        free(src);
        return NULL;
    }
    src->thread = CreateThread(NULL, 0, system_source_thread, src, 0, NULL);
    if (src->thread == NULL) {
        CloseHandle(src->stop_event);
        DeleteCriticalSection(&src->subs_lock);
        free(src);
        return NULL;
    }
    return src;
}

static void mic_source_add_subscriber(MicSource *src, AudioSession *s) {
    EnterCriticalSection(&src->subs_lock);
    if (src->nsubs < PLUME_MAX_SUBSCRIBERS) src->subs[src->nsubs++] = s;
    LeaveCriticalSection(&src->subs_lock);
}

static void mic_source_remove_subscriber(MicSource *src, AudioSession *s) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        if (src->subs[i] == s) {
            src->subs[i] = src->subs[src->nsubs - 1];
            src->nsubs--;
            break;
        }
    }
    LeaveCriticalSection(&src->subs_lock);
}

static void system_source_add_subscriber(SystemSource *src, AudioSession *s) {
    EnterCriticalSection(&src->subs_lock);
    if (src->nsubs < PLUME_MAX_SUBSCRIBERS) src->subs[src->nsubs++] = s;
    LeaveCriticalSection(&src->subs_lock);
}

static void system_source_remove_subscriber(SystemSource *src, AudioSession *s) {
    EnterCriticalSection(&src->subs_lock);
    for (size_t i = 0; i < src->nsubs; i++) {
        if (src->subs[i] == s) {
            src->subs[i] = src->subs[src->nsubs - 1];
            src->nsubs--;
            break;
        }
    }
    LeaveCriticalSection(&src->subs_lock);
}

// Appelé avec g_engine.lock tenu : abonne la session à une source micro partagée par UID.
static void session_acquire_mic_locked(AudioSession *s) {
    if (!s->mic_enabled) return;
    const char *key = s->mic_uid != NULL ? s->mic_uid : "";
    MicSource *src = NULL;
    for (MicSource *it = g_engine.mic_sources; it != NULL; it = it->next) {
        const char *it_key = it->requested_uid != NULL ? it->requested_uid : "";
        if (strcmp(it_key, key) == 0) {
            src = it;
            break;
        }
    }
    bool created = false;
    if (src == NULL) {
        char *dup_key = dup_str(key);
        if (dup_key == NULL) {
            session_add_warning_once(s, "mic_unavailable", kMsgMicUnavailable, kWarnMicUnavailable);
            return;
        }
        src = mic_source_create(dup_key);
        if (src == NULL) {
            free(dup_key);
            session_add_warning_once(s, "mic_unavailable", kMsgMicUnavailable, kWarnMicUnavailable);
            return;
        }
        src->next = g_engine.mic_sources;
        g_engine.mic_sources = src;
        created = true;
    }
    if (!slots_subscribe(src->slots, &s->mic_ring)) {
        if (created) {
            g_engine.mic_sources = src->next;
            stop_mic_source(src);
        }
        session_add_warning_once(s, "mic_unavailable", kMsgMicUnavailable, kWarnMicUnavailable);
        return;
    }
    mic_source_add_subscriber(src, s);
    s->mic_source = src;
    if (key[0] != '\0' && atomic_load_explicit(&src->using_fallback, memory_order_acquire)) {
        session_note_mic_fallback(s);
    }
}

static void session_acquire_system_locked(AudioSession *s) {
    if (!s->system_enabled) return;
    SystemSource *src = g_engine.system_source;
    bool created = false;
    if (src == NULL) {
        src = system_source_create();
        if (src == NULL) {
            session_add_warning_once(s, "system_unavailable", kMsgSystemUnavailable,
                                     kWarnSystemUnavailable);
            return;
        }
        g_engine.system_source = src;
        created = true;
    }
    if (!slots_subscribe(src->slots, &s->sys_ring)) {
        if (created) {
            g_engine.system_source = NULL;
            stop_system_source(src);
        }
        session_add_warning_once(s, "system_unavailable", kMsgSystemUnavailable,
                                 kWarnSystemUnavailable);
        return;
    }
    system_source_add_subscriber(src, s);
    s->system_source = src;
}

static void session_unsubscribe_locked(AudioSession *s) {
    if (s->mic_source != NULL) {
        MicSource *src = s->mic_source;
        mic_source_remove_subscriber(src, s);
        slots_unsubscribe(src->slots, &s->mic_ring);
        s->mic_source = NULL;
        if (src->nsubs == 0) {
            MicSource **pp = &g_engine.mic_sources;
            while (*pp != NULL) {
                if (*pp == src) {
                    *pp = src->next;
                    break;
                }
                pp = &(*pp)->next;
            }
            stop_mic_source(src);
        }
    }
    if (s->system_source != NULL) {
        SystemSource *src = s->system_source;
        system_source_remove_subscriber(src, s);
        slots_unsubscribe(src->slots, &s->sys_ring);
        s->system_source = NULL;
        if (src->nsubs == 0) {
            g_engine.system_source = NULL;
            stop_system_source(src);
        }
    }
}

static void session_free(AudioSession *s) {
    if (s == NULL) return;
    if (s->mic_track.file != INVALID_HANDLE_VALUE && s->mic_track.file != NULL) {
        CloseHandle(s->mic_track.file);
    }
    if (s->sys_track.file != INVALID_HANDLE_VALUE && s->sys_track.file != NULL) {
        CloseHandle(s->sys_track.file);
    }
    if (s->writer_thread != NULL) CloseHandle(s->writer_thread);
    if (s->done_event != NULL) CloseHandle(s->done_event);
    ring_free(&s->mic_ring);
    ring_free(&s->sys_ring);
    for (size_t i = 0; i < s->warnings_len; i++) {
        free(s->warnings[i].kind);
        free(s->warnings[i].message);
    }
    free(s->gaps);
    free(s->warnings);
    free(s->session_id);
    free(s->dir_path);
    free(s->mic_path);
    free(s->sys_path);
    free(s->manifest_path);
    free(s->manifest_tmp_path);
    free(s->mic_uid);
    free(s->reason);
    free(s->io_error_message);
    free(s->pending_reason);
    DeleteCriticalSection(&s->meta_lock);
    free(s);
}

static void archive_remove_id_locked(const char *session_id) {
    AudioSession **pp = &g_engine.archive_head;
    AudioSession *prev = NULL;
    while (*pp != NULL) {
        AudioSession *cur = *pp;
        if (strcmp(cur->session_id, session_id) == 0) {
            *pp = cur->arch_next;
            if (g_engine.archive_tail == cur) g_engine.archive_tail = prev;
            g_engine.archive_count--;
            session_free(cur);
            return;
        }
        prev = cur;
        pp = &cur->arch_next;
    }
}

static void archive_append_locked(AudioSession *s) {
    archive_remove_id_locked(s->session_id);
    s->arch_next = NULL;
    if (g_engine.archive_tail != NULL) g_engine.archive_tail->arch_next = s;
    else g_engine.archive_head = s;
    g_engine.archive_tail = s;
    g_engine.archive_count++;
    while (g_engine.archive_count > PLUME_MAX_SESSIONS_ARCHIVE) {
        AudioSession *old = g_engine.archive_head;
        if (old == NULL) break;
        g_engine.archive_head = old->arch_next;
        if (g_engine.archive_head == NULL) g_engine.archive_tail = NULL;
        g_engine.archive_count--;
        session_free(old);
    }
}

static AudioSession *find_archived_locked(const char *session_id) {
    for (AudioSession *it = g_engine.archive_head; it != NULL; it = it->arch_next) {
        if (strcmp(it->session_id, session_id) == 0) return it;
    }
    return NULL;
}

static void sessions_remove_locked(AudioSession *s) {
    AudioSession **pp = &g_engine.sessions;
    while (*pp != NULL) {
        if (*pp == s) {
            *pp = s->next;
            s->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void session_finalize_locked(AudioSession *s, const char *state, const char *reason,
                                    bool emit_interrupted) {
    EnterCriticalSection(&s->meta_lock);
    snprintf(s->pending_state, sizeof(s->pending_state), "%s", state != NULL ? state : "stopped");
    replace_str(&s->pending_reason, reason != NULL ? reason : "");
    LeaveCriticalSection(&s->meta_lock);
    atomic_store_explicit(&s->stop_time_qpc, qpc_now(), memory_order_release);
    ring_close(&s->mic_ring);
    ring_close(&s->sys_ring);
    atomic_store_explicit(&s->stop_requested, true, memory_order_release);
    session_unsubscribe_locked(s);
    if (s->done_event != NULL) WaitForSingleObject(s->done_event, INFINITE);
    if (s->writer_thread != NULL) WaitForSingleObject(s->writer_thread, INFINITE);
    sessions_remove_locked(s);
    if (s->writer_thread != NULL) {
        CloseHandle(s->writer_thread);
        s->writer_thread = NULL;
    }
    if (s->done_event != NULL) {
        CloseHandle(s->done_event);
        s->done_event = NULL;
    }
    ring_free(&s->mic_ring);
    ring_free(&s->sys_ring);
    s->rings_initialized = false;
    if (emit_interrupted) {
        Buf f;
        buf_init(&f);
        buf_json_kv_str(&f, "session_id", s->session_id != NULL ? s->session_id : "");
        buf_json_kv_str(&f, "reason", reason != NULL ? reason : "");
        buf_json_kv_u64(&f, "elapsed_ms", s->elapsed_ms);
        buf_json_kv_u64(&f, "mic_bytes", s->mic_bytes);
        buf_json_kv_u64(&f, "system_bytes", s->sys_bytes);
        emit_event("record_interrupted", f.data != NULL ? f.data : "");
        buf_free(&f);
    }
    archive_append_locked(s);
}

static int session_ptr_cmp(const void *a, const void *b) {
    const AudioSession *sa = *(const AudioSession *const *)a;
    const AudioSession *sb = *(const AudioSession *const *)b;
    if (sa->started_at < sb->started_at) return -1;
    if (sa->started_at > sb->started_at) return 1;
    return strcmp(sa->session_id != NULL ? sa->session_id : "",
                  sb->session_id != NULL ? sb->session_id : "");
}

static AudioSession **active_sessions_sorted_locked(size_t *out_count) {
    size_t n = 0;
    for (AudioSession *it = g_engine.sessions; it != NULL; it = it->next) n++;
    *out_count = n;
    if (n == 0) return NULL;
    AudioSession **arr = (AudioSession **)malloc(n * sizeof(AudioSession *));
    if (arr == NULL) {
        *out_count = 0;
        return NULL;
    }
    size_t i = 0;
    for (AudioSession *it = g_engine.sessions; it != NULL; it = it->next) arr[i++] = it;
    qsort(arr, n, sizeof(AudioSession *), session_ptr_cmp);
    return arr;
}

static void interrupt_all_sessions_locked(const char *reason, bool emit_interrupted) {
    size_t n = 0;
    AudioSession **active = active_sessions_sorted_locked(&n);
    for (size_t i = 0; i < n; i++) {
        AudioSession *s = active[i];
        bool still_active = false;
        for (AudioSession *it = g_engine.sessions; it != NULL; it = it->next) {
            if (it == s) {
                still_active = true;
                break;
            }
        }
        if (still_active) {
            session_finalize_locked(s, "interrupted", reason, emit_interrupted);
        }
    }
    free(active);
}

// --- Veille et cycle de vie du moteur ---

static ULONG CALLBACK plume_power_callback(PVOID context, ULONG type, PVOID setting) {
    (void)context;
    (void)setting;
    if (type == PBT_APMSUSPEND && g_engine.suspend_event != NULL) {
        SetEvent(g_engine.suspend_event);
    }
    return ERROR_SUCCESS;
}

static DWORD WINAPI engine_control_thread(LPVOID param) {
    (void)param;
    for (;;) {
        HANDLE waits[2];
        waits[0] = g_engine.shutdown_event;
        waits[1] = g_engine.suspend_event;
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0) break;
        if (w == WAIT_OBJECT_0 + 1) {
            EnterCriticalSection(&g_engine.lock);
            interrupt_all_sessions_locked("sleep", true);
            LeaveCriticalSection(&g_engine.lock);
        }
    }
    return 0;
}

static void engine_ensure_init(void) {
    if (g_engine.initialized) return;
    LARGE_INTEGER freq;
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        g_qpc_freq = freq.QuadPart;
    } else {
        g_qpc_freq = 10000000;
    }
    InitializeCriticalSection(&g_engine.lock);
    g_engine.lock_init = true;
    g_engine.shutdown_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_engine.suspend_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_engine.control_thread = CreateThread(NULL, 0, engine_control_thread, NULL, 0, NULL);
    memset(&g_engine.power_params, 0, sizeof(g_engine.power_params));
    g_engine.power_params.Callback = plume_power_callback;
    g_engine.power_params.Context = NULL;
    DWORD perr = PowerRegisterSuspendResumeNotification(
        DEVICE_NOTIFY_CALLBACK, (HANDLE)&g_engine.power_params, &g_engine.power_handle);
    g_engine.power_registered = (perr == ERROR_SUCCESS && g_engine.power_handle != NULL);
    g_engine.initialized = true;
}

static char *generate_session_id(void) {
    char hex[33];
    random_hex(hex, 16u);
    Buf b;
    buf_init(&b);
    buf_append_str(&b, "s");
    buf_append(&b, hex, 8u);
    buf_append_ch(&b, '-');
    buf_append(&b, hex + 8, 4u);
    buf_append_ch(&b, '-');
    buf_append(&b, hex + 12, 4u);
    buf_append_ch(&b, '-');
    buf_append(&b, hex + 16, 4u);
    buf_append_ch(&b, '-');
    buf_append(&b, hex + 20, 12u);
    if (b.data == NULL) return dup_str("s00000000-0000-0000-0000-000000000000");
    return b.data;
}

static void rec_create_dir_recursive(const wchar_t *path) {
    if (path == NULL || path[0] == L'\0') return;
    size_t len = wcslen(path);
    wchar_t *tmp = (wchar_t *)calloc(len + 1u, sizeof(wchar_t));
    if (tmp == NULL) return;
    wcscpy(tmp, path);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/') {
            wchar_t saved = tmp[i];
            tmp[i] = L'\0';
            if (tmp[0] != L'\0') CreateDirectoryW(tmp, NULL);
            tmp[i] = saved;
        }
    }
    CreateDirectoryW(tmp, NULL);
    free(tmp);
}

static bool session_init_rings(AudioSession *s) {
    if (!ring_init(&s->mic_ring, PLUME_RING_CAPACITY, PLUME_META_CAPACITY)) return false;
    if (!ring_init(&s->sys_ring, PLUME_RING_CAPACITY, PLUME_META_CAPACITY)) {
        ring_free(&s->mic_ring);
        return false;
    }
    s->rings_initialized = true;
    return true;
}

static void respond_stop_fields(const JVal *req, const char *session_id, const AudioSession *s,
                                bool already_stopped) {
    bool interrupted = s != NULL && strcmp(s->state, "interrupted") == 0;
    Buf f;
    buf_init(&f);
    buf_json_kv_str(&f, "session_id", session_id != NULL ? session_id : "");
    buf_json_kv_u64(&f, "elapsed_ms", s != NULL ? s->elapsed_ms : 0);
    buf_json_kv_u64(&f, "duration_ms", s != NULL ? s->duration_ms : 0);
    buf_json_kv_u64(&f, "mic_bytes", s != NULL ? s->mic_bytes : 0);
    buf_json_kv_u64(&f, "system_bytes", s != NULL ? s->sys_bytes : 0);
    buf_json_kv_bool(&f, "interrupted", interrupted);
    buf_json_kv_str(&f, "reason", interrupted && s != NULL && s->reason != NULL ? s->reason : "");
    if (already_stopped) buf_json_kv_bool(&f, "already_stopped", true);
    respond_ok(req, f.data != NULL ? f.data : "");
    buf_free(&f);
}

static const char *session_failure_message(const AudioSession *s) {
    if (s == NULL) return kMsgWriteAudio;
    if (s->io_error_message != NULL && s->io_error_message[0] != '\0') return s->io_error_message;
    if (s->reason != NULL && s->reason[0] != '\0') return s->reason;
    return kMsgWriteAudio;
}

void audio_record_start_handle(const JVal *req) {
    engine_ensure_init();
    const char *session_dir = json_obj_str(req, "session_dir");
    if (session_dir == NULL || session_dir[0] == '\0') {
        respond_error(req, "bad_request", "session_dir requis");
        return;
    }
    const char *req_sid = json_obj_str(req, "session_id");
    char *session_id = NULL;
    if (req_sid != NULL && req_sid[0] != '\0') session_id = dup_str(req_sid);
    else session_id = generate_session_id();
    if (session_id == NULL) {
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    wchar_t *wdir = utf8_to_wide(session_dir);
    if (wdir == NULL) {
        free(session_id);
        respond_error(req, "io", "Impossible d'ouvrir les fichiers de session");
        return;
    }
    EnterCriticalSection(&g_engine.lock);
    for (AudioSession *it = g_engine.sessions; it != NULL; it = it->next) {
        if (strcmp(it->session_id, session_id) == 0) {
            LeaveCriticalSection(&g_engine.lock);
            free(session_id);
            free(wdir);
            respond_error(req, "session_exists", "Cette session existe déjà");
            return;
        }
    }
    wchar_t *mic_path = wide_join(wdir, L"mic.pcm");
    wchar_t *sys_path = wide_join(wdir, L"system.pcm");
    wchar_t *manifest_path = wide_join(wdir, L"session.json");
    wchar_t *manifest_tmp_path = wide_concat(manifest_path, L".tmp");
    rec_create_dir_recursive(wdir);
    HANDLE mf = mic_path != NULL
                    ? CreateFileW(mic_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL)
                    : INVALID_HANDLE_VALUE;
    HANDLE sf = sys_path != NULL
                    ? CreateFileW(sys_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL)
                    : INVALID_HANDLE_VALUE;
    if (mf == INVALID_HANDLE_VALUE || sf == INVALID_HANDLE_VALUE || manifest_path == NULL ||
        manifest_tmp_path == NULL) {
        if (mf != INVALID_HANDLE_VALUE) CloseHandle(mf);
        if (sf != INVALID_HANDLE_VALUE) CloseHandle(sf);
        LeaveCriticalSection(&g_engine.lock);
        free(mic_path);
        free(sys_path);
        free(manifest_path);
        free(manifest_tmp_path);
        free(wdir);
        free(session_id);
        respond_error(req, "io", "Impossible d'ouvrir les fichiers de session");
        return;
    }
    AudioSession *s = (AudioSession *)calloc(1, sizeof(AudioSession));
    if (s == NULL) {
        CloseHandle(mf);
        CloseHandle(sf);
        LeaveCriticalSection(&g_engine.lock);
        free(mic_path);
        free(sys_path);
        free(manifest_path);
        free(manifest_tmp_path);
        free(wdir);
        free(session_id);
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    InitializeCriticalSection(&s->meta_lock);
    s->session_id = session_id;
    s->dir_path = wdir;
    s->mic_path = mic_path;
    s->sys_path = sys_path;
    s->manifest_path = manifest_path;
    s->manifest_tmp_path = manifest_tmp_path;
    s->mic_enabled = json_obj_bool(req, "mic_enabled", false);
    s->system_enabled = json_obj_bool(req, "system_enabled", false);
    const char *mic_uid = json_obj_str(req, "mic_uid");
    s->mic_uid = dup_str(mic_uid != NULL ? mic_uid : "");
    s->origin_qpc = qpc_now();
    s->started_at = (uint64_t)time(NULL);
    snprintf(s->state, sizeof(s->state), "%s", "recording");
    s->reason = dup_str("");
    s->pending_reason = dup_str("");
    snprintf(s->pending_state, sizeof(s->pending_state), "%s", "stopped");
    s->mic_track.file = mf;
    s->sys_track.file = sf;
    s->mic_track.enabled = s->mic_enabled;
    s->sys_track.enabled = s->system_enabled;
    atomic_init(&s->stop_requested, false);
    atomic_init(&s->stop_time_qpc, 0);
    if (!session_init_rings(s)) {
        s->rings_initialized = false;
        session_free(s);
        LeaveCriticalSection(&g_engine.lock);
        respond_error(req, "io", "Impossible d'initialiser les tampons audio");
        return;
    }
    if (!session_write_manifest_locked(s)) {
        session_free(s);
        LeaveCriticalSection(&g_engine.lock);
        respond_error(req, "io", "Impossible d'écrire le manifeste de session");
        return;
    }
    s->done_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (s->done_event == NULL) {
        session_free(s);
        LeaveCriticalSection(&g_engine.lock);
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    s->next = g_engine.sessions;
    g_engine.sessions = s;
    s->writer_thread = CreateThread(NULL, 0, session_writer_thread, s, 0, NULL);
    if (s->writer_thread == NULL) {
        sessions_remove_locked(s);
        session_free(s);
        LeaveCriticalSection(&g_engine.lock);
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    archive_remove_id_locked(s->session_id);
    session_acquire_mic_locked(s);
    session_acquire_system_locked(s);
    Buf fields;
    buf_init(&fields);
    buf_json_kv_str(&fields, "session_id", s->session_id);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
    LeaveCriticalSection(&g_engine.lock);
}

static void stop_one_active_locked(const JVal *req, AudioSession *s) {
    session_finalize_locked(s, "stopped", "", false);
    if (strcmp(s->state, "failed") == 0) {
        respond_error(req, "io", session_failure_message(s));
    } else {
        respond_stop_fields(req, s->session_id, s, false);
    }
}

void audio_record_stop_handle(const JVal *req) {
    engine_ensure_init();
    const char *sid = json_obj_str(req, "session_id");
    EnterCriticalSection(&g_engine.lock);
    if (sid != NULL && sid[0] != '\0') {
        AudioSession *s = NULL;
        for (AudioSession *it = g_engine.sessions; it != NULL; it = it->next) {
            if (strcmp(it->session_id, sid) == 0) {
                s = it;
                break;
            }
        }
        if (s != NULL) {
            stop_one_active_locked(req, s);
            LeaveCriticalSection(&g_engine.lock);
            return;
        }
        AudioSession *archived = find_archived_locked(sid);
        if (archived != NULL) {
            if (strcmp(archived->state, "failed") == 0) {
                char *msg = dup_str(session_failure_message(archived));
                LeaveCriticalSection(&g_engine.lock);
                respond_error(req, "io", msg != NULL ? msg : kMsgWriteAudio);
                free(msg);
            } else {
                respond_stop_fields(req, archived->session_id, archived, true);
                LeaveCriticalSection(&g_engine.lock);
            }
            return;
        }
        LeaveCriticalSection(&g_engine.lock);
        respond_stop_fields(req, sid, NULL, true);
        return;
    }
    size_t n = 0;
    AudioSession **active = active_sessions_sorted_locked(&n);
    if (n == 0) {
        free(active);
        LeaveCriticalSection(&g_engine.lock);
        respond_stop_fields(req, "", NULL, true);
        return;
    }
    AudioSession *last = NULL;
    char *failure = NULL;
    for (size_t i = 0; i < n; i++) {
        AudioSession *s = active[i];
        session_finalize_locked(s, "stopped", "", false);
        last = s;
        if (failure == NULL && strcmp(s->state, "failed") == 0) {
            failure = dup_str(session_failure_message(s));
        }
    }
    free(active);
    if (failure != NULL) {
        LeaveCriticalSection(&g_engine.lock);
        respond_error(req, "io", failure);
        free(failure);
        return;
    }
    respond_stop_fields(req, last != NULL ? last->session_id : "", last, false);
    LeaveCriticalSection(&g_engine.lock);
}

// Libère les sessions actives à la fermeture de stdin et arrête le moteur.
void audio_engine_shutdown(const char *reason) {
    if (!g_engine.initialized) return;
    EnterCriticalSection(&g_engine.lock);
    interrupt_all_sessions_locked(reason != NULL ? reason : "exit", true);
    LeaveCriticalSection(&g_engine.lock);
    if (g_engine.shutdown_event != NULL) SetEvent(g_engine.shutdown_event);
    if (g_engine.control_thread != NULL) {
        WaitForSingleObject(g_engine.control_thread, 5000);
        CloseHandle(g_engine.control_thread);
        g_engine.control_thread = NULL;
    }
    if (g_engine.power_registered) {
        PowerUnregisterSuspendResumeNotification(g_engine.power_handle);
        g_engine.power_registered = false;
        g_engine.power_handle = NULL;
    }
    if (g_engine.suspend_event != NULL) {
        CloseHandle(g_engine.suspend_event);
        g_engine.suspend_event = NULL;
    }
    if (g_engine.shutdown_event != NULL) {
        CloseHandle(g_engine.shutdown_event);
        g_engine.shutdown_event = NULL;
    }
    if (g_engine.lock_init) {
        EnterCriticalSection(&g_engine.lock);
        AudioSession *it = g_engine.archive_head;
        g_engine.archive_head = NULL;
        g_engine.archive_tail = NULL;
        g_engine.archive_count = 0;
        LeaveCriticalSection(&g_engine.lock);
        while (it != NULL) {
            AudioSession *next = it->arch_next;
            session_free(it);
            it = next;
        }
        DeleteCriticalSection(&g_engine.lock);
        g_engine.lock_init = false;
    }
    g_engine.initialized = false;
}

// --- Détection des applications qui utilisent l'audio ---

typedef struct AppEntry {
    char *bundle_id;
    char *name;
    uint32_t pid;
} AppEntry;

static int app_entry_cmp(const void *a, const void *b) {
    const AppEntry *aa = (const AppEntry *)a;
    const AppEntry *bb = (const AppEntry *)b;
    int r = _stricmp(aa->bundle_id != NULL ? aa->bundle_id : "",
                     bb->bundle_id != NULL ? bb->bundle_id : "");
    if (r != 0) return r;
    if (aa->pid < bb->pid) return -1;
    if (aa->pid > bb->pid) return 1;
    return 0;
}

static size_t plume_tree_pids(DWORD *pids, size_t max) {
    size_t count = 0;
    DWORD cur = GetCurrentProcessId();
    pids[count++] = cur;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return count;
    for (int gen = 0; gen < 8 && count < max; gen++) {
        PROCESSENTRY32W pe;
        memset(&pe, 0, sizeof(pe));
        pe.dwSize = sizeof(pe);
        DWORD parent = 0;
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == cur) {
                    parent = pe.th32ParentProcessID;
                    break;
                }
            } while (Process32NextW(snap, &pe));
        }
        if (parent == 0 || parent == cur) break;
        bool seen = false;
        for (size_t i = 0; i < count; i++) {
            if (pids[i] == parent) {
                seen = true;
                break;
            }
        }
        if (seen) break;
        pids[count++] = parent;
        cur = parent;
    }
    CloseHandle(snap);
    return count;
}

static bool pid_in_tree(DWORD pid, const DWORD *tree, size_t tree_len) {
    for (size_t i = 0; i < tree_len; i++) {
        if (tree[i] == pid) return true;
    }
    return false;
}

static void collect_sessions_on_endpoint(IMMDevice *dev, AppEntry **items, size_t *len,
                                         size_t *cap) {
    if (dev == NULL) return;
    DWORD tree[9];
    size_t tree_len = plume_tree_pids(tree, sizeof(tree) / sizeof(tree[0]));
    IAudioSessionManager2 *mgr = NULL;
    if (dev->lpVtbl->Activate(dev, &kIidIAudioSessionManager2, CLSCTX_ALL, NULL,
                              (void **)&mgr) != S_OK || mgr == NULL) {
        return;
    }
    IAudioSessionEnumerator *sessions = NULL;
    if (mgr->lpVtbl->GetSessionEnumerator(mgr, &sessions) != S_OK || sessions == NULL) {
        mgr->lpVtbl->Release(mgr);
        return;
    }
    int count = 0;
    if (sessions->lpVtbl->GetCount(sessions, &count) == S_OK) {
        for (int i = 0; i < count; i++) {
            IAudioSessionControl *ctrl = NULL;
            if (sessions->lpVtbl->GetSession(sessions, i, &ctrl) != S_OK || ctrl == NULL) {
                continue;
            }
            IAudioSessionControl2 *ctrl2 = NULL;
            if (ctrl->lpVtbl->QueryInterface(ctrl, &kIidIAudioSessionControl2,
                                              (void **)&ctrl2) == S_OK &&
                ctrl2 != NULL) {
                AudioSessionState state = AudioSessionStateInactive;
                DWORD pid = 0;
                if (ctrl2->lpVtbl->GetState(ctrl2, &state) == S_OK &&
                    state == AudioSessionStateActive &&
                    ctrl2->lpVtbl->IsSystemSoundsSession(ctrl2) != S_OK &&
                    ctrl2->lpVtbl->GetProcessId(ctrl2, &pid) == S_OK && pid != 0 &&
                    !pid_in_tree(pid, tree, tree_len)) {
                    bool exists = false;
                    for (size_t k = 0; k < *len; k++) {
                        if ((*items)[k].pid == pid) {
                            exists = true;
                            break;
                        }
                    }
                    if (!exists) {
                        char *bundle = NULL;
                        char *name = NULL;
                        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                        if (proc != NULL) {
                            wchar_t path[MAX_PATH * 4];
                            DWORD sz = (DWORD)(sizeof(path) / sizeof(path[0]));
                            if (QueryFullProcessImageNameW(proc, 0, path, &sz)) {
                                const wchar_t *base = wcsrchr(path, L'\\');
                                base = base != NULL ? base + 1 : path;
                                wchar_t lower[MAX_PATH * 2];
                                wcscpy_s(lower, sizeof(lower) / sizeof(lower[0]), base);
                                CharLowerBuffW(lower, (DWORD)wcslen(lower));
                                bundle = wide_to_utf8(lower);
                                wchar_t stem[MAX_PATH * 2];
                                wcscpy_s(stem, sizeof(stem) / sizeof(stem[0]), base);
                                wchar_t *dot = wcsrchr(stem, L'.');
                                if (dot != NULL && dot != stem) *dot = L'\0';
                                name = wide_to_utf8(stem);
                            }
                            CloseHandle(proc);
                        }
                        if (bundle == NULL) bundle = str_dup_plume("");
                        if (name == NULL || name[0] == '\0') {
                            free(name);
                            char pbuf[64];
                            snprintf(pbuf, sizeof(pbuf), "pid %lu", (unsigned long)pid);
                            name = str_dup_plume(pbuf);
                        }
                        if (*len == *cap) {
                            size_t ncap = *cap == 0 ? 8u : *cap * 2u;
                            AppEntry *ni = (AppEntry *)realloc(*items, ncap * sizeof(AppEntry));
                            if (ni != NULL) {
                                *items = ni;
                                *cap = ncap;
                            }
                        }
                        if (*len < *cap) {
                            (*items)[*len].bundle_id = bundle;
                            (*items)[*len].name = name;
                            (*items)[*len].pid = pid;
                            (*len)++;
                        } else {
                            free(bundle);
                            free(name);
                        }
                    }
                }
                ctrl2->lpVtbl->Release(ctrl2);
            }
            ctrl->lpVtbl->Release(ctrl);
        }
    }
    sessions->lpVtbl->Release(sessions);
    mgr->lpVtbl->Release(mgr);
}

static char *list_audio_apps_json(void) {
    AppEntry *items = NULL;
    size_t len = 0;
    size_t cap = 0;
    IMMDeviceEnumerator *en = create_enumerator();
    if (en != NULL) {
        IMMDevice *def_capture = default_endpoint(en, eCapture);
        collect_sessions_on_endpoint(def_capture, &items, &len, &cap);
        if (def_capture != NULL) def_capture->lpVtbl->Release(def_capture);
        // Parcourt aussi les autres points de capture actifs (micros, cartes).
        IMMDeviceCollection *coll = NULL;
        if (en->lpVtbl->EnumAudioEndpoints(en, eCapture, DEVICE_STATE_ACTIVE, &coll) == S_OK &&
            coll != NULL) {
            UINT count = 0;
            coll->lpVtbl->GetCount(coll, &count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice *dev = NULL;
                if (coll->lpVtbl->Item(coll, i, &dev) == S_OK && dev != NULL) {
                    collect_sessions_on_endpoint(dev, &items, &len, &cap);
                    dev->lpVtbl->Release(dev);
                }
            }
            coll->lpVtbl->Release(coll);
        }
        en->lpVtbl->Release(en);
    }
    if (len > 1) {
        qsort(items, len, sizeof(AppEntry), app_entry_cmp);
    }
    Buf b;
    buf_init(&b);
    buf_append_ch(&b, '[');
    for (size_t i = 0; i < len; i++) {
        if (i > 0) buf_append_ch(&b, ',');
        buf_append_ch(&b, '{');
        obj_kv_str(&b, "bundle_id", items[i].bundle_id != NULL ? items[i].bundle_id : "");
        buf_append_ch(&b, ',');
        obj_kv_str(&b, "name", items[i].name != NULL ? items[i].name : "");
        buf_append_ch(&b, ',');
        obj_kv_u64(&b, "pid", items[i].pid);
        buf_append_ch(&b, '}');
        free(items[i].bundle_id);
        free(items[i].name);
    }
    buf_append_ch(&b, ']');
    free(items);
    if (b.data == NULL) {
        return str_dup_plume("[]");
    }
    return b.data;
}

// Applications ouvertes, au micro ou non. Un processus lancé par un processus du même nom (onglets
// d'un navigateur) est écarté. Vide si la lecture échoue.
static char *list_open_apps_json(void) {
    Buf b;
    buf_init(&b);
    buf_append_ch(&b, '[');
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W *all = NULL;
    size_t len = 0;
    size_t cap = 0;
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe;
        pe.dwSize = sizeof(pe);
        for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
            if (len == cap) {
                size_t ncap = cap == 0 ? 256u : cap * 2u;
                PROCESSENTRY32W *grown = (PROCESSENTRY32W *)realloc(all, ncap * sizeof(*all));
                if (grown == NULL) break;
                all = grown;
                cap = ncap;
            }
            all[len++] = pe;
        }
        CloseHandle(snap);
    }
    bool first = true;
    for (size_t i = 0; i < len; i++) {
        bool child = false;
        for (size_t k = 0; k < len && !child; k++) {
            child = k != i && all[k].th32ProcessID == all[i].th32ParentProcessID &&
                    _wcsicmp(all[k].szExeFile, all[i].szExeFile) == 0;
        }
        if (child) continue;
        char *name = wide_to_utf8(all[i].szExeFile);
        if (name == NULL) continue;
        if (!first) buf_append_ch(&b, ',');
        first = false;
        buf_append_ch(&b, '{');
        obj_kv_str(&b, "name", name);
        buf_append_ch(&b, ',');
        obj_kv_u64(&b, "pid", all[i].th32ProcessID);
        buf_append_ch(&b, '}');
        free(name);
    }
    free(all);
    buf_append_ch(&b, ']');
    return b.data != NULL ? b.data : str_dup_plume("[]");
}

static CRITICAL_SECTION g_detect_lock;
static bool g_detect_init = false;
static bool g_detect_running = false;
static HANDLE g_detect_thread = NULL;
static HANDLE g_detect_stop = NULL;

static void detect_ensure(void) {
    if (!g_detect_init) {
        InitializeCriticalSection(&g_detect_lock);
        g_detect_init = true;
    }
}

static DWORD WINAPI detect_thread(LPVOID param) {
    HANDLE stop = (HANDLE)param;
    bool com_ok = com_init_thread();
    for (;;) {
        char *apps = list_audio_apps_json();
        Buf fields;
        buf_init(&fields);
        buf_append_str(&fields, ",\"apps\":");
        buf_append_str(&fields, apps != NULL ? apps : "[]");
        char *open = list_open_apps_json();
        buf_append_str(&fields, ",\"open\":");
        buf_append_str(&fields, open != NULL ? open : "[]");
        free(open);
        emit_event("mic_processes", fields.data != NULL ? fields.data : "");
        buf_free(&fields);
        free(apps);
        if (WaitForSingleObject(stop, 500u) == WAIT_OBJECT_0) {
            break;
        }
    }
    com_uninit_thread(com_ok);
    return 0;
}

void audio_detect_start_handle(const JVal *req) {
    detect_ensure();
    EnterCriticalSection(&g_detect_lock);
    if (g_detect_running) {
        LeaveCriticalSection(&g_detect_lock);
        respond_ok(req, "");
        return;
    }
    HANDLE stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (stop == NULL) {
        LeaveCriticalSection(&g_detect_lock);
        respond_error(req, "io", "Impossible de créer l'événement de détection.");
        return;
    }
    g_detect_running = true;
    g_detect_stop = stop;
    g_detect_thread = CreateThread(NULL, 0, detect_thread, stop, 0, NULL);
    if (g_detect_thread == NULL) {
        g_detect_running = false;
        g_detect_stop = NULL;
        LeaveCriticalSection(&g_detect_lock);
        CloseHandle(stop);
        respond_error(req, "io", "Impossible de démarrer la détection.");
        return;
    }
    LeaveCriticalSection(&g_detect_lock);
    respond_ok(req, "");
}

void audio_detect_stop_handle(const JVal *req) {
    detect_ensure();
    EnterCriticalSection(&g_detect_lock);
    HANDLE thread = g_detect_thread;
    HANDLE stop = g_detect_stop;
    g_detect_thread = NULL;
    g_detect_stop = NULL;
    g_detect_running = false;
    LeaveCriticalSection(&g_detect_lock);
    if (stop != NULL) SetEvent(stop);
    if (thread != NULL) {
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
    }
    if (stop != NULL) CloseHandle(stop);
    respond_ok(req, "");
}
