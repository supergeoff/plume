// plume-native.m
// Helper natif de Plume : accès système macOS piloté par lignes JSON sur stdin/stdout.
// Aucune règle métier. Aucun secret, en-tête, corps de requête ni texte transcrit n'est journalisé.

#import <Cocoa/Cocoa.h>
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <AudioToolbox/AudioToolbox.h>
#import <Security/Security.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <QuartzCore/QuartzCore.h>
#import <UserNotifications/UserNotifications.h>
#import <signal.h>
#import <dlfcn.h>
#import <unistd.h>
#import <fcntl.h>
#import <sys/stat.h>
#import <time.h>

#pragma mark - Sortie JSON

static NSLock *gOutLock;

static void sendJSONObject(NSDictionary *obj) {
    NSError *err = nil;
    NSData *data = [NSJSONSerialization dataWithJSONObject:obj options:0 error:&err];
    if (!data) return;
    [gOutLock lock];
    fwrite(data.bytes, 1, data.length, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    [gOutLock unlock];
}

static void respondFields(id rid, NSDictionary *fields) {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"id"] = rid ?: [NSNull null];
    d[@"ok"] = @YES;
    if (fields) [d addEntriesFromDictionary:fields];
    sendJSONObject(d);
}

static void respondError(id rid, NSString *code, NSString *message) {
    sendJSONObject(@{
        @"id": rid ?: [NSNull null],
        @"ok": @NO,
        @"error": code ?: @"error",
        @"message": message ?: @"",
    });
}

static void emitEvent(NSString *name, NSDictionary *fields) {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"event"] = name;
    if (fields) [d addEntriesFromDictionary:fields];
    sendJSONObject(d);
}

#pragma mark - Utilitaires

static uint64_t nowMs(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static NSString *strArg(NSDictionary *r, NSString *key) {
    id v = r[key];
    return [v isKindOfClass:[NSString class]] ? v : nil;
}

static double numArg(NSDictionary *r, NSString *key, double def) {
    id v = r[key];
    return [v isKindOfClass:[NSNumber class]] ? [v doubleValue] : def;
}

static BOOL boolArg(NSDictionary *r, NSString *key, BOOL def) {
    id v = r[key];
    return [v isKindOfClass:[NSNumber class]] ? [v boolValue] : def;
}

static BOOL isValidUTF8(NSData *data) {
    if (data.length == 0) return YES;
    NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (!s) return NO;
    NSData *round = [s dataUsingEncoding:NSUTF8StringEncoding];
    return [round isEqualToData:data];
}

static BOOL writeAll(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return NO;
        }
        p += n;
        len -= (size_t)n;
    }
    return YES;
}

#pragma mark - Permissions

static NSString *micAuthorizationString(void) {
    switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
        case AVAuthorizationStatusAuthorized: return @"authorized";
        case AVAuthorizationStatusDenied: return @"denied";
        case AVAuthorizationStatusRestricted: return @"restricted";
        case AVAuthorizationStatusNotDetermined:
        default: return @"not_determined";
    }
}

// TCC expose le service « Enregistrement de l'audio du système » (kTCCServiceAudioCapture)
// uniquement par SPI privé, comme le fait AudioCap. Le tap Core Audio exige ce service, distinct
// de l'enregistrement de l'écran. Si le SPI manque, on retombe sur l'API publique précédente.
typedef int (*PlumeTCCPreflightFn)(CFStringRef, CFDictionaryRef);
typedef void (*PlumeTCCRequestFn)(CFStringRef, CFDictionaryRef, void (^)(BOOL));

static void *plume_tcc_handle(void) {
    static dispatch_once_t once;
    static void *handle = NULL;
    dispatch_once(&once, ^{
        handle = dlopen("/System/Library/PrivateFrameworks/TCC.framework/Versions/A/TCC", RTLD_LAZY | RTLD_LOCAL);
    });
    return handle;
}

static PlumeTCCPreflightFn plume_tcc_preflight(void) {
    static dispatch_once_t once;
    static PlumeTCCPreflightFn fn = NULL;
    dispatch_once(&once, ^{
        void *handle = plume_tcc_handle();
        if (handle != NULL) {
            void *sym = dlsym(handle, "TCCAccessPreflight");
            if (sym != NULL) memcpy(&fn, &sym, sizeof(fn));
        }
    });
    return fn;
}

static PlumeTCCRequestFn plume_tcc_request(void) {
    static dispatch_once_t once;
    static PlumeTCCRequestFn fn = NULL;
    dispatch_once(&once, ^{
        void *handle = plume_tcc_handle();
        if (handle != NULL) {
            void *sym = dlsym(handle, "TCCAccessRequest");
            if (sym != NULL) memcpy(&fn, &sym, sizeof(fn));
        }
    });
    return fn;
}

static NSString *systemAudioAuthorizationString(void) {
    PlumeTCCPreflightFn preflight = plume_tcc_preflight();
    if (preflight != NULL) {
        int status = preflight(CFSTR("kTCCServiceAudioCapture"), NULL);
        if (status == 0) return @"authorized";
        if (status == 1) return @"denied";
        return @"not_determined";
    }
    return CGPreflightScreenCaptureAccess() ? @"authorized" : @"not_determined";
}

static void handlePermissionsStatus(id rid) {
    respondFields(rid, @{
        @"microphone": micAuthorizationString(),
        @"accessibility": @(AXIsProcessTrusted()),
        @"system_audio": systemAudioAuthorizationString(),
    });
}

static void handlePermissionsRequest(NSDictionary *req, id rid) {
    NSString *kind = strArg(req, @"kind");
    if ([kind isEqualToString:@"microphone"]) {
        AVAuthorizationStatus st = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (st == AVAuthorizationStatusNotDetermined) {
            [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
                (void)granted;
                respondFields(rid, @{@"microphone": micAuthorizationString()});
            }];
        } else {
            respondFields(rid, @{@"microphone": micAuthorizationString()});
        }
    } else if ([kind isEqualToString:@"accessibility"]) {
        NSDictionary *opts = @{(__bridge NSString *)kAXTrustedCheckOptionPrompt: @YES};
        BOOL trusted = AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
        respondFields(rid, @{@"accessibility": @(trusted)});
    } else if ([kind isEqualToString:@"system_audio"] || [kind isEqualToString:@"screen_capture"]) {
        PlumeTCCPreflightFn preflight = plume_tcc_preflight();
        PlumeTCCRequestFn request = plume_tcc_request();
        if (preflight != NULL && request != NULL) {
            int status = preflight(CFSTR("kTCCServiceAudioCapture"), NULL);
            if (status == 0) {
                respondFields(rid, @{@"system_audio": @"authorized"});
            } else if (status == 1) {
                respondFields(rid, @{@"system_audio": @"denied"});
            } else {
                void (^completion)(BOOL) = ^(BOOL granted) {
                    respondFields(rid, @{@"system_audio": granted ? @"authorized" : @"denied"});
                };
                request(CFSTR("kTCCServiceAudioCapture"), NULL, [completion copy]);
            }
        } else {
            BOOL granted = CGRequestScreenCaptureAccess();
            respondFields(rid, @{@"system_audio": granted ? @"authorized" : @"denied"});
        }
    } else {
        respondError(rid, @"bad_request", @"kind inconnu");
    }
}

static void handleOpenSettings(NSDictionary *req, id rid) {
    NSString *pane = strArg(req, @"pane");
    NSString *url = nil;
    if ([pane isEqualToString:@"microphone"]) url = @"x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone";
    else if ([pane isEqualToString:@"system_audio"] || [pane isEqualToString:@"screen_capture"]) url = @"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture";
    else if ([pane isEqualToString:@"accessibility"]) url = @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility";
    else if ([pane isEqualToString:@"notifications"]) url = @"x-apple.systempreferences:com.apple.Notifications-Settings.extension?id=com.plume.app";
    else { respondError(rid, @"bad_request", @"pane inconnu"); return; }
    BOOL opened = [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:url]];
    respondFields(rid, @{@"opened": @(opened)});
}

#pragma mark - Trousseau

static NSString *keychainMessage(OSStatus st) {
    CFStringRef msg = SecCopyErrorMessageString(st, NULL);
    if (msg) {
        NSString *s = (__bridge_transfer NSString *)msg;
        return s ?: [NSString stringWithFormat:@"OSStatus %d", (int)st];
    }
    return [NSString stringWithFormat:@"OSStatus %d", (int)st];
}

static void handleKeychain(NSDictionary *req, id rid, NSString *cmd) {
    NSString *service = strArg(req, @"service");
    NSString *account = strArg(req, @"account");
    if (!service.length || !account.length) {
        respondError(rid, @"bad_request", @"service et account requis");
        return;
    }
    NSDictionary *base = @{
        (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService: service,
        (__bridge id)kSecAttrAccount: account,
    };
    if ([cmd isEqualToString:@"keychain.set"]) {
        id secretObj = req[@"secret"];
        if (![secretObj isKindOfClass:[NSString class]]) {
            respondError(rid, @"bad_request", @"secret requis");
            return;
        }
        NSData *data = [(NSString *)secretObj dataUsingEncoding:NSUTF8StringEncoding];
        NSDictionary *attrs = @{
            (__bridge id)kSecValueData: data,
            (__bridge id)kSecAttrAccessible: (__bridge id)kSecAttrAccessibleAfterFirstUnlock,
        };
        OSStatus st = SecItemUpdate((__bridge CFDictionaryRef)base, (__bridge CFDictionaryRef)attrs);
        if (st == errSecItemNotFound) {
            NSMutableDictionary *add = [base mutableCopy];
            [add addEntriesFromDictionary:attrs];
            st = SecItemAdd((__bridge CFDictionaryRef)add, NULL);
        }
        if (st != errSecSuccess) {
            respondError(rid, @"keychain", keychainMessage(st));
            return;
        }
        respondFields(rid, @{});
    } else if ([cmd isEqualToString:@"keychain.get"]) {
        NSMutableDictionary *q = [base mutableCopy];
        q[(__bridge id)kSecReturnData] = @YES;
        q[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
        CFTypeRef result = NULL;
        OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)q, &result);
        if (st == errSecItemNotFound) {
            respondFields(rid, @{@"value": [NSNull null]});
            return;
        }
        if (st != errSecSuccess) {
            respondError(rid, @"keychain", keychainMessage(st));
            return;
        }
        NSData *data = nil;
        if (result && CFGetTypeID(result) == CFDataGetTypeID()) {
            data = (__bridge_transfer NSData *)result;
        } else if (result) {
            CFRelease(result);
        }
        NSString *value = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : @"";
        if (!value) value = @"";
        respondFields(rid, @{@"value": value});
    } else {
        OSStatus st = SecItemDelete((__bridge CFDictionaryRef)base);
        if (st != errSecSuccess && st != errSecItemNotFound) {
            respondError(rid, @"keychain", keychainMessage(st));
            return;
        }
        respondFields(rid, @{});
    }
}

#pragma mark - HTTP

@interface HTTPDelegate : NSObject <NSURLSessionDataDelegate>
@property (nonatomic, strong) NSMutableData *data;
@property (nonatomic, strong) NSHTTPURLResponse *response;
@property (nonatomic, strong) NSError *error;
@property (nonatomic, strong) dispatch_semaphore_t sem;
@end

@implementation HTTPDelegate
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveResponse:(NSURLResponse *)response completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        self.response = (NSHTTPURLResponse *)response;
    }
    self.data = [NSMutableData data];
    completionHandler(NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)task didReceiveData:(NSData *)data {
    if (!self.data) self.data = [NSMutableData data];
    [self.data appendData:data];
}
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error {
    self.error = error;
    dispatch_semaphore_signal(self.sem);
}
- (void)URLSession:(NSURLSession *)session didReceiveChallenge:(NSURLAuthenticationChallenge *)challenge completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))completionHandler {
    if ([challenge.protectionSpace.authenticationMethod isEqualToString:NSURLAuthenticationMethodServerTrust]) {
        NSString *host = challenge.protectionSpace.host.lowercaseString;
        BOOL loopback = [host isEqualToString:@"localhost"] || [host isEqualToString:@"127.0.0.1"] ||
                        [host isEqualToString:@"::1"] || [host isEqualToString:@"[::1]"] ||
                        [host hasPrefix:@"127."];
        if (loopback && challenge.protectionSpace.serverTrust) {
            completionHandler(NSURLSessionAuthChallengeUseCredential, [NSURLCredential credentialForTrust:challenge.protectionSpace.serverTrust]);
            return;
        }
    }
    completionHandler(NSURLSessionAuthChallengePerformDefaultHandling, nil);
}
@end

