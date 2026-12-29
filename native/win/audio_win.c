// audio_win.c : WASAPI (micro et boucle locale), rééchantillonnage PCM 16 kHz mono s16le,
// détection des applications qui utilisent l'audio.
#include "common.h"

#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmreg.h>
#include <propvarutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <wchar.h>

#define REL_UNKNOWN(x) do { if ((x) != NULL) { ((IUnknown *)(x))->lpVtbl->Release((IUnknown *)(x)); (x) = NULL; } } while (0)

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

static void com_init_thread(void) {
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
}

static void com_uninit_thread(void) {
    CoUninitialize();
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
    com_init_thread();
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
    com_uninit_thread();
}

// --- Enregistrement ---

typedef struct Resampler {
    int channels;
    int sample_rate;
    int bits;
    bool is_float;
    double step;
    double t;
    double prev;
    bool has_prev;
} Resampler;

static void resampler_init(Resampler *r, const WAVEFORMATEX *wfx) {
    memset(r, 0, sizeof(*r));
    r->channels = wfx->nChannels > 0 ? wfx->nChannels : 1;
    r->sample_rate = wfx->nSamplesPerSec > 0 ? (int)wfx->nSamplesPerSec : 48000;
    r->bits = wfx->wBitsPerSample > 0 ? wfx->wBitsPerSample : 32;
    r->is_float = wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)wfx;
        if (ext->SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT) {
            r->is_float = true;
        } else if (ext->SubFormat.Data1 == WAVE_FORMAT_PCM) {
            r->is_float = false;
        }
    }
    if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
        r->is_float = false;
    }
    r->step = (double)r->sample_rate / (double)kPlumeSampleRate;
    r->t = r->step;
    r->has_prev = false;
}

