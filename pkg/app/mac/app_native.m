// Plume, éléments natifs du processus principal (AppKit, UserNotifications, ServiceManagement).
// Aucune règle métier ici : l'application Blood décide de l'état et consomme la file d'actions.
// Ce fichier ne remplace jamais le délégué NSApplication ni le menu principal installés par ui.

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>
#import <ServiceManagement/ServiceManagement.h>
#import <objc/runtime.h>
#import <dispatch/dispatch.h>
#import <crt_externs.h>
#import <dlfcn.h>
#import <mach-o/dyld.h>
#import <pthread.h>
#import <spawn.h>
#import <stdatomic.h>
#import <stdint.h>
#import <stdlib.h>
#import <string.h>
#import <sys/wait.h>
#import <unistd.h>

#pragma mark - Identité face aux autorisations de macOS

extern char **environ;

// macOS attribue les autorisations au programme « responsable » : si une autre application lance
// l'exécutable de Plume, c'est elle qui apparaît dans Réglages Système. Plume se relance alors sur
// place, avec le même pid, en étant responsable de lui-même. Son helper hérite de cette identité.
__attribute__((constructor)) static void plume_become_responsible(void) {
    static const char *const kDone = "PLUME_RESPONSIBLE";
    if (getenv(kDone) != NULL) {
        unsetenv(kDone);
        return;
    }
    char path[4096];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0 || strstr(path, ".app/Contents/MacOS/Plume") == NULL) {
        return;
    }
    pid_t (*responsible)(pid_t) = NULL;
    int (*disclaim)(posix_spawnattr_t *, int) = NULL;
    void *sym = dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
    memcpy(&responsible, &sym, sizeof(responsible));
    sym = dlsym(RTLD_DEFAULT, "responsibility_spawnattrs_setdisclaim");
    memcpy(&disclaim, &sym, sizeof(disclaim));
    if (responsible == NULL || disclaim == NULL || responsible(getpid()) == getpid()) {
        return;
    }
    posix_spawnattr_t attr;
    if (posix_spawnattr_init(&attr) != 0) {
        return;
    }
    if (posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC) == 0 && disclaim(&attr, 1) == 0) {
        setenv(kDone, "1", 1);
        // Ne revient qu'en cas d'échec : Plume continue alors comme avant.
        (void)posix_spawn(&(pid_t){0}, path, NULL, &attr, *_NSGetArgv(), environ);
        unsetenv(kDone);
    }
    posix_spawnattr_destroy(&attr);
}

// Une autorisation donnée à une ancienne signature reste cochée sans rien autoriser. Elle est
// effacée avant la nouvelle demande, pour Plume seulement et une seule fois par ordinateur : un
// deuxième clic effacerait l'accord qui vient d'être donné, si macOS tarde à le signaler.
static void plume_forget_stale_accessibility(void) {
    if (![[[NSBundle mainBundle] bundleIdentifier] isEqualToString:@"com.plume.app"]) {
        return;
    }
    NSUserDefaults *memory = [NSUserDefaults standardUserDefaults];
    if ([memory boolForKey:@"accessibilityReset"]) {
        return;
    }
    [memory setBool:YES forKey:@"accessibilityReset"];
    char *const args[] = { "tccutil", "reset", "Accessibility", "com.plume.app", NULL };
    pid_t pid = 0;
    if (posix_spawn(&pid, "/usr/bin/tccutil", NULL, NULL, args, environ) == 0) {
        (void)waitpid(pid, NULL, 0);
    }
}

#pragma mark - État global

static NSLock *__strong g_state_lock = nil;
static dispatch_once_t g_state_lock_once;
static NSLock *__strong g_queue_lock = nil;
static dispatch_once_t g_queue_lock_once;
static NSMutableArray<NSString *> *__strong g_actions = nil;
static dispatch_once_t g_actions_once;

static BOOL g_recording = NO;
static NSString *__strong g_duration = @"";
static int g_status_state = 0;
static BOOL g_status_enabled = NO;
static NSStatusItem *__strong g_status_item = nil;
static atomic_int g_notif_status = 0;
static BOOL g_initialized = NO;
static BOOL g_observers_installed = NO;
static int g_appearance_context = 0;
static _Atomic BOOL g_shortcut_capturing = false;
static CFMachPortRef g_shortcut_tap = NULL;
static CFRunLoopSourceRef g_shortcut_source = NULL;
static BOOL g_shortcut_tap_can_consume = YES;
static BOOL g_shortcut_thread_started = NO;

// Chaînes d'action déposées dans la file thread-safe.
static NSString *const kActionDockDictate = @"dock:dictate";
static NSString *const kActionDockToggleMeeting = @"dock:toggle_meeting";
static NSString *const kActionDockOpenSettings = @"dock:open_settings";
static NSString *const kActionDockQuit = @"dock:quit";

static NSLock *plume_state_lock(void) {
    dispatch_once(&g_state_lock_once, ^{
        g_state_lock = [[NSLock alloc] init];
    });
    return g_state_lock;
}

static NSLock *plume_queue_lock(void) {
    dispatch_once(&g_queue_lock_once, ^{
        g_queue_lock = [[NSLock alloc] init];
    });
    return g_queue_lock;
}

static NSMutableArray<NSString *> *plume_actions_array(void) {
    dispatch_once(&g_actions_once, ^{
        g_actions = [[NSMutableArray alloc] init];
    });
    return g_actions;
}