static NSString *httpErrorMessage(NSError *err) {
    if (!err) return @"Erreur réseau";
    switch (err.code) {
        case NSURLErrorTimedOut: return @"Délai dépassé";
        case NSURLErrorCannotConnectToHost: return @"Connexion impossible";
        case NSURLErrorCannotFindHost: return @"Hôte introuvable";
        case NSURLErrorNetworkConnectionLost: return @"Connexion interrompue";
        case NSURLErrorNotConnectedToInternet: return @"Pas de connexion Internet";
        case NSURLErrorSecureConnectionFailed: return @"Connexion sécurisée impossible";
        case NSURLErrorServerCertificateUntrusted: return @"Certificat du serveur non approuvé";
        case NSURLErrorCancelled: return @"Requête annulée";
        default: break;
    }
    return err.localizedDescription.length ? err.localizedDescription : @"Erreur réseau";
}

static NSString *mpEscape(NSString *s) {
    return [(s ?: @"") stringByReplacingOccurrencesOfString:@"\"" withString:@"%22"];
}

static void handleHTTPRequest(NSDictionary *req, id rid) {
    NSString *method = strArg(req, @"method") ?: @"GET";
    NSString *urlStr = strArg(req, @"url");
    if (!urlStr.length) { respondError(rid, @"bad_request", @"url requis"); return; }
    NSURL *url = [NSURL URLWithString:urlStr];
    if (!url || !url.scheme.length) { respondError(rid, @"bad_request", @"url invalide"); return; }

    NSMutableURLRequest *urlReq = [NSMutableURLRequest requestWithURL:url];
    urlReq.HTTPMethod = method.uppercaseString;
    double timeoutS = numArg(req, @"timeout_s", 120.0);
    if (timeoutS <= 0) timeoutS = 120.0;
    urlReq.timeoutInterval = timeoutS;
    urlReq.cachePolicy = NSURLRequestReloadIgnoringLocalCacheData;

    BOOL hasContentType = NO;
    id headersObj = req[@"headers"];
    if ([headersObj isKindOfClass:[NSDictionary class]]) {
        for (id k in (NSDictionary *)headersObj) {
            if (![k isKindOfClass:[NSString class]]) continue;
            id v = ((NSDictionary *)headersObj)[k];
            NSString *vs = [v isKindOfClass:[NSString class]] ? v : [v description];
            if (!vs) continue;
            if ([k caseInsensitiveCompare:@"Content-Type"] == NSOrderedSame) hasContentType = YES;
            [urlReq setValue:vs forHTTPHeaderField:k];
        }
    }

    NSString *tempUploadPath = nil;
    NSData *bodyData = nil;
    id multipartObj = req[@"multipart"];
    NSString *bodyB64 = strArg(req, @"body_base64");

    if ([multipartObj isKindOfClass:[NSDictionary class]]) {
        NSDictionary *mp = (NSDictionary *)multipartObj;
        NSString *boundary = strArg(mp, @"boundary");
        id partsObj = mp[@"parts"];
        if (!boundary.length || ![partsObj isKindOfClass:[NSArray class]]) {
            respondError(rid, @"bad_request", @"multipart invalide");
            return;
        }
        NSString *tmp = [NSTemporaryDirectory() stringByAppendingPathComponent:[NSString stringWithFormat:@"plume-upload-%@.tmp", [NSUUID UUID].UUIDString]];
        if (![[NSFileManager defaultManager] createFileAtPath:tmp contents:nil attributes:nil]) {
            respondError(rid, @"io", @"Impossible de créer le fichier temporaire");
            return;
        }
        NSFileHandle *fh = [NSFileHandle fileHandleForWritingAtPath:tmp];
        if (!fh) {
            unlink(tmp.UTF8String);
            respondError(rid, @"io", @"Impossible d'ouvrir le fichier temporaire");
            return;
        }
        BOOL writeOK = YES;
        NSString *ioMsg = nil;
        @try {
            for (id partObj in (NSArray *)partsObj) {
                if (![partObj isKindOfClass:[NSDictionary class]]) continue;
                NSDictionary *part = (NSDictionary *)partObj;
                NSString *name = strArg(part, @"name");
                if (!name.length) { writeOK = NO; ioMsg = @"Champ multipart sans nom"; break; }
                NSString *path = strArg(part, @"path");
                if (path.length) {
                    NSString *filename = strArg(part, @"filename") ?: path.lastPathComponent;
                    NSString *ctype = strArg(part, @"content_type") ?: @"application/octet-stream";
                    NSString *head = [NSString stringWithFormat:@"--%@\r\nContent-Disposition: form-data; name=\"%@\"; filename=\"%@\"\r\nContent-Type: %@\r\n\r\n", boundary, mpEscape(name), mpEscape(filename), ctype];
                    [fh writeData:[head dataUsingEncoding:NSUTF8StringEncoding]];
                    NSFileHandle *src = [NSFileHandle fileHandleForReadingAtPath:path];
                    if (!src) { writeOK = NO; ioMsg = @"Fichier multipart introuvable"; break; }
                    NSData *chunk = nil;
                    while ((chunk = [src readDataOfLength:262144]).length > 0) {
                        [fh writeData:chunk];
                    }
                    [src closeFile];
                    [fh writeData:[@"\r\n" dataUsingEncoding:NSUTF8StringEncoding]];
                } else {
                    id valObj = part[@"value"];
                    NSString *value = [valObj isKindOfClass:[NSString class]] ? valObj : (valObj ? [valObj description] : @"");
                    NSString *head = [NSString stringWithFormat:@"--%@\r\nContent-Disposition: form-data; name=\"%@\"\r\n\r\n", boundary, mpEscape(name)];
                    [fh writeData:[head dataUsingEncoding:NSUTF8StringEncoding]];
                    [fh writeData:[value dataUsingEncoding:NSUTF8StringEncoding]];
                    [fh writeData:[@"\r\n" dataUsingEncoding:NSUTF8StringEncoding]];
                }
            }
            if (writeOK) {
                NSString *tail = [NSString stringWithFormat:@"--%@--\r\n", boundary];
                [fh writeData:[tail dataUsingEncoding:NSUTF8StringEncoding]];
            }
        } @catch (NSException *ex) {
            writeOK = NO;
            ioMsg = @"Erreur d'écriture du corps multipart";
        }
        @try { [fh closeFile]; } @catch (__unused NSException *ex) {}
        if (!writeOK) {
            unlink(tmp.UTF8String);
            respondError(rid, @"bad_request", ioMsg ?: @"multipart invalide");
            return;
        }
        tempUploadPath = tmp;
        if (!hasContentType) {
            [urlReq setValue:[NSString stringWithFormat:@"multipart/form-data; boundary=%@", boundary] forHTTPHeaderField:@"Content-Type"];
        }
    } else if (bodyB64.length > 0) {
        NSData *decoded = [[NSData alloc] initWithBase64EncodedString:bodyB64 options:0];
        if (!decoded) { respondError(rid, @"bad_request", @"body_base64 invalide"); return; }
        bodyData = decoded;
    }

    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.URLCache = nil;
    cfg.HTTPCookieStorage = nil;
    cfg.HTTPShouldSetCookies = NO;
    cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    cfg.timeoutIntervalForRequest = timeoutS;
    cfg.timeoutIntervalForResource = timeoutS;

    HTTPDelegate *delegate = [[HTTPDelegate alloc] init];
    delegate.sem = dispatch_semaphore_create(0);
    NSOperationQueue *opq = [[NSOperationQueue alloc] init];
    opq.maxConcurrentOperationCount = 1;
    NSURLSession *session = [NSURLSession sessionWithConfiguration:cfg delegate:delegate delegateQueue:opq];

    NSURLSessionTask *task = nil;
    if (tempUploadPath) {
        task = [session uploadTaskWithRequest:urlReq fromFile:[NSURL fileURLWithPath:tempUploadPath]];
    } else if (bodyData) {
        task = [session uploadTaskWithRequest:urlReq fromData:bodyData];
    } else {
        task = [session dataTaskWithRequest:urlReq];
    }
    [task resume];

    long waitResult = dispatch_semaphore_wait(delegate.sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)((timeoutS + 10.0) * NSEC_PER_SEC)));
    if (waitResult != 0) {
        [session invalidateAndCancel];
        if (tempUploadPath) unlink(tempUploadPath.UTF8String);
        respondError(rid, @"network", @"Délai dépassé");
        return;
    }
    [session finishTasksAndInvalidate];
    if (tempUploadPath) unlink(tempUploadPath.UTF8String);

    if (delegate.error && !delegate.response) {
        respondError(rid, @"network", httpErrorMessage(delegate.error));
        return;
    }
    NSHTTPURLResponse *resp = delegate.response;
    if (!resp) {
        respondError(rid, @"network", delegate.error ? httpErrorMessage(delegate.error) : @"Réponse absente");
        return;
    }
    NSMutableDictionary *outHeaders = [NSMutableDictionary dictionary];
    [resp.allHeaderFields enumerateKeysAndObjectsUsingBlock:^(id key, id obj, BOOL *stop) {
        NSString *ks = [key isKindOfClass:[NSString class]] ? key : [key description];
        NSString *vs = [obj isKindOfClass:[NSString class]] ? obj : [obj description];
        if (ks && vs) outHeaders[ks] = vs;
    }];
    NSData *body = delegate.data ?: [NSData data];
    NSInteger status = resp.statusCode;
    if (status < 0) status = 0;
    if (status > 65535) status = 65535;
    NSMutableDictionary *fields = [NSMutableDictionary dictionary];
    fields[@"status"] = @((unsigned short)status);
    fields[@"headers"] = outHeaders;
    if (isValidUTF8(body)) {
        fields[@"body"] = [[NSString alloc] initWithData:body encoding:NSUTF8StringEncoding] ?: @"";
    } else {
        NSString *b64 = [body base64EncodedStringWithOptions:0];
        fields[@"body"] = b64;
        fields[@"body_base64"] = b64;
    }
    respondFields(rid, fields);
}

#pragma mark - Core Audio utilitaires

static AudioDeviceID defaultOutputDevice(void) {
    AudioDeviceID dev = kAudioObjectUnknown;
    UInt32 size = sizeof(dev);
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, &dev) != noErr) return kAudioObjectUnknown;
    return dev;
}

static AudioDeviceID defaultInputDevice(void) {
    AudioDeviceID dev = kAudioObjectUnknown;
    UInt32 size = sizeof(dev);
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, &dev) != noErr) return kAudioObjectUnknown;
    return dev;
}

static NSString *deviceUIDForID(AudioDeviceID dev) {
    if (dev == kAudioObjectUnknown) return nil;
    CFStringRef uid = NULL;
    UInt32 size = sizeof(uid);
    AudioObjectPropertyAddress addr = {kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(dev, &addr, 0, NULL, &size, &uid) != noErr || !uid) return nil;
    return (__bridge_transfer NSString *)uid;
}

static NSString *deviceNameForID(AudioDeviceID dev) {
    if (dev == kAudioObjectUnknown) return nil;
    CFStringRef name = NULL;
    UInt32 size = sizeof(name);
    AudioObjectPropertyAddress addr = {kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(dev, &addr, 0, NULL, &size, &name) != noErr || !name) return nil;
    return (__bridge_transfer NSString *)name;
}

static AudioDeviceID deviceIDForUID(NSString *uid) {
    if (!uid.length) return kAudioObjectUnknown;
    AudioDeviceID dev = kAudioObjectUnknown;
    CFStringRef uidRef = (__bridge CFStringRef)uid;
    AudioValueTranslation tr = { &uidRef, sizeof(uidRef), &dev, sizeof(dev) };
    UInt32 size = sizeof(tr);
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, &tr) != noErr) return kAudioObjectUnknown;
    return dev;
}

static BOOL deviceHasInput(AudioDeviceID dev) {
    AudioObjectPropertyAddress addr = {kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &addr, 0, NULL, &size) != noErr || size == 0) return NO;
    AudioBufferList *abl = (AudioBufferList *)malloc(size);
    if (!abl) return NO;
    BOOL has = NO;
    if (AudioObjectGetPropertyData(dev, &addr, 0, NULL, &size, abl) == noErr) {
        for (UInt32 i = 0; i < abl->mNumberBuffers; i++) {
            if (abl->mBuffers[i].mNumberChannels > 0) { has = YES; break; }
        }
    }
    free(abl);
    return has;
}