static double decode_sample(const unsigned char *p, int bits, bool is_float) {
    if (is_float) {
        float f;
        memcpy(&f, p, sizeof(f));
        return (double)f;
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

static void resampler_process(Resampler *r, const unsigned char *data, UINT32 frames,
                              Buf *out) {
    int bytes_per_sample = r->bits / 8;
    if (bytes_per_sample <= 0) return;
    size_t frame_size = (size_t)bytes_per_sample * (size_t)r->channels;
    for (UINT32 i = 0; i < frames; i++) {
        const unsigned char *frame = data + (size_t)i * frame_size;
        double mono = 0.0;
        for (int c = 0; c < r->channels; c++) {
            mono += decode_sample(frame + (size_t)c * (size_t)bytes_per_sample, r->bits,
                                  r->is_float);
        }
        mono /= (double)r->channels;
        if (!r->has_prev) {
            r->prev = mono;
            r->has_prev = true;
            continue;
        }
        while (r->t <= 1.0) {
            double s;
            if (r->t < 0.0) {
                s = r->prev;
            } else {
                s = r->prev + (mono - r->prev) * r->t;
            }
            if (s > 1.0) s = 1.0;
            if (s < -1.0) s = -1.0;
            int16_t v = (int16_t)lrint(s * 32767.0);
            unsigned char bytes[2];
            bytes[0] = (unsigned char)((uint16_t)v & 0xFFu);
            bytes[1] = (unsigned char)(((uint16_t)v >> 8) & 0xFFu);
            buf_append(out, bytes, 2u);
            r->t += r->step;
        }
        r->t -= 1.0;
        r->prev = mono;
    }
}

static double pcm_rms(const unsigned char *data, size_t len) {
    size_t n = len / 2u;
    if (n == 0 || data == NULL) {
        return 0.0;
    }
    double sum = 0.0;
    for (size_t i = 0; i < n; i++) {
        int16_t v = (int16_t)((uint16_t)data[i * 2u] | ((uint16_t)data[i * 2u + 1u] << 8));
        double d = (double)v / 32768.0;
        sum += d * d;
    }
    double rms = sqrt(sum / (double)n);
    if (!isfinite(rms) || rms < 0.0) rms = 0.0;
    if (rms > 1.0) rms = 1.0;
    return rms;
}

typedef struct RecordState {
    CRITICAL_SECTION lock;
    bool initialized;
    bool active;
    HANDLE mic_file;
    HANDLE sys_file;
    uint64_t start_ms;
    uint64_t last_elapsed_ms;
    uint64_t last_mic_bytes;
    uint64_t last_sys_bytes;
    uint64_t mic_bytes;
    uint64_t sys_bytes;
    Buf mic_pending;
    Buf sys_pending;
    uint64_t last_fsync_ms;
    HANDLE mic_thread;
    HANDLE sys_thread;
    HANDLE tick_thread;
    HANDLE mic_stop;
    HANDLE sys_stop;
    HANDLE tick_stop;
    bool mic_enabled;
    bool system_enabled;
    char *mic_uid;
    bool mic_warn_fallback;
    bool mic_warn_unavailable;
    bool sys_warned;
} RecordState;

static RecordState g_rec;

static void rec_ensure_init(void) {
    if (!g_rec.initialized) {
        InitializeCriticalSection(&g_rec.lock);
        buf_init(&g_rec.mic_pending);
        buf_init(&g_rec.sys_pending);
        g_rec.mic_file = INVALID_HANDLE_VALUE;
        g_rec.sys_file = INVALID_HANDLE_VALUE;
        g_rec.initialized = true;
    }
}

static void rec_warn(const char *kind, const char *message, bool *flag, CRITICAL_SECTION *lock) {
    bool emit = false;
    EnterCriticalSection(lock);
    if (!*flag) {
        *flag = true;
        emit = true;
    }
    LeaveCriticalSection(lock);
    if (emit) {
        Buf fields;
        buf_init(&fields);
        buf_json_kv_str(&fields, "kind", kind);
        buf_json_kv_str(&fields, "message", message);
        emit_event("record_warning", fields.data != NULL ? fields.data : "");
        buf_free(&fields);
    }
}

static void rec_warn_mic_fallback(void) {
    rec_warn("mic_fallback", "Le micro choisi est indisponible, le micro système est utilisé.",
             &g_rec.mic_warn_fallback, &g_rec.lock);
}

static void rec_warn_mic_unavailable(void) {
    rec_warn("mic_unavailable", "Le micro n'est pas accessible.", &g_rec.mic_warn_unavailable,
             &g_rec.lock);
}

static void rec_warn_system_unavailable(void) {
    rec_warn("system_unavailable", "Le son du système n'est pas accessible.", &g_rec.sys_warned,
             &g_rec.lock);
}

static void rec_append_pending(bool is_system, const unsigned char *data, size_t len) {
    if (len == 0) return;
    EnterCriticalSection(&g_rec.lock);
    if (g_rec.active) {
        buf_append(is_system ? &g_rec.sys_pending : &g_rec.mic_pending, data, len);
    }
    LeaveCriticalSection(&g_rec.lock);
}

static DWORD WINAPI rec_tick_thread(LPVOID param) {
    (void)param;
    for (;;) {
        DWORD w = WaitForSingleObject(g_rec.tick_stop, 100u);
        if (w == WAIT_OBJECT_0) {
            break;
        }
        Buf mic_chunk;
        Buf sys_chunk;
        buf_init(&mic_chunk);
        buf_init(&sys_chunk);
        uint64_t elapsed = 0;
        bool wrote = false;
        EnterCriticalSection(&g_rec.lock);
        if (!g_rec.active) {
            LeaveCriticalSection(&g_rec.lock);
            buf_free(&mic_chunk);
            buf_free(&sys_chunk);
            break;
        }
        if (g_rec.mic_pending.len > 0) {
            buf_append(&mic_chunk, g_rec.mic_pending.data, g_rec.mic_pending.len);
            buf_reset(&g_rec.mic_pending);
        }
        if (g_rec.sys_pending.len > 0) {
            buf_append(&sys_chunk, g_rec.sys_pending.data, g_rec.sys_pending.len);
            buf_reset(&g_rec.sys_pending);
        }
        if (mic_chunk.len > 0 && g_rec.mic_file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (WriteFile(g_rec.mic_file, mic_chunk.data, (DWORD)mic_chunk.len, &written, NULL) &&
                written == mic_chunk.len) {
                g_rec.mic_bytes += mic_chunk.len;
                wrote = true;
            }
        }
        if (sys_chunk.len > 0 && g_rec.sys_file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (WriteFile(g_rec.sys_file, sys_chunk.data, (DWORD)sys_chunk.len, &written, NULL) &&
                written == sys_chunk.len) {
                g_rec.sys_bytes += sys_chunk.len;
                wrote = true;
            }
        }
        uint64_t t = now_ms();
        if (wrote) {
            // rien de plus : les compteurs suffisent
        }
        if (t - g_rec.last_fsync_ms >= 500u) {
            if (g_rec.mic_file != INVALID_HANDLE_VALUE) FlushFileBuffers(g_rec.mic_file);
            if (g_rec.sys_file != INVALID_HANDLE_VALUE) FlushFileBuffers(g_rec.sys_file);
            g_rec.last_fsync_ms = t;
        }
        elapsed = t - g_rec.start_ms;
        LeaveCriticalSection(&g_rec.lock);

        double mic_level = pcm_rms((const unsigned char *)mic_chunk.data, mic_chunk.len);
        double sys_level = pcm_rms((const unsigned char *)sys_chunk.data, sys_chunk.len);
        Buf fields;
        buf_init(&fields);
        buf_json_kv_u64(&fields, "elapsed_ms", elapsed);
        buf_json_kv_num(&fields, "mic_level", mic_level);
        buf_json_kv_num(&fields, "system_level", sys_level);
        emit_event("record_levels", fields.data != NULL ? fields.data : "");
        buf_free(&fields);
        buf_free(&mic_chunk);
        buf_free(&sys_chunk);
    }
    return 0;
}

// Ouvre un client de capture et boucle jusqu'à l'arrêt ou la perte du périphérique.
static bool capture_open_and_run(IMMDevice *dev, bool loopback, bool is_system,
                                 HANDLE stop_event) {
    IAudioClient *client = NULL;
    IAudioCaptureClient *capture = NULL;
    WAVEFORMATEX *mix = NULL;
    bool device_lost = false;
    HRESULT hr = dev->lpVtbl->Activate(dev, &kIidIAudioClient, CLSCTX_ALL, NULL,
                                       (void **)&client);
    if (FAILED(hr) || client == NULL) {
        return false;
    }
    hr = client->lpVtbl->GetMixFormat(client, &mix);
    if (FAILED(hr) || mix == NULL) {
        client->lpVtbl->Release(client);
        return false;
    }
    DWORD flags = loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
    hr = client->lpVtbl->Initialize(client, AUDCLNT_SHAREMODE_SHARED, flags, 1000000,
                                    0, mix, NULL);
    if (FAILED(hr)) {
        CoTaskMemFree(mix);
        client->lpVtbl->Release(client);
        return false;
    }
    hr = client->lpVtbl->GetService(client, &kIidIAudioCaptureClient, (void **)&capture);
    if (FAILED(hr) || capture == NULL) {
        CoTaskMemFree(mix);
        client->lpVtbl->Release(client);
        return false;
    }
    Resampler resampler;
    resampler_init(&resampler, mix);
    UINT32 frame_size = mix->nBlockAlign > 0 ? mix->nBlockAlign : 4;
    CoTaskMemFree(mix);
    hr = client->lpVtbl->Start(client);
    if (FAILED(hr)) {
        capture->lpVtbl->Release(capture);
        client->lpVtbl->Release(client);
        return false;
    }

    Buf converted;
    buf_init(&converted);
    Buf silence;
    buf_init(&silence);

    for (;;) {
        if (WaitForSingleObject(stop_event, 10u) == WAIT_OBJECT_0) {
            break;
        }
        UINT32 packet = 0;
        hr = capture->lpVtbl->GetNextPacketSize(capture, &packet);
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
            device_lost = true;
            break;
        }
        while (SUCCEEDED(hr) && packet > 0) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD buf_flags = 0;
            hr = capture->lpVtbl->GetBuffer(capture, &data, &frames, &buf_flags, NULL, NULL);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                device_lost = true;
                break;
            }
            if (FAILED(hr)) {
                break;
            }
            if (frames > 0) {
                buf_reset(&converted);
                if ((buf_flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == NULL) {
                    size_t need = (size_t)frames * (size_t)frame_size;
                    if (silence.cap < need + 1u) {
                        buf_reserve(&silence, need);
                    }
                    if (silence.data != NULL && silence.cap >= need) {
                        memset(silence.data, 0, need);
                        silence.len = need;
                        resampler_process(&resampler, (const unsigned char *)silence.data, frames,
                                          &converted);
                    }
                } else {
                    resampler_process(&resampler, data, frames, &converted);
                }
                if (converted.len > 0) {
                    rec_append_pending(is_system, (const unsigned char *)converted.data,
                                       converted.len);
                }
            }
            capture->lpVtbl->ReleaseBuffer(capture, frames);
            if (device_lost) {
                break;
            }
            hr = capture->lpVtbl->GetNextPacketSize(capture, &packet);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                device_lost = true;
                break;
            }
        }
        if (device_lost) {
            break;
        }
    }

    buf_free(&converted);
    buf_free(&silence);
    client->lpVtbl->Stop(client);
    capture->lpVtbl->Release(capture);
    client->lpVtbl->Release(client);
    return !device_lost;
}

