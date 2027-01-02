# Module natif du processus principal

`pkg/app/mac/app_native.m` et `pkg/app/native.blood` exposent à l'application Blood les éléments
macOS qui appartiennent au processus principal : icône et menu du Dock, icône facultative de la
barre des menus, notifications à boutons, lancement à l'ouverture de session, activation de
l'application, ouverture des réglages système, autorisation d'accessibilité et icône du Dock selon
le thème.

Le helper séparé `native/plume-native.m` garde le reste (micro, son système, raccourci, collage,
pastille, trousseau, HTTP, import). Ce module ne contient aucune règle métier : il mémorise l'état
demandé par Blood, affiche ce qu'il faut et dépose les gestes de l'utilisateur dans une file
d'actions que Blood dépile.

## Manifeste

Le paquet `app` déclare les symboles et compile `mac/app_native.m` dans `pkg/app/package.blood` :

```blood
ffi: .Some { value: Ffi {
    symbols: ["plume_app_*"]
    macos: Link {
        c_sources: ["mac/app_native.m"]
        c_flags: ["-std=c23", "-fobjc-arc"]
        frameworks: ["AppKit", "Foundation", "UserNotifications", "ServiceManagement"]
    }
} }
```

L'accès à l'accessibilité charge `ApplicationServices.framework` par `dlopen` et `dlsym`, sans
framework déclaré dans le manifeste. La capture de raccourci importe
`ApplicationServices/ApplicationServices.h` et crée un `CGEventTap` sur un thread dédié avec son
propre `CFRunLoop` : en mode actif, le tap consomme les appuis pendant la capture puis laisse
passer les événements ; en repli `ListenOnly`, il les observe sans les consommer. Sur les cibles
autres que macOS, le service `app.Native` est annoté
`@target(os = "macos")` et les enveloppes Blood ne font rien.

## Service Blood et enveloppes

Le fichier `pkg/app/native.blood` définit `app.Native` (service `extern`) et des fonctions
`app.native_*`. Les fonctions qui appellent le service déclarent `needs { Native }`. Un point
d'entrée Blood (ou un test) fournit le service avec `provide` :

```blood
provide { app.Native } {
    app.native_init()
    app.native_dock_set_state(false, "")
}
```

`app.native_init()` s'appelle une fois au démarrage, de préférence sur le fil principal, avant la
boucle UI. Les autres fonctions UI peuvent être appelées de n'importe quel fil : l'état est
protégé par verrou et les mises à jour AppKit repartent sur le fil principal.

## Fonctions C et enveloppes Blood

