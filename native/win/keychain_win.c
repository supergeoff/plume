// keychain_win.c : keychain.* stocké dans le Gestionnaire d'informations d'identification Windows.
// Les secrets restent dans le coffre du compte utilisateur (Credential Manager), jamais sur disque
// en clair et jamais journalisés.
#include "common.h"

#include <wincred.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static wchar_t *keychain_target(const char *service, const char *account) {
    Buf b;
    buf_init(&b);
    buf_append_str(&b, "Plume:");
    buf_append_str(&b, service != NULL ? service : "");
    buf_append_ch(&b, ':');
    buf_append_str(&b, account != NULL ? account : "");
    wchar_t *w = utf8_to_wide(b.data != NULL ? b.data : "Plume:");
    buf_free(&b);
    return w;
}

void keychain_handle(const JVal *req, const char *cmd) {
    const char *service = json_obj_str(req, "service");
    const char *account = json_obj_str(req, "account");
    if (service == NULL || service[0] == '\0' || account == NULL || account[0] == '\0') {
        respond_error(req, "bad_request", "service et account requis");
        return;
    }
    wchar_t *target = keychain_target(service, account);
    if (target == NULL) {
        respond_error(req, "keychain", "Mémoire insuffisante");
        return;
    }
    if (strcmp(cmd, "keychain.set") == 0) {
        const char *secret = json_obj_str(req, "secret");
        if (secret == NULL) {
            free(target);
            respond_error(req, "bad_request", "secret requis");
            return;
        }
        size_t blen = strlen(secret);
        if (blen > CRED_MAX_CREDENTIAL_BLOB_SIZE) {
            free(target);
            respond_error(req, "keychain", "Secret trop long pour le coffre Windows");
            return;
        }
        CREDENTIALW cred;
        memset(&cred, 0, sizeof(cred));
        cred.Type = CRED_TYPE_GENERIC;
        cred.TargetName = target;
        cred.CredentialBlobSize = (DWORD)blen;
        cred.CredentialBlob = (LPBYTE)secret;
        cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
        cred.Comment = (LPWSTR)L"Plume";
        if (!CredWriteW(&cred, 0)) {
            DWORD err = GetLastError();
            free(target);
            (void)err;
            respond_error(req, "keychain", "Écriture du trousseau impossible");
            return;
        }
        free(target);
        respond_ok(req, "");
        return;
    }
    if (strcmp(cmd, "keychain.get") == 0) {
        PCREDENTIALW cred = NULL;
        if (!CredReadW(target, CRED_TYPE_GENERIC, 0, &cred) || cred == NULL) {
            DWORD err = GetLastError();
            free(target);
            if (err == ERROR_NOT_FOUND) {
                respond_ok(req, ",\"value\":null");
            } else {
                respond_error(req, "keychain", "Lecture du trousseau impossible");
            }
            return;
        }
        free(target);
        char *value = str_dup_n_plume(cred->CredentialBlob != NULL
                                          ? (const char *)cred->CredentialBlob
                                          : "",
                                      (size_t)cred->CredentialBlobSize);
        CredFree(cred);
        if (value == NULL) {
            respond_error(req, "keychain", "Mémoire insuffisante");
            return;
        }
        Buf fields;
        buf_init(&fields);
        buf_json_kv_str(&fields, "value", value);
        free(value);
        respond_ok(req, fields.data != NULL ? fields.data : "");
        buf_free(&fields);
        return;
    }
    // keychain.delete (idempotent)
    if (!CredDeleteW(target, CRED_TYPE_GENERIC, 0)) {
        DWORD err = GetLastError();
        if (err != ERROR_NOT_FOUND) {
            free(target);
            respond_error(req, "keychain", "Suppression du trousseau impossible");
            return;
        }
    }
    free(target);
    respond_ok(req, "");
}