static DWORD WINAPI rec_capture_thread(LPVOID param) {
    bool is_system = param != NULL;
    com_init_thread();
    HANDLE stop = is_system ? g_rec.sys_stop : g_rec.mic_stop;
    char *configured_uid = NULL;
    if (!is_system) {
        EnterCriticalSection(&g_rec.lock);
        configured_uid = g_rec.mic_uid != NULL ? str_dup_plume(g_rec.mic_uid) : NULL;
        LeaveCriticalSection(&g_rec.lock);
    }
    bool using_uid = !is_system && configured_uid != NULL && configured_uid[0] != '\0';
    IMMDeviceEnumerator *en = NULL;

    for (;;) {
        if (WaitForSingleObject(stop, 0u) == WAIT_OBJECT_0) {
            break;
        }
        if (en == NULL) {
            en = create_enumerator();
            if (en == NULL) {
                if (is_system) rec_warn_system_unavailable();
                else rec_warn_mic_unavailable();
                break;
            }
        }
        IMMDevice *dev = NULL;
        if (using_uid) {
            dev = find_capture_by_uid(en, configured_uid);
            if (dev == NULL) {
                rec_warn_mic_fallback();
                using_uid = false;
            }
        }
        if (dev == NULL) {
            dev = default_endpoint(en, is_system ? eRender : eCapture);
        }
        if (dev == NULL) {
            if (is_system) rec_warn_system_unavailable();
            else rec_warn_mic_unavailable();
            break;
        }
        bool ran = capture_open_and_run(dev, is_system, is_system, stop);
        dev->lpVtbl->Release(dev);
        if (WaitForSingleObject(stop, 0u) == WAIT_OBJECT_0) {
            break;
        }
        if (!ran) {
            // Échec d'ouverture : si un UID explicite était demandé, repli sur le micro système.
            if (using_uid) {
                rec_warn_mic_fallback();
                using_uid = false;
                continue;
            }
            if (is_system) rec_warn_system_unavailable();
            else rec_warn_mic_unavailable();
            break;
        }
        // Périphérique perdu en cours de route : nouvelle tentative.
        if (using_uid) {
            rec_warn_mic_fallback();
            using_uid = false;
        }
        if (WaitForSingleObject(stop, 200u) == WAIT_OBJECT_0) {
            break;
        }
    }

    if (en != NULL) en->lpVtbl->Release(en);
    free(configured_uid);
    com_uninit_thread();
    return 0;
}

