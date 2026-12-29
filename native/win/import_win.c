// import_win.c : import_audio via Media Foundation (PCM s16le mono 16 kHz).
#include "common.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool write_all_handle(HANDLE h, const unsigned char *data, size_t len) {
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

void import_audio_handle(const JVal *req) {
    const char *src = json_obj_str(req, "src_path");
    const char *dst = json_obj_str(req, "dst_pcm_path");
    if (src == NULL || src[0] == '\0' || dst == NULL || dst[0] == '\0') {
        respond_error(req, "bad_request", "src_path et dst_pcm_path requis");
        return;
    }
    wchar_t *wsrc = utf8_to_wide(src);
    wchar_t *wdst = utf8_to_wide(dst);
    if (wsrc == NULL || wdst == NULL) {
        free(wsrc);
        free(wdst);
        respond_error(req, "io", "Mémoire insuffisante");
        return;
    }
    DWORD attrs = GetFileAttributesW(wsrc);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        free(wsrc);
        free(wdst);
        respond_error(req, "unsupported_media", "Fichier introuvable");
        return;
    }

    HRESULT hr = MFStartup(MF_VERSION, 0);
    if (FAILED(hr)) {
        free(wsrc);
        free(wdst);
        respond_error(req, "unsupported_media", "Format non pris en charge");
        return;
    }

    IMFSourceReader *reader = NULL;
    hr = MFCreateSourceReaderFromURL(wsrc, NULL, &reader);
    if (FAILED(hr) || reader == NULL) {
        MFShutdown();
        free(wsrc);
        free(wdst);
        respond_error(req, "unsupported_media", "Format non pris en charge");
        return;
    }
    free(wsrc);

    IMFMediaType *out_type = NULL;
    bool type_ok = false;
    if (SUCCEEDED(MFCreateMediaType(&out_type)) && out_type != NULL) {
        out_type->lpVtbl->SetGUID(out_type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        out_type->lpVtbl->SetGUID(out_type, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
        out_type->lpVtbl->SetUINT32(out_type, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16u);
        out_type->lpVtbl->SetUINT32(out_type, &MF_MT_AUDIO_NUM_CHANNELS, 1u);
        out_type->lpVtbl->SetUINT32(out_type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 16000u);
        out_type->lpVtbl->SetUINT32(out_type, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 2u);
        out_type->lpVtbl->SetUINT32(out_type, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 32000u);
        hr = reader->lpVtbl->SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM,
                                                 NULL, out_type);
        if (SUCCEEDED(hr)) {
            IMFMediaType *actual = NULL;
            if (SUCCEEDED(reader->lpVtbl->GetCurrentMediaType(
                    reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &actual)) &&
                actual != NULL) {
                GUID subtype;
                UINT32 bits = 0, channels = 0, rate = 0;
                memset(&subtype, 0, sizeof(subtype));
                if (SUCCEEDED(actual->lpVtbl->GetGUID(actual, &MF_MT_SUBTYPE, &subtype)) &&
                    SUCCEEDED(actual->lpVtbl->GetUINT32(actual, &MF_MT_AUDIO_BITS_PER_SAMPLE,
                                                        &bits)) &&
                    SUCCEEDED(actual->lpVtbl->GetUINT32(actual, &MF_MT_AUDIO_NUM_CHANNELS,
                                                        &channels)) &&
                    SUCCEEDED(actual->lpVtbl->GetUINT32(actual, &MF_MT_AUDIO_SAMPLES_PER_SECOND,
                                                        &rate))) {
                    type_ok = (subtype.Data1 == MFAudioFormat_PCM.Data1 &&
                               bits == 16u && channels == 1u && rate == 16000u);
                }
                actual->lpVtbl->Release(actual);
            }
        }
        out_type->lpVtbl->Release(out_type);
    }
    if (!type_ok) {
        reader->lpVtbl->Release(reader);
        MFShutdown();
        free(wdst);
        respond_error(req, "unsupported_media", "Format non pris en charge");
        return;
    }

    HANDLE out = CreateFileW(wdst, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             NULL);
    if (out == INVALID_HANDLE_VALUE) {
        reader->lpVtbl->Release(reader);
        MFShutdown();
        free(wdst);
        respond_error(req, "io", "Impossible d'écrire le fichier de sortie");
        return;
    }

    uint64_t total = 0;
    bool ok = true;
    bool eos = false;
    const char *fail_msg = "Décodage audio impossible";
    while (!eos && ok) {
        DWORD stream_index = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        IMFSample *sample = NULL;
        hr = reader->lpVtbl->ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0u,
                                        &stream_index, &flags, &timestamp, &sample);
        if (FAILED(hr)) {
            ok = false;
            fail_msg = "Décodage audio impossible";
            if (sample != NULL) sample->lpVtbl->Release(sample);
            break;
        }
        if (sample != NULL) {
            IMFMediaBuffer *buffer = NULL;
            if (SUCCEEDED(sample->lpVtbl->ConvertToContiguousBuffer(sample, &buffer)) &&
                buffer != NULL) {
                BYTE *data = NULL;
                DWORD max_len = 0;
                DWORD cur_len = 0;
                if (SUCCEEDED(buffer->lpVtbl->Lock(buffer, &data, &max_len, &cur_len))) {
                    if (cur_len > 0) {
                        if (!write_all_handle(out, data, cur_len)) {
                            ok = false;
                            fail_msg = "Impossible d'écrire le fichier de sortie";
                        } else {
                            total += cur_len;
                        }
                    }
                    buffer->lpVtbl->Unlock(buffer);
                }
                buffer->lpVtbl->Release(buffer);
            }
            sample->lpVtbl->Release(sample);
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            eos = true;
        }
        if ((flags & MF_SOURCE_READERF_ERROR) != 0) {
            ok = false;
            fail_msg = "Décodage audio impossible";
            break;
        }
    }
    if (ok && total == 0) {
        ok = false;
        fail_msg = "Piste audio vide";
    }
    if (ok) {
        FlushFileBuffers(out);
    }
    CloseHandle(out);
    reader->lpVtbl->Release(reader);
    MFShutdown();

    if (!ok) {
        // Supprime le fichier de sortie partiel sans toucher l'original.
        DeleteFileW(wdst);
        free(wdst);
        const char *code = (strcmp(fail_msg, "Impossible d'écrire le fichier de sortie") == 0)
                               ? "io"
                               : "unsupported_media";
        respond_error(req, code, fail_msg);
        return;
    }
    free(wdst);

    uint64_t duration_ms = total / 32ULL;
    Buf fields;
    buf_init(&fields);
    buf_json_kv_u64(&fields, "duration_ms", duration_ms);
    buf_json_kv_u64(&fields, "bytes", total);
    respond_ok(req, fields.data != NULL ? fields.data : "");
    buf_free(&fields);
}