| C (`plume_app_`) | Blood (`app.native_`) | Rôle |
| --- | --- | --- |
| `init(void)` | `native_init()` | Installe le délégué de notifications, les catégories, le menu du Dock, l'observateur du thème et synchronise l'icône. Idempotente. |
| `dock_set_state(int recording, const char *duration_utf8)` | `native_dock_set_state(recording: bool, duration: str)` | Mémorise l'enregistrement et la durée affichée dans le menu ; met le badge `●` du Dock pendant l'enregistrement (`nil` sinon). |
| `status_set_enabled(int enabled)` | `native_status_set_enabled(enabled: bool)` | Affiche ou retire l'icône de la barre des menus. |
| `status_set_state(int state)` | `native_status_set_state(state: i32)` | Redessine l'icône : 0 repos, 1 enregistrement, 2 traitement. |
| `notifications_status(void) -> int32_t` | `native_notifications_status() -> i32` | Rend le dernier état mémorisé : 0 non demandée, 1 refusée, 2 accordée, 3 provisoire ou autre. |
| `notifications_refresh(void)` | `native_notifications_refresh()` | Relance la lecture asynchrone de l'autorisation. |
| `notifications_request(void)` | `native_notifications_request()` | Demande alertes et sons ; dépose `notif_auth:<status>` une fois réglé. |
| `notify_meeting(const char *ident, const char *title, const char *body)` | `native_notify_meeting(ident: str, title: str, body: str)` | Notification de catégorie `PLUME_MEETING` avec trois boutons. |
| `notify(const char *ident, const char *title, const char *body)` | `native_notify(ident: str, title: str, body: str)` | Notification simple sans boutons. |
| `notifications_clear(const char *ident)` | `native_notifications_clear(ident: str)` | Retire la notification délivrée et la notification en attente. |
| `poll_action(char *out, uint64_t cap) -> int64_t` | `native_poll_action(mut out: [u8]) -> i64` | Dépile la prochaine action, écrit une chaîne UTF-8 terminée par NUL, tronquée à `cap - 1`. Rend la longueur complète en octets, ou -1 si la file est vide. |
| `set_launch_at_login(int enabled) -> int32_t` | `native_set_launch_at_login(enabled: bool) -> i32` | `SMAppService.mainAppService` : 0 accepté, -1 refusé ou hors bundle. |
| `launch_at_login_status(void) -> int32_t` | `native_launch_at_login_status() -> i32` | 0 désactivé, 1 activé, 2 à confirmer dans les Réglages, 3 erreur. |
| `accessibility_trusted(void) -> int32_t` | `native_accessibility_trusted() -> bool` | `AXIsProcessTrusted()`. |
| `request_accessibility(void)` | `native_request_accessibility()` | `AXIsProcessTrustedWithOptions` avec la demande système. |
| `open_settings(const char *pane)` | `native_open_settings(pane: str)` | Ouvre `microphone`, `system_audio` (alias `screen_capture`), `accessibility` ou `notifications` (fiche Plume). Un autre nom ne fait rien. |
| `activate(void)` | `native_activate()` | Active Plume, démine la fenêtre principale si besoin et la met devant. |
| `set_dock_visible(int visible)` | `native_set_dock_visible(visible: bool)` | Affiche ou masque l'icône du Dock (politique d'activation régulière ou accessoire). |
| `capture_hotkey(int enabled)` | `native_capture_hotkey(enabled: bool)` | Active ou coupe la capture du prochain appui clavier par `CGEventTap` ; dépose `keycap:<keycode>:<modifiers>`, `keycap_cancel`, `keycap_invalid` ou `keycap_unavailable`. |
| `quit(void)` | `native_quit()` | Dépose `dock:quit` pour que Blood quitte proprement (n'appelle pas `terminate:`). |
| `sync_icon(void)` | `native_sync_icon()` | Recharge l'icône du Dock selon le thème. |
| `version(void) -> const char *` | `native_version() -> str` | `"0.1.0"`. |
| `system_dark(void) -> int32_t` | `native_system_dark() -> bool` | Vrai si le thème système actif est sombre. |
| `pin_main_window(int w, int h)` | `native_pin_main_window(width: i32, height: i32)` | Fige la fenêtre principale (taille fixe, sans redimensionnement). |

L'enveloppe `native_poll_action_str() -> Option<str>` dépile aussi la file dans une chaîne
possédée, avec une taille fixe de 2048 octets. Les actions plus longues sont tronquées ; les
identifiants de notification doivent rester courts.

## File d'actions

La file est un tableau Objective-C protégé par `NSLock`. Toutes les actions sont des chaînes UTF-8.

| Source | Action |
| --- | --- |
| Menu Dock ou barre des menus, « Dicter » | `dock:dictate` |
| Menu, « Démarrer la réunion » ou « Arrêter la réunion (durée) » | `dock:toggle_meeting` |
| Menu, « Ouvrir les réglages » | `dock:open_settings` |
| Menu, « Quitter » | `dock:quit` |
| Clic sur une notification `ident` | `notif:<ident>:click` |
| Bouton « Enregistrer » | `notif:<ident>:record` |
| Bouton « Ignorer » | `notif:<ident>:ignore` |
| Bouton « Ne plus proposer » | `notif:<ident>:never` |
| Autorisation de notifications réglée | `notif_auth:<status>` |
| Capture d'un raccourci | `keycap:<keycode>:<modifiers>` |
| Échap pendant la capture | `keycap_cancel` |
| Touche sans Ctrl, Option ni Command | `keycap_invalid` |
| Capture impossible (autorisation ou tap indisponible) | `keycap_unavailable` |

Le clic sur une notification simple (`notify`) donne aussi `notif:<ident>:click`. Le bouton de
fermeture d'une notification n'ajoute rien.

## Menu du Dock et barre des menus sans remplacer le délégué de ui

Le paquet `ui` installe son propre délégué `NSApplication` et son menu principal. Ce module ne
modifie jamais `[NSApp delegate]` ni `[NSApp mainMenu]`. À l'initialisation, puis à chaque mise à
jour de l'état et à la notification `NSApplicationDidFinishLaunchingNotification`, il regarde la
classe du délégué courant. Si cette classe ne possède pas déjà `applicationDockMenu:`, il ajoute
la méthode avec :

```objc
class_addMethod([delegate class], @selector(applicationDockMenu:), (IMP)plume_applicationDockMenu, "@@:@");
```

Si la méthode existe déjà, dans la classe ou une classe mère, il ne fait rien. Le menu est
construit à la demande avec l'état mémorisé : « Dicter », « Démarrer la réunion » ou
« Arrêter la réunion (durée) », séparateur, « Ouvrir les réglages », « Quitter ». Chaque item a
pour cible un contrôleur interne qui dépose l'action correspondante.

L'icône de la barre des menus est un `NSStatusItem` créé à la demande, avec le même menu. Son
image est un `NSImage` template de 18 × 18 points dessiné par code : quatre barres verticales
arrondies. L'état repos montre des barres courtes, l'enregistrement des barres pleines,
le traitement des barres partiellement remplies. Le menu est reconstruit quand l'état
d'enregistrement change.

L'icône du Dock suit le thème : si `Contents/Resources` contient à la fois `plume-clair.icns`
et `plume-sombre.icns`, `plume_app_sync_icon` choisit selon `NSApp.effectiveAppearance` (nom
contenant `Dark` pour le sombre) et affecte `NSApp.applicationIconImage`. Un observateur KVO sur
`effectiveAppearance` relance la synchronisation. Sans ces deux fichiers, l'icône existante est
laissée intacte.

## Notifications et autorisations

La catégorie `PLUME_MEETING` porte les actions `PLUME_RECORD` « Enregistrer », `PLUME_IGNORE`
« Ignorer » et `PLUME_NEVER` « Ne plus proposer », toutes avec les options normales. La catégorie
`PLUME_AUTH` est enregistrée sans action. Le délégué `UNUserNotificationCenter` est une classe
`NSObject` dédiée : en avant-plan il présente bannière, liste et son ; au clic il convertit
l'identifiant d'action en action `notif:...` et appelle son gestionnaire de fin.

L'application demande l'autorisation avec `native_notifications_request()`, au moment du guide de
premier lancement et non à l'installation. Un refus laisse l'état 1 et ne bloque pas les autres
fonctions. `native_notifications_status()` ne rend que l'état mémorisé ; `native_init()` et
`native_notifications_refresh()` lancent la lecture asynchrone.

### Notifications Windows

Sous Windows, l'état de la barre des tâches et des notifications (fenêtre cachée, icône,
présence, info-bulle, toasts, hook de capture) appartient au fil tray qui pompe les messages : les
autres fonctions `plume_app_*` ne le modifient jamais directement et déposent un message
`WM_PLUME_*` avec une copie libérée par le fil tray. L'épinglage de la fenêtre principale fait
exception : `plume_app_pin_main_window` et `plume_app_set_chrome` s'appliquent directement sur le
fil Blood qui possède la fenêtre, car `SetWindowSubclass` exige ce fil ; `g_pin_width`,
`g_pin_height` et `g_pin_subclass_hwnd` restent sur ce fil et ne sont pas partagés avec le fil
tray. `g_tray_hwnd` est écrit sous `g_lock` après
la création de la fenêtre et remis à `NULL` sous le même verrou à sa destruction ; les autres
états partagés (`g_recording`, `g_duration`, `g_status_state`, `g_notif_status`) restent protégés
par `g_lock` et la file d'actions par `g_queue_lock`. `plume_ensure_tray` passe par
`InitOnceExecuteOnce` pour ne démarrer qu'un seul fil tray et faire attendre les appelants
jusqu'à ce que la fenêtre soit prête.