static void plume_push_action(NSString *action) {
    if (action == nil) {
        return;
    }
    NSLock *lock = plume_queue_lock();
    [lock lock];
    [plume_actions_array() addObject:action];
    [lock unlock];
}

static void plume_on_main(dispatch_block_t block) {
    if ([NSThread isMainThread]) {
        block();
    } else {
        dispatch_async(dispatch_get_main_queue(), block);
    }
}

static void plume_on_main_sync(dispatch_block_t block) {
    if ([NSThread isMainThread]) {
        block();
    } else {
        dispatch_sync(dispatch_get_main_queue(), block);
    }
}

static NSString *plume_string(const char *utf8) {
    if (utf8 == NULL) {
        return @"";
    }
    NSString *s = [NSString stringWithUTF8String:utf8];
    return s != nil ? s : @"";
}

static BOOL plume_is_app_bundle(void) {
    NSBundle *bundle = [NSBundle mainBundle];
    if (bundle == nil) {
        return NO;
    }
    if (bundle.bundleIdentifier.length == 0) {
        return NO;
    }
    return [bundle.bundleURL.pathExtension isEqualToString:@"app"];
}

static UNUserNotificationCenter *plume_center(void) {
    // Hors bundle, currentNotificationCenter lève une exception qui traverse dispatch_once.
    if (!plume_is_app_bundle()) {
        return nil;
    }
    @try {
        return [UNUserNotificationCenter currentNotificationCenter];
    } @catch (NSException *exception) {
        (void)exception;
        return nil;
    }
}

static int32_t plume_map_auth_status(UNAuthorizationStatus status) {
    switch (status) {
        case UNAuthorizationStatusNotDetermined:
            return 0;
        case UNAuthorizationStatusDenied:
            return 1;
        case UNAuthorizationStatusAuthorized:
            return 2;
        case UNAuthorizationStatusProvisional:
        default:
            return 3;
    }
}

#pragma mark - Délégué des notifications

@interface PlumeNotificationDelegate : NSObject <UNUserNotificationCenterDelegate>
@end

@implementation PlumeNotificationDelegate

- (void)userNotificationCenter:(UNUserNotificationCenter *)center
       willPresentNotification:(UNNotification *)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    (void)center;
    (void)notification;
    UNNotificationPresentationOptions options =
        UNNotificationPresentationOptionBanner |
        UNNotificationPresentationOptionList |
        UNNotificationPresentationOptionSound;
    completionHandler(options);
}

- (void)userNotificationCenter:(UNUserNotificationCenter *)center
didReceiveNotificationResponse:(UNNotificationResponse *)response
         withCompletionHandler:(void (^)(void))completionHandler {
    (void)center;
    @autoreleasepool {
        NSString *ident = response.notification.request.identifier ?: @"";
        NSString *action = response.actionIdentifier ?: @"";
        NSString *suffix = nil;
        if ([action isEqualToString:UNNotificationDefaultActionIdentifier]) {
            suffix = @"click";
        } else if ([action isEqualToString:@"PLUME_RECORD"]) {
            suffix = @"record";
        } else if ([action isEqualToString:@"PLUME_IGNORE"]) {
            suffix = @"ignore";
        } else if ([action isEqualToString:@"PLUME_NEVER"]) {
            suffix = @"never";
        }
        if (suffix != nil) {
            plume_push_action([NSString stringWithFormat:@"notif:%@:%@", ident, suffix]);
        }
    }
    completionHandler();
}

@end

static PlumeNotificationDelegate *__strong g_notification_delegate = nil;
static dispatch_once_t g_notification_delegate_once;

static PlumeNotificationDelegate *plume_notification_delegate(void) {
    dispatch_once(&g_notification_delegate_once, ^{
        g_notification_delegate = [[PlumeNotificationDelegate alloc] init];
    });
    return g_notification_delegate;
}

#pragma mark - Contrôleur des menus et des actions

@class PlumeController;

static NSMenu *plume_build_menu(void);
static void plume_install_dock_menu_hook(void);
static void plume_sync_icon_main(void);
static NSImage *plume_make_status_image(int state);
static void plume_apply_status_icon_main(void);
static id plume_applicationDockMenu(id self, SEL _cmd, NSApplication *sender);
static void plume_refresh_notifications_impl(void);

@interface PlumeController : NSObject
- (void)actionDictate:(id)sender;
- (void)actionToggleMeeting:(id)sender;
- (void)actionOpenSettings:(id)sender;
- (void)actionQuit:(id)sender;
- (void)appDidFinishLaunching:(NSNotification *)note;
- (void)appDidBecomeActive:(NSNotification *)note;
@end

@implementation PlumeController

- (void)actionDictate:(id)sender {
    (void)sender;
    plume_push_action(kActionDockDictate);
}

- (void)actionToggleMeeting:(id)sender {
    (void)sender;
    plume_push_action(kActionDockToggleMeeting);
}

- (void)actionOpenSettings:(id)sender {
    (void)sender;
    plume_push_action(kActionDockOpenSettings);
}

- (void)actionQuit:(id)sender {
    (void)sender;
    plume_push_action(kActionDockQuit);
}

- (void)appDidFinishLaunching:(NSNotification *)note {
    (void)note;
    plume_install_dock_menu_hook();
}

- (void)appDidBecomeActive:(NSNotification *)note {
    (void)note;
    plume_refresh_notifications_impl();
}

- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context {
    if (context == &g_appearance_context) {
        plume_sync_icon_main();
        return;
    }
    [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
}

@end

static PlumeController *__strong g_controller = nil;
static dispatch_once_t g_controller_once;

static PlumeController *plume_controller(void) {
    dispatch_once(&g_controller_once, ^{
        g_controller = [[PlumeController alloc] init];
    });
    return g_controller;
}

#pragma mark - Menu du Dock et de la barre des menus

static NSMenu *plume_build_menu(void) {
    BOOL recording = NO;
    NSString *duration = @"";
    NSLock *lock = plume_state_lock();
    [lock lock];
    recording = g_recording;
    duration = g_duration != nil ? g_duration : @"";
    [lock unlock];

    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Plume"];
    menu.autoenablesItems = NO;
    PlumeController *target = plume_controller();

    NSMenuItem *dictate = [[NSMenuItem alloc] initWithTitle:@"Dicter"
                                                    action:@selector(actionDictate:)
                                             keyEquivalent:@""];
    dictate.target = target;
    dictate.enabled = YES;
    [menu addItem:dictate];

    NSString *toggleTitle = @"Démarrer la réunion";
    if (recording) {
        if (duration.length > 0) {
            toggleTitle = [NSString stringWithFormat:@"Arrêter la réunion (%@)", duration];
        } else {
            toggleTitle = @"Arrêter la réunion";
        }
    }
    NSMenuItem *toggle = [[NSMenuItem alloc] initWithTitle:toggleTitle
                                                   action:@selector(actionToggleMeeting:)
                                            keyEquivalent:@""];
    toggle.target = target;
    toggle.enabled = YES;
    [menu addItem:toggle];

    [menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *settings = [[NSMenuItem alloc] initWithTitle:@"Ouvrir les réglages"
                                                      action:@selector(actionOpenSettings:)
                                               keyEquivalent:@""];
    settings.target = target;
    settings.enabled = YES;
    [menu addItem:settings];

    NSMenuItem *quit = [[NSMenuItem alloc] initWithTitle:@"Quitter"
                                                 action:@selector(actionQuit:)
                                          keyEquivalent:@""];
    quit.target = target;
    quit.enabled = YES;
    [menu addItem:quit];

    return menu;
}

static id plume_applicationDockMenu(id self, SEL _cmd, NSApplication *sender) {
    (void)self;
    (void)_cmd;
    (void)sender;
    return plume_build_menu();
}

// Ajoute applicationDockMenu: à la classe du délégué existant, sans jamais remplacer le délégué.
static void plume_install_dock_menu_hook(void) {
    if (![NSThread isMainThread]) {
        return;
    }
    NSApplication *app = [NSApplication sharedApplication];
    id delegate = app.delegate;
    if (delegate == nil) {
        return;
    }
    Class cls = [delegate class];
    SEL selector = @selector(applicationDockMenu:);
    if (class_getInstanceMethod(cls, selector) != NULL) {
        return;
    }
    class_addMethod(cls, selector, (IMP)plume_applicationDockMenu, "@@:@");
}

#pragma mark - Icône de la barre des menus

static NSImage *plume_make_status_image(int state) {
    NSImage *image = [NSImage imageWithSize:NSMakeSize(18.0, 18.0)
                                    flipped:NO
                             drawingHandler:^BOOL(NSRect rect) {
        (void)rect;
        const CGFloat xs[4] = {2.5, 6.5, 10.5, 14.5};
        const CGFloat barWidth = 2.0;
        const CGFloat restHeights[4] = {4.0, 7.0, 10.0, 6.0};
        const CGFloat fullHeights[4] = {7.0, 11.0, 14.0, 9.0};
        NSColor *solid = [NSColor blackColor];
        NSColor *faint = [NSColor colorWithWhite:0.0 alpha:0.35];
        for (int i = 0; i < 4; i++) {
            CGFloat height = (state == 0) ? restHeights[i] : fullHeights[i];
            CGFloat x = xs[i];
            CGFloat y = (18.0 - height) / 2.0;
            if (state == 2) {
                CGFloat lower = height * 0.45;
                [faint setFill];
                NSRect upper = NSMakeRect(x, y + lower, barWidth, height - lower);
                [[NSBezierPath bezierPathWithRoundedRect:upper xRadius:1.0 yRadius:1.0] fill];
                [solid setFill];
                NSRect bottom = NSMakeRect(x, y, barWidth, lower);
                [[NSBezierPath bezierPathWithRoundedRect:bottom xRadius:1.0 yRadius:1.0] fill];
            } else {
                [solid setFill];
                NSRect bar = NSMakeRect(x, y, barWidth, height);
                [[NSBezierPath bezierPathWithRoundedRect:bar xRadius:1.0 yRadius:1.0] fill];
            }
        }
        return YES;
    }];
    if (image != nil) {
        image.template = YES;
    }
    return image;
}

static void plume_apply_status_icon_main(void) {
    if (![NSThread isMainThread]) {
        return;
    }
    int state = 0;
    NSLock *lock = plume_state_lock();
    [lock lock];
    state = g_status_state;
    [lock unlock];
    if (g_status_item != nil) {
        g_status_item.button.image = plume_make_status_image(state);
    }
}

#pragma mark - Icône du Dock selon le thème

static void plume_sync_icon_main(void) {
    if (![NSThread isMainThread]) {
        return;
    }
    NSBundle *bundle = [NSBundle mainBundle];
    NSString *resources = bundle.resourcePath;
    if (resources == nil) {
        return;
    }
    NSString *darkPath = [resources stringByAppendingPathComponent:@"plume-sombre.icns"];
    NSString *lightPath = [resources stringByAppendingPathComponent:@"plume-clair.icns"];
    NSFileManager *fm = [NSFileManager defaultManager];
    if (![fm fileExistsAtPath:darkPath] || ![fm fileExistsAtPath:lightPath]) {
        return;
    }
    NSString *name = @"plume-clair";
    NSAppearance *appearance = [NSApplication sharedApplication].effectiveAppearance;
    NSString *appearanceName = appearance.name;
    if (appearanceName != nil && [appearanceName containsString:@"Dark"]) {
        name = @"plume-sombre";
    }
    NSImage *image = [NSImage imageNamed:name];
    if (image == nil) {
        NSString *path = [resources stringByAppendingPathComponent:
            [name stringByAppendingPathExtension:@"icns"]];
        image = [[NSImage alloc] initWithContentsOfFile:path];
    }
    NSApplication *app = [NSApplication sharedApplication];
    if (image != nil && app != nil) {
        app.applicationIconImage = image;
    }
}

static void plume_install_observers(void) {
    if (g_observers_installed) {
        return;
    }
    g_observers_installed = YES;
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
    [center addObserver:plume_controller()
               selector:@selector(appDidFinishLaunching:)
                   name:NSApplicationDidFinishLaunchingNotification
                 object:nil];
    [center addObserver:plume_controller()
               selector:@selector(appDidBecomeActive:)
                   name:NSApplicationDidBecomeActiveNotification
                 object:nil];
    @try {
        [[NSApplication sharedApplication] addObserver:plume_controller()
                                            forKeyPath:@"effectiveAppearance"
                                               options:NSKeyValueObservingOptionNew
                                               context:&g_appearance_context];
    } @catch (NSException *exception) {
        (void)exception;
    }
}

#pragma mark - Notifications

static void plume_refresh_notifications_impl(void) {
    UNUserNotificationCenter *center = plume_center();
    if (center == nil) {
        return;
    }
    @try {
        [center getNotificationSettingsWithCompletionHandler:^(UNNotificationSettings *settings) {
            if (settings == nil) {
                return;
            }
            int32_t mapped = plume_map_auth_status(settings.authorizationStatus);
            atomic_store_explicit(&g_notif_status, mapped, memory_order_relaxed);
        }];
    } @catch (NSException *exception) {
        (void)exception;
    }
}

static void plume_add_notification(NSString *ident,
                                   NSString *title,
                                   NSString *body,
                                   NSString *category) {
    if (ident.length == 0) {
        return;
    }
    UNUserNotificationCenter *center = plume_center();
    if (center == nil) {
        return;
    }
    @try {
        UNMutableNotificationContent *content = [[UNMutableNotificationContent alloc] init];
        content.title = title;
        content.body = body;
        content.sound = [UNNotificationSound defaultSound];
        if (category != nil) {
            content.categoryIdentifier = category;
        }
        UNNotificationRequest *request =
            [UNNotificationRequest requestWithIdentifier:ident content:content trigger:nil];
        [center addNotificationRequest:request withCompletionHandler:^(NSError *error) {
            (void)error;
        }];
    } @catch (NSException *exception) {
        (void)exception;
    }
}

#pragma mark - Accessibilité (chargement paresseux d'ApplicationServices)

typedef Boolean (*PlumeAXTrustedFn)(void);
typedef Boolean (*PlumeAXTrustedWithOptionsFn)(CFDictionaryRef);

static void *plume_ax_handle(void) {
    static dispatch_once_t once;
    static void *handle = NULL;
    dispatch_once(&once, ^{
        handle = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices",
                        RTLD_LAZY | RTLD_LOCAL);
    });
    return handle;
}

static PlumeAXTrustedFn plume_ax_trusted_fn(void) {
    static dispatch_once_t once;
    static PlumeAXTrustedFn fn = NULL;
    dispatch_once(&once, ^{
        void *handle = plume_ax_handle();
        if (handle != NULL) {
            void *sym = dlsym(handle, "AXIsProcessTrusted");
            if (sym != NULL) {
                memcpy(&fn, &sym, sizeof(fn));
            }
        }
    });
    return fn;
}

static PlumeAXTrustedWithOptionsFn plume_ax_trusted_with_options_fn(void) {
    static dispatch_once_t once;
    static PlumeAXTrustedWithOptionsFn fn = NULL;
    dispatch_once(&once, ^{
        void *handle = plume_ax_handle();
        if (handle != NULL) {
            void *sym = dlsym(handle, "AXIsProcessTrustedWithOptions");
            if (sym != NULL) {
                memcpy(&fn, &sym, sizeof(fn));
            }
        }
    });
    return fn;
}

static CFStringRef plume_ax_prompt_key(void *handle) {
    if (handle != NULL) {
        void *sym = dlsym(handle, "kAXTrustedCheckOptionPrompt");
        if (sym != NULL) {
            CFStringRef key = NULL;
            memcpy(&key, sym, sizeof(key));
            if (key != NULL) {
                return key;
            }
        }
    }
    return CFSTR("AXTrustedCheckOptionPrompt");
}

#pragma mark - API C exportée

void plume_app_init(void) {
    plume_on_main_sync(^{
        if (g_initialized) {
            plume_install_dock_menu_hook();
            plume_sync_icon_main();
            return;
        }
        g_initialized = YES;
        (void)[NSApplication sharedApplication];
        // Fenêtre cachée, macOS ralentirait Plume et l'appui sur le raccourci serait traité en retard.
        static id __strong awake = nil;
        awake = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                                                               reason:@"Plume écoute son raccourci"];
        plume_install_observers();
        plume_install_dock_menu_hook();

        UNUserNotificationCenter *center = plume_center();
        if (center != nil) {
            @try {
                center.delegate = plume_notification_delegate();
                UNNotificationAction *record =
                    [UNNotificationAction actionWithIdentifier:@"PLUME_RECORD"
                                                         title:@"Enregistrer"
                                                       options:UNNotificationActionOptionNone];
                UNNotificationAction *ignore =
                    [UNNotificationAction actionWithIdentifier:@"PLUME_IGNORE"
                                                         title:@"Ignorer"
                                                       options:UNNotificationActionOptionNone];
                UNNotificationAction *never =
                    [UNNotificationAction actionWithIdentifier:@"PLUME_NEVER"
                                                         title:@"Ne plus proposer"
                                                       options:UNNotificationActionOptionNone];
                UNNotificationCategory *meeting =
                    [UNNotificationCategory categoryWithIdentifier:@"PLUME_MEETING"
                                                           actions:@[record, ignore, never]
                                                 intentIdentifiers:@[]
                                                           options:UNNotificationCategoryOptionNone];
                UNNotificationCategory *auth =
                    [UNNotificationCategory categoryWithIdentifier:@"PLUME_AUTH"
                                                           actions:@[]
                                                 intentIdentifiers:@[]
                                                           options:UNNotificationCategoryOptionNone];
                [center setNotificationCategories:[NSSet setWithObjects:meeting, auth, nil]];
            } @catch (NSException *exception) {
                (void)exception;
            }
        }
        plume_refresh_notifications_impl();
        plume_sync_icon_main();
    });
}