static void rec_create_dir_recursive(const wchar_t *path) {
    if (path == NULL || path[0] == L'\0') return;
    size_t len = wcslen(path);
    wchar_t *tmp = (wchar_t *)calloc(len + 1u, sizeof(wchar_t));
    if (tmp == NULL) return;
    wcscpy_s(tmp, len + 1u, path);
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/') {
            wchar_t saved = tmp[i];
            tmp[i] = L'\0';
            if (tmp[0] != L'\0') {
                CreateDirectoryW(tmp, NULL);
            }
            tmp[i] = saved;
        }
    }
    CreateDirectoryW(tmp, NULL);
    free(tmp);
}

static bool rec_write_all(HANDLE h, const unsigned char *data, size_t len) {
    while (len > 0) {
        DWORD chunk = len > 0x40000000u ? 0x40000000u : (DWORD)len;
        DWORD written = 0;
        if (!WriteFile(h, data, chunk, &written, NULL) || written == 0) {
            return false;
        }
        data += written;
        len -= written;
    }
    return true;
}

static void rec_close_handles_locked(void) {
    if (g_rec.mic_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_rec.mic_file);
        CloseHandle(g_rec.mic_file);
        g_rec.mic_file = INVALID_HANDLE_VALUE;
    }
    if (g_rec.sys_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_rec.sys_file);
        CloseHandle(g_rec.sys_file);
        g_rec.sys_file = INVALID_HANDLE_VALUE;
    }
    if (g_rec.mic_thread != NULL) {
        CloseHandle(g_rec.mic_thread);
        g_rec.mic_thread = NULL;
    }
    if (g_rec.sys_thread != NULL) {
        CloseHandle(g_rec.sys_thread);
        g_rec.sys_thread = NULL;
    }
    if (g_rec.tick_thread != NULL) {
        CloseHandle(g_rec.tick_thread);
        g_rec.tick_thread = NULL;
    }
    if (g_rec.mic_stop != NULL) { CloseHandle(g_rec.mic_stop); g_rec.mic_stop = NULL; }
    if (g_rec.sys_stop != NULL) { CloseHandle(g_rec.sys_stop); g_rec.sys_stop = NULL; }
    if (g_rec.tick_stop != NULL) { CloseHandle(g_rec.tick_stop); g_rec.tick_stop = NULL; }
    free(g_rec.mic_uid);
    g_rec.mic_uid = NULL;
}