Sous Windows, `plume_app_notify_meeting` crée une fenêtre popup native sans activation dans le
processus principal (`pkg/app/win/app_native_win.c`), sur le fil de la barre des tâches qui pompe
les messages. La classe `PlumeToastWnd` est enregistrée une seule fois ; la fenêtre utilise
`WS_POPUP | WS_BORDER` et `WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST`, sans
`SetForegroundWindow` ni `SW_SHOW` (seulement `SW_SHOWNOACTIVATE`). Elle mesure environ 360 × 140
à l'échelle DPI (`GetDpiForWindow` quand il est disponible, sinon `LOGPIXELSX` de `GetDeviceCaps`)
et se place en bas à droite de la zone de travail rendue par
`SystemParametersInfo(SPI_GETWORKAREA, ...)`, les fenêtres simultanées s'empilant vers le haut.
Le fond est sombre, le texte clair et la police Segoe UI.

Elle porte deux contrôles `STATIC` (titre et corps) et trois boutons `BUTTON` « Enregistrer »
(ID 1), « Ignorer » (ID 2) et « Ne plus proposer » (ID 3). `WM_COMMAND` sur ces identifiants, le
clic sur le titre ou le corps (`SS_NOTIFY`) et `WM_LBUTTONUP` poussent respectivement
`notif:<ident>:record`, `notif:<ident>:ignore`, `notif:<ident>:never` ou `notif:<ident>:click`,
puis détruisent la fenêtre. Une minuterie de 10 secondes (`WM_TIMER`) la ferme sans action. Une
table associe chaque identifiant à sa fenêtre : un nouvel appel avec le même identifiant détruit
l'ancienne fenêtre avant d'en créer une, et `plume_app_notifications_clear(ident)` détruit la
fenêtre correspondante. Si la création du toast échoue (toute erreur de `plume_toast_post` ou `plume_toast_create` : tray absent, mémoire, `RegisterClassExW`, `CreateWindowExW`, polices ou contrôles), l'appel retombe sur l'info-bulle
`plume_show_balloon(ident, title, body)` ; `plume_app_notify` garde l'info-bulle actuelle. Depuis
les fils Blood, `plume_show_balloon` dépose un message `WM_PLUME_BALLOON` copié vers le fil tray ;
le repli interne depuis un toast s'affiche directement sur ce fil.