static NSArray<NSNumber *> *allAudioDeviceIDs(void) {
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, NULL, &size) != noErr || size == 0) return @[];
    UInt32 count = size / sizeof(AudioDeviceID);
    AudioDeviceID *ids = (AudioDeviceID *)malloc(size);
    if (!ids) return @[];
    NSMutableArray<NSNumber *> *out = [NSMutableArray array];
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, ids) == noErr) {
        UInt32 got = size / sizeof(AudioDeviceID);
        if (got > count) got = count;
        for (UInt32 i = 0; i < got; i++) [out addObject:@(ids[i])];
    }
    free(ids);
    return out;
}

static void handleAudioInputs(id rid) {
    NSString *defaultUID = deviceUIDForID(defaultInputDevice());
    NSMutableArray *devices = [NSMutableArray array];
    for (NSNumber *n in allAudioDeviceIDs()) {
        AudioDeviceID dev = (AudioDeviceID)n.unsignedIntValue;
        if (!deviceHasInput(dev)) continue;
        NSString *uid = deviceUIDForID(dev);
        if (!uid.length) continue;
        NSString *name = deviceNameForID(dev) ?: uid;
        BOOL isDefault = defaultUID.length && [uid isEqualToString:defaultUID];
        [devices addObject:@{@"uid": uid, @"name": name, @"is_default": @(isDefault)}];
    }
    respondFields(rid, @{@"devices": devices});
}

#pragma mark - Enregistreur

static const uint32_t kPlumeSampleRate = 16000;

static double pcmRMS(NSData *data);
static AVAudioPCMBuffer *convertTo16kMonoInt16(AVAudioPCMBuffer *inBuf, AVAudioFormat *inFormat);

@interface PlumeRecorder : NSObject
@property (nonatomic, strong) dispatch_queue_t queue;
@property (nonatomic, strong) dispatch_queue_t ioQueue;
@property (nonatomic) BOOL active;
@property (nonatomic) BOOL micEnabled;
@property (nonatomic) BOOL systemEnabled;
@property (nonatomic, copy) NSString *sessionDir;
@property (nonatomic, copy) NSString *micUID;
@property (nonatomic) uint64_t startMs;
@property (nonatomic) int micFd;
@property (nonatomic) int sysFd;
@property (nonatomic) uint64_t micBytes;
@property (nonatomic) uint64_t sysBytes;
@property (nonatomic, strong) NSMutableData *micPending;
@property (nonatomic, strong) NSMutableData *sysPending;
@property (nonatomic) uint64_t lastFsyncMs;
@property (nonatomic) uint64_t lastWroteMs;
@property (nonatomic) uint64_t lastElapsedMs;
@property (nonatomic) uint64_t lastMicBytes;
@property (nonatomic) uint64_t lastSysBytes;
@property (nonatomic, strong) dispatch_source_t timer;
@property (nonatomic, strong) AVAudioEngine *engine;
@property (nonatomic, strong) id micObserver;
@property (nonatomic) AudioObjectID tapID;
@property (nonatomic) AudioObjectID aggID;
@property (nonatomic) AudioDeviceIOProcID ioProc;
@property (nonatomic, copy) AudioObjectPropertyListenerBlock outputListener;
@property (nonatomic) BOOL micWarnFallback;
@property (nonatomic) BOOL micWarnUnavailable;
@property (nonatomic) BOOL sysWarned;
@end

@implementation PlumeRecorder

- (instancetype)init {
    self = [super init];
    if (self) {
        _queue = dispatch_queue_create("plume.recorder", DISPATCH_QUEUE_SERIAL);
        _ioQueue = dispatch_queue_create("plume.recorder.io", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(_ioQueue, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));
        _micFd = -1;
        _sysFd = -1;
        _tapID = kAudioObjectUnknown;
        _aggID = kAudioObjectUnknown;
        _micPending = [NSMutableData data];
        _sysPending = [NSMutableData data];
        _micBytes = 0;
        _sysBytes = 0;
    }
    return self;
}

- (void)warnMicFallback {
    if (self.micWarnFallback) return;
    self.micWarnFallback = YES;
    emitEvent(@"record_warning", @{@"kind": @"mic_fallback", @"message": @"Le micro choisi est indisponible, le micro système est utilisé."});
}

- (void)warnMicUnavailable {
    if (self.micWarnUnavailable) return;
    self.micWarnUnavailable = YES;
    emitEvent(@"record_warning", @{@"kind": @"mic_unavailable", @"message": @"Le micro n'est pas accessible."});
}

- (void)warnSystemUnavailable {
    if (self.sysWarned) return;
    self.sysWarned = YES;
    emitEvent(@"record_warning", @{@"kind": @"system_unavailable", @"message": @"Le son du système n'est pas accessible."});
}

- (void)appendMicData:(NSData *)d {
    if (!d.length) return;
    @synchronized (self) {
        [self.micPending appendData:d];
    }
}

- (void)appendSysData:(NSData *)d {
    if (!d.length) return;
    @synchronized (self) {
        [self.sysPending appendData:d];
    }
}

- (void)startWithRequest:(NSDictionary *)req reply:(void (^)(BOOL ok, NSString *code, NSString *message))reply {
    dispatch_async(self.queue, ^{
        if (self.active) {
            reply(NO, @"already_recording", @"Un enregistrement est déjà en cours");
            return;
        }
        NSString *dir = strArg(req, @"session_dir");
        if (!dir.length) {
            reply(NO, @"bad_request", @"session_dir requis");
            return;
        }
        [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
        NSString *micPath = [dir stringByAppendingPathComponent:@"mic.pcm"];
        NSString *sysPath = [dir stringByAppendingPathComponent:@"system.pcm"];
        int mfd = open(micPath.UTF8String, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        int sfd = open(sysPath.UTF8String, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (mfd < 0 || sfd < 0) {
            if (mfd >= 0) close(mfd);
            if (sfd >= 0) close(sfd);
            reply(NO, @"io", @"Impossible d'ouvrir les fichiers de session");
            return;
        }
        self.sessionDir = dir;
        self.micEnabled = boolArg(req, @"mic_enabled", NO);
        self.systemEnabled = boolArg(req, @"system_enabled", NO);
        self.micUID = strArg(req, @"mic_uid");
        self.micFd = mfd;
        self.sysFd = sfd;
        self.micBytes = 0;
        self.sysBytes = 0;
        self.lastMicBytes = 0;
        self.lastSysBytes = 0;
        self.lastElapsedMs = 0;
        @synchronized (self) {
            self.micPending = [NSMutableData data];
            self.sysPending = [NSMutableData data];
        }
        self.micWarnFallback = NO;
        self.micWarnUnavailable = NO;
        self.sysWarned = NO;
        self.startMs = nowMs();
        self.lastFsyncMs = self.startMs;
        self.lastWroteMs = self.startMs;
        self.active = YES;

        if (self.systemEnabled) [self addOutputListener];

        self.timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, self.queue);
        dispatch_source_set_timer(self.timer, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), 100 * NSEC_PER_MSEC, 20 * NSEC_PER_MSEC);
        __weak PlumeRecorder *weakSelf = self;
        dispatch_source_set_event_handler(self.timer, ^{
            [weakSelf tick];
        });
        dispatch_resume(self.timer);

        reply(YES, nil, nil);

        dispatch_async(self.queue, ^{
            if (!self.active) return;
            if (self.micEnabled) [self setupMic];
            if (self.systemEnabled) [self setupSystem];
        });
    });
}

- (void)stopWithReply:(void (^)(uint64_t elapsedMs, uint64_t micBytes, uint64_t sysBytes))reply {
    dispatch_async(self.queue, ^{
        if (!self.active) {
            reply(self.lastElapsedMs, self.lastMicBytes, self.lastSysBytes);
            return;
        }
        self.active = NO;
        if (self.timer) {
            dispatch_source_cancel(self.timer);
            self.timer = nil;
        }
        [self teardownMic];
        [self teardownSystem];

        NSData *micChunk = nil;
        NSData *sysChunk = nil;
        @synchronized (self) {
            micChunk = [self.micPending copy];
            sysChunk = [self.sysPending copy];
            [self.micPending setLength:0];
            [self.sysPending setLength:0];
        }
        if (micChunk.length && self.micFd >= 0) {
            if (writeAll(self.micFd, micChunk.bytes, micChunk.length)) self.micBytes += micChunk.length;
        }
        if (sysChunk.length && self.sysFd >= 0) {
            if (writeAll(self.sysFd, sysChunk.bytes, sysChunk.length)) self.sysBytes += sysChunk.length;
        }
        if (self.micFd >= 0) { fsync(self.micFd); close(self.micFd); self.micFd = -1; }
        if (self.sysFd >= 0) { fsync(self.sysFd); close(self.sysFd); self.sysFd = -1; }

        uint64_t elapsed = nowMs() - self.startMs;
        self.lastElapsedMs = elapsed;
        self.lastMicBytes = self.micBytes;
        self.lastSysBytes = self.sysBytes;
        reply(elapsed, self.micBytes, self.sysBytes);
    });
}

- (void)tick {
    if (!self.active) return;
    NSData *micChunk = nil;
    NSData *sysChunk = nil;
    @synchronized (self) {
        micChunk = [self.micPending copy];
        sysChunk = [self.sysPending copy];
        [self.micPending setLength:0];
        [self.sysPending setLength:0];
    }
    uint64_t t = nowMs();
    BOOL wrote = NO;
    if (micChunk.length && self.micFd >= 0) {
        if (writeAll(self.micFd, micChunk.bytes, micChunk.length)) {
            self.micBytes += micChunk.length;
            wrote = YES;
        }
    }
    if (sysChunk.length && self.sysFd >= 0) {
        if (writeAll(self.sysFd, sysChunk.bytes, sysChunk.length)) {
            self.sysBytes += sysChunk.length;
            wrote = YES;
        }
    }
    if (wrote) self.lastWroteMs = t;
    if (t - self.lastFsyncMs >= 500) {
        if (self.micFd >= 0) fsync(self.micFd);
        if (self.sysFd >= 0) fsync(self.sysFd);
        self.lastFsyncMs = t;
    }
    double micLevel = pcmRMS(micChunk);
    double sysLevel = pcmRMS(sysChunk);
    if (!isfinite(micLevel) || micLevel < 0) micLevel = 0;
    if (micLevel > 1) micLevel = 1;
    if (!isfinite(sysLevel) || sysLevel < 0) sysLevel = 0;
    if (sysLevel > 1) sysLevel = 1;
    emitEvent(@"record_levels", @{
        @"elapsed_ms": @(t - self.startMs),
        @"mic_level": @(micLevel),
        @"system_level": @(sysLevel),
    });
}

#pragma mark Micro

- (void)setupMic {
    if (!self.active || !self.micEnabled || self.engine) return;
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] != AVAuthorizationStatusAuthorized) {
        [self warnMicUnavailable];
        return;
    }
    AVAudioEngine *engine = [[AVAudioEngine alloc] init];
    AVAudioInputNode *input = engine.inputNode;
    AudioUnit au = input.audioUnit;
    BOOL fellBack = NO;
    if (self.micUID.length > 0) {
        AudioDeviceID dev = deviceIDForUID(self.micUID);
        if (dev == kAudioObjectUnknown || !au) {
            if (dev == kAudioObjectUnknown) fellBack = YES;
        } else {
            OSStatus st = AudioUnitSetProperty(au, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &dev, sizeof(dev));
            if (st != noErr) fellBack = YES;
        }
    }
    if (fellBack) [self warnMicFallback];

    AVAudioFormat *fmt = [input inputFormatForBus:0];
    if (!fmt || fmt.sampleRate <= 0 || fmt.channelCount == 0) {
        fmt = [input outputFormatForBus:0];
    }
    if (!fmt || fmt.sampleRate <= 0 || fmt.channelCount == 0) {
        [self warnMicUnavailable];
        [engine stop];
        return;
    }

    __weak PlumeRecorder *weakSelf = self;
    @try {
        [input installTapOnBus:0 bufferSize:4096 format:fmt block:^(AVAudioPCMBuffer * _Nonnull buffer, AVAudioTime * _Nonnull when) {
            (void)when;
            PlumeRecorder *s = weakSelf;
            if (!s || !s.active) return;
            AVAudioPCMBuffer *out = convertTo16kMonoInt16(buffer, fmt);
            if (out && out.frameLength > 0 && out.int16ChannelData) {
                NSData *d = [NSData dataWithBytes:out.int16ChannelData[0] length:out.frameLength * sizeof(int16_t)];
                [s appendMicData:d];
            }
        }];
    } @catch (NSException *ex) {
        [self warnMicUnavailable];
        [engine stop];
        return;
    }

    self.micObserver = [[NSNotificationCenter defaultCenter] addObserverForName:AVAudioEngineConfigurationChangeNotification object:engine queue:nil usingBlock:^(NSNotification *note) {
        (void)note;
        __strong PlumeRecorder *s = weakSelf;
        if (!s) return;
        dispatch_async(s.queue, ^{
            if (!s.active) return;
            [s rebuildMic];
        });
    }];

    [engine prepare];
    NSError *err = nil;
    if (![engine startAndReturnError:&err]) {
        [self warnMicUnavailable];
        [self teardownMic];
        return;
    }
    self.engine = engine;
}