void plume_app_dock_set_state(int recording, const char *duration_utf8) {
    @autoreleasepool {
        BOOL rec = recording != 0;
        NSString *duration = plume_string(duration_utf8);
        NSLock *lock = plume_state_lock();
        [lock lock];
        g_recording = rec;
        g_duration = duration;
        [lock unlock];
        plume_on_main(^{
            plume_install_dock_menu_hook();
            NSDockTile *tile = [NSApplication sharedApplication].dockTile;
            if (tile != nil) {
                tile.badgeLabel = rec ? @"●" : nil;
                [tile display];
            }
            if (g_status_item != nil) {
                g_status_item.menu = plume_build_menu();
            }
        });
    }
}

void plume_app_status_set_enabled(int enabled) {
    BOOL want = enabled != 0;
    NSLock *lock = plume_state_lock();
    [lock lock];
    g_status_enabled = want;
    [lock unlock];
    plume_on_main(^{
        plume_install_dock_menu_hook();
        if (want) {
            if (g_status_item == nil) {
                NSStatusItem *item =
                    [[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength];
                if (item != nil) {
                    item.button.imagePosition = NSImageOnly;
                    item.button.toolTip = @"Plume";
                    g_status_item = item;
                }
            }
            if (g_status_item != nil) {
                plume_apply_status_icon_main();
                g_status_item.menu = plume_build_menu();
            }
        } else if (g_status_item != nil) {
            [[NSStatusBar systemStatusBar] removeStatusItem:g_status_item];
            g_status_item = nil;
        }
    });
}

void plume_app_status_set_state(int state) {
    if (state < 0) {
        state = 0;
    } else if (state > 2) {
        state = 2;
    }
    NSLock *lock = plume_state_lock();
    [lock lock];
    g_status_state = state;
    [lock unlock];
    plume_on_main(^{
        plume_apply_status_icon_main();
    });
}

int32_t plume_app_notifications_status(void) {
    return (int32_t)atomic_load_explicit(&g_notif_status, memory_order_relaxed);
}

void plume_app_notifications_refresh(void) {
    plume_refresh_notifications_impl();
}

void plume_app_notifications_request(void) {
    UNUserNotificationCenter *center = plume_center();
    if (center == nil) {
        atomic_store_explicit(&g_notif_status, 1, memory_order_relaxed);
        plume_push_action(@"notif_auth:1");
        return;
    }
    @try {
        [center requestAuthorizationWithOptions:(UNAuthorizationOptionAlert | UNAuthorizationOptionSound)
                               completionHandler:^(BOOL granted, NSError *error) {
            (void)error;
            int32_t status = granted ? 2 : 1;
            atomic_store_explicit(&g_notif_status, status, memory_order_relaxed);
            @autoreleasepool {
                plume_push_action([NSString stringWithFormat:@"notif_auth:%d", status]);
            }
        }];
    } @catch (NSException *exception) {
        (void)exception;
        atomic_store_explicit(&g_notif_status, 1, memory_order_relaxed);
        plume_push_action(@"notif_auth:1");
    }
}

void plume_app_notify_meeting(const char *ident, const char *title, const char *body) {
    @autoreleasepool {
        plume_add_notification(plume_string(ident), plume_string(title), plume_string(body),
                               @"PLUME_MEETING");
    }
}

void plume_app_notify(const char *ident, const char *title, const char *body) {
    @autoreleasepool {
        plume_add_notification(plume_string(ident), plume_string(title), plume_string(body), nil);
    }
}

void plume_app_notifications_clear(const char *ident) {
    @autoreleasepool {
        NSString *ident_s = plume_string(ident);
        if (ident_s.length == 0) {
            return;
        }
        UNUserNotificationCenter *center = plume_center();
        if (center == nil) {
            return;
        }
        @try {
            NSArray<NSString *> *ids = @[ident_s];
            [center removeDeliveredNotificationsWithIdentifiers:ids];
            [center removePendingNotificationRequestsWithIdentifiers:ids];
        } @catch (NSException *exception) {
            (void)exception;
        }
    }
}

int64_t plume_app_poll_action(char *out, uint64_t cap) {
    if (out == NULL) {
        return -1;
    }
    NSString *action = nil;
    @autoreleasepool {
        NSLock *lock = plume_queue_lock();
        [lock lock];
        NSMutableArray<NSString *> *queue = plume_actions_array();
        if (queue.count > 0) {
            action = queue[0];
            [queue removeObjectAtIndex:0];
        }
        [lock unlock];
    }
    if (action == nil) {
        return -1;
    }
    const char *utf8 = action.UTF8String;
    if (utf8 == NULL) {
        return -1;
    }
    size_t full = strlen(utf8);
    if (cap > 0) {
        size_t n = full;
        if (n > (size_t)(cap - 1)) {
            n = (size_t)(cap - 1);
        }
        memcpy(out, utf8, n);
        out[n] = '\0';
    }
    return (int64_t)full;
}

int32_t plume_app_set_launch_at_login(int enabled) {
    if (!plume_is_app_bundle()) {
        return -1;
    }
    if (@available(macOS 13.0, *)) {
        @try {
            SMAppService *service = [SMAppService mainAppService];
            if (service == nil) {
                return -1;
            }
            NSError *error = nil;
            BOOL ok = enabled ? [service registerAndReturnError:&error]
                              : [service unregisterAndReturnError:&error];
            (void)error;
            return ok ? 0 : -1;
        } @catch (NSException *exception) {
            (void)exception;
            return -1;
        }
    }
    return -1;
}

int32_t plume_app_launch_at_login_status(void) {
    if (!plume_is_app_bundle()) {
        return 3;
    }
    if (@available(macOS 13.0, *)) {
        @try {
            SMAppService *service = [SMAppService mainAppService];
            if (service == nil) {
                return 3;
            }
            switch (service.status) {
                case SMAppServiceStatusNotRegistered:
                    return 0;
                case SMAppServiceStatusEnabled:
                    return 1;
                case SMAppServiceStatusRequiresApproval:
                    return 2;
                case SMAppServiceStatusNotFound:
                default:
                    return 3;
            }
        } @catch (NSException *exception) {
            (void)exception;
            return 3;
        }
    }
    return 3;
}

// Même règle que le helper (plumeAccessGranted) : macOS 27.3 a séparé l'envoi de touches.
int32_t plume_app_accessibility_trusted(void) {
    if (@available(macOS 27.3, *)) return CGPreflightPostEventAccess() ? 1 : 0;
    PlumeAXTrustedFn fn = plume_ax_trusted_fn();
    if (fn == NULL) {
        return 0;
    }
    return fn() ? 1 : 0;
}

void plume_app_request_accessibility(void) {
    PlumeAXTrustedWithOptionsFn fn = plume_ax_trusted_with_options_fn();
    if (fn == NULL || plume_app_accessibility_trusted() == 1) {
        return;
    }
    plume_forget_stale_accessibility();
    CFStringRef key = plume_ax_prompt_key(plume_ax_handle());
    const void *keys[] = { key };
    const void *values[] = { kCFBooleanTrue };
    CFDictionaryRef options = CFDictionaryCreate(kCFAllocatorDefault,
                                                 keys,
                                                 values,
                                                 1,
                                                 &kCFTypeDictionaryKeyCallBacks,
                                                 &kCFTypeDictionaryValueCallBacks);
    if (options == NULL) {
        return;
    }
    (void)fn(options);
    CFRelease(options);
    if (@available(macOS 27.3, *)) (void)CGRequestPostEventAccess();
}

void plume_app_open_settings(const char *pane) {
    @autoreleasepool {
        if (pane == NULL) {
            return;
        }
        NSString *key = plume_string(pane);
        NSString *urlString = nil;
        if ([key isEqualToString:@"microphone"]) {
            urlString = @"x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone";
        } else if ([key isEqualToString:@"system_audio"] || [key isEqualToString:@"screen_capture"]) {
            urlString = @"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture";
        } else if ([key isEqualToString:@"accessibility"]) {
            urlString = @"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility";
        } else if ([key isEqualToString:@"notifications"]) {
            urlString = @"x-apple.systempreferences:com.apple.Notifications-Settings.extension?id=com.plume.app";
        }
        if (urlString == nil) {
            return;
        }
        NSURL *url = [NSURL URLWithString:urlString];
        if (url == nil) {
            return;
        }
        plume_on_main(^{
            [[NSWorkspace sharedWorkspace] openURL:url];
        });
    }
}

void plume_app_set_dock_visible(int visible) {
    plume_on_main(^{
        NSApplication *app = [NSApplication sharedApplication];
        if (app == nil) {
            return;
        }
        NSApplicationActivationPolicy policy =
            visible != 0 ? NSApplicationActivationPolicyRegular : NSApplicationActivationPolicyAccessory;
        if (app.activationPolicy != policy) {
            [app setActivationPolicy:policy];
        }
    });
}

static CGEventRef plume_shortcut_event_callback(CGEventTapProxy proxy,
                                                 CGEventType type,
                                                 CGEventRef event,
                                                 void *refcon) {
    (void)proxy;
    (void)refcon;
    @autoreleasepool {
        if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
            if (g_shortcut_tap != NULL) {
                CGEventTapEnable(g_shortcut_tap, true);
            }
            return event;
        }
        if (type != kCGEventKeyDown || event == NULL) {
            return event;
        }
        if (!atomic_load_explicit(&g_shortcut_capturing, memory_order_acquire)) {
            return event;
        }
        CGKeyCode keyCode = (CGKeyCode)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
        CGEventFlags flags = CGEventGetFlags(event);
        UInt32 carbon = 0;
        if (flags & kCGEventFlagMaskControl) carbon |= 4096u;
        if (flags & kCGEventFlagMaskAlternate) carbon |= 2048u;
        if (flags & kCGEventFlagMaskCommand) carbon |= 256u;
        if (flags & kCGEventFlagMaskShift) carbon |= 512u;
        CGEventRef consumed = g_shortcut_tap_can_consume ? NULL : event;
        if (keyCode == 53 && carbon == 0) {
            atomic_store_explicit(&g_shortcut_capturing, false, memory_order_release);
            plume_push_action(@"keycap_cancel");
            return consumed;
        }
        if ((carbon & (4096u | 2048u | 256u)) == 0) {
            plume_push_action(@"keycap_invalid");
            return consumed;
        }
        atomic_store_explicit(&g_shortcut_capturing, false, memory_order_release);
        plume_push_action([NSString stringWithFormat:@"keycap:%lu:%u",
                                                     (unsigned long)keyCode, (unsigned)carbon]);
        return consumed;
    }
}