void audio_record_start_handle(const JVal *req) {
    rec_ensure_init();
    const char *session_dir = json_obj_str(req, "session_dir");
    if (session_dir == NULL || session_dir[0] == '\0') {
        respond_error(req, "bad_request", "session_dir requis");
        return;
    }
    EnterCriticalSection(&g_rec.lock);
    if (g_rec.active) {
        LeaveCriticalSection(&g_rec.lock);
        respond_error(req, "already_recording", "Un enregistrement est déjà en cours");
        return;
    }
    wchar_t *wdir = utf8_to_wide(session_dir);
    if (wdir == NULL) {
        LeaveCriticalSection(&g_rec.lock);
        respond_error(req, "io", "Impossible d'ouvrir les fichiers de session");
        return;
    }
    rec_create_dir_recursive(wdir);
    wchar_t mic_path[MAX_PATH * 4];
    wchar_t sys_path[MAX_PATH * 4];
    _snwprintf_s(mic_path, sizeof(mic_path) / sizeof(mic_path[0]), _TRUNCATE, L"%s\\mic.pcm", wdir);
    _snwprintf_s(sys_path, sizeof(sys_path) / sizeof(sys_path[0]), _TRUNCATE, L"%s\\system.pcm", wdir);
    free(wdir);
    HANDLE mf = CreateFileW(mic_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE sf = CreateFileW(sys_path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (mf == INVALID_HANDLE_VALUE || sf == INVALID_HANDLE_VALUE) {
        if (mf != INVALID_HANDLE_VALUE) CloseHandle(mf);
        if (sf != INVALID_HANDLE_VALUE) CloseHandle(sf);
        LeaveCriticalSection(&g_rec.lock);
        respond_error(req, "io", "Impossible d'ouvrir les fichiers de session");
        return;
    }
    g_rec.mic_file = mf;
    g_rec.sys_file = sf;
    g_rec.mic_bytes = 0;
    g_rec.sys_bytes = 0;
    g_rec.last_mic_bytes = 0;
    g_rec.last_sys_bytes = 0;
    g_rec.last_elapsed_ms = 0;
    buf_reset(&g_rec.mic_pending);
    buf_reset(&g_rec.sys_pending);
    g_rec.mic_warn_fallback = false;
    g_rec.mic_warn_unavailable = false;
    g_rec.sys_warned = false;
    g_rec.mic_enabled = json_obj_bool(req, "mic_enabled", false);
    g_rec.system_enabled = json_obj_bool(req, "system_enabled", false);
    const char *mic_uid = json_obj_str(req, "mic_uid");
    free(g_rec.mic_uid);
    g_rec.mic_uid = mic_uid != NULL ? str_dup_plume(mic_uid) : NULL;
    g_rec.start_ms = now_ms();
    g_rec.last_fsync_ms = g_rec.start_ms;
    g_rec.active = true;
    g_rec.mic_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_rec.sys_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_rec.tick_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_rec.tick_thread = CreateThread(NULL, 0, rec_tick_thread, NULL, 0, NULL);
    if (g_rec.mic_enabled) {
        g_rec.mic_thread = CreateThread(NULL, 0, rec_capture_thread, NULL, 0, NULL);
    }
    if (g_rec.system_enabled) {
        g_rec.sys_thread = CreateThread(NULL, 0, rec_capture_thread, (LPVOID)(intptr_t)1, 0, NULL);
    }
    LeaveCriticalSection(&g_rec.lock);
    respond_ok(req, "");
}

void audio_record_stop_handle(const JVal *req) {
    rec_ensure_init();
    EnterCriticalSection(&g_rec.lock);
    if (!g_rec.active) {
        uint64_t elapsed = g_rec.last_elapsed_ms;
        uint64_t mb = g_rec.last_mic_bytes;
        uint64_t sb = g_rec.last_sys_bytes;
        LeaveCriticalSection(&g_rec.lock);
        Buf fields;
        buf_init(&fields);
        buf_json_kv_u64(&fields, "elapsed_ms", elapsed);
        buf_json_kv_u64(&fields, "mic_bytes", mb);
        buf_json_kv_u64(&fields, "system_bytes", sb);
        respond_ok(req, fields.data != NULL ? fields.data : "");
        buf_free(&fields);
        return;
    }
    g_rec.active = false;
    if (g_rec.mic_stop != NULL) SetEvent(g_rec.mic_stop);
    if (g_rec.sys_stop != NULL) SetEvent(g_rec.sys_stop);
    if (g_rec.tick_stop != NULL) SetEvent(g_rec.tick_stop);
    HANDLE mic_thread = g_rec.mic_thread;
    HANDLE sys_thread = g_rec.sys_thread;
    HANDLE tick_thread = g_rec.tick_thread;
    LeaveCriticalSection(&g_rec.lock);

    if (mic_thread != NULL) {
        WaitForSingleObject(mic_thread, 3000);
    }
    if (sys_thread != NULL) {
        WaitForSingleObject(sys_thread, 3000);
    }
    if (tick_thread != NULL) {
        WaitForSingleObject(tick_thread, 1000);
    }

    EnterCriticalSection(&g_rec.lock);
    if (g_rec.mic_pending.len > 0 && g_rec.mic_file != INVALID_HANDLE_VALUE) {
        if (rec_write_all(g_rec.mic_file, (const unsigned char *)g_rec.mic_pending.data,
                          g_rec.mic_pending.len)) {
            g_rec.mic_bytes += g_rec.mic_pending.len;
        }
    }
    if (g_rec.sys_pending.len > 0 && g_rec.sys_file != INVALID_HANDLE_VALUE) {
        if (rec_write_all(g_rec.sys_file, (const unsigned char *)g_rec.sys_pending.data,
                          g_rec.sys_pending.len)) {
            g_rec.sys_bytes += g_rec.sys_pending.len;
        }
    }
    buf_reset(&g_rec.mic_pending);
    buf_reset(&g_rec.sys_pending);
    rec_close_handles_locked();
    uint64_t elapsed = now_ms() - g_rec.start_ms;
    g_rec.last_elapsed_ms = elapsed;
    g_rec.last_mic_bytes = g_rec.mic_bytes;
    g_rec.last_sys_bytes = g_rec.sys_bytes;
    uint64_t mb = g_rec.mic_bytes;
    uint64_t sb = g_rec.sys_bytes;
    LeaveCriticalSection(&g_rec.lock);

    Buf fields;
    buf_init(&fields);
    buf_json_kv_u64(&fields, "elapsed_ms", elapsed);
    buf_json_kv_u64(&fields, "mic_bytes", mb);
    buf_json_kv_u64(&fields, "system_bytes", sb);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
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

static void collect_sessions_on_endpoint(IMMDevice *dev, DWORD own_pid, AppEntry **items,
                                         size_t *len, size_t *cap) {
    if (dev == NULL) return;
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
                    ctrl2->lpVtbl->GetProcessId(ctrl2, &pid) == S_OK && pid != 0 &&
                    pid != own_pid) {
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
                                bundle = wide_to_utf8(base);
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
    DWORD own_pid = GetCurrentProcessId();
    IMMDeviceEnumerator *en = create_enumerator();
    if (en != NULL) {
        IMMDevice *def_render = default_endpoint(en, eRender);
        IMMDevice *def_capture = default_endpoint(en, eCapture);
        collect_sessions_on_endpoint(def_render, own_pid, &items, &len, &cap);
        collect_sessions_on_endpoint(def_capture, own_pid, &items, &len, &cap);
        if (def_render != NULL) def_render->lpVtbl->Release(def_render);
        if (def_capture != NULL) def_capture->lpVtbl->Release(def_capture);
        // Parcourt aussi les autres points de sortie actifs (haut-parleurs, casque).
        IMMDeviceCollection *coll = NULL;
        if (en->lpVtbl->EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &coll) == S_OK &&
            coll != NULL) {
            UINT count = 0;
            coll->lpVtbl->GetCount(coll, &count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice *dev = NULL;
                if (coll->lpVtbl->Item(coll, i, &dev) == S_OK && dev != NULL) {
                    collect_sessions_on_endpoint(dev, own_pid, &items, &len, &cap);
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

static CRITICAL_SECTION g_detect_lock;
static bool g_detect_init = false;
static bool g_detect_running = false;
static HANDLE g_detect_thread = NULL;
static HANDLE g_detect_stop = NULL;
static char *g_detect_last_json = NULL;

static void detect_ensure(void) {
    if (!g_detect_init) {
        InitializeCriticalSection(&g_detect_lock);
        g_detect_init = true;
    }
}

static DWORD WINAPI detect_thread(LPVOID param) {
    (void)param;
    com_init_thread();
    for (;;) {
        char *apps = list_audio_apps_json();
        bool changed = false;
        EnterCriticalSection(&g_detect_lock);
        if (g_detect_last_json == NULL || strcmp(g_detect_last_json, apps) != 0) {
            free(g_detect_last_json);
            g_detect_last_json = str_dup_plume(apps);
            changed = true;
        }
        LeaveCriticalSection(&g_detect_lock);
        if (changed) {
            Buf fields;
            buf_init(&fields);
            buf_append_str(&fields, ",\"apps\":");
            buf_append_str(&fields, apps != NULL ? apps : "[]");
            emit_event("mic_processes", fields.data != NULL ? fields.data : "");
            buf_free(&fields);
        }
        free(apps);
        if (WaitForSingleObject(g_detect_stop, 500u) == WAIT_OBJECT_0) {
            break;
        }
    }
    com_uninit_thread();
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
    g_detect_running = true;
    free(g_detect_last_json);
    g_detect_last_json = NULL;
    g_detect_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_detect_thread = CreateThread(NULL, 0, detect_thread, NULL, 0, NULL);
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
    free(g_detect_last_json);
    g_detect_last_json = NULL;
    LeaveCriticalSection(&g_detect_lock);
    if (stop != NULL) SetEvent(stop);
    if (thread != NULL) {
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
    }
    if (stop != NULL) CloseHandle(stop);
    respond_ok(req, "");
}