- (void)teardownMic {
    if (self.micObserver) {
        [[NSNotificationCenter defaultCenter] removeObserver:self.micObserver];
        self.micObserver = nil;
    }
    if (self.engine) {
        AVAudioEngine *e = self.engine;
        self.engine = nil;
        @try { [e.inputNode removeTapOnBus:0]; } @catch (__unused NSException *ex) {}
        [e stop];
    }
}

- (void)rebuildMic {
    if (!self.active) return;
    [self teardownMic];
    if (self.micEnabled) [self setupMic];
}

#pragma mark Son du système

- (void)addOutputListener {
    if (self.outputListener) return;
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    __weak PlumeRecorder *weakSelf = self;
    AudioObjectPropertyListenerBlock blk = ^(UInt32 inNumberAddresses, const AudioObjectPropertyAddress *inAddresses) {
        (void)inNumberAddresses;
        (void)inAddresses;
        __strong PlumeRecorder *s = weakSelf;
        if (!s) return;
        dispatch_async(s.queue, ^{
            if (!s.active || !s.systemEnabled) return;
            [s rebuildSystem];
        });
    };
    self.outputListener = blk;
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &addr, self.queue, blk);
}

- (void)removeOutputListener {
    if (!self.outputListener) return;
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &addr, self.queue, self.outputListener);
    self.outputListener = nil;
}

- (void)teardownSystemInternal {
    if (self.aggID != kAudioObjectUnknown) {
        if (self.ioProc) {
            AudioDeviceStop(self.aggID, self.ioProc);
            AudioDeviceDestroyIOProcID(self.aggID, self.ioProc);
            self.ioProc = NULL;
        }
        AudioHardwareDestroyAggregateDevice(self.aggID);
        self.aggID = kAudioObjectUnknown;
    }
    if (self.tapID != kAudioObjectUnknown) {
        AudioHardwareDestroyProcessTap(self.tapID);
        self.tapID = kAudioObjectUnknown;
    }
}

- (void)teardownSystem {
    [self removeOutputListener];
    [self teardownSystemInternal];
}

- (void)rebuildSystem {
    if (!self.active) return;
    [self teardownSystemInternal];
    if (self.systemEnabled) [self setupSystem];
}

- (void)setupSystem {
    if (!self.active || !self.systemEnabled || self.aggID != kAudioObjectUnknown) return;
    if (@available(macOS 14.2, *)) {
        AudioDeviceID outDev = defaultOutputDevice();
        NSString *outUID = deviceUIDForID(outDev);
        CATapDescription *desc = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[]];
        if (!desc) { [self warnSystemUnavailable]; return; }
        desc.UUID = [NSUUID UUID];
        desc.name = @"Plume System Audio";
        desc.privateTap = YES;
        desc.muteBehavior = CATapUnmuted;

        AudioObjectID tapID = kAudioObjectUnknown;
        OSStatus st = AudioHardwareCreateProcessTap(desc, &tapID);
        if (st != noErr || tapID == kAudioObjectUnknown) {
            [self warnSystemUnavailable];
            return;
        }
        AudioStreamBasicDescription asbd;
        UInt32 sz = sizeof(asbd);
        AudioObjectPropertyAddress fa = {kAudioTapPropertyFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        st = AudioObjectGetPropertyData(tapID, &fa, 0, NULL, &sz, &asbd);
        if (st != noErr || sz < sizeof(asbd)) {
            AudioHardwareDestroyProcessTap(tapID);
            [self warnSystemUnavailable];
            return;
        }
        AVAudioFormat *tapFmt = [[AVAudioFormat alloc] initWithStreamDescription:&asbd];
        if (!tapFmt) {
            AudioHardwareDestroyProcessTap(tapID);
            [self warnSystemUnavailable];
            return;
        }

        NSString *tapUID = desc.UUID.UUIDString;
        NSMutableDictionary *agg = [NSMutableDictionary dictionary];
        agg[@"name"] = @"Plume System Aggregate";
        agg[@"uid"] = [NSUUID UUID].UUIDString;
        agg[@"private"] = @YES;
        agg[@"stacked"] = @NO;
        agg[@"tapautostart"] = @NO;
        if (outUID.length) {
            agg[@"master"] = outUID;
            agg[@"subdevices"] = @[@{@"uid": outUID}];
        }
        agg[@"taps"] = @[@{@"uid": tapUID, @"drift": @YES}];

        AudioObjectID aggID = kAudioObjectUnknown;
        st = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)agg, &aggID);
        if (st != noErr || aggID == kAudioObjectUnknown) {
            AudioHardwareDestroyProcessTap(tapID);
            [self warnSystemUnavailable];
            return;
        }

        __weak PlumeRecorder *weakSelf = self;
        AudioDeviceIOProcID procID = NULL;
        st = AudioDeviceCreateIOProcIDWithBlock(&procID, aggID, self.ioQueue, ^(const AudioTimeStamp *inNow, const AudioBufferList *inInputData, const AudioTimeStamp *inInputTime, AudioBufferList *outOutputData, const AudioTimeStamp *inOutputTime) {
            (void)inNow; (void)inInputTime; (void)outOutputData; (void)inOutputTime;
            PlumeRecorder *s = weakSelf;
            if (!s || !s.active) return;
            if (inInputData && inInputData->mNumberBuffers > 0) {
                [s handleSystemABL:inInputData format:tapFmt];
            }
        });
        if (st != noErr || !procID) {
            AudioHardwareDestroyAggregateDevice(aggID);
            AudioHardwareDestroyProcessTap(tapID);
            [self warnSystemUnavailable];
            return;
        }

        st = AudioDeviceStart(aggID, procID);
        if (st != noErr) {
            AudioDeviceDestroyIOProcID(aggID, procID);
            AudioHardwareDestroyAggregateDevice(aggID);
            AudioHardwareDestroyProcessTap(tapID);
            [self warnSystemUnavailable];
            return;
        }
        self.tapID = tapID;
        self.aggID = aggID;
        self.ioProc = procID;
    } else {
        [self warnSystemUnavailable];
    }
}

- (void)handleSystemABL:(const AudioBufferList *)abl format:(AVAudioFormat *)format {
    const AudioStreamBasicDescription *asbd = format.streamDescription;
    if (!asbd || asbd->mBytesPerFrame == 0) return;
    if (abl->mNumberBuffers == 0) return;
    const AudioBuffer *b0 = &abl->mBuffers[0];
    if (!b0->mData || b0->mDataByteSize == 0) return;
    AVAudioFrameCount frames = (AVAudioFrameCount)(b0->mDataByteSize / asbd->mBytesPerFrame);
    if (frames == 0) return;
    AVAudioPCMBuffer *pcm = [[AVAudioPCMBuffer alloc] initWithPCMFormat:format frameCapacity:frames];
    if (!pcm) return;
    pcm.frameLength = frames;
    const AudioBufferList *dabl = pcm.audioBufferList;
    UInt32 n = MIN(abl->mNumberBuffers, dabl->mNumberBuffers);
    for (UInt32 i = 0; i < n; i++) {
        void *src = abl->mBuffers[i].mData;
        void *dst = dabl->mBuffers[i].mData;
        if (!src || !dst) continue;
        size_t bytes = (size_t)abl->mBuffers[i].mDataByteSize;
        if (dabl->mBuffers[i].mDataByteSize > 0) bytes = MIN(bytes, (size_t)dabl->mBuffers[i].mDataByteSize);
        else bytes = MIN(bytes, (size_t)frames * asbd->mBytesPerFrame);
        memcpy(dst, src, bytes);
    }
    AVAudioPCMBuffer *out = convertTo16kMonoInt16(pcm, format);
    if (out && out.frameLength > 0 && out.int16ChannelData) {
        NSData *d = [NSData dataWithBytes:out.int16ChannelData[0] length:out.frameLength * sizeof(int16_t)];
        [self appendSysData:d];
    }
}

@end

static double pcmRMS(NSData *data) {
    const uint8_t *p = (const uint8_t *)data.bytes;
    NSUInteger n = data.length / 2;
    if (n == 0 || !p) return 0.0;
    double sum = 0.0;
    for (NSUInteger i = 0; i < n; i++) {
        int16_t v = (int16_t)((uint16_t)p[2 * i] | ((uint16_t)p[2 * i + 1] << 8));
        double f = (double)v / 32768.0;
        sum += f * f;
    }
    double r = sqrt(sum / (double)n);
    if (!isfinite(r) || r < 0) return 0.0;
    if (r > 1.0) return 1.0;
    return r;
}

static AVAudioPCMBuffer *convertTo16kMonoInt16(AVAudioPCMBuffer *inBuf, AVAudioFormat *inFormat) {
    if (!inBuf || !inFormat || inBuf.frameLength == 0 || inFormat.sampleRate <= 0) return nil;
    AVAudioFormat *outFmt = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatInt16 sampleRate:(double)kPlumeSampleRate channels:1 interleaved:YES];
    if (!outFmt) return nil;
    double ratio = (double)kPlumeSampleRate / inFormat.sampleRate;
    AVAudioFrameCount cap = (AVAudioFrameCount)ceil((double)inBuf.frameLength * ratio) + 256;
    if (cap < 256) cap = 256;
    AVAudioPCMBuffer *out = [[AVAudioPCMBuffer alloc] initWithPCMFormat:outFmt frameCapacity:cap];
    if (!out) return nil;
    AVAudioConverter *conv = [[AVAudioConverter alloc] initFromFormat:inFormat toFormat:outFmt];
    if (!conv) return nil;
    __block BOOL supplied = NO;
    NSError *err = nil;
    AVAudioConverterOutputStatus st = [conv convertToBuffer:out error:&err withInputFromBlock:^AVAudioBuffer * _Nullable(AVAudioPacketCount inNumberOfPackets, AVAudioConverterInputStatus * _Nonnull outStatus) {
        (void)inNumberOfPackets;
        if (!supplied) {
            supplied = YES;
            *outStatus = AVAudioConverterInputStatus_HaveData;
            return inBuf;
        }
        *outStatus = AVAudioConverterInputStatus_EndOfStream;
        return nil;
    }];
    if (st == AVAudioConverterOutputStatus_Error) return nil;
    if (out.frameLength == 0) return nil;
    return out;
}

static PlumeRecorder *gRecorder;

#pragma mark - Détection des applications qui utilisent le micro