static void *plume_shortcut_thread_main(void *unused) {
    (void)unused;
    CFRunLoopRef rl = CFRunLoopGetCurrent();
    CFRunLoopAddSource(rl, g_shortcut_source, kCFRunLoopCommonModes);
    if (g_shortcut_tap != NULL) {
        CGEventTapEnable(g_shortcut_tap, true);
    }
    CFRunLoopRun();
    return NULL;
}

void plume_app_capture_hotkey(int enabled) {
    plume_on_main(^{
        if (enabled == 0) {
            atomic_store_explicit(&g_shortcut_capturing, false, memory_order_release);
            return;
        }
        if (g_shortcut_tap == NULL && !g_shortcut_thread_started) {
            CGEventMask mask = CGEventMaskBit(kCGEventKeyDown);
            CGEventTapOptions mode = kCGEventTapOptionDefault;
            CFMachPortRef tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, mode,
                                                 mask, plume_shortcut_event_callback, NULL);
            if (tap == NULL) {
                tap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, mode,
                                       mask, plume_shortcut_event_callback, NULL);
            }
            if (tap == NULL) {
                mode = kCGEventTapOptionListenOnly;
                tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, mode,
                                       mask, plume_shortcut_event_callback, NULL);
            }
            if (tap == NULL) {
                tap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, mode,
                                       mask, plume_shortcut_event_callback, NULL);
            }
            CFRunLoopSourceRef source =
                (tap != NULL) ? CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0) : NULL;
            BOOL started = NO;
            if (tap != NULL && source != NULL) {
                g_shortcut_tap = tap;
                g_shortcut_source = source;
                g_shortcut_tap_can_consume = (mode == kCGEventTapOptionDefault);
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
                pthread_t thread;
                int rc = pthread_create(&thread, &attr, plume_shortcut_thread_main, NULL);
                pthread_attr_destroy(&attr);
                if (rc == 0) {
                    g_shortcut_thread_started = YES;
                    started = YES;
                } else {
                    g_shortcut_tap = NULL;
                    g_shortcut_source = NULL;
                }
            }
            if (!started) {
                if (source != NULL) CFRelease(source);
                if (tap != NULL) CFRelease(tap);
                atomic_store_explicit(&g_shortcut_capturing, false, memory_order_release);
                plume_push_action(@"keycap_unavailable");
                return;
            }
        }
        atomic_store_explicit(&g_shortcut_capturing, true, memory_order_release);
    });
}