Tests manuels Windows à faire sur une machine Windows (non exécutés sur macOS) : déclencher une
détection de réunion et vérifier la popup en bas à droite sans vol de focus, avec le titre, le
corps et les trois boutons lisibles ; cliquer « Enregistrer », « Ignorer » puis « Ne plus
demander » et vérifier l'action `notif:<ident>:...` correspondante et la fermeture de la popup ;
cliquer sur le texte et vérifier `notif:<ident>:click` ; laisser la popup ouverte 10 secondes et
vérifier sa fermeture sans action ; appeler deux fois `notify_meeting` avec le même identifiant et
vérifier le remplacement, puis avec deux identifiants différents et vérifier l'empilement et
`notifications_clear` ; vérifier le repli en info-bulle quand la création de fenêtre échoue. La
compilation Windows réelle de `pkg/app/win/app_native_win.c` n'a pas été lancée sur macOS : seuls
une analyse syntaxique C17 avec des en-têtes factices et un contrôle des symboles ont été faits,
donc `./scripts/verify-windows.ps1` et ces tests restent à exécuter sur Windows.

Le lancement à l'ouverture de session utilise `SMAppService.mainAppService` et demande une
application signée dans un bundle `.app`. macOS peut placer le service en attente de confirmation
dans les Réglages Système, ce que rend l'état 2. L'accessibilité sert au collage : l'application
affiche l'état avec `native_accessibility_trusted()` et déclenche la demande système avec
`native_request_accessibility()`.

## Lot C : sessions audio, reprise et import

Le lot C ne change pas les fonctions C du module du processus principal. Le moteur audio
multi-sessions vit dans le helper séparé (`native/plume-native.m` sous macOS, `native/win/audio_win.c`
sous Windows) ; `plume_app_dock_set_state` et l'icône de la barre des tâches continuent de refléter
l'enregistrement, et Blood pilote `prevent_sleep` tant qu'une session est active.

- **Sessions concurrentes** : Blood ouvre une session helper par dictée (`d<id>`) et par réunion
  (`m<id>`), avec `record.start` (`session_id`, `mic_enabled`, `system_enabled`, `mic_uid`) et
  `record.stop`. Les deux peuvent tourner ensemble ; `shutdown_runtime` arrête chaque session active
  avant de fermer le helper. Les événements `record_levels`, `record_warning` et
  `record_interrupted` sont routés par `session_id` ; le détail du protocole et de `session.json` est
  dans `native/README.md` et `docs/contracts.md`.