static NSArray<NSDictionary *> *listMicProcesses(void) {
    AudioObjectPropertyAddress addr = {kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, NULL, &size) != noErr || size == 0) return @[];
    UInt32 n = size / sizeof(AudioObjectID);
    AudioObjectID *objs = (AudioObjectID *)malloc(size);
    if (!objs) return @[];
    NSMutableArray<NSDictionary *> *out = [NSMutableArray array];
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, objs) == noErr) {
        UInt32 got = size / sizeof(AudioObjectID);
        if (got > n) got = n;
        pid_t me = getpid();
        for (UInt32 i = 0; i < got; i++) {
            AudioObjectID obj = objs[i];
            UInt32 running = 0;
            UInt32 rsize = sizeof(running);
            AudioObjectPropertyAddress aIn = {kAudioProcessPropertyIsRunningInput, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            if (AudioObjectGetPropertyData(obj, &aIn, 0, NULL, &rsize, &running) != noErr || !running) continue;
            pid_t pid = 0;
            UInt32 psize = sizeof(pid);
            AudioObjectPropertyAddress aPid = {kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            if (AudioObjectGetPropertyData(obj, &aPid, 0, NULL, &psize, &pid) != noErr) continue;
            if (pid == me || pid <= 0) continue;
            CFStringRef bid = NULL;
            UInt32 bsize = sizeof(bid);
            AudioObjectPropertyAddress aBid = {kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            NSString *bundleID = @"";
            if (AudioObjectGetPropertyData(obj, &aBid, 0, NULL, &bsize, &bid) == noErr && bid) {
                bundleID = (__bridge_transfer NSString *)bid;
            }
            if (!bundleID) bundleID = @"";
            NSString *name = bundleID;
            if (bundleID.length) {
                NSURL *appURL = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:bundleID];
                if (appURL) {
                    NSString *n2 = appURL.lastPathComponent.stringByDeletingPathExtension;
                    if (n2.length) name = n2;
                }
            }
            if (!name.length) name = [NSString stringWithFormat:@"pid %d", (int)pid];
            [out addObject:@{@"bundle_id": bundleID, @"name": name, @"pid": @((int)pid)}];
        }
    }
    free(objs);
    [out sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        NSComparisonResult r = [a[@"bundle_id"] compare:b[@"bundle_id"]];
        if (r != NSOrderedSame) return r;
        return [a[@"pid"] compare:b[@"pid"]];
    }];
    return out;
}

static dispatch_queue_t gDetectQueue;
static dispatch_source_t gDetectTimer;
static NSArray *gLastMicApps;

static void handleDetectStart(id rid) {
    if (gDetectTimer) {
        respondFields(rid, @{});
        return;
    }
    if (!gDetectQueue) gDetectQueue = dispatch_queue_create("plume.detect", DISPATCH_QUEUE_SERIAL);
    gLastMicApps = nil;
    gDetectTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, gDetectQueue);
    dispatch_source_set_timer(gDetectTimer, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), 500 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(gDetectTimer, ^{
        NSArray *apps = listMicProcesses();
        if (!gLastMicApps || ![gLastMicApps isEqualToArray:apps]) {
            gLastMicApps = apps;
            emitEvent(@"mic_processes", @{@"apps": apps});
        }
    });
    dispatch_resume(gDetectTimer);
    respondFields(rid, @{});
    dispatch_async(gDetectQueue, ^{
        if (!gDetectTimer) return;
        NSArray *apps = listMicProcesses();
        if (!gLastMicApps || ![gLastMicApps isEqualToArray:apps]) {
            gLastMicApps = apps;
            emitEvent(@"mic_processes", @{@"apps": apps});
        }
    });
}

static void handleDetectStop(id rid) {
    if (gDetectTimer) {
        dispatch_source_cancel(gDetectTimer);
        gDetectTimer = nil;
    }
    gLastMicApps = nil;
    respondFields(rid, @{});
}

#pragma mark - Raccourcis clavier globaux et Échap

static const int64_t PLUME_EVENT_MAGIC = 0x504C4D45;

// Le tap clavier unique vit sur son propre fil et protège cet état par gTapLock.
typedef struct {
    bool used;
    UInt32 keyCode;
    CGKeyCode macKey;
    UInt32 carbonMods;
    CGEventFlags cgMods;
    bool pressed;
    CGKeyCode pressedKey;
} PlumeTapBinding;

static NSLock *gTapLock;
static CFMachPortRef gTap;
static CFRunLoopSourceRef gTapSource;
static CFRunLoopRef gTapRunLoop;
static dispatch_semaphore_t gTapReady;
static dispatch_semaphore_t gTapStopped;
static NSThread *gTapThread;
static PlumeTapBinding gBindings[2];
static bool gEscapeMonitor;
static bool gEscapePressed;

static const CGEventFlags kPlumeTapModMask =
    kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskCommand | kCGEventFlagMaskShift;

static int plumeSlotIndex(NSString *slot) {
    if ([slot isEqualToString:@"dictation"]) return 0;
    if ([slot isEqualToString:@"meeting"]) return 1;
    return -1;
}

// Codes virtuels Carbon courants ; sous macOS, le code clavier CGEvent partage les mêmes
// codes physiques ANSI que Carbon pour les touches constantes (49 Espace, 15 R, etc.).
static BOOL plumeCarbonKeySupported(UInt32 kc) {
    if (kc <= 50) return YES;
    switch (kc) {
        case 51: case 53:
        case 64: case 65: case 67: case 69: case 71: case 72: case 73: case 74:
        case 75: case 76: case 78: case 79: case 80: case 81: case 82: case 83:
        case 84: case 85: case 86: case 87: case 88: case 89: case 90: case 91:
        case 92: case 93: case 94: case 95: case 96: case 97: case 98: case 99:
        case 100: case 101: case 102: case 103: case 104: case 105: case 106: case 107:
        case 109: case 111: case 113: case 114: case 115: case 116: case 117: case 118:
        case 119: case 120: case 121: case 122: case 123: case 124: case 125: case 126:
            return YES;
        default:
            return NO;
    }
}

static CGKeyCode plumePhysicalKeyForCarbon(UInt32 kc) {
    return plumeCarbonKeySupported(kc) ? (CGKeyCode)kc : (CGKeyCode)0xFFFF;
}

static CGEventFlags plumeCGFlagsFromCarbon(UInt32 carbon) {
    CGEventFlags flags = 0;
    if (carbon & 4096u) flags |= kCGEventFlagMaskControl;
    if (carbon & 2048u) flags |= kCGEventFlagMaskAlternate;
    if (carbon & 256u) flags |= kCGEventFlagMaskCommand;
    if (carbon & 512u) flags |= kCGEventFlagMaskShift;
    return flags;
}

static UInt32 plumeCarbonModsFromSystem(UInt32 raw) {
    UInt32 carbon = 0;
    if (raw & (1u << 20)) carbon |= 256u;  // NSEvent Command
    if (raw & (1u << 17)) carbon |= 512u;  // NSEvent Shift
    if (raw & (1u << 19)) carbon |= 2048u; // NSEvent Option
    if (raw & (1u << 18)) carbon |= 4096u; // NSEvent Control
    if (carbon == 0) {
        if (raw & 256u) carbon |= 256u;
        if (raw & 512u) carbon |= 512u;
        if (raw & 2048u) carbon |= 2048u;
        if (raw & 4096u) carbon |= 4096u;
    }
    return carbon;
}

static BOOL plumeSystemHotkeyConflict(UInt32 keyCode, UInt32 carbonMods) {
    CFPropertyListRef pref = CFPreferencesCopyAppValue(CFSTR("AppleSymbolicHotKeys"), CFSTR("com.apple.symbolichotkeys"));
    if (pref) {
        if (CFGetTypeID(pref) == CFDictionaryGetTypeID()) {
            NSDictionary *hotkeys = (__bridge_transfer NSDictionary *)pref;
            for (id entryKey in hotkeys) {
                id entry = hotkeys[entryKey];
                if (![entry isKindOfClass:[NSDictionary class]]) continue;
                id enabled = entry[@"enabled"];
                if (![enabled isKindOfClass:[NSNumber class]] || ![(NSNumber *)enabled boolValue]) continue;
                id value = entry[@"value"];
                if (![value isKindOfClass:[NSDictionary class]]) continue;
                id parameters = value[@"parameters"];
                if (![parameters isKindOfClass:[NSArray class]] || [(NSArray *)parameters count] < 3) continue;
                NSArray *params = (NSArray *)parameters;
                if (![params[1] isKindOfClass:[NSNumber class]] || ![params[2] isKindOfClass:[NSNumber class]]) continue;
                UInt32 sysKey = [(NSNumber *)params[1] unsignedIntValue];
                UInt32 sysMods = plumeCarbonModsFromSystem([(NSNumber *)params[2] unsignedIntValue]);
                if (sysKey == keyCode && sysMods == carbonMods) return YES;
            }
        } else {
            CFRelease(pref);
        }
    }
    static UInt32 tempCounter = 1;
    EventHotKeyID hkid;
    hkid.signature = 'PLUM';
    hkid.id = 0x7F000000u | (tempCounter++ & 0xFFFFu);
    EventHotKeyRef ref = NULL;
    OSStatus st = RegisterEventHotKey(keyCode, carbonMods, hkid, GetApplicationEventTarget(), 0, &ref);
    if (st != noErr || !ref) return YES;
    UnregisterEventHotKey(ref);
    return NO;
}

static void plumeTapThreadMain(void);

static BOOL startPlumeTap(void) {
    [gTapLock lock];
    if (gTap != NULL) {
        [gTapLock unlock];
        return YES;
    }
    if (!AXIsProcessTrusted()) {
        [gTapLock unlock];
        return NO;
    }
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    dispatch_semaphore_t stopped = dispatch_semaphore_create(0);
    gTapReady = ready;
    gTapStopped = stopped;
    gBindings[0].pressed = false;
    gBindings[1].pressed = false;
    gEscapePressed = false;
    NSThread *thread = [[NSThread alloc] initWithBlock:^{
        plumeTapThreadMain();
    }];
    thread.name = @"plume-tap";
    gTapThread = thread;
    [gTapLock unlock];

    [thread start];
    dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
    [gTapLock lock];
    BOOL ok = (gTap != NULL);
    [gTapLock unlock];
    return ok;
}

static void stopPlumeTapNow(void) {
    dispatch_semaphore_t stopped = nil;
    [gTapLock lock];
    if (gTapRunLoop != NULL) {
        CFRunLoopStop(gTapRunLoop);
        stopped = gTapStopped;
    }
    [gTapLock unlock];
    if (stopped) {
        dispatch_semaphore_wait(stopped, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
    }
}

static void stopPlumeTapIfIdle(void) {
    [gTapLock lock];
    bool needed = gBindings[0].used || gBindings[1].used || gEscapeMonitor;
    [gTapLock unlock];
    if (!needed) stopPlumeTapNow();
}

static CGEventRef plumeTapHandleEvent(CGEventType type, CGEventRef ev) {
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        [gTapLock lock];
        CFMachPortRef tap = gTap;
        gBindings[0].pressed = false;
        gBindings[1].pressed = false;
        gEscapePressed = false;
        [gTapLock unlock];
        if (tap) CGEventTapEnable(tap, true);
        return ev;
    }
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return ev;
    if (ev == NULL) return ev;
    if (CGEventGetIntegerValueField(ev, kCGEventSourceUserData) == PLUME_EVENT_MAGIC) return ev;
    pid_t sourcePid = (pid_t)CGEventGetIntegerValueField(ev, kCGEventSourceUnixProcessID);
    if (sourcePid == getpid()) return ev;

    CGKeyCode keycode = (CGKeyCode)CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode);
    CGEventFlags physical = CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & kPlumeTapModMask;
    CGEventFlags eventMods = CGEventGetFlags(ev) & kPlumeTapModMask;
    CGEventFlags mods = physical | eventMods;
    BOOL nakedEscape = (mods & kPlumeTapModMask) == 0;
    BOOL repeat = CGEventGetIntegerValueField(ev, kCGKeyboardEventAutorepeat) != 0;

    BOOL consume = NO;
    BOOL emitEscapeDown = NO;
    BOOL emitEscapeUp = NO;
    int hotkeyIndex = -1;
    BOOL hotkeyPressed = NO;

    [gTapLock lock];
    if (type == kCGEventKeyDown) {
        if (keycode == 53 && nakedEscape) {
            if (gEscapeMonitor) {
                if (!gEscapePressed && !repeat) {
                    gEscapePressed = true;
                    emitEscapeDown = YES;
                    consume = YES;
                } else if (gEscapePressed || repeat) {
                    consume = YES;
                }
            }
        }
        if (!consume) {
            for (int i = 0; i < 2; i++) {
                PlumeTapBinding *b = &gBindings[i];
                if (!b->used || keycode != b->macKey) continue;
                if (b->pressed) {
                    consume = YES;
                    break;
                }
                if (repeat) continue;
                if (mods == b->cgMods) {
                    b->pressed = true;
                    b->pressedKey = keycode;
                    hotkeyIndex = i;
                    hotkeyPressed = YES;
                    consume = YES;
                    break;
                }
            }
        }
    } else {
        if (keycode == 53 && gEscapePressed) {
            gEscapePressed = false;
            // Le relâchement reste consommé pour l'appui déjà consommé, mais aucun événement
            // n'est émis si le moniteur a été désactivé entre-temps.
            emitEscapeUp = gEscapeMonitor;
            consume = YES;
        } else {
            for (int i = 0; i < 2; i++) {
                PlumeTapBinding *b = &gBindings[i];
                if (b->used && b->pressed && b->pressedKey == keycode) {
                    b->pressed = false;
                    hotkeyIndex = i;
                    hotkeyPressed = NO;
                    consume = YES;
                    break;
                }
            }
        }
    }
    [gTapLock unlock];

    if (emitEscapeDown) emitEvent(@"escape", @{@"pressed": @YES, @"repeat": @NO});
    else if (emitEscapeUp) emitEvent(@"escape", @{@"pressed": @NO, @"repeat": @NO});
    if (hotkeyIndex >= 0) {
        NSString *slot = hotkeyIndex == 0 ? @"dictation" : @"meeting";
        emitEvent(@"hotkey", @{@"slot": slot, @"phase": hotkeyPressed ? @"pressed" : @"released", @"repeat": @NO});
    }
    return consume ? NULL : ev;
}