void plume_app_activate(void) {
    plume_on_main(^{
        NSApplication *app = [NSApplication sharedApplication];
        if (app == nil) {
            return;
        }
        [app activateIgnoringOtherApps:YES];
        NSWindow *target = app.mainWindow;
        if (target == nil) {
            for (NSWindow *window in app.windows) {
                if (window.canBecomeMainWindow) {
                    target = window;
                    break;
                }
            }
        }
        if (target != nil) {
            if (target.isMiniaturized) {
                [target deminiaturize:nil];
            }
            [target makeKeyAndOrderFront:nil];
        }
    });
}

void plume_app_quit(void) {
    @autoreleasepool {
        plume_push_action(kActionDockQuit);
    }
}

void plume_app_sync_icon(void) {
    plume_on_main(^{
        plume_sync_icon_main();
    });
}

static const char *plume_copy_static(const char *src, char *buf, size_t cap) {
    if (src == NULL) {
        buf[0] = '\0';
        return buf;
    }
    strlcpy(buf, src, cap);
    return buf;
}

const char *plume_app_executable_dir(void) {
    static _Thread_local char buf[4096];
    @autoreleasepool {
        NSBundle *bundle = [NSBundle mainBundle];
        NSString *path = bundle != nil ? bundle.executablePath : nil;
        NSString *dir = path != nil ? [path stringByDeletingLastPathComponent] : @"";
        return plume_copy_static(dir.UTF8String, buf, sizeof(buf));
    }
}

