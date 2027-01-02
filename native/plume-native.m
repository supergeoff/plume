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
#import <CoreText/CoreText.h>
#include "plume_tokens.h"
#include "plume_sounds.h"
#include <mach-o/dyld.h>
#import <UserNotifications/UserNotifications.h>
#import <signal.h>
#import <dlfcn.h>
#import <unistd.h>
#import <fcntl.h>
#import <sys/stat.h>
#import <sys/sysctl.h>
#import <libproc.h>
#import <time.h>
#import <math.h>
#import <stdatomic.h>
#import <mach/mach_time.h>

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

// L'accès qui permet d'écouter le raccourci et de coller, lu comme le fait Hex (anomalyco/hex, licence
// MIT) : AXIsProcessTrusted suit le réglage en direct ; depuis macOS 27.3, seul l'accès à l'envoi de
// touches compte. Rend un vrai BOOL : AXIsProcessTrusted rend un entier, que JSON écrirait 1.
static BOOL plumeAccessGranted(void) {
    if (@available(macOS 27.3, *)) return CGPreflightPostEventAccess() ? YES : NO;
    return AXIsProcessTrusted() ? YES : NO;
}

static void handlePermissionsStatus(id rid) {
    respondFields(rid, @{
        @"microphone": micAuthorizationString(),
        @"accessibility": @(plumeAccessGranted()),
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
@end

@interface HTTPTrustDelegate : NSObject <NSURLSessionDelegate>
@end

@implementation HTTPTrustDelegate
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

static NSURLSession *newHTTPSession(void) {
    NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
    cfg.URLCache = nil;
    cfg.HTTPCookieStorage = nil;
    cfg.HTTPShouldSetCookies = NO;
    cfg.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
    return [NSURLSession sessionWithConfiguration:cfg delegate:[[HTTPTrustDelegate alloc] init] delegateQueue:nil];
}

// Connexions ouvertes pendant la dictée. Au-delà de ce délai, une connexion a pu mourir sans bruit.
static const uint64_t kPlumeWarmMs = 300000;
static NSURLSession *gWarmSession = nil; // protégé par @synchronized([HTTPTrustDelegate class])
static uint64_t gWarmAtMs = 0;

static NSURLSessionTask *makeHTTPTask(NSURLSession *session, NSURLRequest *urlReq, NSString *uploadPath, NSData *bodyData) {
    if (uploadPath) return [session uploadTaskWithRequest:urlReq fromFile:[NSURL fileURLWithPath:uploadPath]];
    if (bodyData) return [session uploadTaskWithRequest:urlReq fromData:bodyData];
    return [session dataTaskWithRequest:urlReq];
}

/// Envoie la requête et attend sa fin. Rend nil si le délai est dépassé.
static HTTPDelegate *runHTTPTask(NSURLRequest *urlReq, NSString *uploadPath, NSData *bodyData, double timeoutS, BOOL allowWarm, BOOL *usedWarm) {
    HTTPDelegate *delegate = [[HTTPDelegate alloc] init];
    delegate.sem = dispatch_semaphore_create(0);
    NSURLSessionTask *task = nil;
    *usedWarm = NO;
    if (allowWarm) {
        @synchronized([HTTPTrustDelegate class]) {
            if (gWarmSession && nowMs() - gWarmAtMs < kPlumeWarmMs) {
                task = makeHTTPTask(gWarmSession, urlReq, uploadPath, bodyData);
                *usedWarm = YES;
            }
        }
    }
    NSURLSession *own = nil;
    if (!task) {
        own = newHTTPSession();
        task = makeHTTPTask(own, urlReq, uploadPath, bodyData);
    }
    task.delegate = delegate;
    [task resume];
    long late = dispatch_semaphore_wait(delegate.sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(timeoutS * NSEC_PER_SEC)));
    if (late) [task cancel];
    [own finishTasksAndInvalidate];
    return late ? nil : delegate;
}

/// Ouvre d'avance une connexion par serveur, sans clé ni contenu. N'attend aucune réponse.
static void handleHTTPWarm(NSDictionary *req, id rid) {
    id urls = req[@"urls"];
    if (![urls isKindOfClass:[NSArray class]]) { respondError(rid, @"bad_request", @"urls requis"); return; }
    NSURLSession *fresh = newHTTPSession();
    for (id item in (NSArray *)urls) {
        NSURL *base = [item isKindOfClass:[NSString class]] ? [NSURL URLWithString:item] : nil;
        NSURL *root = base.host.length ? [NSURL URLWithString:@"/" relativeToURL:base] : nil;
        if (!root) continue;
        NSMutableURLRequest *head = [NSMutableURLRequest requestWithURL:root];
        head.HTTPMethod = @"HEAD";
        head.timeoutInterval = 10;
        [[fresh dataTaskWithRequest:head] resume];
    }
    NSURLSession *old = nil;
    @synchronized([HTTPTrustDelegate class]) {
        old = gWarmSession;
        gWarmSession = fresh;
        gWarmAtMs = nowMs();
    }
    [old finishTasksAndInvalidate];
    respondFields(rid, @{});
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

    BOOL usedWarm = NO;
    HTTPDelegate *delegate = runHTTPTask(urlReq, tempUploadPath, bodyData, timeoutS, YES, &usedWarm);
    // Le serveur a pu fermer la connexion ouverte d'avance : un seul nouvel essai, sur une connexion neuve.
    if (usedWarm && delegate.error.code == NSURLErrorNetworkConnectionLost && !delegate.response) {
        delegate = runHTTPTask(urlReq, tempUploadPath, bodyData, timeoutS, NO, &usedWarm);
    }
    if (tempUploadPath) unlink(tempUploadPath.UTF8String);
    if (!delegate) {
        respondError(rid, @"network", @"Délai dépassé");
        return;
    }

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

#pragma mark - Moteur audio

#pragma mark - Moteur audio multi-sessions

static const uint32_t kPlumeSampleRate = 16000;
static const uint32_t kPlumeRingCapacity = 1u << 17;
static const uint32_t kPlumeMetaCapacity = 1024;
enum { kPlumeMaxSubscribers = 8 };
static const uint64_t kPlumeGapToleranceSamples = 32; // 2 ms
static const uint64_t kPlumeSparseGapSamples = 2ULL * kPlumeSampleRate; // 2 s

static mach_timebase_info_data_t gPlumeTimebase = {1, 1};

static uint64_t plumeTicksToNs(uint64_t ticks) {
    return (uint64_t)(((__uint128_t)ticks * (uint64_t)gPlumeTimebase.numer) / (uint64_t)gPlumeTimebase.denom);
}

static uint64_t plumeNowNs(void) {
    return plumeTicksToNs(mach_continuous_time());
}

static uint64_t plumeHostTicksToNs(uint64_t hostTicks) {
    uint64_t delta = mach_continuous_time() - mach_absolute_time();
    return plumeTicksToNs(hostTicks + delta);
}

static uint64_t plumeSamplePosition(uint64_t timeNs, uint64_t originNs) {
    if (timeNs <= originNs) return 0;
    uint64_t d = timeNs - originNs;
    return (uint64_t)(((__uint128_t)d * (uint64_t)kPlumeSampleRate) / 1000000000ULL);
}

typedef struct {
    uint32_t frames;
    uint32_t sampleRate;
    uint64_t timeNs;
} PlumeBlockMeta;

typedef struct {
    int16_t *samples;
    PlumeBlockMeta *metas;
    uint32_t capacity;
    uint32_t metaCapacity;
    _Atomic uint64_t head;
    _Atomic uint64_t tail;
    _Atomic uint64_t metaHead;
    _Atomic uint64_t metaTail;
    _Atomic uint64_t overflows;
    _Atomic bool accepting;
    _Atomic uint32_t producers;
} PlumeRing;

static BOOL plumeRingInit(PlumeRing *ring, uint32_t capacity, uint32_t metaCapacity) {
    memset(ring, 0, sizeof(*ring));
    ring->samples = (int16_t *)malloc((size_t)capacity * sizeof(int16_t));
    ring->metas = (PlumeBlockMeta *)malloc((size_t)metaCapacity * sizeof(PlumeBlockMeta));
    if (!ring->samples || !ring->metas) {
        free(ring->samples);
        free(ring->metas);
        memset(ring, 0, sizeof(*ring));
        return NO;
    }
    ring->capacity = capacity;
    ring->metaCapacity = metaCapacity;
    atomic_init(&ring->head, 0);
    atomic_init(&ring->tail, 0);
    atomic_init(&ring->metaHead, 0);
    atomic_init(&ring->metaTail, 0);
    atomic_init(&ring->overflows, 0);
    atomic_init(&ring->accepting, true);
    atomic_init(&ring->producers, 0);
    return YES;
}

static void plumeRingFree(PlumeRing *ring) {
    if (!ring) return;
    free(ring->samples);
    free(ring->metas);
    ring->samples = NULL;
    ring->metas = NULL;
}

static BOOL plumeRingPush(PlumeRing *ring, uint32_t sampleRate, uint64_t timeNs, const int16_t *samples, uint32_t frames) {
    if (!ring || frames == 0) return NO;
    atomic_fetch_add_explicit(&ring->producers, 1, memory_order_acq_rel);
    if (!atomic_load_explicit(&ring->accepting, memory_order_acquire)) {
        atomic_fetch_sub_explicit(&ring->producers, 1, memory_order_release);
        return NO;
    }
    uint64_t mh = atomic_load_explicit(&ring->metaHead, memory_order_relaxed);
    uint64_t mt = atomic_load_explicit(&ring->metaTail, memory_order_acquire);
    BOOL ok = NO;
    if (mh - mt < (uint64_t)ring->metaCapacity) {
        uint64_t h = atomic_load_explicit(&ring->head, memory_order_relaxed);
        uint64_t t = atomic_load_explicit(&ring->tail, memory_order_acquire);
        if (h - t + (uint64_t)frames <= (uint64_t)ring->capacity) {
            uint32_t idx = (uint32_t)(h & (uint64_t)(ring->capacity - 1));
            uint32_t first = ring->capacity - idx;
            if (first > frames) first = frames;
            memcpy(ring->samples + idx, samples, (size_t)first * sizeof(int16_t));
            if (first < frames) memcpy(ring->samples, samples + first, (size_t)(frames - first) * sizeof(int16_t));
            ring->metas[mh & (uint64_t)(ring->metaCapacity - 1)] = (PlumeBlockMeta){ frames, sampleRate, timeNs };
            atomic_store_explicit(&ring->head, h + (uint64_t)frames, memory_order_release);
            atomic_store_explicit(&ring->metaHead, mh + 1, memory_order_release);
            ok = YES;
        }
    }
    if (!ok) atomic_fetch_add_explicit(&ring->overflows, 1, memory_order_relaxed);
    atomic_fetch_sub_explicit(&ring->producers, 1, memory_order_release);
    return ok;
}

static BOOL plumeRingPopMeta(PlumeRing *ring, PlumeBlockMeta *outMeta) {
    uint64_t mh = atomic_load_explicit(&ring->metaHead, memory_order_acquire);
    uint64_t mt = atomic_load_explicit(&ring->metaTail, memory_order_relaxed);
    if (mt == mh) return NO;
    *outMeta = ring->metas[mt & (uint64_t)(ring->metaCapacity - 1)];
    atomic_store_explicit(&ring->metaTail, mt + 1, memory_order_release);
    return YES;
}

static void plumeRingRead(PlumeRing *ring, int16_t *dst, uint32_t frames) {
    uint64_t t = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    uint32_t idx = (uint32_t)(t & (uint64_t)(ring->capacity - 1));
    uint32_t first = ring->capacity - idx;
    if (first > frames) first = frames;
    memcpy(dst, ring->samples + idx, (size_t)first * sizeof(int16_t));
    if (first < frames) memcpy(dst + first, ring->samples, (size_t)(frames - first) * sizeof(int16_t));
    atomic_store_explicit(&ring->tail, t + (uint64_t)frames, memory_order_release);
}

static void plumeRingClose(PlumeRing *ring) {
    atomic_store_explicit(&ring->accepting, false, memory_order_release);
}

static void plumeRingWaitIdle(PlumeRing *ring) {
    while (atomic_load_explicit(&ring->producers, memory_order_acquire) > 0) {
        usleep(200);
    }
}

typedef struct {
    _Atomic(PlumeRing *) ring;
    _Atomic bool active;
    _Atomic uint32_t users;
} PlumeSlot;

static BOOL plumeSlotsSubscribe(PlumeSlot *slots, PlumeRing *ring) {
    for (int i = 0; i < kPlumeMaxSubscribers; i++) {
        if (!atomic_load_explicit(&slots[i].active, memory_order_seq_cst)) {
            atomic_store_explicit(&slots[i].ring, ring, memory_order_seq_cst);
            atomic_store_explicit(&slots[i].active, true, memory_order_seq_cst);
            return YES;
        }
    }
    return NO;
}

static void plumeSlotsUnsubscribe(PlumeSlot *slots, PlumeRing *ring) {
    for (int i = 0; i < kPlumeMaxSubscribers; i++) {
        if (atomic_load_explicit(&slots[i].active, memory_order_seq_cst)) {
            PlumeRing *current = atomic_load_explicit(&slots[i].ring, memory_order_seq_cst);
            if (current != ring) continue;
            atomic_store_explicit(&slots[i].active, false, memory_order_seq_cst);
            while (atomic_load_explicit(&slots[i].users, memory_order_seq_cst) > 0) {
                usleep(50);
            }
            atomic_store_explicit(&slots[i].ring, NULL, memory_order_seq_cst);
        }
    }
}

static void plumeBroadcast(PlumeSlot *slots, uint32_t sampleRate, uint64_t timeNs, const int16_t *samples, uint32_t frames) {
    for (int i = 0; i < kPlumeMaxSubscribers; i++) {
        atomic_fetch_add_explicit(&slots[i].users, 1, memory_order_seq_cst);
        if (atomic_load_explicit(&slots[i].active, memory_order_seq_cst)) {
            PlumeRing *ring = atomic_load_explicit(&slots[i].ring, memory_order_seq_cst);
            if (ring) plumeRingPush(ring, sampleRate, timeNs, samples, frames);
        }
        atomic_fetch_sub_explicit(&slots[i].users, 1, memory_order_seq_cst);
    }
}

typedef struct {
    int fd;
    BOOL enabled;
    uint64_t writtenSamples;
    BOOL aligned;
    BOOL rInit;
    uint32_t rRate;
    double rPhase;
    int32_t rPrev;
    uint64_t trim;
    double levelSumSq;
    uint64_t levelCount;
    uint64_t seenOverflows;
    BOOL failed;
} PlumeTrack;

@class PlumeAudioSession;
@class PlumeAudioEngine;
@class PlumeMicSource;
@class PlumeSystemSource;

@interface PlumeAudioSession : NSObject {
@public
    PlumeRing micRing;
    PlumeRing sysRing;
    PlumeTrack micTrack;
    PlumeTrack sysTrack;
    _Atomic bool stopRequested;
    _Atomic uint64_t stopTimeNs;
    dispatch_semaphore_t doneSem;
    BOOL ringsInitialized;
}
@property (nonatomic, copy) NSString *sessionId;
@property (nonatomic, copy) NSString *dir;
@property (nonatomic, copy) NSString *micPath;
@property (nonatomic, copy) NSString *sysPath;
@property (nonatomic, copy) NSString *manifestPath;
@property (nonatomic) BOOL micEnabled;
@property (nonatomic) BOOL systemEnabled;
@property (nonatomic, copy) NSString *micUID;
@property (nonatomic) uint64_t originNs;
@property (nonatomic) uint64_t startedAt;
@property (nonatomic, strong) NSLock *metaLock;
@property (nonatomic, copy) NSString *state;
@property (nonatomic, copy) NSString *reason;
@property (nonatomic) uint64_t elapsedMs;
@property (nonatomic) uint64_t durationMs;
@property (nonatomic) uint64_t micSamples;
@property (nonatomic) uint64_t micBytes;
@property (nonatomic) uint64_t sysSamples;
@property (nonatomic) uint64_t sysBytes;
@property (nonatomic) uint64_t micOverflows;
@property (nonatomic) uint64_t sysOverflows;
@property (nonatomic) uint64_t micDeviceChanges;
@property (nonatomic) uint64_t sysDeviceChanges;
@property (nonatomic, strong) NSMutableArray *gaps;
@property (nonatomic, strong) NSMutableArray *warnings;
@property (nonatomic, copy) NSString *micSourceKey;
@property (nonatomic) BOOL hasSystemSource;
@property (nonatomic) BOOL warnedMicFallback;
@property (nonatomic) BOOL warnedMicUnavailable;
@property (nonatomic) BOOL warnedSystemUnavailable;
@property (nonatomic) BOOL warnedOverflow;
@property (nonatomic) BOOL ioFailed;
@property (nonatomic) BOOL warnedIOError;
@property (nonatomic, copy) NSString *ioErrorMessage;
@property (nonatomic, copy) NSString *pendingState;
@property (nonatomic, copy) NSString *pendingReason;
- (NSDictionary *)manifestDictionaryLocked;
- (BOOL)writeManifestLocked;
- (BOOL)persistManifest;
- (void)startWriter;
- (void)writerMain;
@end

@interface PlumeMicSource : NSObject {
@public
    PlumeSlot slots[kPlumeMaxSubscribers];
    _Atomic bool running;
    _Atomic uint32_t callbacks;
    uint32_t fRate;
    uint32_t fChannels;
    NSInteger fCommon;
    BOOL fInterleaved;
    BOOL usingFallback;
    BOOL startedOnce;
    AudioDeviceID lastDeviceID;
    _Atomic bool heard;
    int restarts;
}
@property (nonatomic, copy) NSString *requestedUID;
@property (nonatomic, strong) AVAudioEngine *engine;
@property (nonatomic, strong) id configObserver;
@property (nonatomic, strong) NSMutableArray<PlumeAudioSession *> *subscribers;
@end

typedef struct {
    uint32_t sampleRate;
    uint32_t channels;
    uint32_t bits;
    BOOL isFloat;
    BOOL nonInterleaved;
} PlumeStreamFormat;

@interface PlumeSystemSource : NSObject {
@public
    PlumeSlot slots[kPlumeMaxSubscribers];
    _Atomic bool running;
    _Atomic uint32_t callbacks;
    AudioObjectID tapID;
    AudioObjectID aggID;
    AudioDeviceIOProcID ioProc;
    PlumeStreamFormat format;
    BOOL startedOnce;
    AudioDeviceID lastOutputID;
    dispatch_queue_t ioQueue;
}
@property (nonatomic, strong) NSMutableArray<PlumeAudioSession *> *subscribers;
@end

static void plumeMirrorTrack(PlumeAudioSession *s, BOOL isMic) {
    [s.metaLock lock];
    if (isMic) {
        s.micSamples = s->micTrack.writtenSamples;
        s.micBytes = s->micTrack.writtenSamples * 2ULL;
    } else {
        s.sysSamples = s->sysTrack.writtenSamples;
        s.sysBytes = s->sysTrack.writtenSamples * 2ULL;
    }
    [s.metaLock unlock];
}

static BOOL plumeRecordIOFailureLocked(PlumeAudioSession *s, NSString *message) {
    NSString *msg = message ?: @"L'écriture audio a échoué.";
    if (!s.ioFailed) {
        s.ioFailed = YES;
        s.ioErrorMessage = msg;
        s.state = @"failed";
        s.reason = msg;
    }
    if (!s.warnedIOError) {
        s.warnedIOError = YES;
        [s.warnings addObject:@{@"kind": @"io_error", @"message": msg}];
        return YES;
    }
    return NO;
}

static void plumeEmitIOWarning(PlumeAudioSession *s) {
    NSString *msg = nil;
    NSString *sid = nil;
    [s.metaLock lock];
    msg = s.ioErrorMessage;
    sid = s.sessionId ?: @"";
    [s.metaLock unlock];
    emitEvent(@"record_warning", @{
        @"session_id": sid ?: @"",
        @"kind": @"io_error",
        @"message": msg ?: @"L'écriture audio a échoué.",
    });
}

static void plumeMarkIOError(PlumeAudioSession *s, NSString *message, BOOL persist) {
    BOOL emit = NO;
    [s.metaLock lock];
    emit = plumeRecordIOFailureLocked(s, message);
    if (persist) [s writeManifestLocked];
    [s.metaLock unlock];
    if (emit) plumeEmitIOWarning(s);
}

static void plumeMarkTrackError(PlumeAudioSession *s, PlumeTrack *t, BOOL isMic) {
    if (!t->failed) {
        t->failed = YES;
        if (t->fd >= 0) {
            struct stat st;
            if (fstat(t->fd, &st) == 0 && st.st_size >= 0) {
                t->writtenSamples = (uint64_t)st.st_size / 2ULL;
            }
        }
        plumeMirrorTrack(s, isMic);
    }
    plumeMarkIOError(s, @"L'écriture audio a échoué.", YES);
}

static void plumeAddGap(PlumeAudioSession *s, const char *trackName, uint64_t startSample, uint64_t endSample) {
    NSString *track = [NSString stringWithUTF8String:trackName] ?: @"";
    [s.metaLock lock];
    [s.gaps addObject:@{@"track": track, @"start_sample": @(startSample), @"end_sample": @(endSample)}];
    [s.metaLock unlock];
}

static BOOL plumeFillGapTo(PlumeAudioSession *s, const char *trackName, PlumeTrack *t, BOOL isMic, uint64_t targetSample) {
    if (targetSample <= t->writtenSamples) return YES;
    if (t->fd < 0 || t->failed) return NO;
    uint64_t gap = targetSample - t->writtenSamples;
    if (gap > kPlumeSparseGapSamples) {
        off_t endOff = (off_t)(targetSample * 2ULL);
        if (ftruncate(t->fd, endOff) != 0) {
            plumeMarkTrackError(s, t, isMic);
            return NO;
        }
        if (lseek(t->fd, endOff, SEEK_SET) < 0) {
            plumeMarkTrackError(s, t, isMic);
            return NO;
        }
        plumeAddGap(s, trackName, t->writtenSamples, targetSample);
    } else {
        static const int16_t zeros[4096];
        uint64_t left = gap;
        while (left > 0) {
            uint32_t n = (uint32_t)(left > 4096 ? 4096 : left);
            if (!writeAll(t->fd, zeros, (size_t)n * sizeof(int16_t))) {
                plumeMarkTrackError(s, t, isMic);
                return NO;
            }
            left -= n;
        }
    }
    t->writtenSamples = targetSample;
    return YES;
}

static void plumeWriteTrackSamples(PlumeAudioSession *s, const char *trackName, PlumeTrack *t, BOOL isMic, const int16_t *buf, uint32_t n) {
    (void)trackName;
    if (!t->enabled || t->fd < 0 || n == 0 || t->failed) return;
    if (t->trim > 0) {
        uint64_t skip = t->trim > n ? n : t->trim;
        t->trim -= skip;
        buf += skip;
        n -= (uint32_t)skip;
        if (n == 0) return;
    }
    if (!writeAll(t->fd, buf, (size_t)n * sizeof(int16_t))) {
        plumeMarkTrackError(s, t, isMic);
        return;
    }
    t->writtenSamples += n;
    double sum = 0.0;
    for (uint32_t i = 0; i < n; i++) {
        double f = (double)buf[i] / 32768.0;
        sum += f * f;
    }
    t->levelSumSq += sum;
    t->levelCount += n;
    plumeMirrorTrack(s, isMic);
}

static void plumeProcessTrackInput(PlumeAudioSession *s, const char *trackName, PlumeTrack *t, BOOL isMic, const int16_t *in, uint32_t frames, uint32_t rate) {
    if (frames == 0 || t->failed) return;
    if (rate == kPlumeSampleRate) {
        plumeWriteTrackSamples(s, trackName, t, isMic, in, frames);
        return;
    }
    if (!t->rInit || t->rRate != rate) {
        t->rInit = YES;
        t->rRate = rate;
        t->rPhase = 0.0;
        t->rPrev = in[0];
    }
    double step = (double)rate / (double)kPlumeSampleRate;
    double p = t->rPhase;
    double limit = (double)(frames - 1);
    int16_t outBuf[2048];
    uint32_t outN = 0;
    while (p < limit && !t->failed) {
        long i0 = (long)floor(p);
        double frac = p - (double)i0;
        int32_t s0 = (i0 < 0) ? t->rPrev : (i0 < (long)frames ? in[i0] : in[frames - 1]);
        int32_t s1 = (i0 + 1 >= 0 && i0 + 1 < (long)frames) ? in[i0 + 1] : in[frames - 1];
        double v = (double)s0 + ((double)(s1 - s0) * frac);
        long iv = lrint(v);
        if (iv > 32767) iv = 32767;
        else if (iv < -32768) iv = -32768;
        outBuf[outN++] = (int16_t)iv;
        if (outN == 2048) {
            plumeWriteTrackSamples(s, trackName, t, isMic, outBuf, outN);
            outN = 0;
        }
        p += step;
    }
    if (outN > 0 && !t->failed) plumeWriteTrackSamples(s, trackName, t, isMic, outBuf, outN);
    t->rPhase = p - (double)frames;
    t->rPrev = in[frames - 1];
}

static void plumeDrainTrack(PlumeAudioSession *s, const char *trackName, PlumeTrack *t, BOOL isMic, PlumeRing *ring) {
    PlumeBlockMeta meta;
    while (plumeRingPopMeta(ring, &meta)) {
        if (!t->enabled || t->fd < 0 || t->failed) {
            uint64_t left = meta.frames;
            int16_t tmp[512];
            while (left > 0) {
                uint32_t n = (uint32_t)(left > 512 ? 512 : left);
                plumeRingRead(ring, tmp, n);
                left -= n;
            }
            continue;
        }
        uint32_t rate = meta.sampleRate ? meta.sampleRate : kPlumeSampleRate;
        uint64_t blockPos = plumeSamplePosition(meta.timeNs, s.originNs);
        if (!t->aligned) {
            if (blockPos > t->writtenSamples) plumeFillGapTo(s, trackName, t, isMic, blockPos);
            t->aligned = YES;
            t->rInit = NO;
        } else if (blockPos > t->writtenSamples + kPlumeGapToleranceSamples) {
            plumeFillGapTo(s, trackName, t, isMic, blockPos);
            t->rInit = NO;
        } else if (t->writtenSamples > blockPos + kPlumeGapToleranceSamples) {
            t->trim += t->writtenSamples - blockPos;
            t->rInit = NO;
        }
        uint64_t consumed = 0;
        while (consumed < meta.frames) {
            uint32_t n = meta.frames - (uint32_t)consumed;
            if (n > 1024) n = 1024;
            int16_t in[1024];
            plumeRingRead(ring, in, n);
            if (!t->failed) plumeProcessTrackInput(s, trackName, t, isMic, in, n, rate);
            consumed += n;
        }
        plumeMirrorTrack(s, isMic);
    }
}

static void plumeCompleteTrack(PlumeAudioSession *s, const char *trackName, PlumeTrack *t, BOOL isMic, uint64_t finalSamples) {
    if (!t->enabled || t->fd < 0 || t->failed) return;
    if (t->writtenSamples > finalSamples) {
        off_t endOff = (off_t)(finalSamples * 2ULL);
        if (ftruncate(t->fd, endOff) != 0) {
            plumeMarkTrackError(s, t, isMic);
            return;
        }
        if (lseek(t->fd, endOff, SEEK_SET) < 0) {
            plumeMarkTrackError(s, t, isMic);
            return;
        }
        t->writtenSamples = finalSamples;
    } else if (t->writtenSamples < finalSamples) {
        plumeFillGapTo(s, trackName, t, isMic, finalSamples);
    }
}

static void plumeCheckOverflows(PlumeAudioSession *s, PlumeTrack *t, BOOL isMic, PlumeRing *ring) {
    uint64_t ov = atomic_load_explicit(&ring->overflows, memory_order_relaxed);
    if (ov == t->seenOverflows) return;
    t->seenOverflows = ov;
    NSString *message = isMic ? @"Des échantillons audio ont été perdus (micro)." : @"Des échantillons audio ont été perdus (son du système).";
    BOOL warn = NO;
    BOOL manifestError = NO;
    [s.metaLock lock];
    if (isMic) s.micOverflows = ov;
    else s.sysOverflows = ov;
    if (!s.warnedOverflow) {
        s.warnedOverflow = YES;
        [s.warnings addObject:@{@"kind": @"audio_overflow", @"message": message}];
        warn = YES;
    }
    if (![s writeManifestLocked]) {
        manifestError = plumeRecordIOFailureLocked(s, @"L'écriture du manifeste a échoué.");
    }
    [s.metaLock unlock];
    if (warn) {
        emitEvent(@"record_warning", @{
            @"session_id": s.sessionId ?: @"",
            @"kind": @"audio_overflow",
            @"message": message,
        });
    }
    if (manifestError) plumeEmitIOWarning(s);
}

@implementation PlumeAudioSession

- (NSDictionary *)manifestDictionaryLocked {
    NSDictionary *micInfo = @{
        @"bytes": @(self.micBytes),
        @"samples": @(self.micSamples),
        @"overflows": @(self.micOverflows),
        @"device_changes": @(self.micDeviceChanges),
    };
    NSDictionary *sysInfo = @{
        @"bytes": @(self.sysBytes),
        @"samples": @(self.sysSamples),
        @"overflows": @(self.sysOverflows),
        @"device_changes": @(self.sysDeviceChanges),
    };
    return @{
        @"version": @1,
        @"session_id": self.sessionId ?: @"",
        @"state": self.state ?: @"recording",
        @"reason": self.reason ?: @"",
        @"started_at": @(self.startedAt),
        @"elapsed_ms": @(self.elapsedMs),
        @"duration_ms": @(self.durationMs),
        @"sample_rate": @(kPlumeSampleRate),
        @"channels": @1,
        @"format": @"s16le",
        @"mic_enabled": @(self.micEnabled),
        @"system_enabled": @(self.systemEnabled),
        @"mic_uid": self.micUID ?: @"",
        @"tracks": @{@"mic": micInfo, @"system": sysInfo},
        @"gaps": [self.gaps copy] ?: @[],
        @"warnings": [self.warnings copy] ?: @[],
    };
}

- (BOOL)writeManifestLocked {
    if (!self.manifestPath.length) return NO;
    NSDictionary *manifest = [self manifestDictionaryLocked];
    NSError *err = nil;
    NSData *data = [NSJSONSerialization dataWithJSONObject:manifest options:0 error:&err];
    if (!data) return NO;
    NSString *tmpPath = [self.manifestPath stringByAppendingString:@".tmp"];
    int fd = open(tmpPath.UTF8String, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return NO;
    BOOL ok = writeAll(fd, data.bytes, data.length);
    if (ok && fsync(fd) != 0) ok = NO;
    if (close(fd) != 0) ok = NO;
    if (!ok) {
        unlink(tmpPath.UTF8String);
        return NO;
    }
    if (rename(tmpPath.UTF8String, self.manifestPath.UTF8String) != 0) {
        unlink(tmpPath.UTF8String);
        return NO;
    }
    return YES;
}

- (BOOL)persistManifest {
    [self.metaLock lock];
    BOOL ok = [self writeManifestLocked];
    [self.metaLock unlock];
    return ok;
}

- (void)startWriter {
    self->doneSem = dispatch_semaphore_create(0);
    atomic_store_explicit(&self->stopRequested, false, memory_order_release);
    NSThread *thread = [[NSThread alloc] initWithTarget:self selector:@selector(writerMain) object:nil];
    thread.name = [NSString stringWithFormat:@"plume.audio.write.%@", self.sessionId ?: @""];
    [thread start];
}

- (void)emitLevelsAt:(uint64_t)nowNs {
    double micLevel = self->micTrack.levelCount > 0 ? sqrt(self->micTrack.levelSumSq / (double)self->micTrack.levelCount) : 0.0;
    double sysLevel = self->sysTrack.levelCount > 0 ? sqrt(self->sysTrack.levelSumSq / (double)self->sysTrack.levelCount) : 0.0;
    self->micTrack.levelSumSq = 0.0;
    self->micTrack.levelCount = 0;
    self->sysTrack.levelSumSq = 0.0;
    self->sysTrack.levelCount = 0;
    if (!isfinite(micLevel) || micLevel < 0) micLevel = 0.0;
    if (micLevel > 1.0) micLevel = 1.0;
    if (!isfinite(sysLevel) || sysLevel < 0) sysLevel = 0.0;
    if (sysLevel > 1.0) sysLevel = 1.0;
    uint64_t elapsedMs = nowNs > self.originNs ? (nowNs - self.originNs) / 1000000ULL : 0;
    [self.metaLock lock];
    self.elapsedMs = elapsedMs;
    self.durationMs = elapsedMs;
    [self.metaLock unlock];
    emitEvent(@"record_levels", @{
        @"session_id": self.sessionId ?: @"",
        @"elapsed_ms": @(elapsedMs),
        @"mic_level": @(micLevel),
        @"system_level": @(sysLevel),
    });
}

- (void)maintenanceAt:(uint64_t)nowNs {
    if (self->micTrack.fd >= 0 && fsync(self->micTrack.fd) != 0) {
        plumeMarkTrackError(self, &self->micTrack, YES);
    }
    if (self->sysTrack.fd >= 0 && fsync(self->sysTrack.fd) != 0) {
        plumeMarkTrackError(self, &self->sysTrack, NO);
    }
    uint64_t elapsedMs = nowNs > self.originNs ? (nowNs - self.originNs) / 1000000ULL : 0;
    BOOL manifestError = NO;
    [self.metaLock lock];
    self.elapsedMs = elapsedMs;
    self.durationMs = elapsedMs;
    if (![self writeManifestLocked]) {
        manifestError = plumeRecordIOFailureLocked(self, @"L'écriture du manifeste a échoué.");
    }
    [self.metaLock unlock];
    if (manifestError) plumeEmitIOWarning(self);
}

- (void)writerMain {
    @autoreleasepool {
        uint64_t lastLevelNs = plumeNowNs();
        uint64_t lastMaintNs = lastLevelNs;
        while (!atomic_load_explicit(&self->stopRequested, memory_order_acquire)) {
            @autoreleasepool {
                plumeDrainTrack(self, "mic", &self->micTrack, YES, &self->micRing);
                plumeDrainTrack(self, "system", &self->sysTrack, NO, &self->sysRing);
                plumeCheckOverflows(self, &self->micTrack, YES, &self->micRing);
                plumeCheckOverflows(self, &self->sysTrack, NO, &self->sysRing);
                uint64_t now = plumeNowNs();
                if (now - lastLevelNs >= 100000000ULL) {
                    [self emitLevelsAt:now];
                    lastLevelNs = now;
                }
                if (now - lastMaintNs >= 500000000ULL) {
                    [self maintenanceAt:now];
                    lastMaintNs = now;
                }
            }
            usleep(15000);
        }
        @autoreleasepool {
            plumeRingWaitIdle(&self->micRing);
            plumeRingWaitIdle(&self->sysRing);
            plumeDrainTrack(self, "mic", &self->micTrack, YES, &self->micRing);
            plumeDrainTrack(self, "system", &self->sysTrack, NO, &self->sysRing);
            plumeCheckOverflows(self, &self->micTrack, YES, &self->micRing);
            plumeCheckOverflows(self, &self->sysTrack, NO, &self->sysRing);
            uint64_t stopNs = atomic_load_explicit(&self->stopTimeNs, memory_order_acquire);
            uint64_t elapsedMs = stopNs > self.originNs ? (stopNs - self.originNs) / 1000000ULL : 0;
            uint64_t finalSamples = elapsedMs * (uint64_t)(kPlumeSampleRate / 1000);
            plumeCompleteTrack(self, "mic", &self->micTrack, YES, finalSamples);
            plumeCompleteTrack(self, "system", &self->sysTrack, NO, finalSamples);
            if (self->micTrack.fd >= 0) {
                if (fsync(self->micTrack.fd) != 0) plumeMarkTrackError(self, &self->micTrack, YES);
                if (close(self->micTrack.fd) != 0) plumeMarkTrackError(self, &self->micTrack, YES);
                self->micTrack.fd = -1;
            }
            if (self->sysTrack.fd >= 0) {
                if (fsync(self->sysTrack.fd) != 0) plumeMarkTrackError(self, &self->sysTrack, NO);
                if (close(self->sysTrack.fd) != 0) plumeMarkTrackError(self, &self->sysTrack, NO);
                self->sysTrack.fd = -1;
            }
            BOOL manifestError = NO;
            [self.metaLock lock];
            BOOL failed = self.ioFailed || self->micTrack.failed || self->sysTrack.failed;
            NSString *finalState = failed ? @"failed" : (self.pendingState ?: @"stopped");
            NSString *finalReason = failed ? (self.ioErrorMessage ?: @"L'écriture audio a échoué.") : (self.pendingReason ?: @"");
            self.state = finalState;
            self.reason = finalReason;
            self.elapsedMs = elapsedMs;
            self.durationMs = elapsedMs;
            self.micSamples = self->micTrack.enabled ? self->micTrack.writtenSamples : 0;
            self.micBytes = self.micSamples * 2ULL;
            self.sysSamples = self->sysTrack.enabled ? self->sysTrack.writtenSamples : 0;
            self.sysBytes = self.sysSamples * 2ULL;
            self.micOverflows = atomic_load_explicit(&self->micRing.overflows, memory_order_relaxed);
            self.sysOverflows = atomic_load_explicit(&self->sysRing.overflows, memory_order_relaxed);
            if (![self writeManifestLocked]) {
                manifestError = plumeRecordIOFailureLocked(self, @"L'écriture du manifeste a échoué.");
                self.state = @"failed";
                self.reason = self.ioErrorMessage;
            }
            [self.metaLock unlock];
            if (manifestError) plumeEmitIOWarning(self);
            if (self->doneSem) dispatch_semaphore_signal(self->doneSem);
        }
    }
}

- (void)dealloc {
    if (self->micTrack.fd >= 0) close(self->micTrack.fd);
    if (self->sysTrack.fd >= 0) close(self->sysTrack.fd);
    if (self->ringsInitialized) {
        plumeRingFree(&self->micRing);
        plumeRingFree(&self->sysRing);
    }
}

@end

@implementation PlumeMicSource

- (instancetype)init {
    self = [super init];
    if (self) {
        for (int i = 0; i < kPlumeMaxSubscribers; i++) {
            atomic_init(&self->slots[i].ring, NULL);
            atomic_init(&self->slots[i].active, false);
            atomic_init(&self->slots[i].users, 0);
        }
        atomic_init(&self->running, false);
        atomic_init(&self->callbacks, 0);
        atomic_init(&self->heard, false);
        self->restarts = 0;
        self->usingFallback = NO;
        self->startedOnce = NO;
        self->lastDeviceID = kAudioObjectUnknown;
        _subscribers = [NSMutableArray array];
    }
    return self;
}

@end

static int kPlumeSystemIOQueueKey;

@implementation PlumeSystemSource

- (instancetype)init {
    self = [super init];
    if (self) {
        for (int i = 0; i < kPlumeMaxSubscribers; i++) {
            atomic_init(&self->slots[i].ring, NULL);
            atomic_init(&self->slots[i].active, false);
            atomic_init(&self->slots[i].users, 0);
        }
        atomic_init(&self->running, false);
        atomic_init(&self->callbacks, 0);
        self->tapID = kAudioObjectUnknown;
        self->aggID = kAudioObjectUnknown;
        self->ioProc = NULL;
        self->startedOnce = NO;
        self->lastOutputID = kAudioObjectUnknown;
        self->ioQueue = dispatch_queue_create("plume.audio.system.io", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(self->ioQueue, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));
        dispatch_queue_set_specific(self->ioQueue, &kPlumeSystemIOQueueKey, (void *)1, NULL);
        _subscribers = [NSMutableArray array];
    }
    return self;
}

@end

static void plumeMicConvertChunk(PlumeMicSource *src, AVAudioPCMBuffer *buffer, uint32_t startFrame, uint32_t frames, int16_t *out) {
    uint32_t channels = src->fChannels ? src->fChannels : 1;
    NSInteger common = src->fCommon;
    BOOL interleaved = src->fInterleaved;
    if (common == AVAudioPCMFormatFloat32) {
        float *const *ch = buffer.floatChannelData;
        if (!ch) {
            memset(out, 0, (size_t)frames * sizeof(int16_t));
            return;
        }
        for (uint32_t i = 0; i < frames; i++) {
            double sum = 0.0;
            if (interleaved) {
                const float *p = ch[0] + (size_t)(startFrame + i) * channels;
                for (uint32_t c = 0; c < channels; c++) sum += p[c];
            } else {
                for (uint32_t c = 0; c < channels; c++) {
                    const float *pc = ch[c];
                    sum += pc ? pc[startFrame + i] : 0.0;
                }
            }
            double v = sum / (double)channels;
            if (!isfinite(v)) v = 0.0;
            if (v > 1.0) v = 1.0;
            else if (v < -1.0) v = -1.0;
            long iv = lrint(v * 32767.0);
            if (iv > 32767) iv = 32767;
            else if (iv < -32768) iv = -32768;
            out[i] = (int16_t)iv;
        }
    } else if (common == AVAudioPCMFormatInt16) {
        int16_t *const *ch = buffer.int16ChannelData;
        if (!ch) {
            memset(out, 0, (size_t)frames * sizeof(int16_t));
            return;
        }
        for (uint32_t i = 0; i < frames; i++) {
            int64_t sum = 0;
            if (interleaved) {
                const int16_t *p = ch[0] + (size_t)(startFrame + i) * channels;
                for (uint32_t c = 0; c < channels; c++) sum += p[c];
            } else {
                for (uint32_t c = 0; c < channels; c++) {
                    const int16_t *pc = ch[c];
                    sum += pc ? pc[startFrame + i] : 0;
                }
            }
            out[i] = (int16_t)(sum / (int64_t)channels);
        }
    } else if (common == AVAudioPCMFormatInt32) {
        int32_t *const *ch = buffer.int32ChannelData;
        if (!ch) {
            memset(out, 0, (size_t)frames * sizeof(int16_t));
            return;
        }
        for (uint32_t i = 0; i < frames; i++) {
            double sum = 0.0;
            if (interleaved) {
                const int32_t *p = ch[0] + (size_t)(startFrame + i) * channels;
                for (uint32_t c = 0; c < channels; c++) sum += p[c];
            } else {
                for (uint32_t c = 0; c < channels; c++) {
                    const int32_t *pc = ch[c];
                    sum += pc ? pc[startFrame + i] : 0;
                }
            }
            long iv = lrint((sum / (double)channels) / 65536.0);
            if (iv > 32767) iv = 32767;
            else if (iv < -32768) iv = -32768;
            out[i] = (int16_t)iv;
        }
    } else {
        memset(out, 0, (size_t)frames * sizeof(int16_t));
    }
}

static void plumeMicCallback(PlumeMicSource *src, AVAudioPCMBuffer *buffer, AVAudioTime *when) {
    if (!src || !buffer) return;
    if (!atomic_load_explicit(&src->running, memory_order_acquire)) return;
    uint32_t frames = (uint32_t)buffer.frameLength;
    uint32_t rate = src->fRate ? src->fRate : 48000;
    if (frames == 0) return;
    atomic_store_explicit(&src->heard, true, memory_order_release);
    uint64_t hostTicks = mach_absolute_time();
    if (when && when.hostTimeValid && when.hostTime != 0) hostTicks = when.hostTime;
    uint64_t startNs = plumeHostTicksToNs(hostTicks);
    int16_t tmp[1024];
    for (uint32_t off = 0; off < frames; off += 1024) {
        uint32_t n = frames - off;
        if (n > 1024) n = 1024;
        plumeMicConvertChunk(src, buffer, off, n, tmp);
        uint64_t chunkNs = startNs + (uint64_t)(((__uint128_t)off * 1000000000ULL) / rate);
        plumeBroadcast(src->slots, rate, chunkNs, tmp, n);
    }
}

static int16_t plumeClampSample(double v) {
    if (!isfinite(v)) return 0;
    long iv = lrint(v * 32767.0);
    if (iv > 32767) iv = 32767;
    else if (iv < -32768) iv = -32768;
    return (int16_t)iv;
}

static void plumeSystemConvertChunk(const AudioBufferList *abl, const PlumeStreamFormat *f, uint32_t startFrame, uint32_t frames, int16_t *out) {
    uint32_t channels = f->channels ? f->channels : 1;
    if (channels > 8) channels = 8;
    BOOL planar = f->nonInterleaved && abl->mNumberBuffers >= channels;
    if (f->isFloat && f->bits == 32) {
        if (planar) {
            const float *ptrs[8];
            for (uint32_t c = 0; c < channels; c++) ptrs[c] = (const float *)abl->mBuffers[c].mData;
            for (uint32_t i = 0; i < frames; i++) {
                double sum = 0.0;
                for (uint32_t c = 0; c < channels; c++) sum += ptrs[c] ? ptrs[c][startFrame + i] : 0.0;
                out[i] = plumeClampSample(sum / (double)channels);
            }
        } else {
            const float *p = (const float *)abl->mBuffers[0].mData;
            for (uint32_t i = 0; i < frames; i++) {
                double sum = 0.0;
                const float *row = p + (size_t)(startFrame + i) * channels;
                for (uint32_t c = 0; c < channels; c++) sum += row[c];
                out[i] = plumeClampSample(sum / (double)channels);
            }
        }
    } else if (!f->isFloat && f->bits == 16) {
        if (planar) {
            const int16_t *ptrs[8];
            for (uint32_t c = 0; c < channels; c++) ptrs[c] = (const int16_t *)abl->mBuffers[c].mData;
            for (uint32_t i = 0; i < frames; i++) {
                int64_t sum = 0;
                for (uint32_t c = 0; c < channels; c++) sum += ptrs[c] ? ptrs[c][startFrame + i] : 0;
                out[i] = (int16_t)(sum / (int64_t)channels);
            }
        } else {
            const int16_t *p = (const int16_t *)abl->mBuffers[0].mData;
            for (uint32_t i = 0; i < frames; i++) {
                int64_t sum = 0;
                const int16_t *row = p + (size_t)(startFrame + i) * channels;
                for (uint32_t c = 0; c < channels; c++) sum += row[c];
                out[i] = (int16_t)(sum / (int64_t)channels);
            }
        }
    } else if (!f->isFloat && f->bits == 32) {
        if (planar) {
            const int32_t *ptrs[8];
            for (uint32_t c = 0; c < channels; c++) ptrs[c] = (const int32_t *)abl->mBuffers[c].mData;
            for (uint32_t i = 0; i < frames; i++) {
                double sum = 0.0;
                for (uint32_t c = 0; c < channels; c++) sum += ptrs[c] ? ptrs[c][startFrame + i] : 0;
                long iv = lrint((sum / (double)channels) / 65536.0);
                if (iv > 32767) iv = 32767;
                else if (iv < -32768) iv = -32768;
                out[i] = (int16_t)iv;
            }
        } else {
            const int32_t *p = (const int32_t *)abl->mBuffers[0].mData;
            for (uint32_t i = 0; i < frames; i++) {
                double sum = 0.0;
                const int32_t *row = p + (size_t)(startFrame + i) * channels;
                for (uint32_t c = 0; c < channels; c++) sum += row[c];
                long iv = lrint((sum / (double)channels) / 65536.0);
                if (iv > 32767) iv = 32767;
                else if (iv < -32768) iv = -32768;
                out[i] = (int16_t)iv;
            }
        }
    } else {
        memset(out, 0, (size_t)frames * sizeof(int16_t));
    }
}

static void plumeSystemCallback(PlumeSystemSource *src, const AudioBufferList *abl, const AudioTimeStamp *inInputTime) {
    if (!src || !abl) return;
    if (!atomic_load_explicit(&src->running, memory_order_acquire)) return;
    if (abl->mNumberBuffers == 0) return;
    const AudioBuffer *b0 = &abl->mBuffers[0];
    if (!b0->mData || b0->mDataByteSize == 0) return;
    const PlumeStreamFormat *f = &src->format;
    if (f->sampleRate == 0 || f->channels == 0 || f->bits == 0) return;
    uint32_t bytesPerSample = f->bits / 8;
    if (bytesPerSample == 0) return;
    uint32_t bytesPerFrame = (f->nonInterleaved ? 1u : f->channels) * bytesPerSample;
    if (bytesPerFrame == 0) return;
    uint32_t frames = (uint32_t)(b0->mDataByteSize / bytesPerFrame);
    if (frames == 0) return;
    uint64_t hostTicks = mach_absolute_time();
    if (inInputTime && (inInputTime->mFlags & kAudioTimeStampHostTimeValid) && inInputTime->mHostTime != 0) {
        hostTicks = inInputTime->mHostTime;
    }
    uint64_t startNs = plumeHostTicksToNs(hostTicks);
    uint32_t rate = f->sampleRate;
    int16_t tmp[1024];
    for (uint32_t off = 0; off < frames; off += 1024) {
        uint32_t n = frames - off;
        if (n > 1024) n = 1024;
        plumeSystemConvertChunk(abl, f, off, n, tmp);
        uint64_t chunkNs = startNs + (uint64_t)(((__uint128_t)off * 1000000000ULL) / rate);
        plumeBroadcast(src->slots, rate, chunkNs, tmp, n);
    }
}

@interface PlumeAudioEngine : NSObject
@property (nonatomic, strong) dispatch_queue_t queue;
@property (nonatomic, strong) NSMutableDictionary<NSString *, PlumeAudioSession *> *sessions;
@property (nonatomic, strong) NSMutableDictionary<NSString *, PlumeAudioSession *> *stoppedSessions;
@property (nonatomic, strong) NSMutableArray<NSString *> *stoppedOrder;
@property (nonatomic, strong) NSMutableDictionary<NSString *, PlumeMicSource *> *micSources;
@property (nonatomic, strong) id sleepObserver;
@property (nonatomic, strong) PlumeSystemSource *systemSource;
@property (nonatomic, copy) AudioObjectPropertyListenerBlock inputListener;
@property (nonatomic, copy) AudioObjectPropertyListenerBlock outputListener;
- (void)startWithRequest:(NSDictionary *)req reply:(void (^)(NSString *sessionId, NSString *code, NSString *message))reply;
- (void)stopWithSessionId:(NSString *)sid reply:(void (^)(NSDictionary *fields, NSString *code, NSString *message))reply;
- (void)interruptAllWithReason:(NSString *)reason emitInterrupted:(BOOL)emit;
- (void)shutdownWithReason:(NSString *)reason;
@end

@implementation PlumeAudioEngine

- (instancetype)init {
    self = [super init];
    if (self) {
        mach_timebase_info(&gPlumeTimebase);
        _queue = dispatch_queue_create("plume.audio", DISPATCH_QUEUE_SERIAL);
        _sessions = [NSMutableDictionary dictionary];
        _stoppedSessions = [NSMutableDictionary dictionary];
        _stoppedOrder = [NSMutableArray array];
        _micSources = [NSMutableDictionary dictionary];
        [self installHardwareListeners];
        __weak PlumeAudioEngine *weakSleep = self;
        _sleepObserver = [[[NSWorkspace sharedWorkspace] notificationCenter] addObserverForName:NSWorkspaceWillSleepNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:^(NSNotification *note) {
            (void)note;
            PlumeAudioEngine *eng = weakSleep;
            if (eng) [eng interruptAllWithReason:@"sleep" emitInterrupted:YES];
        }];
    }
    return self;
}

- (void)installHardwareListeners {
    __weak PlumeAudioEngine *weakSelf = self;
    AudioObjectPropertyAddress inAddr = {kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectPropertyAddress devAddr = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectPropertyListenerBlock inBlk = ^(UInt32 inNumberAddresses, const AudioObjectPropertyAddress *inAddresses) {
        (void)inNumberAddresses;
        (void)inAddresses;
        PlumeAudioEngine *s = weakSelf;
        if (!s) return;
        [s handleInputHardwareChanged];
    };
    self.inputListener = inBlk;
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &inAddr, self.queue, inBlk);
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &devAddr, self.queue, inBlk);

    AudioObjectPropertyAddress outAddr = {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioObjectPropertyListenerBlock outBlk = ^(UInt32 inNumberAddresses, const AudioObjectPropertyAddress *inAddresses) {
        (void)inNumberAddresses;
        (void)inAddresses;
        PlumeAudioEngine *s = weakSelf;
        if (!s) return;
        [s handleOutputHardwareChanged];
    };
    self.outputListener = outBlk;
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &outAddr, self.queue, outBlk);
}

- (void)handleInputHardwareChanged {
    for (NSString *key in [self.micSources.allKeys copy]) {
        PlumeMicSource *src = self.micSources[key];
        if (src.subscribers.count == 0) continue;
        [self configureMicSource:src force:NO];
    }
}

- (void)handleOutputHardwareChanged {
    PlumeSystemSource *src = self.systemSource;
    if (!src || src.subscribers.count == 0) return;
    [self configureSystemSource:src force:YES];
}

- (void)addWarningToSession:(PlumeAudioSession *)s kind:(NSString *)kind message:(NSString *)message {
    BOOL manifestError = NO;
    [s.metaLock lock];
    [s.warnings addObject:@{@"kind": kind ?: @"", @"message": message ?: @""}];
    if (![s writeManifestLocked]) {
        manifestError = plumeRecordIOFailureLocked(s, @"L'écriture du manifeste a échoué.");
    }
    [s.metaLock unlock];
    emitEvent(@"record_warning", @{
        @"session_id": s.sessionId ?: @"",
        @"kind": kind ?: @"",
        @"message": message ?: @"",
    });
    if (manifestError) plumeEmitIOWarning(s);
}

- (void)noteMicFallbackForSession:(PlumeAudioSession *)s {
    BOOL willWarn = !s.warnedMicFallback;
    if (willWarn) s.warnedMicFallback = YES;
    NSString *message = @"Le micro choisi n'est plus disponible, le micro du système prend le relais.";
    BOOL manifestError = NO;
    [s.metaLock lock];
    s.micDeviceChanges += 1;
    if (willWarn) [s.warnings addObject:@{@"kind": @"mic_fallback", @"message": message}];
    if (![s writeManifestLocked]) {
        manifestError = plumeRecordIOFailureLocked(s, @"L'écriture du manifeste a échoué.");
    }
    [s.metaLock unlock];
    if (willWarn) {
        emitEvent(@"record_warning", @{
            @"session_id": s.sessionId ?: @"",
            @"kind": @"mic_fallback",
            @"message": message,
        });
    }
    if (manifestError) plumeEmitIOWarning(s);
}

- (void)notifyMicFallbackForSource:(PlumeMicSource *)src {
    for (PlumeAudioSession *s in src.subscribers) {
        [self noteMicFallbackForSession:s];
    }
}

- (void)notifyMicUnavailableForSource:(PlumeMicSource *)src {
    for (PlumeAudioSession *s in src.subscribers) {
        if (s.warnedMicUnavailable) continue;
        s.warnedMicUnavailable = YES;
        [self addWarningToSession:s kind:@"mic_unavailable" message:@"Le micro n'est pas accessible."];
    }
}

- (void)noteMicDeviceChangeForSource:(PlumeMicSource *)src {
    for (PlumeAudioSession *s in src.subscribers) {
        BOOL manifestError = NO;
        [s.metaLock lock];
        s.micDeviceChanges += 1;
        if (![s writeManifestLocked]) {
            manifestError = plumeRecordIOFailureLocked(s, @"L'écriture du manifeste a échoué.");
        }
        [s.metaLock unlock];
        if (manifestError) plumeEmitIOWarning(s);
    }
}

- (void)notifySystemUnavailableForSource:(PlumeSystemSource *)src {
    for (PlumeAudioSession *s in src.subscribers) {
        if (s.warnedSystemUnavailable) continue;
        s.warnedSystemUnavailable = YES;
        [self addWarningToSession:s kind:@"system_unavailable" message:@"Le son du système n'est pas accessible."];
    }
}

- (void)noteSystemDeviceChangeForSource:(PlumeSystemSource *)src {
    for (PlumeAudioSession *s in src.subscribers) {
        BOOL manifestError = NO;
        [s.metaLock lock];
        s.sysDeviceChanges += 1;
        if (![s writeManifestLocked]) {
            manifestError = plumeRecordIOFailureLocked(s, @"L'écriture du manifeste a échoué.");
        }
        [s.metaLock unlock];
        if (manifestError) plumeEmitIOWarning(s);
    }
}

- (void)teardownMicSource:(PlumeMicSource *)src {
    atomic_store_explicit(&src->running, false, memory_order_release);
    if (src.configObserver) {
        [[NSNotificationCenter defaultCenter] removeObserver:src.configObserver];
        src.configObserver = nil;
    }
    if (src.engine) {
        AVAudioEngine *e = src.engine;
        src.engine = nil;
        @try { [e.inputNode removeTapOnBus:0]; } @catch (__unused NSException *ex) {}
        [e stop];
    }
    while (atomic_load_explicit(&src->callbacks, memory_order_acquire) > 0) {
        usleep(50);
    }
}

- (BOOL)startMicEngineForSource:(PlumeMicSource *)src device:(AudioDeviceID)dev {
    AVAudioEngine *engine = [[AVAudioEngine alloc] init];
    AVAudioInputNode *input = engine.inputNode;
    AudioUnit au = input.audioUnit;
    if (!au) return NO;
    if (dev != kAudioObjectUnknown) {
        OSStatus st = AudioUnitSetProperty(au, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &dev, sizeof(dev));
        if (st != noErr) return NO;
    }
    AVAudioFormat *fmt = [input inputFormatForBus:0];
    if (!fmt || fmt.sampleRate <= 0 || fmt.channelCount == 0) fmt = [input outputFormatForBus:0];
    if (!fmt || fmt.sampleRate <= 0 || fmt.channelCount == 0) return NO;
    src->fRate = (uint32_t)llround(fmt.sampleRate);
    src->fChannels = (uint32_t)fmt.channelCount;
    src->fCommon = (NSInteger)fmt.commonFormat;
    src->fInterleaved = fmt.isInterleaved;
    PlumeMicSource *tapSrc = src;
    @try {
        [input installTapOnBus:0 bufferSize:4096 format:fmt block:^(AVAudioPCMBuffer *buffer, AVAudioTime *when) {
            PlumeMicSource *keep = tapSrc;
            atomic_fetch_add_explicit(&keep->callbacks, 1, memory_order_acq_rel);
            plumeMicCallback(keep, buffer, when);
            atomic_fetch_sub_explicit(&keep->callbacks, 1, memory_order_release);
        }];
    } @catch (NSException *ex) {
        return NO;
    }
    __weak PlumeAudioEngine *weakSelf = self;
    __weak PlumeMicSource *weakSrc = src;
    id token = [[NSNotificationCenter defaultCenter] addObserverForName:AVAudioEngineConfigurationChangeNotification object:engine queue:nil usingBlock:^(NSNotification *note) {
        (void)note;
        PlumeAudioEngine *eng = weakSelf;
        PlumeMicSource *strongSrc = weakSrc;
        if (eng && strongSrc) {
            dispatch_async(eng.queue, ^{
                [eng micConfigurationChangedForSource:strongSrc];
            });
        }
    }];
    src.configObserver = token;
    [engine prepare];
    NSError *err = nil;
    if (![engine startAndReturnError:&err]) {
        [[NSNotificationCenter defaultCenter] removeObserver:token];
        src.configObserver = nil;
        @try { [input removeTapOnBus:0]; } @catch (__unused NSException *ex) {}
        [engine stop];
        return NO;
    }
    src.engine = engine;
    atomic_store_explicit(&src->running, true, memory_order_release);
    return YES;
}

// macOS signale aussi un changement quand Plume choisit lui-même le micro. Tout reconstruire à chaque
// signal relançait le micro en boucle, sans qu'aucun son n'arrive : on garde le moteur tant que le
// micro et son format sont les mêmes, et on s'arrête après cinq essais sans son.
- (void)micConfigurationChangedForSource:(PlumeMicSource *)src {
    AVAudioEngine *engine = src.engine;
    if (!engine || src.subscribers.count == 0) return;
    if (atomic_exchange_explicit(&src->heard, false, memory_order_acq_rel)) src->restarts = 0;
    AVAudioFormat *fmt = [engine.inputNode inputFormatForBus:0];
    BOOL sameFormat = fmt && (uint32_t)llround(fmt.sampleRate) == src->fRate && (uint32_t)fmt.channelCount == src->fChannels;
    if (engine.isRunning && sameFormat) {
        [self configureMicSource:src force:NO];
        return;
    }
    src->restarts += 1;
    if (src->restarts > 5) {
        [self teardownMicSource:src];
        [self notifyMicUnavailableForSource:src];
        return;
    }
    NSError *err = nil;
    if (sameFormat && [engine startAndReturnError:&err]) {
        [self configureMicSource:src force:NO];
        return;
    }
    [self configureMicSource:src force:YES];
}

- (void)configureMicSource:(PlumeMicSource *)src force:(BOOL)force {
    if (!src || src.subscribers.count == 0) return;
    AVAuthorizationStatus access = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (access == AVAuthorizationStatusNotDetermined) {
        // Premier enregistrement : macOS pose la question, puis le micro s'ouvre si la session dure encore.
        __weak PlumeAudioEngine *weakSelf = self;
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
            PlumeAudioEngine *eng = weakSelf;
            if (!eng) return;
            dispatch_async(eng.queue, ^{
                if (granted) [eng configureMicSource:src force:YES];
                else [eng notifyMicUnavailableForSource:src];
            });
        }];
        // Rien à signaler tant que la question est posée : seul un refus rend le micro inaccessible.
        [self teardownMicSource:src];
        return;
    }
    if (access != AVAuthorizationStatusAuthorized) {
        [self teardownMicSource:src];
        [self notifyMicUnavailableForSource:src];
        return;
    }
    NSString *req = src.requestedUID ?: @"";
    AudioDeviceID dev = kAudioObjectUnknown;
    BOOL fellBackNow = NO;
    if (req.length > 0) {
        if (!src->usingFallback) {
            AudioDeviceID d = deviceIDForUID(req);
            if (d != kAudioObjectUnknown && deviceHasInput(d)) dev = d;
            else {
                src->usingFallback = YES;
                fellBackNow = YES;
            }
        }
        if (src->usingFallback) {
            AudioDeviceID def = defaultInputDevice();
            if (def != kAudioObjectUnknown && deviceHasInput(def)) dev = def;
        }
    } else {
        AudioDeviceID def = defaultInputDevice();
        if (def != kAudioObjectUnknown && deviceHasInput(def)) dev = def;
    }
    if (dev == kAudioObjectUnknown) {
        [self teardownMicSource:src];
        [self notifyMicUnavailableForSource:src];
        return;
    }
    BOOL hadEngine = (src.engine != nil);
    BOOL hadPrev = src->startedOnce;
    AudioDeviceID prevDev = src->lastDeviceID;
    if (fellBackNow) [self notifyMicFallbackForSource:src];
    if (!force && hadEngine && dev == prevDev) return;
    if (hadEngine) [self teardownMicSource:src];
    BOOL ok = [self startMicEngineForSource:src device:dev];
    if (!ok && req.length > 0 && !src->usingFallback) {
        src->usingFallback = YES;
        [self notifyMicFallbackForSource:src];
        fellBackNow = YES;
        AudioDeviceID def = defaultInputDevice();
        if (def != kAudioObjectUnknown && deviceHasInput(def)) {
            ok = [self startMicEngineForSource:src device:def];
            dev = def;
        }
    }
    if (ok) {
        src->lastDeviceID = dev;
        src->startedOnce = YES;
        if (hadPrev && prevDev != kAudioObjectUnknown && prevDev != dev && !fellBackNow) {
            [self noteMicDeviceChangeForSource:src];
        }
    } else {
        [self teardownMicSource:src];
        [self notifyMicUnavailableForSource:src];
    }
}

- (void)acquireMicroForSession:(PlumeAudioSession *)s {
    if (!s.micEnabled) return;
    NSString *key = @"default";
    BOOL fallbackAtStart = NO;
    if (s.micUID.length > 0) {
        AudioDeviceID d = deviceIDForUID(s.micUID);
        if (d != kAudioObjectUnknown && deviceHasInput(d)) key = s.micUID;
        else fallbackAtStart = YES;
    }
    PlumeMicSource *src = self.micSources[key];
    if (!src) {
        src = [[PlumeMicSource alloc] init];
        src.requestedUID = [key isEqualToString:@"default"] ? @"" : key;
        self.micSources[key] = src;
    }
    if (!plumeSlotsSubscribe(src->slots, &s->micRing)) {
        if (!s.warnedMicUnavailable) {
            s.warnedMicUnavailable = YES;
            [self addWarningToSession:s kind:@"mic_unavailable" message:@"Le micro n'est pas accessible."];
        }
        return;
    }
    [src.subscribers addObject:s];
    s.micSourceKey = key;
    if (fallbackAtStart && !s.warnedMicFallback) [self noteMicFallbackForSession:s];
    if (src->usingFallback && s.micUID.length > 0 && !s.warnedMicFallback) {
        [self noteMicFallbackForSession:s];
    }
    [self configureMicSource:src force:NO];
}

- (void)stopSystemTap:(PlumeSystemSource *)src {
    atomic_store_explicit(&src->running, false, memory_order_release);
    if (src->aggID != kAudioObjectUnknown) {
        if (src->ioProc) {
            AudioDeviceStop(src->aggID, src->ioProc);
            AudioDeviceDestroyIOProcID(src->aggID, src->ioProc);
            src->ioProc = NULL;
        }
        if (dispatch_get_specific(&kPlumeSystemIOQueueKey) == NULL) {
            dispatch_sync(src->ioQueue, ^{});
        }
        while (atomic_load_explicit(&src->callbacks, memory_order_acquire) > 0) {
            usleep(50);
        }
        AudioHardwareDestroyAggregateDevice(src->aggID);
        src->aggID = kAudioObjectUnknown;
    } else if (dispatch_get_specific(&kPlumeSystemIOQueueKey) == NULL) {
        dispatch_sync(src->ioQueue, ^{});
    }
    if (src->tapID != kAudioObjectUnknown) {
        AudioHardwareDestroyProcessTap(src->tapID);
        src->tapID = kAudioObjectUnknown;
    }
}

- (BOOL)startSystemTapForSource:(PlumeSystemSource *)src outUID:(NSString *)outUID {
    if (@available(macOS 14.2, *)) {
        // continue
    } else {
        return NO;
    }
    NSMutableArray<NSNumber *> *exclude = [NSMutableArray array];
    pid_t me = getpid();
    pid_t parent = getppid();
    if (me > 0) [exclude addObject:@(me)];
    if (parent > 0 && parent != me) [exclude addObject:@(parent)];
    CATapDescription *desc = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:exclude];
    if (!desc) return NO;
    desc.UUID = [NSUUID UUID];
    desc.name = @"Plume System Audio";
    desc.privateTap = YES;
    desc.muteBehavior = CATapUnmuted;

    AudioObjectID tapID = kAudioObjectUnknown;
    OSStatus st = AudioHardwareCreateProcessTap(desc, &tapID);
    if (st != noErr || tapID == kAudioObjectUnknown) return NO;
    AudioStreamBasicDescription asbd;
    UInt32 sz = sizeof(asbd);
    AudioObjectPropertyAddress fa = {kAudioTapPropertyFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    st = AudioObjectGetPropertyData(tapID, &fa, 0, NULL, &sz, &asbd);
    if (st != noErr || sz < sizeof(asbd)) {
        AudioHardwareDestroyProcessTap(tapID);
        return NO;
    }
    src->format.sampleRate = asbd.mSampleRate > 0 ? (uint32_t)llround(asbd.mSampleRate) : 48000;
    src->format.channels = asbd.mChannelsPerFrame > 0 ? asbd.mChannelsPerFrame : 2;
    src->format.bits = asbd.mBitsPerChannel > 0 ? asbd.mBitsPerChannel : 32;
    src->format.isFloat = (asbd.mFormatFlags & kAudioFormatFlagIsFloat) != 0;
    src->format.nonInterleaved = (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;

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
        return NO;
    }

    PlumeSystemSource *ioSrc = src;
    AudioDeviceIOProcID procID = NULL;
    st = AudioDeviceCreateIOProcIDWithBlock(&procID, aggID, src->ioQueue, ^(const AudioTimeStamp *inNow, const AudioBufferList *inInputData, const AudioTimeStamp *inInputTime, AudioBufferList *outOutputData, const AudioTimeStamp *inOutputTime) {
        (void)inNow;
        (void)outOutputData;
        (void)inOutputTime;
        PlumeSystemSource *keep = ioSrc;
        atomic_fetch_add_explicit(&keep->callbacks, 1, memory_order_acq_rel);
        plumeSystemCallback(keep, inInputData, inInputTime);
        atomic_fetch_sub_explicit(&keep->callbacks, 1, memory_order_release);
    });
    if (st != noErr || !procID) {
        AudioHardwareDestroyAggregateDevice(aggID);
        AudioHardwareDestroyProcessTap(tapID);
        return NO;
    }
    st = AudioDeviceStart(aggID, procID);
    if (st != noErr) {
        AudioDeviceDestroyIOProcID(aggID, procID);
        AudioHardwareDestroyAggregateDevice(aggID);
        AudioHardwareDestroyProcessTap(tapID);
        return NO;
    }
    src->tapID = tapID;
    src->aggID = aggID;
    src->ioProc = procID;
    atomic_store_explicit(&src->running, true, memory_order_release);
    return YES;
}

- (void)configureSystemSource:(PlumeSystemSource *)src force:(BOOL)force {
    if (!src || src.subscribers.count == 0) return;
    AudioDeviceID outDev = defaultOutputDevice();
    NSString *outUID = deviceUIDForID(outDev);
    if (outDev == kAudioObjectUnknown || !outUID.length) {
        [self stopSystemTap:src];
        [self notifySystemUnavailableForSource:src];
        return;
    }
    BOOL hadPrev = src->startedOnce;
    AudioDeviceID prevDev = src->lastOutputID;
    if (!force && src->ioProc != NULL && src->lastOutputID == outDev) return;
    [self stopSystemTap:src];
    BOOL ok = [self startSystemTapForSource:src outUID:outUID];
    if (ok) {
        src->lastOutputID = outDev;
        src->startedOnce = YES;
        if (hadPrev && prevDev != kAudioObjectUnknown && prevDev != outDev) {
            [self noteSystemDeviceChangeForSource:src];
        }
    } else {
        [self stopSystemTap:src];
        [self notifySystemUnavailableForSource:src];
    }
}

- (void)acquireSystemForSession:(PlumeAudioSession *)s {
    if (!s.systemEnabled) return;
    if (!self.systemSource) self.systemSource = [[PlumeSystemSource alloc] init];
    PlumeSystemSource *src = self.systemSource;
    if (!plumeSlotsSubscribe(src->slots, &s->sysRing)) {
        if (!s.warnedSystemUnavailable) {
            s.warnedSystemUnavailable = YES;
            [self addWarningToSession:s kind:@"system_unavailable" message:@"Le son du système n'est pas accessible."];
        }
        return;
    }
    [src.subscribers addObject:s];
    s.hasSystemSource = YES;
    [self configureSystemSource:src force:NO];
}

- (void)unsubscribeSession:(PlumeAudioSession *)s {
    if (s.micSourceKey.length) {
        PlumeMicSource *src = self.micSources[s.micSourceKey];
        if (src) {
            plumeSlotsUnsubscribe(src->slots, &s->micRing);
            [src.subscribers removeObjectIdenticalTo:s];
            if (src.subscribers.count == 0) {
                [self teardownMicSource:src];
                [self.micSources removeObjectForKey:s.micSourceKey];
            }
        }
        s.micSourceKey = @"";
    }
    if (s.hasSystemSource && self.systemSource) {
        PlumeSystemSource *src = self.systemSource;
        plumeSlotsUnsubscribe(src->slots, &s->sysRing);
        [src.subscribers removeObjectIdenticalTo:s];
        if (src.subscribers.count == 0) {
            [self stopSystemTap:src];
            self.systemSource = nil;
        }
        s.hasSystemSource = NO;
    }
}

- (void)finalizeSession:(PlumeAudioSession *)s state:(NSString *)state reason:(NSString *)reason emitInterrupted:(BOOL)emit {
    [self unsubscribeSession:s];
    [s.metaLock lock];
    s.pendingState = state ?: @"stopped";
    s.pendingReason = reason ?: @"";
    [s.metaLock unlock];
    atomic_store_explicit(&s->stopTimeNs, plumeNowNs(), memory_order_release);
    plumeRingClose(&s->micRing);
    plumeRingClose(&s->sysRing);
    atomic_store_explicit(&s->stopRequested, true, memory_order_release);
    if (s->doneSem) dispatch_semaphore_wait(s->doneSem, DISPATCH_TIME_FOREVER);
    [self.sessions removeObjectForKey:s.sessionId];
    if (s.sessionId) {
        if (!self.stoppedSessions[s.sessionId]) [self.stoppedOrder addObject:s.sessionId];
        self.stoppedSessions[s.sessionId] = s;
        while (self.stoppedOrder.count > 16) {
            NSString *old = self.stoppedOrder.firstObject;
            [self.stoppedOrder removeObjectAtIndex:0];
            [self.stoppedSessions removeObjectForKey:old];
        }
    }
    if (emit) {
        emitEvent(@"record_interrupted", @{
            @"session_id": s.sessionId ?: @"",
            @"reason": reason ?: @"",
            @"elapsed_ms": @(s.elapsedMs),
            @"mic_bytes": @(s.micBytes),
            @"system_bytes": @(s.sysBytes),
        });
    }
}

- (NSDictionary *)stopFieldsForSession:(PlumeAudioSession *)s alreadyStopped:(BOOL)already {
    BOOL interrupted = [s.state isEqualToString:@"interrupted"];
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"session_id"] = s.sessionId ?: @"";
    d[@"elapsed_ms"] = @(s.elapsedMs);
    d[@"duration_ms"] = @(s.durationMs);
    d[@"mic_bytes"] = @(s.micBytes);
    d[@"system_bytes"] = @(s.sysBytes);
    d[@"interrupted"] = @(interrupted);
    d[@"reason"] = interrupted ? (s.reason ?: @"") : @"";
    if (already) d[@"already_stopped"] = @YES;
    return d;
}