static CGEventRef plumeTapCallback(CGEventTapProxy proxy, CGEventType type, CGEventRef ev, void *refcon) {
    (void)proxy;
    (void)refcon;
    @autoreleasepool {
        return plumeTapHandleEvent(type, ev);
    }
}

static void plumeTapThreadMain(void) {
    @autoreleasepool {
        CFRunLoopRef rl = CFRunLoopGetCurrent();
        // kCGEventTapDisabledByTimeout et kCGEventTapDisabledByUserInput ne sont pas des bits de
        // masque (valeurs sentinelles) : le tap les reçoit toujours dans le callback.
        CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
                           CGEventMaskBit(kCGEventFlagsChanged);
        CFMachPortRef tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
                                             kCGEventTapOptionDefault, mask,
                                             plumeTapCallback, NULL);
        CFRunLoopSourceRef source = tap ? CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0) : NULL;
        if (!tap || !source) {
            if (source) CFRelease(source);
            if (tap) CFRelease(tap);
            dispatch_semaphore_t ready = nil;
            [gTapLock lock];
            gTapThread = nil;
            ready = gTapReady;
            [gTapLock unlock];
            if (ready) dispatch_semaphore_signal(ready);
            return;
        }
        dispatch_semaphore_t ready = nil;
        [gTapLock lock];
        gTap = tap;
        gTapSource = source;
        gTapRunLoop = (CFRunLoopRef)CFRetain(rl);
        ready = gTapReady;
        [gTapLock unlock];

        CFRunLoopAddSource(rl, source, kCFRunLoopCommonModes);
        CGEventTapEnable(tap, true);
        if (ready) dispatch_semaphore_signal(ready);
        CFRunLoopRun();

        [gTapLock lock];
        CFMachPortRef tapOut = gTap;
        CFRunLoopSourceRef sourceOut = gTapSource;
        CFRunLoopRef runLoopOut = gTapRunLoop;
        dispatch_semaphore_t stopped = gTapStopped;
        gTap = NULL;
        gTapSource = NULL;
        gTapRunLoop = NULL;
        gTapThread = nil;
        gBindings[0].pressed = false;
        gBindings[1].pressed = false;
        gEscapePressed = false;
        [gTapLock unlock];

        if (sourceOut) CFRunLoopRemoveSource(rl, sourceOut, kCFRunLoopCommonModes);
        if (tapOut) {
            CGEventTapEnable(tapOut, false);
            CFMachPortInvalidate(tapOut);
            CFRelease(tapOut);
        }
        if (sourceOut) CFRelease(sourceOut);
        if (runLoopOut) CFRelease(runLoopOut);
        if (stopped) dispatch_semaphore_signal(stopped);
    }
}

static void respondAccessibilityError(id rid, BOOL escapeFields, BOOL accessibility) {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"id"] = rid ?: [NSNull null];
    d[@"ok"] = @NO;
    d[@"error"] = @"accessibility";
    d[@"message"] = @"Autorise l'accessibilité pour utiliser le raccourci global.";
    if (escapeFields) {
        d[@"enabled"] = @NO;
        d[@"accessibility"] = @(accessibility);
        d[@"global"] = @NO;
    }
    sendJSONObject(d);
}

static void handleHotKeyRegister(NSDictionary *req, id rid) {
    NSString *slot = strArg(req, @"slot");
    int idx = plumeSlotIndex(slot);
    if (idx < 0) {
        respondError(rid, @"bad_request", @"slot invalide");
        return;
    }
    id keyObj = req[@"key_code"];
    id modObj = req[@"modifiers"];
    if (![keyObj isKindOfClass:[NSNumber class]] || ![modObj isKindOfClass:[NSNumber class]]) {
        respondError(rid, @"hotkey_failed", @"Touche non prise en charge");
        return;
    }
    double keyValue = [(NSNumber *)keyObj doubleValue];
    double modValue = [(NSNumber *)modObj doubleValue];
    if (keyValue < 0 || keyValue > 4294967295.0 || keyValue != floor(keyValue)) {
        respondError(rid, @"hotkey_failed", @"Touche non prise en charge");
        return;
    }
    UInt32 keyCode = (UInt32)keyValue;
    CGKeyCode macKey = plumePhysicalKeyForCarbon(keyCode);
    if (macKey == 0xFFFF) {
        respondError(rid, @"hotkey_failed", @"Touche non prise en charge");
        return;
    }
    if (modValue < 0 || modValue > 4294967295.0 || modValue != floor(modValue)) {
        respondError(rid, @"hotkey_failed", @"Un modificateur est requis");
        return;
    }
    UInt32 carbonMods = (UInt32)modValue & (256u | 512u | 2048u | 4096u);
    if (carbonMods == 0) {
        respondError(rid, @"hotkey_failed", @"Un modificateur est requis");
        return;
    }
    if (!AXIsProcessTrusted()) {
        respondAccessibilityError(rid, NO, NO);
        return;
    }

    int other = idx == 0 ? 1 : 0;
    BOOL conflict = NO;
    [gTapLock lock];
    if (gBindings[other].used && gBindings[other].keyCode == keyCode && gBindings[other].carbonMods == carbonMods) {
        conflict = YES;
    }
    [gTapLock unlock];
    if (conflict) {
        NSString *otherName = other == 0 ? @"la dictée" : @"les réunions";
        respondError(rid, @"hotkey_conflict", [NSString stringWithFormat:@"Ce raccourci est déjà utilisé pour %@.", otherName]);
        return;
    }
    if (plumeSystemHotkeyConflict(keyCode, carbonMods)) {
        respondError(rid, @"hotkey_taken", @"Ce raccourci est déjà utilisé par le système.");
        return;
    }
    if (!startPlumeTap()) {
        if (!AXIsProcessTrusted()) respondAccessibilityError(rid, NO, NO);
        else respondError(rid, @"hotkey_failed", @"Service des raccourcis indisponible");
        return;
    }

    CGEventFlags cgMods = plumeCGFlagsFromCarbon(carbonMods);
    [gTapLock lock];
    PlumeTapBinding *b = &gBindings[idx];
    b->used = true;
    b->keyCode = keyCode;
    b->macKey = macKey;
    b->carbonMods = carbonMods;
    b->cgMods = cgMods;
    b->pressed = false;
    b->pressedKey = 0;
    [gTapLock unlock];
    respondFields(rid, @{@"slot": slot, @"key_code": @(keyCode), @"modifiers": @(carbonMods)});
}

static void handleHotKeyUnregister(NSDictionary *req, id rid) {
    NSString *slot = strArg(req, @"slot");
    if (!slot.length) { respondError(rid, @"bad_request", @"slot requis"); return; }
    int idx = plumeSlotIndex(slot);
    if (idx >= 0) {
        [gTapLock lock];
        memset(&gBindings[idx], 0, sizeof(gBindings[idx]));
        [gTapLock unlock];
    }
    stopPlumeTapIfIdle();
    respondFields(rid, @{});
}

static void handleEscapeMonitor(NSDictionary *req, id rid) {
    BOOL enabled = boolArg(req, @"enabled", NO);
    if (enabled) {
        if (!AXIsProcessTrusted()) {
            [gTapLock lock];
            gEscapeMonitor = false;
            [gTapLock unlock];
            stopPlumeTapIfIdle();
            respondAccessibilityError(rid, YES, NO);
            return;
        }
        [gTapLock lock];
        gEscapeMonitor = true;
        [gTapLock unlock];
        if (!startPlumeTap()) {
            [gTapLock lock];
            gEscapeMonitor = false;
            [gTapLock unlock];
            stopPlumeTapIfIdle();
            respondAccessibilityError(rid, YES, AXIsProcessTrusted());
            return;
        }
    } else {
        [gTapLock lock];
        gEscapeMonitor = false;
        [gTapLock unlock];
        stopPlumeTapIfIdle();
    }
    BOOL ax = AXIsProcessTrusted();
    bool active = false;
    bool tapRunning = false;
    [gTapLock lock];
    active = gEscapeMonitor;
    tapRunning = (gTap != NULL);
    [gTapLock unlock];
    BOOL global = active && tapRunning;
    respondFields(rid, @{@"enabled": @(active), @"accessibility": @(ax), @"global": @(global)});
}

#pragma mark - Presse-papiers et collage

static const NSUInteger kPlumeMaxPasteBytes = 16u * 1024u * 1024u;
static dispatch_queue_t gPasteQueue;

static BOOL isProtectedPasteboardType(NSString *type) {
    if (!type.length) return NO;
    if ([type isEqualToString:@"org.nspasteboard.ConcealedType"] ||
        [type isEqualToString:@"org.nspasteboard.TransientType"] ||
        [type isEqualToString:@"org.nspasteboard.AutoGeneratedType"] ||
        [type isEqualToString:NSFilesPromisePboardType] ||
        [type isEqualToString:@"com.apple.pasteboard.promised-file-url"] ||
        [type isEqualToString:@"com.apple.pasteboard.promised-file-content-type"]) {
        return YES;
    }
    NSString *lower = type.lowercaseString;
    return [lower containsString:@"onepassword"] || [lower containsString:@"password"];
}

static void respondPasteResult(id rid, BOOL pasted, NSString *reason, BOOL restored, BOOL leftText) {
    respondFields(rid, @{
        @"pasted": @(pasted),
        @"reason": reason ?: @"",
        @"restored": @(restored),
        @"left_text": @(leftText),
    });
}

static void handleTargetCapture(id rid) {
    NSRunningApplication *front = [NSWorkspace sharedWorkspace].frontmostApplication;
    pid_t myPid = [[NSRunningApplication currentApplication] processIdentifier];
    if (!front || front.processIdentifier == myPid) {
        respondError(rid, @"no_target", @"Aucune application active.");
        return;
    }
    respondFields(rid, @{@"target": @{
        @"platform": @"mac",
        @"pid": @(front.processIdentifier),
        @"bundle_id": front.bundleIdentifier ?: @"",
        @"name": front.localizedName ?: @"",
    }});
}

// Copie tous les types de tous les items dans la borne de 16 Mio.
static NSArray<NSDictionary<NSString *, NSData *> *> *snapshotPasteboard(NSPasteboard *pb, NSUInteger *outItemCount, NSString **outReason) {
    NSArray<NSPasteboardItem *> *items = pb.pasteboardItems ?: @[];
    NSMutableArray<NSDictionary<NSString *, NSData *> *> *saved = [NSMutableArray array];
    NSUInteger total = 0;
    for (NSPasteboardItem *item in items) {
        NSMutableDictionary<NSString *, NSData *> *types = [NSMutableDictionary dictionary];
        for (NSPasteboardType t in item.types) {
            if (isProtectedPasteboardType(t)) {
                if (outReason) *outReason = @"clipboard_protected";
                return nil;
            }
            NSData *d = [item dataForType:t];
            if (!d) {
                if (outReason) *outReason = @"snapshot_failed";
                return nil;
            }
            if (d.length > kPlumeMaxPasteBytes - total) {
                if (outReason) *outReason = @"clipboard_too_large";
                return nil;
            }
            total += d.length;
            types[t] = d;
        }
        if (types.count) [saved addObject:types];
    }
    if (outItemCount) *outItemCount = items.count;
    return saved;
}