const char *plume_app_resources_dir(void) {
    static _Thread_local char buf[4096];
    @autoreleasepool {
        NSBundle *bundle = [NSBundle mainBundle];
        NSString *dir = @"";
        if (bundle != nil && [bundle.bundleURL.pathExtension isEqualToString:@"app"]) {
            NSString *res = bundle.resourcePath;
            if (res != nil) {
                dir = res;
            }
        }
        return plume_copy_static(dir.UTF8String, buf, sizeof(buf));
    }
}

const char *plume_app_version(void) {
    return "0.1.0";
}

int32_t plume_app_system_dark(void) {
    __block int32_t dark = 0;
    plume_on_main_sync(^{
        NSApplication *app = [NSApplication sharedApplication];
        if (app == nil) {
            return;
        }
        NSAppearance *ap = app.effectiveAppearance;
        if (ap == nil) {
            return;
        }
        NSAppearanceName name = [ap bestMatchFromAppearancesWithNames:@[
            NSAppearanceNameAqua,
            NSAppearanceNameDarkAqua
        ]];
        dark = [name isEqualToString:NSAppearanceNameDarkAqua] ? 1 : 0;
    });
    return dark;
}

void plume_app_pin_main_window(int width, int height) {
    if (width <= 0 || height <= 0) {
        return;
    }
    NSSize target = NSMakeSize((CGFloat)width, (CGFloat)height);
    plume_on_main(^{
        NSApplication *app = [NSApplication sharedApplication];
        if (app == nil) {
            return;
        }
        for (NSWindow *win in app.windows) {
            if ([win isKindOfClass:[NSPanel class]]) {
                continue;
            }
            if ((win.styleMask & NSWindowStyleMaskTitled) == 0) {
                continue;
            }
            // Blood ajoute NSWindowStyleMaskFullSizeContentView à toute fenêtre Standard ;
            // on le retire pour que le contenu de 660 points commence sous la barre native.
            BOOL hadFullSize = (win.styleMask & NSWindowStyleMaskFullSizeContentView) != 0;
            if (!hadFullSize
                && NSEqualSizes(win.contentMinSize, target)
                && NSEqualSizes(win.contentMaxSize, target)
                && (win.styleMask & NSWindowStyleMaskResizable) == 0
                && NSEqualSizes(win.contentView.bounds.size, target)) {
                continue;
            }
            NSRect oldFrame = win.frame;
            win.styleMask &= ~(NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView);
            win.contentMinSize = target;
            win.contentMaxSize = target;
            NSSize current = win.contentView.bounds.size;
            if (hadFullSize || !NSEqualSizes(current, target)) {
                NSRect newFrame = [win frameRectForContentRect:NSMakeRect(0.0, 0.0, target.width, target.height)];
                newFrame.origin.x = oldFrame.origin.x;
                newFrame.origin.y = oldFrame.origin.y + oldFrame.size.height - newFrame.size.height;
                [win setFrame:newFrame display:NO];
            }
        }
    });
}