- (void)startSessionOnQueue:(NSDictionary *)req reply:(void (^)(NSString *sessionId, NSString *code, NSString *message))reply {
    NSString *dir = strArg(req, @"session_dir");
    if (!dir.length) {
        reply(nil, @"bad_request", @"session_dir requis");
        return;
    }
    NSString *sessionId = strArg(req, @"session_id");
    if (!sessionId.length) sessionId = [NSString stringWithFormat:@"s%@", [NSUUID UUID].UUIDString];
    if (self.sessions[sessionId]) {
        reply(nil, @"session_exists", @"Cette session existe déjà");
        return;
    }
    [[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:NULL];
    NSString *micPath = [dir stringByAppendingPathComponent:@"mic.pcm"];
    NSString *sysPath = [dir stringByAppendingPathComponent:@"system.pcm"];
    NSString *manifestPath = [dir stringByAppendingPathComponent:@"session.json"];
    int mfd = open(micPath.UTF8String, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int sfd = open(sysPath.UTF8String, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (mfd < 0 || sfd < 0) {
        if (mfd >= 0) close(mfd);
        if (sfd >= 0) close(sfd);
        reply(nil, @"io", @"Impossible d'ouvrir les fichiers de session");
        return;
    }
    PlumeAudioSession *s = [[PlumeAudioSession alloc] init];
    if (!plumeRingInit(&s->micRing, kPlumeRingCapacity, kPlumeMetaCapacity) ||
        !plumeRingInit(&s->sysRing, kPlumeRingCapacity, kPlumeMetaCapacity)) {
        plumeRingFree(&s->micRing);
        plumeRingFree(&s->sysRing);
        close(mfd);
        close(sfd);
        reply(nil, @"io", @"Impossible d'initialiser les tampons audio");
        return;
    }
    s->ringsInitialized = YES;
    s.sessionId = sessionId;
    s.dir = dir;
    s.micPath = micPath;
    s.sysPath = sysPath;
    s.manifestPath = manifestPath;
    s.micEnabled = boolArg(req, @"mic_enabled", NO);
    s.systemEnabled = boolArg(req, @"system_enabled", NO);
    s.micUID = strArg(req, @"mic_uid") ?: @"";
    s.originNs = plumeNowNs();
    s.startedAt = (uint64_t)time(NULL);
    s.metaLock = [[NSLock alloc] init];
    s.state = @"recording";
    s.reason = @"";
    s.gaps = [NSMutableArray array];
    s.warnings = [NSMutableArray array];
    s->micTrack = (PlumeTrack){ .fd = mfd, .enabled = s.micEnabled, .writtenSamples = 0 };
    s->sysTrack = (PlumeTrack){ .fd = sfd, .enabled = s.systemEnabled, .writtenSamples = 0 };
    atomic_init(&s->stopRequested, false);
    atomic_init(&s->stopTimeNs, 0);
    if (![s persistManifest]) {
        close(mfd);
        close(sfd);
        s->micTrack.fd = -1;
        s->sysTrack.fd = -1;
        reply(nil, @"io", @"Impossible d'écrire le manifeste de session");
        return;
    }
    self.sessions[sessionId] = s;
    [self.stoppedSessions removeObjectForKey:sessionId];
    [self.stoppedOrder removeObject:sessionId];
    [s startWriter];
    [self acquireMicroForSession:s];
    [self acquireSystemForSession:s];
    reply(sessionId, nil, nil);
}

- (void)startWithRequest:(NSDictionary *)req reply:(void (^)(NSString *sessionId, NSString *code, NSString *message))reply {
    dispatch_async(self.queue, ^{
        @autoreleasepool {
            [self startSessionOnQueue:req reply:reply];
        }
    });
}

- (void)stopWithSessionId:(NSString *)sid reply:(void (^)(NSDictionary *fields, NSString *code, NSString *message))reply {
    NSString *sessionId = sid ?: @"";
    dispatch_async(self.queue, ^{
        @autoreleasepool {
            if (sessionId.length > 0) {
                PlumeAudioSession *s = self.sessions[sessionId];
                if (s) {
                    [self finalizeSession:s state:@"stopped" reason:@"" emitInterrupted:NO];
                    if ([s.state isEqualToString:@"failed"]) {
                        NSString *msg = s.ioErrorMessage.length ? s.ioErrorMessage : (s.reason.length ? s.reason : @"L'écriture audio a échoué.");
                        reply(nil, @"io", msg);
                    } else {
                        reply([self stopFieldsForSession:s alreadyStopped:NO], nil, nil);
                    }
                } else {
                    PlumeAudioSession *archived = self.stoppedSessions[sessionId];
                    if (archived) {
                        if ([archived.state isEqualToString:@"failed"]) {
                            NSString *msg = archived.ioErrorMessage.length ? archived.ioErrorMessage : (archived.reason.length ? archived.reason : @"L'écriture audio a échoué.");
                            reply(nil, @"io", msg);
                        } else {
                            reply([self stopFieldsForSession:archived alreadyStopped:YES], nil, nil);
                        }
                    } else {
                        reply(@{
                            @"session_id": sessionId,
                            @"elapsed_ms": @0,
                            @"duration_ms": @0,
                            @"mic_bytes": @0,
                            @"system_bytes": @0,
                            @"interrupted": @NO,
                            @"reason": @"",
                            @"already_stopped": @YES,
                        }, nil, nil);
                    }
                }
                return;
            }
            NSArray<PlumeAudioSession *> *active = [self.sessions.allValues sortedArrayUsingComparator:^NSComparisonResult(PlumeAudioSession *a, PlumeAudioSession *b) {
                if (a.startedAt < b.startedAt) return NSOrderedAscending;
                if (a.startedAt > b.startedAt) return NSOrderedDescending;
                return [a.sessionId compare:b.sessionId];
            }];
            if (active.count == 0) {
                reply(@{
                    @"session_id": @"",
                    @"elapsed_ms": @0,
                    @"duration_ms": @0,
                    @"mic_bytes": @0,
                    @"system_bytes": @0,
                    @"interrupted": @NO,
                    @"reason": @"",
                    @"already_stopped": @YES,
                }, nil, nil);
                return;
            }
            PlumeAudioSession *last = nil;
            PlumeAudioSession *failed = nil;
            for (PlumeAudioSession *s in active) {
                [self finalizeSession:s state:@"stopped" reason:@"" emitInterrupted:NO];
                last = s;
                if (!failed && [s.state isEqualToString:@"failed"]) failed = s;
            }
            if (failed) {
                NSString *msg = failed.ioErrorMessage.length ? failed.ioErrorMessage : (failed.reason.length ? failed.reason : @"L'écriture audio a échoué.");
                reply(nil, @"io", msg);
            } else {
                reply([self stopFieldsForSession:last alreadyStopped:NO], nil, nil);
            }
        }
    });
}

- (void)interruptAllOnQueueWithReason:(NSString *)reason emitInterrupted:(BOOL)emit {
    NSArray<PlumeAudioSession *> *active = [self.sessions.allValues sortedArrayUsingComparator:^NSComparisonResult(PlumeAudioSession *a, PlumeAudioSession *b) {
        if (a.startedAt < b.startedAt) return NSOrderedAscending;
        if (a.startedAt > b.startedAt) return NSOrderedDescending;
        return [a.sessionId compare:b.sessionId];
    }];
    for (PlumeAudioSession *s in active) {
        [self finalizeSession:s state:@"interrupted" reason:reason emitInterrupted:emit];
    }
}

- (void)interruptAllWithReason:(NSString *)reason emitInterrupted:(BOOL)emit {
    dispatch_sync(self.queue, ^{
        @autoreleasepool {
            [self interruptAllOnQueueWithReason:reason emitInterrupted:emit];
        }
    });
}

- (void)shutdownWithReason:(NSString *)reason {
    dispatch_sync(self.queue, ^{
        @autoreleasepool {
            [self interruptAllOnQueueWithReason:reason emitInterrupted:YES];
        }
    });
}

@end

static PlumeAudioEngine *gAudioEngine;

#pragma mark - Détection des applications qui utilisent le micro

static size_t collectExcludedPids(pid_t *pids, size_t max) {
    size_t count = 0;
    pid_t me = getpid();
    pids[count++] = me;
    pid_t cur = me;
    for (int gen = 0; gen < 8 && count < max; gen++) {
        struct kinfo_proc info;
        size_t size = sizeof(info);
        int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, cur};
        if (sysctl(mib, 4, &info, &size, NULL, 0) != 0 || size == 0) break;
        pid_t parent = info.kp_eproc.e_ppid;
        if (parent <= 0 || parent == cur) break;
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
    return count;
}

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
        pid_t excluded[9];
        size_t excludedCount = collectExcludedPids(excluded, sizeof(excluded) / sizeof(excluded[0]));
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
            if (pid <= 0) continue;
            bool excludedPid = false;
            for (size_t k = 0; k < excludedCount; k++) {
                if (excluded[k] == pid) {
                    excludedPid = true;
                    break;
                }
            }
            if (excludedPid) continue;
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

// Applications ouvertes, au micro ou non : nom de l'exécutable principal de chaque paquet .app. Les
// sous-processus logés dans un paquet imbriqué (« Helper.app ») sont écartés. Vide si la lecture échoue.
static NSArray<NSDictionary *> *listOpenApps(void) {
    int wanted = proc_listallpids(NULL, 0);
    if (wanted <= 0) return @[];
    int cap = wanted + 64;
    pid_t *pids = (pid_t *)calloc((size_t)cap, sizeof(pid_t));
    if (!pids) return @[];
    int got = proc_listallpids(pids, cap * (int)sizeof(pid_t));
    NSMutableArray<NSDictionary *> *out = [NSMutableArray array];
    for (int i = 0; i < got && i < cap; i++) {
        char path[PROC_PIDPATHINFO_MAXSIZE];
        if (pids[i] <= 0 || proc_pidpath(pids[i], path, sizeof(path)) <= 0) continue;
        const char *app = strstr(path, ".app/");
        if (!app || strstr(app + 1, ".app/")) continue;
        const char *base = strrchr(path, '/');
        NSString *name = [NSString stringWithUTF8String:base ? base + 1 : path];
        if (name.length) [out addObject:@{@"name": name, @"pid": @((int)pids[i])}];
    }
    free(pids);
    return out;
}

static dispatch_queue_t gDetectQueue;
static dispatch_source_t gDetectTimer;

static void handleDetectStart(id rid) {
    if (gDetectTimer) {
        respondFields(rid, @{});
        return;
    }
    if (!gDetectQueue) gDetectQueue = dispatch_queue_create("plume.detect", DISPATCH_QUEUE_SERIAL);
    gDetectTimer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, gDetectQueue);
    dispatch_source_set_timer(gDetectTimer, dispatch_time(DISPATCH_TIME_NOW, 500 * NSEC_PER_MSEC), 500 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(gDetectTimer, ^{
        if (!gDetectTimer) return;
        emitEvent(@"mic_processes", @{@"apps": listMicProcesses(), @"open": listOpenApps()});
    });
    dispatch_resume(gDetectTimer);
    respondFields(rid, @{});
    dispatch_async(gDetectQueue, ^{
        if (!gDetectTimer) return;
        emitEvent(@"mic_processes", @{@"apps": listMicProcesses(), @"open": listOpenApps()});
    });
}

static void handleDetectStop(id rid) {
    if (gDetectTimer) {
        dispatch_source_cancel(gDetectTimer);
        gDetectTimer = nil;
    }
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
    bool hardware; // appui vu par le clavier matériel, et non envoyé par un logiciel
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
    if (!plumeAccessGranted()) {
        [gTapLock unlock];
        return NO;
    }
    dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    dispatch_semaphore_t stopped = dispatch_semaphore_create(0);
    gTapReady = ready;
    gTapStopped = stopped;
    // Une touche tenue pendant la recréation garde son état, sinon son relâchement serait ignoré.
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

// Un relâchement perdu (veille, saisie sécurisée, écoute coupée) laisserait la touche « appuyée » et
// ferait ignorer l'appui suivant. L'état physique du clavier tranche.
static void plumeReleaseLostKeys(void) {
    BOOL released[2] = {NO, NO};
    BOOL escape = NO;
    [gTapLock lock];
    for (int i = 0; i < 2; i++) {
        PlumeTapBinding *b = &gBindings[i];
        if (b->used && b->pressed && b->hardware && !CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, b->pressedKey)) {
            b->pressed = false;
            released[i] = YES;
        }
    }
    if (gEscapePressed && !CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, 53)) {
        gEscapePressed = false;
        escape = gEscapeMonitor;
    }
    [gTapLock unlock];
    for (int i = 0; i < 2; i++) {
        if (released[i]) emitEvent(@"hotkey", @{@"slot": i == 0 ? @"dictation" : @"meeting", @"phase": @"released", @"repeat": @NO});
    }
    if (escape) emitEvent(@"escape", @{@"pressed": @NO, @"repeat": @NO});
}

// Contrôle de l'écoute toutes les 5 s, d'après Hex (anomalyco/hex, src/suppression/tap.rs, licence MIT) :
// macOS peut la couper sans prévenir. Elle est réactivée, sinon recréée, avec des essais de plus en
// plus espacés (5 s à 60 s) tant que macOS la refuse. Appelé sur la file principale.
static void plumeTapHealthCheck(void) {
    static unsigned stuck = 0;
    static unsigned wait = 0;
    [gTapLock lock];
    bool needed = gBindings[0].used || gBindings[1].used || gEscapeMonitor;
    CFMachPortRef tap = gTap ? (CFMachPortRef)CFRetain(gTap) : NULL;
    [gTapLock unlock];
    BOOL alive = NO;
    if (needed && tap && CFMachPortIsValid(tap)) {
        if (!CGEventTapIsEnabled(tap)) CGEventTapEnable(tap, true);
        alive = CGEventTapIsEnabled(tap);
    }
    if (tap) CFRelease(tap);
    if (!needed) return;
    if (alive) {
        stuck = wait = 0;
        plumeReleaseLostKeys();
        return;
    }
    if (!plumeAccessGranted()) {
        // Rien à recréer sans accès, mais la reprise sera immédiate quand il reviendra.
        stuck = wait = 0;
        return;
    }
    if (wait > 0) {
        wait--;
        return;
    }
    wait = MIN((1u << MIN(stuck, 4u)) - 1u, 11u);
    stuck++;
    plumeReleaseLostKeys();
    stopPlumeTapNow();
    (void)startPlumeTap();
}

static CGEventRef plumeTapHandleEvent(CGEventType type, CGEventRef ev) {
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        [gTapLock lock];
        CFMachPortRef tap = gTap;
        [gTapLock unlock];
        if (tap) CGEventTapEnable(tap, true);
        plumeReleaseLostKeys();
        return ev;
    }
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return ev;
    if (ev == NULL) return ev;
    if (CGEventGetIntegerValueField(ev, kCGEventSourceUserData) == PLUME_EVENT_MAGIC) return ev;
    pid_t sourcePid = (pid_t)CGEventGetIntegerValueField(ev, kCGEventSourceUnixProcessID);
    if (sourcePid == getpid()) return ev;

    CGKeyCode keycode = (CGKeyCode)CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode);
    // Les modificateurs de l'événement seuls : l'état de la session peut garder une touche relâchée.
    CGEventFlags mods = CGEventGetFlags(ev) & kPlumeTapModMask;
    BOOL nakedEscape = mods == 0;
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
                // Un appui qui n'est pas une répétition est nouveau, même si le relâchement
                // précédent s'est perdu.
                if (!repeat) {
                    gEscapePressed = true;
                    emitEscapeDown = YES;
                }
                consume = YES;
            }
        }
        if (!consume) {
            for (int i = 0; i < 2; i++) {
                PlumeTapBinding *b = &gBindings[i];
                if (!b->used || keycode != b->macKey) continue;
                if (repeat) {
                    if (!b->pressed) continue;
                    consume = YES;
                    break;
                }
                if (mods == b->cgMods) {
                    b->pressed = true;
                    b->hardware = CGEventSourceKeyState(kCGEventSourceStateHIDSystemState, keycode);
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
    if (!plumeAccessGranted()) {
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
        if (!plumeAccessGranted()) respondAccessibilityError(rid, NO, NO);
        else respondError(rid, @"tap_failed", @"macOS n'a pas encore activé l'écoute du raccourci.");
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
        if (!plumeAccessGranted()) {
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
            respondAccessibilityError(rid, YES, plumeAccessGranted());
            return;
        }
    } else {
        [gTapLock lock];
        gEscapeMonitor = false;
        [gTapLock unlock];
        stopPlumeTapIfIdle();
    }
    BOOL ax = plumeAccessGranted();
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
    pid_t parentPid = getppid();
    if (!front || front.processIdentifier == myPid ||
        (parentPid > 0 && front.processIdentifier == parentPid)) {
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

    if (!plumeAccessGranted()) {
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

static BOOL gPillFontsTried = NO;
static BOOL gPillFontLoaded = NO;
static CTFontRef gPillFont = NULL;

static void ensurePillFonts(void) {
    if (gPillFontsTried) return;
    gPillFontsTried = YES;
    char exeBuf[PATH_MAX];
    uint32_t exeSize = (uint32_t)sizeof(exeBuf);
    NSString *exeDir = nil;
    if (_NSGetExecutablePath(exeBuf, &exeSize) == 0) {
        NSString *exePath = [NSString stringWithUTF8String:exeBuf];
        exeDir = [exePath stringByDeletingLastPathComponent];
    }
    NSMutableArray<NSString *> *candidates = [NSMutableArray array];
    if (exeDir != nil) {
        [candidates addObject:[exeDir stringByAppendingPathComponent:@"../../../../Resources/fonts/Figtree-Medium.ttf"]];
        [candidates addObject:[exeDir stringByAppendingPathComponent:@"../Resources/fonts/Figtree-Medium.ttf"]];
        [candidates addObject:[exeDir stringByAppendingPathComponent:@"fonts/Figtree-Medium.ttf"]];
        [candidates addObject:[exeDir stringByAppendingPathComponent:@"../design/plume-fonts/Figtree-Medium.ttf"]];
    }
    [candidates addObject:@"design/plume-fonts/Figtree-Medium.ttf"];
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *path in candidates) {
        if (![fm fileExistsAtPath:path]) continue;
        NSURL *url = [NSURL fileURLWithPath:path];
        CFErrorRef err = NULL;
        BOOL ok = CTFontManagerRegisterFontsForURL((__bridge CFURLRef)url, kCTFontManagerScopeProcess, &err);
        if (err != NULL) CFRelease(err);
        if (ok) {
            gPillFontLoaded = YES;
            break;
        }
    }
    CTFontRef font = NULL;
    if (gPillFontLoaded) {
        CTFontDescriptorRef base = CTFontDescriptorCreateWithNameAndSize(CFSTR("Figtree-Medium"), 13.0);
        if (base != NULL) {
            NSArray *features = @[ @{
                (__bridge id)kCTFontFeatureTypeIdentifierKey: @(kNumberSpacingType),
                (__bridge id)kCTFontFeatureSelectorIdentifierKey: @(kMonospacedNumbersSelector),
            } ];
            const void *keys[] = { kCTFontFeatureSettingsAttribute };
            const void *vals[] = { (__bridge CFTypeRef)features };
            CFDictionaryRef attrs = CFDictionaryCreate(NULL, keys, vals, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CTFontDescriptorRef desc = CTFontDescriptorCreateCopyWithAttributes(base, attrs);
            CFRelease(attrs);
            CFRelease(base);
            if (desc != NULL) {
                font = CTFontCreateWithFontDescriptor(desc, 13.0, NULL);
                CFRelease(desc);
            }
        }
    }
    if (font == NULL) {
        NSString *fallback = gPillFontLoaded ? @"Figtree-Medium" : @".AppleSystemUIFontMedium";
        font = CTFontCreateWithName((__bridge CFStringRef)fallback, 13.0, NULL);
    }
    if (font == NULL) {
        font = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 13.0, NULL);
    }
    gPillFont = font;
}

static NSColor *pillRGB(unsigned int hex) {
    return [NSColor colorWithSRGBRed:(CGFloat)((hex >> 16) & 255u) / 255.0
                               green:(CGFloat)((hex >> 8) & 255u) / 255.0
                                blue:(CGFloat)(hex & 255u) / 255.0
                               alpha:1.0];
}

typedef NS_ENUM(NSInteger, PillKind) {
    PillKindLegacy = 0,
    PillKindListening,
    PillKindWorking,
    PillKindDone,
    PillKindCopied,
    PillKindMessage,
};

static PillKind pillKindForState(NSString *state) {
    if (![state isKindOfClass:[NSString class]] || state.length == 0) return PillKindLegacy;
    if ([state isEqualToString:@"listening"]) return PillKindListening;
    if ([state isEqualToString:@"working"]) return PillKindWorking;
    if ([state isEqualToString:@"done"]) return PillKindDone;
    if ([state isEqualToString:@"copied"]) return PillKindCopied;
    if ([state isEqualToString:@"message"]) return PillKindMessage;
    return PillKindLegacy;
}

static CGFloat pillIconWidth(PillKind kind) {
    switch (kind) {
        case PillKindListening:
        case PillKindLegacy: return 27.0;
        case PillKindWorking: return 23.0;
        case PillKindDone:
        case PillKindCopied: return 16.0;
        case PillKindMessage: return 0.0;
    }
    return 0.0;
}

static NSString *pillDurationText(uint64_t durationMs) {
    uint64_t totalSec = durationMs / 1000ULL;
    unsigned long long mm = totalSec / 60ULL;
    unsigned long long ss = totalSec % 60ULL;
    return [NSString stringWithFormat:@"%llu:%02llu", mm, ss];
}

static NSString *pillLabelText(PillKind kind, NSString *text) {
    NSString *t = [text isKindOfClass:[NSString class]] ? text : @"";
    switch (kind) {
        case PillKindListening: return @"";
        case PillKindLegacy: return t;
        case PillKindWorking: return t.length > 0 ? t : @"Transcription";
        case PillKindDone: return t.length > 0 ? t : @"Texte collé";
        case PillKindCopied: return t.length > 0 ? t : @"Texte copié";
        case PillKindMessage: return t;
    }
    return t;
}

static CGFloat pillMeasureText(NSString *text) {
    if (text.length == 0) return 0.0;
    ensurePillFonts();
    NSDictionary *attrs = @{ (__bridge NSString *)kCTFontAttributeName: (__bridge id)gPillFont };
    NSAttributedString *as = [[NSAttributedString alloc] initWithString:text attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);
    if (line == NULL) return 0.0;
    double w = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    CFRelease(line);
    return (CGFloat)w;
}

typedef struct {
    PillKind kind;
    NSString *label;
    NSString *timeText;
    CGFloat iconW;
    CGFloat timeW;
    CGFloat labelW;
    BOOL showTime;
    BOOL gapBeforeLabel;
    CGFloat width;
} PillMetrics;

static PillMetrics pillComputeMetrics(NSString *state, NSString *text, uint64_t durationMs) {
    PillMetrics m;
    m.kind = pillKindForState(state);
    m.label = pillLabelText(m.kind, text);
    m.iconW = pillIconWidth(m.kind);
    m.showTime = (m.kind == PillKindListening || m.kind == PillKindLegacy);
    m.timeText = m.showTime ? pillDurationText(durationMs) : @"";
    m.timeW = m.showTime ? pillMeasureText(m.timeText) : 0.0;
    m.labelW = pillMeasureText(m.label);
    m.gapBeforeLabel = (m.labelW > 0.0) && (m.iconW > 0.0 || m.timeW > 0.0);
    CGFloat content = m.iconW;
    if (m.timeW > 0.0) {
        if (content > 0.0) content += 10.0;
        content += m.timeW;
    }
    if (m.labelW > 0.0) {
        if (content > 0.0) content += 10.0;
        content += m.labelW;
    }
    m.width = 2.0 + 32.0 + content;
    return m;
}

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
@property (nonatomic, copy) NSString *state;
@end

@implementation PillView

- (BOOL)isFlipped { return NO; }

- (void)drawPillText:(NSString *)text atX:(CGFloat)x height:(CGFloat)h context:(CGContextRef)ctx {
    if (text.length == 0) return;
    ensurePillFonts();
    NSColor *color = pillRGB(PLUME_PILL_CONTENT);
    NSDictionary *attrs = @{
        (__bridge NSString *)kCTFontAttributeName: (__bridge id)gPillFont,
        (__bridge NSString *)kCTForegroundColorAttributeName: (__bridge id)color.CGColor,
    };
    NSAttributedString *as = [[NSAttributedString alloc] initWithString:text attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);
    if (line == NULL) return;
    CGFloat asc = 0.0, desc = 0.0;
    CTLineGetTypographicBounds(line, &asc, &desc, NULL);
    CGFloat baseline = (h - (asc + desc)) / 2.0 + desc + 1.0;
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CGContextSetTextPosition(ctx, x, baseline);
    CTLineDraw(line, ctx);
    CFRelease(line);
}

- (void)drawBarsInRect:(NSRect)b level:(float)level {
    float lv = level;
    if (!isfinite(lv) || lv < 0.0f) lv = 0.0f;
    if (lv > 1.0f) lv = 1.0f;
    const CGFloat pattern[5] = { 0.55, 0.85, 1.0, 0.8, 0.55 };
    const CGFloat centerY = 20.0;
    NSColor *content = pillRGB(PLUME_PILL_CONTENT);
    for (int i = 0; i < 5; i++) {
        CGFloat frac = (lv - (CGFloat)i * 0.16) / 0.28;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        CGFloat barH = 6.0 + frac * 12.0 * pattern[i];
        CGFloat x = 17.0 + (CGFloat)i * 6.0;
        NSRect bar = NSMakeRect(x, b.size.height - (centerY + barH / 2.0), 3.0, barH);
        [content setFill];
        [[NSBezierPath bezierPathWithRoundedRect:bar xRadius:1.5 yRadius:1.5] fill];
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    CGFloat h = b.size.height;
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    CGContextClearRect(ctx, b);

    NSColor *bg = pillRGB(PLUME_PILL_BG);
    NSColor *border = pillRGB(PLUME_PILL_BORDER);
    NSColor *content = pillRGB(PLUME_PILL_CONTENT);

    NSRect outer = NSInsetRect(b, 0.5, 0.5);
    NSBezierPath *capsule = [NSBezierPath bezierPathWithRoundedRect:outer
                                                            xRadius:(h - 1.0) / 2.0
                                                            yRadius:(h - 1.0) / 2.0];
    [bg setFill];
    [capsule fill];
    [border setStroke];
    capsule.lineWidth = 1.0;
    [capsule stroke];

    PillMetrics m = pillComputeMetrics(self.state, self.statusText, self.durationMs);
    CGFloat x = 17.0;

    if (m.kind == PillKindListening || m.kind == PillKindLegacy) {
        [self drawBarsInRect:b level:self.level];
        x += 27.0 + 10.0;
        [self drawPillText:m.timeText atX:x height:h context:ctx];
        x += m.timeW;
        if (m.labelW > 0.0) {
            x += 10.0;
            [self drawPillText:m.label atX:x height:h context:ctx];
        }
        return;
    }

    if (m.kind == PillKindWorking) {
        NSColor *colors[3] = {
            pillRGB(0xececec),
            pillRGB(0x8a8a8a),
            pillRGB(0x5c5c5c),
        };
        for (int i = 0; i < 3; i++) {
            NSRect dot = NSMakeRect(17.0 + (CGFloat)i * 9.0, h - (20.0 + 2.5), 5.0, 5.0);
            [colors[i] setFill];
            [[NSBezierPath bezierPathWithOvalInRect:dot] fill];
        }
        x += 23.0 + 10.0;
    } else if (m.kind == PillKindDone) {
        NSBezierPath *check = [NSBezierPath bezierPath];
        check.lineWidth = 1.6 * 16.0 / 24.0;
        check.lineCapStyle = NSLineCapStyleRound;
        check.lineJoinStyle = NSLineJoinStyleRound;
        [check moveToPoint:NSMakePoint(17.0 + 5.0 * 2.0 / 3.0, h - (12.0 + 12.5 * 2.0 / 3.0))];
        [check lineToPoint:NSMakePoint(17.0 + 9.5 * 2.0 / 3.0, h - (12.0 + 17.0 * 2.0 / 3.0))];
        [check lineToPoint:NSMakePoint(17.0 + 19.0 * 2.0 / 3.0, h - (12.0 + 7.5 * 2.0 / 3.0))];
        [content setStroke];
        [check stroke];
        x += 16.0 + 10.0;
    } else if (m.kind == PillKindCopied) {
        const CGFloat sw = 1.6 * 16.0 / 24.0;
        const CGFloat u = 2.0 / 3.0;
        NSBezierPath *back = [NSBezierPath bezierPath];
        back.lineWidth = sw;
        back.lineCapStyle = NSLineCapStyleRound;
        back.lineJoinStyle = NSLineJoinStyleRound;
        [back moveToPoint:NSMakePoint(17.0 + 5.0 * u, h - (12.0 + 15.0 * u))];
        [back lineToPoint:NSMakePoint(17.0 + 4.0 * u, h - (12.0 + 15.0 * u))];
        [back lineToPoint:NSMakePoint(17.0 + 4.0 * u, h - (12.0 + 4.0 * u))];
        [back lineToPoint:NSMakePoint(17.0 + 15.0 * u, h - (12.0 + 4.0 * u))];
        [back lineToPoint:NSMakePoint(17.0 + 15.0 * u, h - (12.0 + 5.0 * u))];
        [content setStroke];
        [back stroke];
        CGFloat fx = 17.0 + 9.0 * u;
        CGFloat fyTop = 12.0 + 9.0 * u;
        CGFloat fw = 11.0 * u;
        NSRect front = NSMakeRect(fx, h - (fyTop + fw), fw, fw);
        NSBezierPath *frontPath = [NSBezierPath bezierPathWithRoundedRect:front xRadius:2.0 * u yRadius:2.0 * u];
        frontPath.lineWidth = sw;
        [frontPath stroke];
        x += 16.0 + 10.0;
    }

    [self drawPillText:m.label atX:x height:h context:ctx];
}

@end

static PillPanel *gPillPanel;
static PillView *gPillView;

static void layoutPill(void) {
    if (!gPillPanel || !gPillView) return;
    PillMetrics m = pillComputeMetrics(gPillView.state, gPillView.statusText, gPillView.durationMs);
    CGFloat w = ceil(m.width);
    CGFloat h = 40.0;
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
    ensurePillFonts();
    NSRect initial = NSMakeRect(0, 0, 99, 40);
    PillPanel *p = [[PillPanel alloc] initWithContentRect:initial styleMask:(NSWindowStyleMaskNonactivatingPanel | NSWindowStyleMaskBorderless) backing:NSBackingStoreBuffered defer:NO];
    p.opaque = NO;
    p.backgroundColor = [NSColor clearColor];
    p.hasShadow = NO;
    p.level = NSStatusWindowLevel;
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
    p.hidesOnDeactivate = NO;
    p.ignoresMouseEvents = YES;
    p.releasedWhenClosed = NO;
    p.movable = NO;
    PillView *v = [[PillView alloc] initWithFrame:initial];
    v.wantsLayer = YES;
    v.layer.backgroundColor = [NSColor clearColor].CGColor;
    v.state = @"";
    v.statusText = @"";
    p.contentView = v;
    gPillPanel = p;
    gPillView = v;
}

static void handlePillShow(id rid) {
    ensurePillPanel();
    gPillView.level = 0.0f;
    gPillView.durationMs = 0;
    gPillView.statusText = @"";
    gPillView.state = @"";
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
    NSString *state = strArg(req, @"state");
    gPillView.state = state ?: @"";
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

static void releaseSleepAssertion(void) {
    if (gSleepAssertion != kIOPMNullAssertionID) {
        IOPMAssertionRelease(gSleepAssertion);
        gSleepAssertion = kIOPMNullAssertionID;
    }
}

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
        releaseSleepAssertion();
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

#pragma mark - Sons de début et de fin

static void handleSoundPlay(NSDictionary *req, id rid) {
    static NSSound *start, *stop;
    if (!start) {
        start = [[NSSound alloc] initWithData:[NSData dataWithBytes:kPlumeSoundStart length:sizeof(kPlumeSoundStart)]];
        stop = [[NSSound alloc] initWithData:[NSData dataWithBytes:kPlumeSoundStop length:sizeof(kPlumeSoundStop)]];
    }
    NSSound *s = [strArg(req, @"kind") isEqualToString:@"stop"] ? stop : start;
    [s stop]; // play échoue si le son précédent n'est pas terminé
    BOOL played = [s play];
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

    // Traité dans l'ordre des lignes : la requête suivante doit trouver la session ouverte d'avance
    if ([cmd isEqualToString:@"http.warm"]) {
        handleHTTPWarm(req, rid);
        return;
    }

    // Enregistrement
    if ([cmd isEqualToString:@"record.start"]) {
        [gAudioEngine startWithRequest:req reply:^(NSString *sessionId, NSString *code, NSString *message) {
            if (sessionId) respondFields(rid, @{@"session_id": sessionId});
            else respondError(rid, code, message);
        }];
        return;
    }
    if ([cmd isEqualToString:@"record.stop"]) {
        NSString *sessionId = strArg(req, @"session_id");
        [gAudioEngine stopWithSessionId:sessionId reply:^(NSDictionary *fields, NSString *code, NSString *message) {
            if (fields) respondFields(rid, fields);
            else respondError(rid, code, message);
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

static void handleStdinClose(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (gAudioEngine) [gAudioEngine shutdownWithReason:@"exit"];
        releaseSleepAssertion();
        stopPlumeTapNow();
        exit(0);
    });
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
                handleStdinClose();
                break;
            } else {
                if (errno == EINTR) continue;
                handleStdinClose();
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
        gAudioEngine = [[PlumeAudioEngine alloc] init];
        gPasteQueue = dispatch_queue_create("plume.paste", DISPATCH_QUEUE_SERIAL);

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

        // Sans cela, macOS endort le processus en arrière-plan et l'appui sur le raccourci se perd.
        id awake = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                                                  reason:@"Plume écoute son raccourci"];
        dispatch_source_t health = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(health, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), 5 * NSEC_PER_SEC, NSEC_PER_SEC / 2);
        dispatch_source_set_event_handler(health, ^{ plumeTapHealthCheck(); });
        dispatch_resume(health);

        startStdinReader();
        [NSApp run];
        (void)awake;
    }
    return 0;
}