static BOOL restorePasteboard(NSPasteboard *pb, NSArray<NSDictionary<NSString *, NSData *> *> *saved, NSUInteger itemCount) {
    [pb clearContents];
    if (saved.count != itemCount) return NO;
    if (itemCount == 0) return YES;
    NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray arrayWithCapacity:saved.count];
    for (NSDictionary<NSString *, NSData *> *types in saved) {
        NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
        for (NSString *t in types) {
            if (![item setData:types[t] forType:t]) return NO;
        }
        [items addObject:item];
    }
    if (![pb writeObjects:items]) return NO;
    return pb.pasteboardItems.count == itemCount;
}

static void handleClipboardSet(NSDictionary *req, id rid) {
    NSString *text = strArg(req, @"text");
    if (text == nil) { respondError(rid, @"bad_request", @"text requis"); return; }
    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    if (![pb setString:text forType:NSPasteboardTypeString]) {
        respondError(rid, @"clipboard_failed", @"Impossible d'écrire dans le presse-papiers");
        return;
    }
    respondFields(rid, @{@"change_count": @(pb.changeCount)});
}

static void handleClipboardGet(NSDictionary *req, id rid) {
    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    NSString *text = [pb stringForType:NSPasteboardTypeString];
    respondFields(rid, @{@"text": text ?: @""});
}

static void handlePasteText(NSDictionary *req, id rid) {
    NSString *text = strArg(req, @"text");
    if (text == nil) { respondError(rid, @"bad_request", @"text requis"); return; }
    if (text.length == 0) {
        respondPasteResult(rid, NO, @"empty", NO, NO);
        return;
    }
    if ([text lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > kPlumeMaxPasteBytes) {
        respondPasteResult(rid, NO, @"too_large", NO, NO);
        return;
    }

    id targetObj = req[@"target"];
    if (targetObj && ![targetObj isKindOfClass:[NSNull class]]) {
        id pidObj = [targetObj isKindOfClass:[NSDictionary class]] ? ((NSDictionary *)targetObj)[@"pid"] : nil;
        if (![pidObj isKindOfClass:[NSNumber class]] || [(NSNumber *)pidObj intValue] <= 0) {
            respondPasteResult(rid, NO, @"target_gone", NO, NO);
            return;
        }
        pid_t targetPid = (pid_t)[(NSNumber *)pidObj intValue];
        NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:targetPid];
        if (!app || app.isTerminated) {
            respondPasteResult(rid, NO, @"target_gone", NO, NO);
            return;
        }
        [app activateWithOptions:NSApplicationActivateIgnoringOtherApps];
        uint64_t deadline = nowMs() + 500;
        for (;;) {
            NSRunningApplication *front = [NSWorkspace sharedWorkspace].frontmostApplication;
            if (front && front.processIdentifier == targetPid) break;
            if (nowMs() >= deadline) {
                respondPasteResult(rid, NO, @"target_gone", NO, NO);
                return;
            }
            usleep(10000);
        }
    }

    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    for (NSPasteboardType t in pb.types ?: @[]) {
        if (isProtectedPasteboardType(t)) {
            respondPasteResult(rid, NO, @"clipboard_protected", NO, NO);
            return;
        }
    }
    NSUInteger itemCount = 0;
    NSString *snapshotReason = nil;
    NSArray<NSDictionary<NSString *, NSData *> *> *saved = snapshotPasteboard(pb, &itemCount, &snapshotReason);
    if (!saved) {
        respondPasteResult(rid, NO, snapshotReason ?: @"snapshot_failed", NO, NO);
        return;
    }
    BOOL wantRestore = boolArg(req, @"restore", YES);

    [pb clearContents];
    if (![pb setString:text forType:NSPasteboardTypeString]) {
        BOOL restored = restorePasteboard(pb, saved, itemCount);
        respondPasteResult(rid, NO, @"inject_failed", restored, NO);
        return;
    }
    NSInteger setCount = pb.changeCount;

    const CGEventFlags modsMask = kCGEventFlagMaskCommand | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate | kCGEventFlagMaskShift;
    uint64_t modDeadline = nowMs() + 400;
    while ((CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) & modsMask) != 0) {
        if (nowMs() >= modDeadline) {
            respondPasteResult(rid, NO, @"modifiers_held", NO, YES);
            return;
        }
        usleep(10000);
    }

    if (!AXIsProcessTrusted()) {
        respondPasteResult(rid, NO, @"accessibility", NO, YES);
        return;
    }

    BOOL injected = NO;
    CGEventSourceRef src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    if (src) {
        CGEventRef down = CGEventCreateKeyboardEvent(src, (CGKeyCode)9, true);
        CGEventRef up = CGEventCreateKeyboardEvent(src, (CGKeyCode)9, false);
        if (down && up) {
            CGEventSetFlags(down, kCGEventFlagMaskCommand);
            CGEventSetFlags(up, kCGEventFlagMaskCommand);
            CGEventSetIntegerValueField(down, kCGEventSourceUserData, PLUME_EVENT_MAGIC);
            CGEventSetIntegerValueField(up, kCGEventSourceUserData, PLUME_EVENT_MAGIC);
            CGEventPost(kCGSessionEventTap, down);
            CGEventPost(kCGSessionEventTap, up);
            injected = YES;
        }
        if (down) CFRelease(down);
        if (up) CFRelease(up);
        CFRelease(src);
    }
    if (!injected) {
        respondPasteResult(rid, NO, @"inject_failed", NO, YES);
        return;
    }

    usleep(180000);
    BOOL restored = NO;
    BOOL leftText = NO;
    NSString *reason = @"";
    if (!wantRestore) {
        leftText = YES;
    } else if (pb.changeCount != setCount) {
        reason = @"clipboard_changed";
    } else {
        restored = restorePasteboard(pb, saved, itemCount);
        if (!restored) reason = @"restore_failed";
    }
    respondPasteResult(rid, YES, reason, restored, leftText);
}

#pragma mark - Pastille

@interface PillPanel : NSPanel
@end
@implementation PillPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

@interface PillView : NSView
@property (nonatomic) float level;
@property (nonatomic) uint64_t durationMs;
@property (nonatomic, copy) NSString *statusText;
@end

@implementation PillView

- (BOOL)isFlipped { return NO; }

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:b xRadius:22 yRadius:22];
    [[NSColor colorWithSRGBRed:0.08 green:0.08 blue:0.09 alpha:0.93] setFill];
    [bg fill];

    float level = self.level;
    if (!isfinite(level) || level < 0) level = 0;
    if (level > 1) level = 1;

    const CGFloat maxBarH = 24.0;
    const CGFloat minBarH = 4.0;
    const CGFloat barW = 3.5;
    const CGFloat gap = 3.5;
    CGFloat barsTotalW = 5 * barW + 4 * gap;
    CGFloat barsX = 20.0;
    CGFloat midY = self.statusText.length ? b.size.height - 30.0 : b.size.height / 2.0;
    CGFloat pattern[5] = { 0.55, 0.85, 1.0, 0.8, 0.55 };
    for (int i = 0; i < 5; i++) {
        CGFloat frac = (level - (CGFloat)i * 0.16) / 0.28;
        if (frac < 0) frac = 0;
        if (frac > 1) frac = 1;
        CGFloat h = minBarH + frac * (maxBarH - minBarH) * pattern[i];
        NSRect bar = NSMakeRect(barsX + (CGFloat)i * (barW + gap), midY - h / 2.0, barW, h);
        NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:bar xRadius:barW / 2.0 yRadius:barW / 2.0];
        CGFloat alpha = frac > 0.02 ? 0.95 : 0.32;
        [[NSColor colorWithWhite:1.0 alpha:alpha] setFill];
        [p fill];
    }

    uint64_t totalSec = self.durationMs / 1000ULL;
    unsigned long long mm = totalSec / 60ULL;
    unsigned long long ss = totalSec % 60ULL;
    NSString *dur = [NSString stringWithFormat:@"%02llu:%02llu", mm, ss];
    NSDictionary *durAttrs = @{
        NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:16 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.95],
    };
    NSSize durSize = [dur sizeWithAttributes:durAttrs];
    CGFloat durX = barsX + barsTotalW + 12.0;
    CGFloat durY = self.statusText.length ? (b.size.height - 30.0 - durSize.height / 2.0) : (b.size.height - durSize.height) / 2.0;
    [dur drawAtPoint:NSMakePoint(durX, durY) withAttributes:durAttrs];

    if (self.statusText.length) {
        NSDictionary *txtAttrs = @{
            NSFontAttributeName: [NSFont systemFontOfSize:11 weight:NSFontWeightRegular],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.66],
        };
        NSRect tr = NSMakeRect(durX, 8.0, b.size.width - durX - 16.0, 16.0);
        [self.statusText drawWithRect:tr options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine attributes:txtAttrs];
    }
}

@end

static PillPanel *gPillPanel;
static PillView *gPillView;

static void layoutPill(void) {
    if (!gPillPanel || !gPillView) return;
    CGFloat w = 150.0;
    CGFloat h = 56.0;
    if (gPillView.statusText.length) {
        NSDictionary *txtAttrs = @{ NSFontAttributeName: [NSFont systemFontOfSize:11 weight:NSFontWeightRegular] };
        NSSize ts = [gPillView.statusText sizeWithAttributes:txtAttrs];
        w = MAX(176.0, MIN(360.0, 20.0 + 38.0 + 12.0 + ts.width + 20.0));
        h = 64.0;
    }
    NSScreen *screen = [NSScreen screens].firstObject ?: [NSScreen mainScreen];
    NSRect sf = screen ? screen.frame : NSMakeRect(0, 0, 1440, 900);
    CGFloat x = sf.origin.x + (sf.size.width - w) / 2.0;
    CGFloat y = sf.origin.y + 80.0;
    [gPillPanel setFrame:NSMakeRect(x, y, w, h) display:YES];
    [gPillView setFrame:NSMakeRect(0, 0, w, h)];
    [gPillView setNeedsDisplay:YES];
}

static void ensurePillPanel(void) {
    if (gPillPanel) return;
    NSRect initial = NSMakeRect(0, 0, 150, 56);
    PillPanel *p = [[PillPanel alloc] initWithContentRect:initial styleMask:(NSWindowStyleMaskNonactivatingPanel | NSWindowStyleMaskBorderless) backing:NSBackingStoreBuffered defer:NO];
    p.opaque = NO;
    p.backgroundColor = [NSColor clearColor];
    p.hasShadow = YES;
    p.level = NSStatusWindowLevel;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    p.hidesOnDeactivate = NO;
    p.ignoresMouseEvents = YES;
    p.releasedWhenClosed = NO;
    p.movable = NO;
    PillView *v = [[PillView alloc] initWithFrame:initial];
    v.wantsLayer = YES;
    v.layer.backgroundColor = [NSColor clearColor].CGColor;
    p.contentView = v;
    gPillPanel = p;
    gPillView = v;
}

static void handlePillShow(id rid) {
    ensurePillPanel();
    layoutPill();
    [gPillPanel orderFrontRegardless];
    [gPillView setNeedsDisplay:YES];
    respondFields(rid, @{});
}

static void handlePillUpdate(NSDictionary *req, id rid) {
    ensurePillPanel();
    double level = numArg(req, @"level", 0);
    if (!isfinite(level)) level = 0;
    if (level < 0) level = 0;
    if (level > 1) level = 1;
    gPillView.level = (float)level;
    double dur = numArg(req, @"duration_ms", 0);
    if (!isfinite(dur) || dur < 0) dur = 0;
    gPillView.durationMs = (uint64_t)dur;
    NSString *text = strArg(req, @"text");
    gPillView.statusText = text ?: @"";
    layoutPill();
    if (!gPillPanel.isVisible) [gPillPanel orderFrontRegardless];
    [gPillView setNeedsDisplay:YES];
    respondFields(rid, @{});
}

static void handlePillHide(id rid) {
    if (gPillPanel) [gPillPanel orderOut:nil];
    respondFields(rid, @{});
}

#pragma mark - Empêcher la veille

static IOPMAssertionID gSleepAssertion = kIOPMNullAssertionID;

static void handlePreventSleep(NSDictionary *req, id rid) {
    BOOL enabled = boolArg(req, @"enabled", NO);
    if (enabled) {
        if (gSleepAssertion == kIOPMNullAssertionID) {
            IOReturn r = IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn, CFSTR("Plume recording"), &gSleepAssertion);
            if (r != kIOReturnSuccess) {
                gSleepAssertion = kIOPMNullAssertionID;
                respondError(rid, @"io", [NSString stringWithFormat:@"Impossible d'empêcher la veille (code %d)", (int)r]);
                return;
            }
        }
    } else {
        if (gSleepAssertion != kIOPMNullAssertionID) {
            IOPMAssertionRelease(gSleepAssertion);
            gSleepAssertion = kIOPMNullAssertionID;
        }
    }
    respondFields(rid, @{@"enabled": @(enabled)});
}