// Applique la couleur de la barre de titre native de la fenêtre principale.
void plume_app_set_chrome(unsigned int chrome, unsigned int outline, int dark) {
    (void)outline;
    (void)dark;
    CGFloat r = (CGFloat)((chrome >> 16) & 255u) / 255.0;
    CGFloat g = (CGFloat)((chrome >> 8) & 255u) / 255.0;
    CGFloat b = (CGFloat)(chrome & 255u) / 255.0;
    plume_on_main(^{
        NSApplication *app = [NSApplication sharedApplication];
        if (app == nil) {
            return;
        }
        NSColor *color = [NSColor colorWithSRGBRed:r green:g blue:b alpha:1.0];
        for (NSWindow *win in app.windows) {
            if ([win isKindOfClass:[NSPanel class]]) {
                continue;
            }
            if ((win.styleMask & NSWindowStyleMaskTitled) == 0) {
                continue;
            }
            win.titlebarAppearsTransparent = YES;
            win.titleVisibility = NSWindowTitleHidden;
            win.backgroundColor = color;
        }
    });
}

// Ouvre un dossier ou un fichier dans l'application associée du système (Finder pour un dossier).
void plume_app_open_path(const char *path_utf8) {
    if (path_utf8 == NULL) {
        return;
    }
    NSString *path = [NSString stringWithUTF8String:path_utf8];
    if (path.length == 0) {
        return;
    }
    NSURL *url = [NSURL fileURLWithPath:path];
    plume_on_main(^{
        [[NSWorkspace sharedWorkspace] openURL:url];
    });
}

// Affiche un sélecteur de fichier ou de dossier et dépose le chemin choisi dans la file
// d'actions sous la forme `path:<mode>:<chemin>`. mode 0 : fichier audio ou vidéo, mode 1 : dossier.
void plume_app_pick_path(int mode) {
    plume_on_main(^{
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.canChooseFiles = (mode == 0);
        panel.canChooseDirectories = (mode == 1);
        panel.allowsMultipleSelection = NO;
        panel.canCreateDirectories = (mode == 1);
        if (mode == 0) {
            panel.message = @"Choisir un fichier audio ou vidéo";
            panel.allowedContentTypes = @[];
            panel.allowsOtherFileTypes = YES;
        } else {
            panel.message = @"Choisir le dossier d'export";
            panel.prompt = @"Choisir";
        }
        NSModalResponse response = [panel runModal];
        if (response == NSModalResponseOK && panel.URL != nil) {
            NSString *path = panel.URL.path;
            if (path.length > 0) {
                NSString *action = [NSString stringWithFormat:@"path:%d:%@", mode, path];
                plume_push_action(action);
            }
        }
    });
}