- **Arrêt du helper** : à chaque tour, `watch_helper` vérifie que le processus vit encore. S'il s'est
  arrêté, la dictée en cours repart à l'envoi, la réunion en cours est clôturée et proposée à la
  reprise, puis le helper est relancé au plus une fois toutes les 5 s. Aucun enregistrement ne
  redémarre seul. Un enregistrement en cours ne peut pas être supprimé.
- **Reprise** : au lancement, une réunion restée `recording` avec de l'audio est clôturée en
  `recorded` avec `halted` et `recovery_id` s'il est vide, sans essai automatique. La modale
  « Reprendre une réunion interrompue » propose « Ignorer » (`recovery:ignore`, qui pose
  `halted: "Reprise ignorée"`) et « Traiter » (`recovery:process`, qui ajoute `meeting_resume`). Le
  détail d'une réunion arrêtée non transcrite offre « Reprendre la transcription »
  (`meeting:resume:<id>`). Une interruption de veille (événement `record_interrupted`) produit le
  même état et la même proposition.
- **Micro seul** : le réglage `meeting_mic_only` (clé SQLite `meeting_mic_only`, défaut `false`),
  exposé dans Réglages › Réunions par l'interrupteur « Micro seulement » et l'action
  `setting:toggle:meeting_mic_only`, envoie `system_enabled:false` et crée la réunion avec
  `has_system:false` ; `system.pcm` reste vide. Le changer pendant un enregistrement ne modifie pas
  la session en cours.
- **Import et parties bornées** : l'import est refusé pendant une capture en cours (enregistrement ou dictée), pas pendant la transcription, l'URL
  audio est validée avant toute extraction et un échec supprime le dossier créé. Les parties sont
  bornées par `PART_MAX_SECONDS` et `PART_MAX_MB` (`max_samples_for_bytes`, `fits_payload`), recoupées
  une fois dans un silence si besoin, et leurs bornes sont mémorisées dans `meeting_part_ranges`.
- **Essais persistants** : la table `retries` conserve les essais en attente entre deux lancements
  et un essai non consommé est replanifié sans être perdu.
- **Vérifications** : `blood check --all-errors`, `blood lint`, `blood test`, `./scripts/build-native.sh` et
  `./scripts/verify.sh --fast` passent à la clôture. Les sondes macOS exécutées (sessions concurrentes,
  routage par `session_id`, idempotence, fermeture de stdin, trous, échecs d'écriture simulés) et ce qui
  reste à confirmer (capture réelle avec autorisations TCC, débranchement matériel, veille réelle,
  gestes dans Plume.app) sont consignés dans `native/README.md`. Sous Windows, la compilation réelle et
  les sondes manuelles restent à faire sur une machine Windows.

## Limites et précautions

- `UNUserNotificationCenter` et `SMAppService` exigent un bundle `.app` avec un identifiant. Hors
  bundle, les fonctions de notification ne font rien, `notifications_request` dépose
  `notif_auth:1`, et le lancement à l'ouverture de session rend -1 ou 3 sans planter.
- `currentNotificationCenter` lève une exception hors bundle ; le module vérifie d'abord
  `NSBundle.mainBundle` (extension `.app` et identifiant non vide) avant tout appel.
- Aucune donnée sensible n'est journalisée : le module n'appelle aucun `NSLog` et n'écrit rien
  sur la sortie standard.
- La durée du menu est une chaîne déjà formatée par Blood (`MM:SS` ou `HH:MM:SS`), le module ne
  la calcule pas.
- Les actions de notification reprennent l'identifiant tel quel entre `notif:` et le dernier `:`.
  Un identifiant vide ne produit aucune notification.
- `plume_app_quit` ne termine pas le processus directement : Blood doit traiter `dock:quit` et
  fermer proprement.
- L'ouverture des réglages système et l'activation peuvent être visibles ; elles passent par le
  fil principal et ne bloquent pas l'appelant.

## Licence

Les portions adaptées de hex sont couvertes par `THIRD_PARTY_NOTICES.md` (licence MIT, copyright 2026 Christopher Langton).