#pragma mark - Import audio

static void handleImportAudio(NSDictionary *req, id rid) {
    NSString *src = strArg(req, @"src_path");
    NSString *dst = strArg(req, @"dst_pcm_path");
    if (!src.length || !dst.length) {
        respondError(rid, @"bad_request", @"src_path et dst_pcm_path requis");
        return;
    }
    if (![[NSFileManager defaultManager] fileExistsAtPath:src]) {
        respondError(rid, @"unsupported_media", @"Fichier introuvable");
        return;
    }
    NSURL *url = [NSURL fileURLWithPath:src];
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:@{AVURLAssetPreferPreciseDurationAndTimingKey: @YES}];
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSArray<AVAssetTrack *> *tracks = nil;
    [asset loadTracksWithMediaType:AVMediaTypeAudio completionHandler:^(NSArray<AVAssetTrack *> *t, NSError *e) {
        (void)e;
        tracks = t;
        dispatch_semaphore_signal(sem);
    }];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 30LL * NSEC_PER_SEC)) != 0) {
        respondError(rid, @"unsupported_media", @"Lecture du fichier trop longue");
        return;
    }
    AVAssetTrack *track = tracks.firstObject;
    if (!track) {
        respondError(rid, @"unsupported_media", @"Aucune piste audio lisible");
        return;
    }
    NSError *err = nil;
    AVAssetReader *reader = [[AVAssetReader alloc] initWithAsset:asset error:&err];
    if (!reader) {
        respondError(rid, @"unsupported_media", @"Format non pris en charge");
        return;
    }
    NSDictionary *settings = @{
        AVFormatIDKey: @(kAudioFormatLinearPCM),
        AVSampleRateKey: @((double)kPlumeSampleRate),
        AVNumberOfChannelsKey: @1,
        AVLinearPCMBitDepthKey: @16,
        AVLinearPCMIsFloatKey: @NO,
        AVLinearPCMIsBigEndianKey: @NO,
        AVLinearPCMIsNonInterleaved: @NO,
    };
    AVAssetReaderTrackOutput *output = [[AVAssetReaderTrackOutput alloc] initWithTrack:track outputSettings:settings];
    output.alwaysCopiesSampleData = NO;
    if (![reader canAddOutput:output]) {
        respondError(rid, @"unsupported_media", @"Format non pris en charge");
        return;
    }
    [reader addOutput:output];
    if (![reader startReading]) {
        respondError(rid, @"unsupported_media", @"Lecture du fichier impossible");
        return;
    }
    int fd = open(dst.UTF8String, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        [reader cancelReading];
        respondError(rid, @"io", @"Impossible d'écrire le fichier de sortie");
        return;
    }
    uint64_t total = 0;
    BOOL writeOK = YES;
    uint8_t *chunkBuf = (uint8_t *)malloc(65536);
    if (!chunkBuf) {
        close(fd);
        [reader cancelReading];
        unlink(dst.UTF8String);
        respondError(rid, @"io", @"Mémoire insuffisante");
        return;
    }
    while (reader.status == AVAssetReaderStatusReading) {
        CMSampleBufferRef sb = [output copyNextSampleBuffer];
        if (!sb) break;
        CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
        if (bb) {
            size_t len = CMBlockBufferGetDataLength(bb);
            size_t off = 0;
            while (off < len) {
                size_t chunk = MIN((size_t)65536, len - off);
                if (CMBlockBufferCopyDataBytes(bb, off, chunk, chunkBuf) != kCMBlockBufferNoErr) { writeOK = NO; break; }
                if (!writeAll(fd, chunkBuf, chunk)) { writeOK = NO; break; }
                off += chunk;
            }
            if (writeOK) total += len;
        }
        CFRelease(sb);
        if (!writeOK) break;
    }
    free(chunkBuf);
    AVAssetReaderStatus finalStatus = reader.status;
    if (finalStatus == AVAssetReaderStatusReading) [reader cancelReading];
    if (!writeOK || finalStatus == AVAssetReaderStatusFailed || finalStatus == AVAssetReaderStatusCancelled) {
        close(fd);
        unlink(dst.UTF8String);
        respondError(rid, @"unsupported_media", @"Décodage audio impossible");
        return;
    }
    if (total == 0) {
        close(fd);
        unlink(dst.UTF8String);
        respondError(rid, @"unsupported_media", @"Piste audio vide");
        return;
    }
    fsync(fd);
    close(fd);
    uint64_t durationMs = total / 32ULL; // 32000 octets par seconde (s16le mono 16 kHz)
    respondFields(rid, @{@"duration_ms": @(durationMs), @"bytes": @(total)});
}

#pragma mark - Sons système

static void handleSoundPlay(NSDictionary *req, id rid) {
    NSString *kind = strArg(req, @"kind");
    NSString *name = [kind isEqualToString:@"stop"] ? @"Pop" : @"Tink";
    NSSound *s = [NSSound soundNamed:name];
    BOOL played = NO;
    if (s) {
        played = [s play];
    }
    respondFields(rid, @{@"played": @(played)});
}

#pragma mark - Répartition des commandes

static void dispatchCommand(NSDictionary *req) {
    id rid = req[@"id"];
    NSString *cmd = strArg(req, @"cmd");
    if (!cmd.length) {
        respondError(rid, @"bad_request", @"cmd requis");
        return;
    }

    if ([cmd isEqualToString:@"ping"]) {
        respondFields(rid, @{
            @"version": @"0.1.0",
            @"macos": [NSProcessInfo processInfo].operatingSystemVersionString ?: @"",
        });
        return;
    }
    if ([cmd isEqualToString:@"permissions.status"]) {
        handlePermissionsStatus(rid);
        return;
    }

    // Commandes UI / thread principal
    if ([cmd isEqualToString:@"permissions.request"]) {
        dispatch_async(dispatch_get_main_queue(), ^{ handlePermissionsRequest(req, rid); });
        return;
    }
    if ([cmd isEqualToString:@"open_settings"]) {
        dispatch_async(dispatch_get_main_queue(), ^{ handleOpenSettings(req, rid); });
        return;
    }
    if ([cmd hasPrefix:@"pill."]) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if ([cmd isEqualToString:@"pill.show"]) handlePillShow(rid);
            else if ([cmd isEqualToString:@"pill.update"]) handlePillUpdate(req, rid);
            else if ([cmd isEqualToString:@"pill.hide"]) handlePillHide(rid);
            else respondError(rid, @"unknown_command", @"Commande inconnue");
        });
        return;
    }
    if ([cmd hasPrefix:@"hotkey."]) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if ([cmd isEqualToString:@"hotkey.register"]) handleHotKeyRegister(req, rid);
            else if ([cmd isEqualToString:@"hotkey.unregister"]) handleHotKeyUnregister(req, rid);
            else respondError(rid, @"unknown_command", @"Commande inconnue");
        });
        return;
    }
    if ([cmd isEqualToString:@"escape.monitor"]) {
        dispatch_async(dispatch_get_main_queue(), ^{ handleEscapeMonitor(req, rid); });
        return;
    }
    if ([cmd isEqualToString:@"sound.play"]) {
        dispatch_async(dispatch_get_main_queue(), ^{ handleSoundPlay(req, rid); });
        return;
    }
    if ([cmd isEqualToString:@"target.capture"]) {
        dispatch_async(dispatch_get_main_queue(), ^{ handleTargetCapture(rid); });
        return;
    }

    // Enregistrement
    if ([cmd isEqualToString:@"record.start"]) {
        [gRecorder startWithRequest:req reply:^(BOOL ok, NSString *code, NSString *message) {
            if (ok) respondFields(rid, @{});
            else respondError(rid, code, message);
        }];
        return;
    }
    if ([cmd isEqualToString:@"record.stop"]) {
        [gRecorder stopWithReply:^(uint64_t elapsedMs, uint64_t micBytes, uint64_t sysBytes) {
            respondFields(rid, @{
                @"elapsed_ms": @(elapsedMs),
                @"mic_bytes": @(micBytes),
                @"system_bytes": @(sysBytes),
            });
        }];
        return;
    }

    // Détection
    if ([cmd isEqualToString:@"detect.start"]) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ handleDetectStart(rid); });
        return;
    }
    if ([cmd isEqualToString:@"detect.stop"]) {
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ handleDetectStop(rid); });
        return;
    }

    // Collage sérialisé sur sa propre file pour ne pas bloquer stdin
    if ([cmd isEqualToString:@"paste.text"]) {
        dispatch_async(gPasteQueue, ^{
            @autoreleasepool {
                handlePasteText(req, rid);
            }
        });
        return;
    }

    // Tâches bloquantes hors thread principal
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        if ([cmd hasPrefix:@"keychain."]) {
            handleKeychain(req, rid, cmd);
        } else if ([cmd isEqualToString:@"http.request"]) {
            handleHTTPRequest(req, rid);
        } else if ([cmd isEqualToString:@"audio.inputs"]) {
            handleAudioInputs(rid);
        } else if ([cmd isEqualToString:@"clipboard.set_text"]) {
            handleClipboardSet(req, rid);
        } else if ([cmd isEqualToString:@"clipboard.get_text"]) {
            handleClipboardGet(req, rid);
        } else if ([cmd isEqualToString:@"prevent_sleep"]) {
            handlePreventSleep(req, rid);
        } else if ([cmd isEqualToString:@"import_audio"]) {
            handleImportAudio(req, rid);
        } else {
            respondError(rid, @"unknown_command", @"Commande inconnue");
        }
    });
}

static void handleLine(NSData *line) {
    NSError *err = nil;
    id obj = [NSJSONSerialization JSONObjectWithData:line options:0 error:&err];
    if (![obj isKindOfClass:[NSDictionary class]]) {
        respondError(nil, @"bad_request", @"JSON invalide");
        return;
    }
    @try {
        dispatchCommand((NSDictionary *)obj);
    } @catch (NSException *ex) {
        respondError(((NSDictionary *)obj)[@"id"], @"internal", @"Erreur interne");
    }
}

static void startStdinReader(void) {
    NSThread *t = [[NSThread alloc] initWithBlock:^{
        NSMutableData *buf = [NSMutableData data];
        uint8_t chunk[65536];
        NSUInteger scanFrom = 0;
        for (;;) {
            ssize_t n = read(STDIN_FILENO, chunk, sizeof(chunk));
            if (n > 0) {
                NSUInteger oldLen = buf.length;
                [buf appendBytes:chunk length:(NSUInteger)n];
                scanFrom = oldLen;
                for (;;) {
                    const uint8_t *bytes = (const uint8_t *)buf.bytes;
                    NSUInteger len = buf.length;
                    if (scanFrom >= len) break;
                    const uint8_t *nl = memchr(bytes + scanFrom, '\n', len - scanFrom);
                    if (!nl) { scanFrom = len; break; }
                    NSUInteger lineLen = (NSUInteger)(nl - bytes);
                    NSData *line = [NSData dataWithBytes:bytes length:lineLen];
                    [buf replaceBytesInRange:NSMakeRange(0, lineLen + 1) withBytes:NULL length:0];
                    scanFrom = 0;
                    if (line.length && ((const uint8_t *)line.bytes)[line.length - 1] == '\r') {
                        line = [line subdataWithRange:NSMakeRange(0, line.length - 1)];
                    }
                    if (line.length == 0) continue;
                    @autoreleasepool {
                        handleLine(line);
                    }
                }
            } else if (n == 0) {
                dispatch_async(dispatch_get_main_queue(), ^{ stopPlumeTapNow(); exit(0); });
                break;
            } else {
                if (errno == EINTR) continue;
                dispatch_async(dispatch_get_main_queue(), ^{ stopPlumeTapNow(); exit(0); });
                break;
            }
        }
    }];
    t.name = @"plume-stdin";
    [t start];
}

int main(int argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        signal(SIGPIPE, SIG_IGN);
        gOutLock = [[NSLock alloc] init];
        gTapLock = [[NSLock alloc] init];
        gRecorder = [[PlumeRecorder alloc] init];
        gPasteQueue = dispatch_queue_create("plume.paste", DISPATCH_QUEUE_SERIAL);

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

        startStdinReader();
        [NSApp run];
    }
    return 0;
}
