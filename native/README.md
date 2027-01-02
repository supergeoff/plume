# Helper natif de Plume (`plume-native`)

Programme séparé, lancé par l'application Blood `Plume` : `plume-native` Objective-C (ARC) sous macOS, `plume-native.exe` en C sous Windows (`native/win/`). Il ne contient aucune règle métier : il expose les accès système de la plateforme (permissions, trousseau, HTTP, audio, raccourcis, collage, pastille, import) et répond à des lignes JSON sur son entrée standard. Il écrit ses réponses et ses événements sur sa sortie standard, une ligne JSON par message. Il n'écrit rien sur stderr et ne journalise jamais de secret, d'en-tête HTTP, de corps de requête ni de texte transcrit.

## Compilation

macOS :

```sh
./scripts/build-native.sh
```

Le script compile `native/plume-native.m` avec `clang -fobjc-arc` et produit `build/plume-native` (cible minimale macOS 15), lié à Foundation, AppKit, AVFoundation, CoreAudio, CoreMedia, AudioToolbox, Security, UserNotifications, CoreGraphics, Carbon, IOKit et QuartzCore.

L'application installe le binaire dans `/Applications/Plume.app/Contents/MacOS/plume-native`, à côté de l'exécutable principal, pour que les autorisations TCC (micro, son du système, accessibilité, notifications) portent l'identité de Plume.

Windows (dans un environnement MSVC avec clang et le SDK Windows) :

```powershell
./scripts/build-native-win.ps1
```

Le script compile tous les fichiers de `native/win/*.c` avec `clang --target=x86_64-pc-windows-msvc`, en sous-système graphique (pas de fenêtre de console), et produit `build\plume-native.exe`. Il est copié à côté de `Plume.exe` dans le paquet portable. Les bibliothèques liées sont `user32`, `gdi32`, `shell32`, `ole32`, `oleaut32`, `uuid`, `advapi32`, `winhttp`, `winmm`, `mmdevapi`, `powrprof`, `mfplat`, `mfreadwrite`, `mfuuid`, `propsys` et `shlwapi`.

## Spécificités Windows

Le protocole, les commandes, les réponses et les événements sont les mêmes que sous macOS. Les modules C sont organisés ainsi :

| Fichier | Rôle |
| --- | --- |
| `native/win/common.c` | tampons, conversions UTF-8/UTF-16, JSON minimal, base64, sortie JSON lines verrouillée |
| `native/win/http_win.c` | `http.request` par WinHTTP, corps mémoire base64 ou multipart dans un fichier temporaire, certificat auto-signé toléré seulement sur la boucle locale |
| `native/win/keychain_win.c` | `keychain.*` dans le Gestionnaire d'informations d'identification Windows (`CredWriteW`, `CredReadW`, `CredDeleteW`) |
| `native/win/audio_win.c` | moteur audio multi-sessions WASAPI : anneaux SPSC, conversion et rééchantillonnage sur fil d'écriture vers PCM 16 kHz mono s16le, niveaux RMS, micro événementiel avec `IMMNotificationClient`, boucle locale système, veille `powrprof`, manifeste atomique et détection des applications audio |
| `native/win/paste_win.c` | `target.capture`, `paste.text` sur le fil unique de collage, presse-papiers (`clipboard.set_text`/`get_text`), protection, snapshot borné à 16 Mio, collage par `SendInput` et restauration conditionnée au compteur |
| `native/win/ui_win.c` | autorisations, `open_settings` par URI `ms-settings:`, `prevent_sleep`, sons, pastille en image 32 bits avec transparence (`UpdateLayeredWindow`) et activation DPI par écran version 2 |
| `native/win/hotkey_win.c` | `hotkey.register`/`unregister` et `escape.monitor` : hook clavier bas niveau unique `WH_KEYBOARD_LL` sur un fil dédié, filtrage AltGr, injections et répétitions, enregistrement atomique et Échap nue |
| `native/win/import_win.c` | `import_audio` par Media Foundation vers PCM s16le mono 16 kHz |
| `native/win/main.c` | lecture des lignes stdin, répartition des commandes, traitements asynchrones (HTTP, import), file FIFO de collage sur un fil unique, finalisation des sessions et libération de la file à la fermeture de stdin |

Différences de comportement sous Windows :

- `permissions.status` et `permissions.request` répondent toujours `microphone: "authorized"`, `accessibility: true` et `system_audio: "authorized"` : Windows ne fournit pas d'API d'état équivalente pour le micro ou la capture système ; l'autorisation micro est demandée par le système au premier accès au périphérique.
- `open_settings` ouvre `ms-settings:privacy-microphone`, `ms-settings:sound`, `ms-settings:easeofaccess` ou `ms-settings:notifications`.
- Les masques de modificateurs et les codes de touches restent ceux de Carbon côté Blood (`key_code` 49 pour Espace, 15 pour R, `modifiers` 4096 Ctrl, 2048 Alt, 256 Windows, 512 Maj) ; le helper les traduit en touches virtuelles Windows. Un seul hook clavier bas niveau `WH_KEYBOARD_LL` tourne sur un fil dédié dès le premier raccourci ou `escape.monitor` actif et s'arrête quand plus rien n'est demandé, y compris à la fermeture de l'entrée standard. Il émet `hotkey` (`pressed` puis `released` avec `repeat:false`) et `escape` (`pressed:true` puis `pressed:false` avec `repeat:false`), ignore les événements injectés (`LLKHF_INJECTED`, `LLKHF_LOWER_IL_INJECTED`, marqueur `0x504C4D45` du collage), supprime les répétitions, filtre AltGr et ne consomme qu'Échap nue. `hotkey.register` valide le créneau, la touche et les modificateurs, refuse un conflit avec l'autre créneau (`hotkey_conflict`), essaie `RegisterHotKey` avec un identifiant temporaire `0xF000 + index` puis le libère immédiatement (`hotkey_taken` en cas d'échec) et ne remplace la liaison qu'après ces contrôles ; un échec conserve l'ancienne liaison. Si le hook ne s'installe pas, `hotkey.register` et `escape.monitor` répondent `error:"hotkey_failed"`.
- `target.capture` lit `GetForegroundWindow`, refuse la fenêtre nulle, le processus courant ou son père, puis rend `{platform:"win", pid, bundle_id, name, hwnd}` avec le nom d'exécutable en minuscules, son nom sans extension et `hwnd` au format hexadécimal (`"0x%llX"`). `paste.text` est déposé dans une file FIFO bornée à 32 commandes consommée par un fil unique : les collages s'exécutent dans l'ordre d'arrivée sans bloquer la lecture de stdin ni les autres commandes, une file pleine répond `ok:false, error:"busy"` et un fil impossible à démarrer `ok:false, error:"io"` ; à la fermeture de stdin, le fil termine la commande en cours puis la file restante est libérée. Le collage applique la même séquence et les mêmes causes que macOS, avec un presse-papiers protégé par les formats `Clipboard Viewer Ignore`, `ExcludeClipboardContentFromMonitorProcessing`, `Content Is Transient`, `CanUploadToCloudClipboard` et `CanIncludeInClipboardHistory` (refus si l'un des trois premiers est présent, si l'un des deux `DWORD` vaut autre chose que 1, ou si `GetClipboardData` rend NULL pour une promesse non satisfaite), un snapshot des formats globaux borné à 16 Mio, une écriture `CF_UNICODETEXT` avec réessai d'ouverture 200 ms, une attente des modificateurs `GetAsyncKeyState` de 400 ms, une injection de quatre entrées `SendInput` (Ctrl, V par `VkKeyScanW` et `MapVirtualKeyW` en `KEYEVENTF_SCANCODE`, puis relâchements, `dwExtraInfo` `0x504C4D45`), un délai de 180 ms puis une restauration si `GetClipboardSequenceNumber` n'a pas changé.
- `detect.*` n'énumère que les points de capture actifs (`eCapture`, plus le point de capture par défaut), jamais les points de rendu. Sur un point de capture, seules les sessions `AudioSessionStateActive` dont le PID n'appartient pas à l'arbre de Plume (helper et jusqu'à 8 générations de parents via `CreateToolhelp32Snapshot`) et qui ne sont pas la session système (`IsSystemSoundsSession`) sont retenues. `bundle_id` porte le nom d'exécutable en minuscules avec extension (« teams.exe »), `name` le nom sans extension (« Teams ») et `pid` le PID ; aucun PID n'est répété. `mic_processes` est émis à chaque tick de 500 ms tant que `detect.start` est actif, même si la liste n'a pas changé.
- `record.*` : le moteur Windows reprend le protocole, les événements et le manifeste `session.json` du moteur macOS. Chaque session possède deux anneaux SPSC d'octets bruts (capacité 1 Mio, 1 024 métadonnées de blocs avec horodatage `pu64QPCPosition` sur QPC) entre le producteur WASAPI et le fil d'écriture ; la conversion stéréo/fréquence et le rééchantillonnage vers 16 kHz mono s16le s'exécutent hors du callback, et les trous de plus de 2 secondes sont comblés par un silence court ou par un creux `SetFilePointerEx` consigné dans `gaps`. `session.json` est écrit atomiquement (`session.json.tmp`, `FlushFileBuffers`, `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING)`) à chaque changement ou avertissement et toutes les 500 ms environ avec `FlushFileBuffers` des pistes. Le micro est capturé en mode partagé événementiel ; `IMMNotificationClient` signale la disparition du micro choisi ou le changement de défaut, le moteur rouvre alors le micro par défaut et émet une fois par type et par session `mic_fallback` (« Le micro choisi n'est plus disponible, le micro du système prend le relais. »), en alignant la piste par du silence si le flux arrive tard ou s'arrête. Le son du système utilise une boucle locale par processus excluant l'arbre Plume lorsque `ActivateAudioInterfaceAsync` et `RtlGetVersion` (build 20348 ou plus) sont disponibles, sinon la boucle locale partagée du point de rendu par défaut ; une source système unique est partagée par toutes les sessions. Sans paquet pendant plus de 30 secondes consécutives, le moteur synthétise un silence borné sur QPC puis laisse un trou manifeste. La veille est captée par `PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, ...)` sans fenêtre cachée et finalise les sessions actives en `interrupted` avec `reason:"sleep"` et `record_interrupted` ; la fermeture de stdin fait de même avec `reason:"exit"`. Le moteur garde en archive les 16 dernières sessions arrêtées et accepte jusqu'à 8 sessions abonnées par source (`mic_unavailable` ou `system_unavailable` au-delà). La bibliothèque `powrprof` est liée pour la notification de veille.
- `import_audio` accepte les formats décodés par Media Foundation et échoue avec `unsupported_media` sans laisser de fichier de sortie partiel.
- **Notifications de réunion Windows** : elles ne passent pas par ce helper mais par le processus principal (`pkg/app/win/app_native_win.c`, API `plume_app_notify_meeting`, `plume_app_notify` et `plume_app_notifications_clear`). `plume_app_notify_meeting` affiche une fenêtre popup native `PlumeToastWnd` (`WS_POPUP | WS_BORDER`, `WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST`) sur le fil de la barre des tâches, dimensionnée selon le DPI et placée en bas à droite de `SPI_GETWORKAREA`, avec fond sombre, texte clair, Segoe UI, deux `STATIC` (titre et corps) et trois `BUTTON` « Enregistrer » (ID 1), « Ignorer » (ID 2) et « Ne plus proposer » (ID 3). Un clic sur un bouton, sur le texte ou `WM_LBUTTONUP` pousse `notif:<ident>:record|ignore|never|click` puis détruit la fenêtre ; une minuterie de 10 secondes la ferme sans action. Une table `(ident, hwnd)` remplace la fenêtre d'un même identifiant et `notifications_clear` la détruit ; plusieurs fenêtres coexistent en s'empilant. La fenêtre n'est jamais activée (`SW_SHOWNOACTIVATE`, pas de `SetForegroundWindow`) ; en cas d'échec de création du toast (toute erreur de `plume_toast_post` ou `plume_toast_create` : tray absent, mémoire, `RegisterClassExW`, `CreateWindowExW`, polices ou contrôles), l'appel retombe sur `plume_show_balloon`, qui s'affiche directement sur le fil tray, tandis que `plume_app_notify` dépose `WM_PLUME_BALLOON` et conserve l'info-bulle. Tout l'état de la barre des tâches et des notifications (fenêtre cachée, icône, présence, info-bulle, toasts, hook de capture) appartient au fil tray : `plume_ensure_tray`, appelée par `plume_app_init` et les fonctions qui créent l'icône ou la capture, démarre un seul fil tray via `InitOnceExecuteOnce` et attend la création de sa fenêtre au plus 3 s ; les autres fonctions `plume_app_*` déposent un message `WM_PLUME_*` (`TOAST`, `BALLOON`, `STATUS`, `CAPTURE`, `TASKBAR`) par `PostMessageW` sans bloquer l'appelant et échouent proprement si la fenêtre n'existe pas encore ; `g_tray_hwnd` est écrit et remis à `NULL` sous `g_lock`, et les autres états partagés (`g_recording`, `g_duration`, `g_status_state`, `g_notif_status`) restent protégés par `g_lock`. L'épinglage de la fenêtre principale fait exception : `plume_app_pin_main_window` et `plume_app_set_chrome` appliquent style, taille et sous-classement directement sur le fil Blood qui possède la fenêtre (exigence de `SetWindowSubclass`), et `g_pin_width`, `g_pin_height` et `g_pin_subclass_hwnd` restent sur ce fil.
- Les scripts d'installation et CI Windows sont `scripts/verify-windows.ps1`, `scripts/build-native-win.ps1`, `scripts/package-windows.ps1` et `scripts/build-msi.ps1` (WiX, `packaging/windows/plume.wxs`) ; `scripts/check-msi.ps1` installe, met à jour et désinstalle le MSI dans la CI.

## Protocole

Requête (une ligne) :

```json
{"id": 12, "cmd": "ping"}
```

Réponse positive : `{"id":12,"ok":true,...}`. Réponse négative : `{"id":12,"ok":false,"error":"code","message":"..."}`. Événement asynchrone, sans `id` : `{"event":"nom",...}`. Les `id` sont rendus tels quels et les réponses peuvent arriver dans un autre ordre que les requêtes. Les lignes partielles, très longues (corps base64, multipart) et l'UTF-8 sont pris en charge : la lecture accumule les octets jusqu'au `\n`. Les commandes UI (AppKit, Carbon, presse-papiers) s'exécutent sur le thread principal, les traitements bloquants (Keychain, HTTP, import, Core Audio) sur des files de fond, sans bloquer la lecture de stdin. Quand stdin se ferme, le helper quitte.

## Commandes

| Commande | Paramètres | Réponse |
| --- | --- | --- |
| `ping` | | `version`, `macos` |
| `permissions.status` | | `microphone` (`authorized`, `denied`, `not_determined`, `restricted`), `accessibility`, `system_audio` (`authorized`, `denied`, `not_determined`) |
| `permissions.request` | `kind`: `microphone`, `accessibility` ou `system_audio` (alias `screen_capture`) | état après demande ; pour le micro et le son du système, la réponse arrive après le choix de l'utilisateur |
| `open_settings` | `pane`: `microphone`, `system_audio` (alias `screen_capture`), `accessibility`, `notifications` | `opened` |
| `keychain.set` | `service`, `account`, `secret` | `{}` ; élément générique mis à jour ou ajouté, accessible après le premier déverrouillage |
| `keychain.get` | `service`, `account` | `value` (chaîne ou `null`) |
| `keychain.delete` | `service`, `account` | `{}` (idempotent) |
| `http.request` | `method`, `url`, `headers`, `body_base64` ou `multipart`, `timeout_s` | `status`, `headers`, `body` ; `body_base64` en plus si le corps n'est pas de l'UTF-8 valide |
| `http.warm` (macOS) | `urls` | `{}` sans attendre les serveurs ; ouvre d'avance une connexion par serveur |
| `audio.inputs` | | `devices`: `[{uid, name, is_default}]` (périphériques ayant une entrée) |
| `record.start` | `session_dir`, `mic_enabled`, `system_enabled`, `mic_uid`, `session_id` (facultatif ; généré en `s<UUID>` si absent) | `session_id` ; crée `mic.pcm`, `system.pcm` (PCM s16le mono 16 kHz, vides si la piste est désactivée) et `session.json`, puis démarre les pistes ; doublon actif : erreur `session_exists` ; fichiers, tampons ou manifeste impossibles à écrire : erreur `io` |
| `record.stop` | `session_id` (facultatif ; vide ou absent : toutes les sessions actives) | `session_id`, `elapsed_ms`, `duration_ms` (égaux), `mic_bytes`, `system_bytes`, `interrupted`, `reason`, et `already_stopped:true` au rappel ; pour une session inconnue, champs à zéro avec `session_id` égal à celui demandé ; sans session active, champs à zéro avec `session_id:""` et `already_stopped:true` ; idempotent ; erreur `io` si une session a échoué en écriture |
| `detect.start` / `detect.stop` | | `{}` ; sonde les processus qui utilisent l'entrée audio toutes les 500 ms |
| `hotkey.register` | `slot`: `dictation` ou `meeting`, `key_code`, `modifiers` (masques Carbon : control 4096, option 2048, command 256, shift 512) | `slot`, `key_code`, `modifiers` masqués ou erreur `hotkey_failed`, `hotkey_conflict`, `hotkey_taken`, `accessibility`, `tap_failed` (macOS refuse encore l'écoute malgré l'accès : Plume réessaie) |
| `hotkey.unregister` | `slot` | `{}` |
| `escape.monitor` | `enabled` | `enabled`, `accessibility`, `global` ; sans accessibilité pour `enabled:true`, erreur `accessibility` avec `enabled:false`, `accessibility:false`, `global:false` ; sous Windows, erreur `hotkey_failed` si le hook ne s'installe pas |
| `target.capture` | | `target`: `{platform, pid, bundle_id, name}` (plus `hwnd` sous Windows) ou erreur `no_target` |
| `paste.text` | `text`, `target` (facultatif), `restore` (facultatif, `true` par défaut) | `pasted`, `reason`, `restored`, `left_text` |
| `clipboard.set_text` | `text` | `change_count` ou erreur `clipboard_failed` |
| `clipboard.get_text` | | `text` |
| `pill.show` | | `{}` |
| `pill.update` | `level` (0..1), `duration_ms`, `text`, `state` facultatif (`listening`, `working`, `done`, `copied`, `message`) | `{}` |
| `pill.hide` | | `{}` |
| `prevent_sleep` | `enabled` | `enabled` |
| `import_audio` | `src_path`, `dst_pcm_path` | `duration_ms`, `bytes`, ou erreur `unsupported_media` sans toucher l'original |
| `sound.play` | `kind`: `start` ou `stop` (sons embarqués, voir `design/sounds`) | `played` |

### `http.request`

Session `NSURLSession` éphémère (pas de cache, pas de cookies, pas de stockage). Les en-têtes fournis sont posés tels quels, dont `Authorization`. Un corps `multipart` (`boundary` et `parts` avec `{name, value}` ou `{name, filename, path, content_type}`) est assemblé dans un fichier temporaire de `NSTemporaryDirectory()` puis envoyé par `uploadTaskWithRequest:fromFile:`, sans charger le fichier joint en RAM ; le fichier temporaire est supprimé ensuite. Il n'est jamais écrit dans le dossier d'export. Une erreur réseau donne `error: "network"` avec un message générique qui ne contient ni en-tête ni corps. Un certificat auto-signé n'est accepté que pour un hôte de boucle locale (`localhost`, `127.0.0.1`, `127.*`, `::1`) ; sinon la validation système normale s'applique. Le corps est rendu en UTF-8 s'il est valide, sinon en base64 dans `body` et `body_base64`.

`http.warm` ouvre une session neuve et envoie un `HEAD /` sans clé à chaque serveur. Pendant cinq minutes, `http.request` réutilise ces connexions ; ensuite, chaque requête reprend sa propre session. Si le serveur a fermé la connexion entre-temps, la requête repart une seule fois sur une connexion neuve.

### Enregistrement (`record.start` / `record.stop`)

Le helper héberge un moteur audio multi-sessions (`PlumeAudioEngine` et `PlumeAudioSession`). Le registre des sessions est protégé par la file série `plume.audio` ; les callbacks audio ne prennent jamais ce verrou. Chaque session crée dans `session_dir` `mic.pcm` et `system.pcm` (PCM s16le mono 16 kHz, vides si la piste est désactivée) et un manifeste `session.json`.

- **Horloge et alignement** : chaque session prend son origine sur `mach_continuous_time()` et son `started_at` en secondes epoch. Chaque source horodate ses blocs avec son horloge matérielle (`AVAudioTime` du tap micro ou `AudioTimeStamp` de l'IOProc système) convertie sur la même base ; le fil d'écriture de la session place chaque bloc à la position d'échantillon `floor((t - origine) * 16000 / 1e9)`. Un trou en début de piste ou entre deux blocs est comblé par du silence jusqu'à 2 secondes ; au-delà, le fichier est étendu par un trou creux (`ftruncate`/`lseek`) et le trou est noté dans `gaps`. À l'arrêt, chaque piste active est complétée ou tronquée à `elapsed_ms * 16` échantillons : `mic.pcm` et `system.pcm` ont exactement la même longueur, tandis qu'une piste désactivée reste vide.
- **Anneaux et conversion** : chaque session possède un anneau sans verrou par piste, de capacité `1 << 17` échantillons s16le, accompagné d'une file d'horodatages. Le callback audio convertit seulement le format d'échantillon (float ou int vers s16, moyenne stéréo vers mono) sans allocation ni verrou, puis pousse dans les anneaux des sessions abonnées. Chaque abonnement occupe un emplacement (`PlumeSlot`) qui reste actif tant qu'un callback peut le lire : le bloc audio retient la source pendant son exécution et incrémente un compteur de callbacks, tandis que le désabonnement désactive l'emplacement, attend la fin des callbacks qui l'utilisent puis un `dispatch_sync` sur la file `ioQueue` du tap système avant de détruire la source et de libérer les anneaux. Le rééchantillonnage vers 16 kHz (accumulateur de phase et interpolation linéaire à état) et l'écriture s'exécutent sur le fil dédié de la session ; une source déjà à 16 kHz mono s16 est copiée directement. Un dépassement d'anneau incrémente `overflows` et émet une fois par session `record_warning` de type `audio_overflow`.
- **Micro** : `AVAudioEngine` sur l'entrée, choix du périphérique par UID via `kAudioOutputUnitProperty_CurrentDevice`, tap sur le bus 0. Un changement de configuration de l'`AVAudioEngine` ou des propriétés HAL `kAudioHardwarePropertyDevices` et `kAudioHardwarePropertyDefaultInputDevice` bascule sur le micro par défaut sans arrêter la session, incrémente `device_changes` et émet une fois par session `record_warning` `mic_fallback` (« Le micro choisi n'est plus disponible, le micro du système prend le relais. »). Si l'autorisation micro n'est pas accordée, `record_warning` `mic_unavailable` est émis et la piste micro reste du silence aligné. Plusieurs sessions partagent une même source micro par UID, avec comptage de références.
- **Son du système** : `AudioHardwareCreateProcessTap` avec un `CATapDescription` stéréo global (privé, non muet) qui exclut le processus helper et son parent, agrégat privé et IOProc, partagé par toutes les sessions qui demandent le système. Si le tap ou l'agrégat échoue, `record_warning` `system_unavailable` est émis et la piste système reste du silence aligné. Un changement de périphérique de sortie par défaut détruit puis reconstruit le tap et l'agrégat sans fermer les fichiers ; le trou correspondant suit la règle des trous.
- **Écriture et niveaux** : le fil d'écriture de chaque session vide les anneaux, met à jour les compteurs et émet `record_levels {session_id, elapsed_ms, mic_level, system_level}` (niveaux RMS 0..1) toutes les 100 ms environ. Toutes les 500 ms environ, il fait `fsync` des fichiers et réécrit `session.json` atomiquement (`session.json.tmp`, `writeAll`, `fsync`, `close`, `rename`). Les retours de `writeAll`, `ftruncate`, `lseek`, `fsync`, `close` et d'écriture du manifeste sont vérifiés : le premier échec marque la piste et la session en erreur, ajoute une fois `record_warning` de type `io_error` (« L'écriture audio a échoué. » ou « L'écriture du manifeste a échoué. »), fixe `state:"failed"` et `reason` dans le manifeste, cesse d'écrire sur la piste fautive et se propage à `record.stop` qui répond `ok:false, error:"io"` avec le même message.
- **Manifeste `session.json`** : `version` (1), `session_id`, `state` (`recording`, `stopped`, `interrupted` ou `failed`), `reason`, `started_at`, `elapsed_ms`, `duration_ms` (même durée commune), `sample_rate` (16000), `channels` (1), `format` (`s16le`), `mic_enabled`, `system_enabled`, `mic_uid`, `tracks.mic` et `tracks.system` (`bytes`, `samples`, `overflows`, `device_changes`), `gaps` (`[{track, start_sample, end_sample}]`) et `warnings` (`[{kind, message}]`). Les champs `mic_bytes` et `system_bytes` de `record.stop` reprennent `tracks.mic.bytes` et `tracks.system.bytes`. Il est réécrit à chaque changement d'état ou avertissement.
- **Arrêt, veille et sortie** : `record.stop` cible une session par `session_id` (ou toutes les sessions actives si vide ou absent). Il désabonne la session, vide ses anneaux, complète ou tronque les pistes à `elapsed_ms * 16` échantillons, fait `fsync`, ferme les fichiers, puis seulement ensuite l'état final (`stopped`, `interrupted` ou `failed`) est écrit dans `session.json`. Sans erreur, la réponse porte `session_id`, `elapsed_ms`, `duration_ms` (égaux), `mic_bytes`, `system_bytes`, `interrupted` (`false` pour un arrêt normal, `true` avec `reason` `sleep` ou `exit` pour une session interrompue) et `reason` ; sans identifiant, toutes les sessions actives sont arrêtées et la réponse décrit la dernière dans l'ordre `started_at` puis `session_id`. S'il n'y a aucune session active, la réponse rend les champs à zéro avec `session_id:""` et `already_stopped:true`. Un rappel pour une session déjà arrêtée rend ses dernières valeurs avec `already_stopped:true` ; une session inconnue (ou plus dans l'archive des 16 dernières sessions) rend zéro avec `session_id` égal à celui demandé et `already_stopped:true`. Une session `failed` rend `ok:false, error:"io"` avec le message d'échec, au premier arrêt comme aux rappels ; en cas d'arrêt global, cette erreur est renvoyée dès qu'une session a échoué. L'observateur `NSWorkspaceWillSleepNotification` sur la file principale finalise chaque session active en `state:"interrupted"`, `reason:"sleep"` (ou `state:"failed"` si une écriture a échoué), complète les pistes sur la même longueur et émet `record_interrupted {session_id, reason:"sleep", elapsed_ms, mic_bytes, system_bytes}` ; la fermeture de stdin fait de même avec `reason:"exit"`, libère l'assertion de veille et les sources puis quitte. Deux `record.start` avec le même `session_id` actif rendent `session_exists`.

### Cible et collage (`target.capture`, `paste.text`)

`target.capture` lit l'application au premier plan sur le fil principal et rend `target: {platform:"mac", pid, bundle_id, name}` ; aucune application active, le processus helper lui-même ou son processus parent (`getppid()`, Plume.app) donne `ok:false, error:"no_target"`. La cible est un objet opaque que Blood conserve et renvoie tel quel.

`paste.text` s'exécute sur une file série dédiée (`plume.paste`), sans bloquer la lecture de stdin ni les autres commandes. La réponse porte toujours `pasted`, `reason`, `restored` et `left_text`. Les étapes s'enchaînent dans cet ordre :

1. Texte vide (`reason:"empty"`) ou texte UTF-8 de plus de 16 Mio (`reason:"too_large"`) : refus sans toucher au presse-papiers.
2. Si `target` est fourni, l'application est retrouvée par son `pid` ; si elle est terminée, absente ou ne devient pas au premier plan sous 500 ms après `activateWithOptions:NSApplicationActivateIgnoringOtherApps`, la réponse est `reason:"target_gone"` avec le presse-papiers intact.
3. Un presse-papiers contenant un type protégé ou une promesse de fichier (`org.nspasteboard.ConcealedType`, `TransientType`, `AutoGeneratedType`, un type dont l'identifiant contient `onepassword` ou `password`, `NSFilesPromisePboardType`, `com.apple.pasteboard.promised-file-url`, `com.apple.pasteboard.promised-file-content-type`) est refusé avec `reason:"clipboard_protected"`, sans écriture.
4. Tous les items et tous les types sont copiés (`dataForType:`), `NSPasteboardTypeString` comprise, dans une borne cumulée de 16 Mio (`reason:"clipboard_too_large"` au-delà, `reason:"snapshot_failed"` si une lecture rend nil). En cas de refus, le presse-papiers reste intact.
5. Le texte est écrit comme chaîne Unicode (`clearContents`, `setString:forType:NSPasteboardTypeString`) et `changeCount` est relevé. Si `setString:forType:` échoue, le snapshot est restauré et la réponse est `pasted:false, reason:"inject_failed", left_text:false` (`restored` vaut le résultat de la restauration).
6. Le helper attend la libération de Command, Control, Option et Shift (`CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState)`) au plus 400 ms : au-delà, `pasted:false, reason:"modifiers_held", restored:false, left_text:true`.
7. Sans autorisation Accessibilité (`AXIsProcessTrusted()`), la réponse est `pasted:false, reason:"accessibility", restored:false, left_text:true` et le texte reste dans le presse-papiers.
8. Les deux `CGEvent` (appui et relâchement de la touche V, code 9, drapeau Command) sont créés et vérifiés avant d'être postés dans `kCGSessionEventTap`. Chacun porte `kCGEventSourceUserData` égal à `PLUME_EVENT_MAGIC` (`0x504C4D45`) pour que le tap clavier de Plume ignore son propre événement. En cas d'échec de création, `pasted:false, reason:"inject_failed", restored:false, left_text:true`.
9. Après 180 ms, si `restore` vaut `true` (défaut) et que `changeCount` n'a pas bougé depuis l'écriture, le snapshot est réécrit (`NSPasteboardItem`, `setData:forType:`, `writeObjects:`) ; un échec donne `pasted:true, restored:false, left_text:false, reason:"restore_failed"`. Un `changeCount` différent donne `reason:"clipboard_changed"`, `left_text:false`. Avec `restore:false`, le texte reste dans le presse-papiers (`left_text:true`) et `reason` est vide.

Seul le succès vérifié rend `pasted:true` : `restored:true, left_text:false, reason:""` si la restauration a eu lieu, `restored:false, left_text:false` avec `clipboard_changed` ou `restore_failed` sinon. `clipboard.set_text` garde sa réponse `change_count` et rend `ok:false, error:"clipboard_failed"` si `setString:forType:` échoue.

Codes de cause des réponses de `paste.text` (macOS et Windows) :

| `reason` | `pasted` | `restored` | `left_text` | Effet sur le presse-papiers |
| --- | --- | --- | --- | --- |
| `empty` | `false` | `false` | `false` | Intact : texte vide. |
| `too_large` | `false` | `false` | `false` | Intact : texte UTF-8 de plus de 16 Mio. |
| `target_gone` | `false` | `false` | `false` | Intact : cible absente ou pas au premier plan sous 500 ms. |
| `clipboard_protected` | `false` | `false` | `false` | Intact : type ou format protégé, ou promesse non satisfaite. |
| `clipboard_too_large` | `false` | `false` | `false` | Intact : snapshot au-delà de 16 Mio. |
| `snapshot_failed` | `false` | `false` | `false` | Intact : lecture du snapshot impossible. |
| `modifiers_held` | `false` | `false` | `true` | Texte laissé pour un collage manuel après 400 ms de modificateur tenu. |
| `accessibility` | `false` | `false` | `true` | Texte laissé pour un collage manuel (macOS sans autorisation Accessibilité). |
| `inject_failed` | `false` | `false` | `true` | Texte laissé pour un collage manuel après échec de l'injection. |
| `clipboard_changed` | `true` | `false` | `false` | Non restauré : un autre programme a modifié le presse-papiers pendant le collage. |
| `restore_failed` | `true` | `false` | `false` | Restauration du snapshot impossible après un collage réussi. |

Quand `inject_failed` vient d'un échec d'écriture du texte après vidage (macOS `setString:forType:`, Windows `EmptyClipboard`/`SetClipboardData`), le snapshot est restauré si possible, `left_text` vaut `false` et `restored` rend le résultat de la restauration. Sous Windows, l'injection envoie quatre entrées `SendInput` (Ctrl bas, V bas, V haut, Ctrl haut) et vérifie que `SendInput` en envoie quatre.

### Raccourcis et Échap (`hotkey.*`, `escape.monitor`)

Un seul tap clavier `CGEventTap` (`kCGSessionEventTap`, `kCGHeadInsertEventTap`, `kCGEventTapOptionDefault`) tourne sur un fil dédié avec sa boucle `CFRunLoop`, dès le premier `hotkey.register` ou `escape.monitor`. Il écoute les appuis, relâchements et changements de modificateurs ; les événements `kCGEventTapDisabledByTimeout` et `kCGEventTapDisabledByUserInput`, reçus directement par le callback, réactivent le tap et rendent l'événement. Le callback ignore les événements portant `kCGEventSourceUserData` égal à `0x504C4D45` (collage automatique de Plume) ou dont le processus source est le helper lui-même. Les répétitions (`kCGKeyboardEventAutorepeat`) n'émettent pas de nouvel événement. Le tap s'arrête proprement (`CFRunLoopStop`, attente de fin du fil) quand plus aucun raccourci n'est enregistré et que `escape.monitor` est inactif, ainsi qu'à la fermeture de l'entrée standard.

- **Raccourcis** : à l'appui non répété, les modificateurs sont lus dans les drapeaux de l'événement (`CGEventGetFlags`) et masqués (Command, Shift, Option, Control), puis comparés exactement aux modificateurs de la liaison et à son code physique. Un modificateur en trop annule la correspondance et l'événement passe. Une correspondance émet `hotkey {"slot","phase":"pressed","repeat":false}` et consomme l'événement ; le relâchement de la touche principale émet `phase:"released"` et est consommé, même si les modificateurs ont changé entre-temps.
- **Codes de touches** : les codes `key_code` Blood sont les codes virtuels Carbon, identiques aux codes physiques `kCGKeyboardEventKeycode` pour les touches ANSI constantes (49 Espace, 15 R). La table accepte les codes Carbon courants (0 à 50, 51 supprimer, 53 Échap, pavé numérique, flèches, F1 à F20/Fonction, touches JIS et volume) et refuse les codes inconnus avec `hotkey_failed`. Les modificateurs sont masqués à `256 | 512 | 2048 | 4096` ; aucun modificateur donne `hotkey_failed`.
- **Échap** : quand `escape.monitor` est actif, seule la touche Échap nue (aucun modificateur dans les drapeaux de l'événement) est consommée : l'appui non répété émet `escape {"pressed":true,"repeat":false}`, le relâchement de cet appui consommé émet `{"pressed":false,"repeat":false}` seulement si `escape.monitor` est encore actif à ce moment ; s'il a été désactivé entre l'appui et le relâchement, le relâchement reste consommé mais aucun événement n'est émis. Les répétitions sont consommées sans événement. Option+Échap, Ctrl+Échap et les autres Échap modifiées passent toujours ; quand le moniteur est inactif, Échap passe et aucun événement n'est émis. Le callback du tap s'exécute dans un `@autoreleasepool` local pour ne pas accumuler les objets temporaires créés par les événements.
- **Enregistrement atomique** : `hotkey.register` valide le créneau, le code et les modificateurs, refuse une combinaison déjà prise par l'autre créneau (`hotkey_conflict`, message nommant la dictée ou les réunions), vérifie les raccourcis système activés de `AppleSymbolicHotKeys` (`com.apple.symbolichotkeys`, paramètres `{ASCII, keyCode, modificateurs NSEvent}` normalisés en masque Carbon) puis essaie `RegisterEventHotKey` avec un identifiant temporaire immédiatement libéré (`hotkey_taken` si échec ou correspondance). Seulement après ces contrôles, la liaison du créneau est remplacée sous verrou et la réponse rend `{slot, key_code, modifiers}` ; en cas d'échec, l'ancienne liaison reste intacte et continue d'émettre.
- **Identité** : au démarrage, Plume devient responsable de lui-même (`plume_become_responsible`), donc seul Plume apparaît dans Accessibilité, quel que soit le programme qui l'a lancé. `scripts/check-identity.sh` le vérifie. Un raccourci refusé faute d'accès est enregistré de nouveau dès que `permissions.status` rend `accessibility: true`.
- **Contrôle de l'écoute** : toutes les 5 s, un tap désactivé est réactivé, sinon recréé (essais espacés de 5 à 60 s), et une touche dont le relâchement s'est perdu est libérée. Le processus refuse l'App Nap. Méthode reprise de Hex (`anomalyco/hex`, `src/suppression/tap.rs`, licence MIT).
- **Accessibilité** : sans `plumeAccessGranted()` (`AXIsProcessTrusted()`, ou `CGPreflightPostEventAccess()` depuis macOS 27.3), aucun tap n'est créé ; `hotkey.register` répond `ok:false, error:"accessibility"` et `escape.monitor` avec `enabled:true` répond `ok:false, error:"accessibility"` avec `enabled:false`, `accessibility:false`, `global:false`. Désactiver `escape.monitor` reste possible sans autorisation.
- **Windows** : un seul hook `WH_KEYBOARD_LL` installé sur un fil dédié avec `GetMessageW` remplace `RegisterHotKey` pour la détection et s'arrête par `PostThreadMessageW(threadId, WM_QUIT, 0, 0)` puis `UnhookWindowsHookEx`. Le callback lit les modificateurs physiques par `GetAsyncKeyState`, traduit le scan code via `MapVirtualKeyW` (`MAPVK_VK_TO_VSC_EX`) vers les codes Carbon de la disposition active, ignore les événements injectés ou marqués `0x504C4D45`, ignore les répétitions et n'interprète jamais AltGr (Alt droit avec Ctrl synthétique) comme Ctrl+Alt. Échap nue n'est consommée que si `escape.monitor` est actif ou si un appui consommé se relâche ; le relâchement d'un appui consommé est reconnu même si un modificateur a été enfoncé entre-temps, et reste consommé sans émettre d'événement si le moniteur a été désactivé. Le verrou protège les liaisons et l'état des appuis entre le callback et les requêtes. `escape.monitor` répond `accessibility:true` et `global` vaut `enabled && hook actif`.

### Pastille (`pill.*`)

`NSPanel` non activant, sans cadre, au niveau `NSStatusWindowLevel`, visible sur tous les espaces et en plein écran, `ignoresMouseEvents`, qui ne devient jamais key ni main (`canBecomeKeyWindow` et `canBecomeMainWindow` rendent `NO`). Elle est placée en bas au centre de l'écran principal, à 80 pt du bas. C'est une capsule de 40 pt de haut, de largeur adaptée au contenu (marge intérieure 16, écart 10), aux couleurs fixes `#151515` (fond), `#2f2f2f` (contour) et `#ececec` (contenu) dans les deux thèmes, avec Figtree Medium 13 pt et des chiffres de largeur égale. Elle n'active jamais Plume.

Le champ facultatif `state` de `pill.update` choisit le contenu :

| `state` | Icône | Texte |
| --- | --- | --- |
| `listening` | cinq barres animées par `level`, 3 de large, 6 à 18 de haut | durée `M:SS` (`0:07`) |
| `working` | trois points | `text`, ou « Transcription » si vide |
| `done` | coche | `text`, ou « Texte collé » si vide |
| `copied` | copie | `text`, ou « Texte copié » si vide |
| `message` | aucune | `text` |
| absent | cinq barres | durée `M:SS` puis `text` |

macOS charge `Figtree-Medium.ttf` depuis les ressources de l'application (`Contents/Resources/fonts`, ou `design/plume-fonts/` en développement) avec `CTFontManagerRegisterFontsForURL` et la portée du processus (`kCTFontManagerScopeProcess`). Windows charge la police avec `AddFontResourceExW` et `FR_PRIVATE` depuis `resources\fonts\Figtree-Medium.ttf` (ou `design\plume-fonts\` en développement), active le mode DPI « par écran, version 2 » au démarrage du helper, dessine la capsule à quatre fois la taille dans une image 32 bits avec transparence puis la réduit et l'affiche avec `UpdateLayeredWindow`, sans `SetLayeredWindowAttributes` ni région arrondie en escalier. Les dimensions sont multipliées par `DPI / 96`.

## Événements

| Événement | Champs | Quand |
| --- | --- | --- |
| `record_levels` | `session_id`, `elapsed_ms`, `mic_level`, `system_level` | toutes les ~100 ms par session active |
| `record_warning` | `session_id`, `kind` (`mic_fallback`, `mic_unavailable`, `system_unavailable`, `audio_overflow`, `io_error`), `message` | micro choisi indisponible, micro refusé, son du système indisponible, dépassement de l'anneau ou échec d'écriture audio ou de manifeste (une fois par type et par session) |
| `record_interrupted` | `session_id`, `reason` (`sleep` ou `exit`), `elapsed_ms`, `mic_bytes`, `system_bytes` | veille système ou fermeture de stdin pendant une session active |
| `mic_processes` | `apps`: `[{bundle_id, name, pid}]`, `open`: `[{name, pid}]` | au démarrage de `detect.start` puis à chaque tick de 500 ms tant que la détection est active, même liste inchangée (processus actifs sur l'entrée audio, hors helper et arbre de Plume). `open` liste les programmes ouverts, au micro ou non (macOS : exécutable principal de chaque paquet `.app` ; Windows : exécutable, sans les enfants du même nom), et reste vide si la lecture échoue |
| `hotkey` | `slot`, `phase` (`pressed` ou `released`), `repeat` (`false`) | appui ou relâchement du raccourci enregistré, consommé par le tap ou le hook |
| `escape` | `pressed` (`true` ou `false`), `repeat` (`false`) | appui ou relâchement d'Échap nue pendant que `escape.monitor` est actif, consommé par le tap ou le hook |

## Autorisations TCC

| Fonction | Autorisation | Comportement sans autorisation |
| --- | --- | --- |
| Micro (`permissions.*`, `record.start`, `detect`) | Microphone | `permissions.request` déclenche la demande ; `record.start` émet `mic_unavailable` et enregistre le son du système seulement |
| Son du système (`permissions.*`, `record.start`) | Enregistrement de l'audio du système (`kTCCServiceAudioCapture`, section « Enregistrement de l'audio du système uniquement ») | `permissions.request` déclenche la demande ; `record.start` laisse le micro actif et affiche « Le son du système reste muet » |
| Collage (`paste.text`), raccourcis (`hotkey.register`) et Échap (`escape.monitor`) | Accessibilité | `paste.text` laisse le texte dans le presse-papiers (`reason: "accessibility"`, `left_text: true`) ; `hotkey.register` répond `error: "accessibility"` ; `escape.monitor` activé répond `error: "accessibility"` avec `enabled: false`, `accessibility: false`, `global: false` ; aucun tap n'est créé |

Le service `kTCCServiceAudioCapture` n'a pas d'API publique de statut ni de demande : le helper charge dynamiquement le SPI `TCCAccessPreflight` et `TCCAccessRequest` du framework privé `TCC.framework`, comme AudioCap. Si ces symboles manquent, il retombe sur `CGPreflightScreenCaptureAccess` et `CGRequestScreenCaptureAccess`. Une fois refusé, macOS ne redemande jamais : l'application ouvre alors le panneau « Enregistrement de l'écran et de l'audio système » des Réglages Système. `permissions.request` pour le micro et le son du système attend le choix de l'utilisateur pour la première demande. `record.start` ne déclenche jamais de demande interactive : il vérifie l'état et répond immédiatement.

## Limites connues

- Le son du système repose sur les process taps de Core Audio (macOS 14.2 et plus) et exige l'autorisation « Enregistrement de l'audio du système » (`kTCCServiceAudioCapture`) pour Plume, distincte de l'enregistrement de l'écran, que le système affiche sous « Enregistrement de l'écran et de l'audio système » puis « Enregistrement de l'audio du système uniquement ». Sans elle, le tap peut être créé mais rester muet, ou échouer avec `system_unavailable`.
- Le titre des processus détectés vient de `URLForApplicationWithBundleIdentifier` ; un processus sans application installée garde son identifiant de bundle ou `pid N`.
- La détection d'un raccourci système combine la lecture de `AppleSymbolicHotKeys` et un essai temporaire de `RegisterEventHotKey` ; si le système accepte cet essai et que la combinaison n'est pas active dans `AppleSymbolicHotKeys` (par exemple Spotlight désactivé), le raccourci est accepté.
- Un certificat auto-signé n'est toléré que sur la boucle locale ; un certificat invalide sur un autre hôte échoue avec `error: "network"`.
- Le moteur audio garde en archive les 16 dernières sessions arrêtées, interrompues ou échouées pour les rappels idempotents de `record.stop` ; au-delà, la plus ancienne est oubliée et un rappel rend la réponse de session inconnue (champs à zéro, `session_id` demandé et `already_stopped:true`).
- Chaque source micro et le tap système acceptent au plus 8 sessions abonnées à la fois (`kPlumeMaxSubscribers`) ; une session supplémentaire reçoit `record_warning` `mic_unavailable` ou `system_unavailable` et sa piste reste un silence aligné.

## Orchestration Blood du lot C

Le helper expose les primitives ; Blood orchestre les sessions et la reprise. Les contrats détaillés sont dans `docs/contracts.md`, et le module natif du processus principal dans `docs/app-native.md`.

- **Sessions concurrentes** : chaque dictée ouvre une session `d<id>` et chaque réunion une session `m<id>`, envoyées dans `record.start` avec `session_id`, `mic_enabled`, `system_enabled` et `mic_uid` ; les deux peuvent tourner en même temps. `record.stop` cible la session à arrêter ; `shutdown_runtime` arrête chaque session active avant de fermer le helper. `prevent_sleep` n'est demandé que tant qu'une session est active.
- **Routage** : `record_levels`, `record_warning` et `record_interrupted` sont routés par `session_id` vers la dictée ou la réunion ; un identifiant inconnu ou périmé est ignoré. Une interruption `sleep` clôt la réunion en `recorded` avec `halted` « Enregistrement interrompu par la mise en veille. » et pose `recovery_id` s'il est vide, sans ajouter d'essai ; une interruption de dictée la passe en attente avec un essai `dict_send`.
- **Reprise** : au lancement, une réunion restée `recording` avec au moins 128 octets d'audio est clôturée en `recorded`, `halted` « Enregistrement interrompu. », et proposée par la modale « Reprendre une réunion interrompue » (`recovery_id`). « Traiter » (`recovery:process`) efface `halted` et ajoute un essai `meeting_resume` ; « Ignorer » (`recovery:ignore`) pose `halted: "Reprise ignorée"` sans essai. Le détail d'une réunion arrêtée non transcrite offre « Reprendre la transcription » (`meeting:resume:<id>`).
- **Micro seul** : le réglage `meeting_mic_only` (clé SQLite `meeting_mic_only`, défaut `false`, Réglages › Réunions « Micro seulement », description « N'enregistre que le micro, sans le son du système. ») envoie `system_enabled:false` et crée la réunion avec `has_system:false` ; `system.pcm` reste vide et aucun avertissement système n'est émis. Le changer pendant un enregistrement ne modifie pas la session en cours.
- **Essais persistants** : la table `retries` est créée par `CREATE TABLE IF NOT EXISTS`, rechargée au démarrage et mise à jour à chaque ajout, retrait ou report d'échéance ; un essai dû non consommé est replanifié à `now + 5000` au lieu d'être perdu.
- **Parties bornées** : `max_mb` borne la durée de chaque partie (`effective_chunk_limits`, `max_samples_for_bytes`, `fits_payload`), une partie trop lourde est recoupée une fois dans un silence, sinon la réunion s'arrête avec `halted: "Partie audio trop volumineuse pour la limite de N Mo."` ; la table `meeting_part_ranges` mémorise les bornes pour que la détection « Moi » ne lise que la tranche de la partie.
- **Import** : l'URL audio est validée avant toute création de réunion ou extraction, l'import est refusé pendant une capture en cours (enregistrement ou dictée), pas pendant la transcription, et un échec supprime le dossier audio créé sans laisser de fichier partiel ; une URL devenue invalide pendant l'extraction conserve l'audio et arrête la réunion sans essai.
- **Vérifications** : les tests Blood couvrent ces règles (`./scripts/verify.sh --fast`), et les sondes natives macOS ci-dessous couvrent les sessions concurrentes, les événements routés, l'idempotence, l'interruption par fermeture de stdin, les trous et les échecs d'écriture simulés. Restent à confirmer par un geste dans Plume.app : dicter pendant une réunion, quitter pendant un enregistrement puis relancer pour voir la modale de reprise, activer « Micro seulement » et vérifier `system.pcm` vide. Sur macOS, restent à confirmer avec autorisations TCC accordées la capture réelle (ton 440 Hz, choix du micro par UID, `mic_fallback`, niveaux non nuls), le débranchement matériel d'un micro ou d'une sortie et la veille réelle. Sous Windows, la compilation réelle et les sondes restent à faire sur une machine Windows.

## Tester le son du système avec un son connu

1. Générer un son de 440 Hz et le jouer avec `afplay` pendant un enregistrement piloté par un petit script Python, puis vérifier le manifeste et l'égalité des pistes :

```sh
python3 - <<'EOF'
import subprocess, json, time, wave, struct, math, os
with wave.open('/tmp/plume-ton.wav', 'wb') as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(44100)
    w.writeframes(b''.join(struct.pack('<h', int(9000 * math.sin(2 * math.pi * 440 * i / 44100))) for i in range(88200)))
os.makedirs('/tmp/plume-session', exist_ok=True)
p = subprocess.Popen(['./build/plume-native'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
def call(obj):
    p.stdin.write(json.dumps(obj) + '\n'); p.stdin.flush()
    while True:
        r = json.loads(p.stdout.readline())
        if r.get('id') == obj['id']:
            print(r); return r
call({'id': 1, 'cmd': 'record.start', 'session_id': 'm1', 'session_dir': '/tmp/plume-session', 'mic_enabled': True, 'system_enabled': True, 'mic_uid': ''})
time.sleep(0.4)
af = subprocess.Popen(['afplay', '/tmp/plume-ton.wav'])
time.sleep(2.3); af.wait()
call({'id': 2, 'cmd': 'record.stop', 'session_id': 'm1'})
p.stdin.close(); p.wait()
m = json.load(open('/tmp/plume-session/session.json'))
print('manifeste', m['state'], m['duration_ms'], m['tracks'])
print('longueurs', os.path.getsize('/tmp/plume-session/mic.pcm'), os.path.getsize('/tmp/plume-session/system.pcm'))
EOF
```

2. Relire `system.pcm` (PCM s16le mono 16 kHz, 32000 octets par seconde) et vérifier le niveau :

```sh
python3 - <<'EOF'
import struct, math
data = open('/tmp/plume-session/system.pcm', 'rb').read()
n = len(data) // 2
s = struct.unpack('<%dh' % n, data[:n * 2])
rms = math.sqrt(sum((v / 32768.0) ** 2 for v in s) / max(1, n))
print('durée ms', len(data) / 32, 'rms', round(rms, 4), 'pic', max(abs(v) for v in s))
EOF
```

Le son de 440 Hz à l'amplitude 9000 donne un RMS d'environ 0,14 à 0,19 et un pic proche de 9000. Les événements `record_levels` portent `session_id: "m1"` et montrent aussi `system_level` non nul pendant la lecture. Pour vérifier le changement de périphérique, brancher ou retirer un casque pendant l'enregistrement : les fichiers restent ouverts, le tap système est reconstruit et un éventuel trou est noté dans `gaps`.

### Sonde Python des sessions concurrentes

Le script suivant lance deux sessions (`m1` réunion, `d1` dictée), vérifie le doublon actif, attend les événements `record_levels` distincts, arrête une seule session, rappelle `record.stop` pour vérifier l'idempotence, puis ferme stdin en pleine session pour vérifier `state:"interrupted"`, `reason:"exit"` et l'égalité des longueurs :

```sh
python3 - <<'EOF'
import json, os, subprocess, threading, time, shutil
base = '/tmp/plume-c8'
shutil.rmtree(base, ignore_errors=True); os.makedirs(base)
p = subprocess.Popen(['./build/plume-native'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
events, responses, cv = [], {}, threading.Condition()
def reader():
    for line in p.stdout:
        obj = json.loads(line)
        with cv:
            if 'event' in obj:
                events.append(obj)
            else:
                responses[obj['id']] = obj
            cv.notify_all()
threading.Thread(target=reader, daemon=True).start()
nid = 1
def call(obj, timeout=5):
    global nid
    obj = dict(obj, id=nid); rid = nid; nid += 1
    p.stdin.write(json.dumps(obj) + '\n'); p.stdin.flush()
    end = time.time() + timeout
    with cv:
        while rid not in responses and time.time() < end: cv.wait(0.1)
        r = responses.get(rid); print(r); return r
start = lambda sid, mic, sys: call({'cmd': 'record.start', 'session_id': sid, 'session_dir': f'{base}/{sid}', 'mic_enabled': mic, 'system_enabled': sys, 'mic_uid': ''})
assert start('m1', False, True)['ok']
assert start('d1', True, False)['ok']
assert start('m1', False, True)['error'] == 'session_exists'
time.sleep(1.2)
call({'cmd': 'record.stop', 'session_id': 'm1'})
call({'cmd': 'record.stop', 'session_id': 'm1'})  # already_stopped:true
assert start('e1', True, True)['ok']
time.sleep(0.6)
p.stdin.close(); p.wait(timeout=5)
assert any(e.get('event') == 'record_warning' and e.get('session_id') for e in events)
levels = sorted({e['session_id'] for e in events if e.get('event') == 'record_levels'})
print('sessions avec niveaux', levels)
for sid in ('m1', 'd1', 'e1'):
    m = json.load(open(f'{base}/{sid}/session.json'))
    a = os.path.getsize(f'{base}/{sid}/mic.pcm'); b = os.path.getsize(f'{base}/{sid}/system.pcm')
    print(sid, m['state'], m['reason'], m['duration_ms'], a, b, m['gaps'], m['warnings'])
assert json.load(open(f'{base}/e1/session.json'))['state'] == 'interrupted'
EOF
```

Sans autorisation TCC accordée au binaire lancé depuis le terminal, les sessions émettent `mic_unavailable` ou `system_unavailable` par `session_id` et les pistes concernées restent du silence aligné (longueurs égales à l'arrêt) ; avec les autorisations accordées à Plume.app, le ton de 440 Hz se retrouve dans `system.pcm` et `mic.pcm` contient le micro.

## Tests manuels effectués

Les tests ont été lancés sur macOS 26.7.3 (arm64) avec un serveur HTTP/HTTPS local en Python dans `/tmp` : `ping`, lignes partielles et très longues (texte UTF-8 de 200 000 caractères), `permissions.status`, `clipboard.set_text`/`get_text`, `keychain.set`/`get`/`delete` avec une valeur factice, `http.request` (GET, POST base64, multipart avec fichier de 300 Ko, corps binaire non UTF-8, erreur de connexion, délai dépassé, HTTPS auto-signé sur `localhost`), `audio.inputs`, `import_audio` (WAV et M4A, fichier illisible refusé sans sortie résiduelle), `sound.play`, `prevent_sleep`, `pill.show`/`update`/`hide` (capture d'écran vérifiée), `hotkey.register`/`unregister` avec événements `pressed` et `released`, `escape.monitor` avec événement `escape`, `detect.start`/`stop`. Les sondes de l'ancien enregistreur unique (ton de 440 Hz dans `system.pcm`, `record.start` en double avec `already_recording`) sont remplacées par les sondes du moteur multi-sessions ci-dessous. Aucun secret n'est apparu sur stdout ou stderr.

Sondes de la détection audio (macOS 26.7.3 arm64, helper lancé depuis le terminal) : `listMicProcesses` lit les propriétés `kAudioProcessPropertyIsRunningInput` et exclut le PID du helper ainsi que ses ancêtres jusqu'à 8 générations (`sysctl` `KERN_PROC_PID`, `kp_eproc.e_ppid`). Une extraction compilée de cette remontée a rendu la chaîne exacte du pid courant jusqu'à `launchd` (`pid ppid` conformes à `ps`). Pendant une lecture audio de sortie (`afplay`) sans micro actif, `detect.start` a émis `mic_processes` avec `apps: []` aux instants 0,18 s, 0,73 s, 1,23 s, 1,80 s, 2,23 s, puis `detect.stop` a rendu `ok:true` sans aucune émission pendant les 0,8 s suivantes. Aucun processus capturant réellement le micro n'était lancé (autorisation micro du terminal `not_determined`) : la liste non vide avec un tel processus et son exclusion quand il est parent du helper restent à vérifier avec l'autorisation accordée.

Sondes du moteur audio multi-sessions (macOS 26.7.3 arm64, helper lancé depuis le terminal sans autorisation micro ni « Enregistrement de l'audio du système ») : trois sessions concurrentes `m1` (système seul), `d1` (micro seul) et `m2` (micro et système) démarrent (`ok:true, session_id`), le doublon actif `m1` rend `session_exists`, les événements `record_levels` portent des `session_id` distincts (`m1`, `d1`, `m2`) et les avertissements `mic_unavailable` et `system_unavailable` sont routés par `session_id`, une seule fois par session ; `record.stop` ciblé sur `m1` rend `elapsed_ms:1257, duration_ms:1257, mic_bytes:0, system_bytes:40224` (piste désactivée vide), sur `d1` rend `mic_bytes:40288, system_bytes:0`, et sur `m2` rend `mic_bytes:52864, system_bytes:52864` pour `elapsed_ms:1652`, soit exactement `1652 * 16` échantillons par piste ; le rappel de `record.stop` sur `m2` rend les mêmes valeurs avec `already_stopped:true` et un identifiant inconnu rend zéro avec le `session_id` demandé et `already_stopped:true`. Les manifestes `session.json` sont du JSON valide avec `state:"stopped"`, les champs `tracks`, `gaps`, `warnings` et les longueurs de fichiers égales pour les pistes actives. Une session `e1` interrompue par la fermeture de stdin émet `record_interrupted {session_id:"e1", reason:"exit", elapsed_ms:643, mic_bytes:20576, system_bytes:20576}`, le processus quitte avec le code 0, le manifeste porte `state:"interrupted"`, `reason:"exit"` et les deux fichiers font 20576 octets. Un `record.start` sans `session_id` génère un identifiant `s<UUID>` rendu dans la réponse ; `record.stop` sans `session_id` arrête toutes les sessions actives. Une session de 2,6 s avec sources indisponibles produit des fichiers creux (`st_blocks` nul, taille 84320 octets) et deux entrées `gaps` `{track:"mic"|"system", start_sample:0, end_sample:42160}` avec longueurs égales. Restent non rejouées pendant cette session : la capture audio réelle avec autorisations TCC accordées (ton 440 Hz, niveaux non nuls, choix du micro par UID et `mic_fallback`), le débranchement matériel d'un micro ou d'une sortie, et l'interruption par une veille réelle (`pmset sleepnow` ou menu Pomme), car elles exigent une autorisation TCC, du matériel ou une suspension de la machine ; le code correspondant est en place et à confirmer par un geste dans Plume.app.

Sondes du collage et de la cible (helper macOS) : `clipboard.set_text` avec une chaîne factice rend `ok:true` et `change_count`, et `clipboard.get_text` relit la chaîne ; `target.capture` rend `{platform:"mac", pid, bundle_id, name}` ; `paste.text` vide rend `empty`, un texte de 16 Mio + 1 octet rend `too_large`, un texte de 16 Mio pile n'est pas rejeté pour la taille, une cible absente ou malformée rend `target_gone` immédiatement et une application existante qui ne devient pas au premier plan rend `target_gone` après environ 0,5 s, chaque fois sans modifier le presse-papiers ; un presse-papiers `org.nspasteboard.ConcealedType`, un type `com.example.onepassword` ou un type promesse `com.apple.pasteboard.promised-file-url` est refusé avec `clipboard_protected`, contenu et `changeCount` intacts ; un presse-papiers de 17 Mio est refusé avec `clipboard_too_large`, contenu et `changeCount` intacts ; sans autorisation Accessibilité (helper lancé hors de l'arbre TCC du terminal par `launchctl submit`), `paste.text` rend `pasted:false, reason:"accessibility", restored:false, left_text:true` et laisse le texte dans le presse-papiers ; un `ping` envoyé pendant un collage en attente répond immédiatement et deux collages en attente s'exécutent l'un après l'autre (environ 0,5 s puis 1,1 s).

Sondes des raccourcis et d'Échap (helper macOS) : depuis le terminal avec autorisation Accessibilité, `hotkey.register` refuse un créneau inconnu (`bad_request`), un code 127 (`hotkey_failed`), zéro modificateur (`hotkey_failed`) et masque les bits superflus (`modifiers:6145` rend `6144`) ; enregistrer `meeting` sur la combinaison de `dictation` rend `hotkey_conflict` avec « Ce raccourci est déjà utilisé pour la dictée. » sans perdre l'ancienne liaison ; `hotkey.unregister` répété rend `ok:true` ; `escape.monitor` activé deux fois est idempotent et rend `enabled:true, accessibility:true, global:true`, puis `enabled:false, accessibility:true, global:false` à la désactivation. Les raccourcis système actifs de `AppleSymbolicHotKeys` (Cmd+Option+Espace `49/2304`, Ctrl+F1 `122/4096`, Ctrl+F5 `96/4096`) rendent `hotkey_taken` avec « Ce raccourci est déjà utilisé par le système. » ; Command+Espace (`49/256`) a été accepté sur cette machine car l'entrée Spotlight 64 est désactivée dans `AppleSymbolicHotKeys` (seuls les raccourcis marqués `enabled` sont refusés, et `RegisterEventHotKey` temporaire a réussi). Une sonde synthétique par événements `CGEvent` a émis `hotkey` `pressed` puis `released` (`repeat:false`) pour `dictation` (F13, `105`, Ctrl+Option) et `meeting` (F14, `107`, Ctrl+Option), supprimé la répétition d'un raccourci maintenu, émis `released` après relâchement avec des drapeaux de modificateurs à zéro, ignoré un appui avec un modificateur en trop (Maj en plus) et un événement portant le marqueur `0x504C4D45`, puis vérifié qu'après remplacement de `dictation` par Cmd+R (`15/256`) l'ancien F13 n'émet plus et que le nouveau émet `pressed`/`released`. Avec `escape.monitor`, la sonde a émis `escape` `pressed:true` puis `pressed:false` (`repeat:false`) pour Échap nue, supprimé la répétition d'Échap, laissé passer Option+Échap sans événement et laissé Échap passer sans événement moniteur inactif ; elle a aussi vérifié qu'un appui d'Échap consommé suivi d'une désactivation de `escape.monitor` avant le relâchement, avec un raccourci enregistré qui maintient le tap actif, n'émet aucun événement au relâchement, puis que la réactivation fonctionne à nouveau normalement. La non-réception d'Échap dans TextEdit reste à confirmer par un geste réel dans une application au premier plan, car la sonde synthétique ne vérifie que les événements et la consommation dans le tap. Sans autorisation Accessibilité (helper lancé hors de l'arbre TCC du terminal par `launchctl submit`), `permissions.status` rend `accessibility:false`, `hotkey.register` valide rend `ok:false, error:"accessibility"`, `escape.monitor` activé rend `ok:false, error:"accessibility"` avec `enabled:false, accessibility:false, global:false`, et sa désactivation rend `ok:true, enabled:false, accessibility:false, global:false`.

Restent à confirmer par un geste utilisateur dans Plume.app : l'enregistrement micro avec autorisation accordée (le choix du micro par UID et le repli `mic_fallback`), le collage réel Cmd+V dans une application active avec restauration d'une image, les causes `modifiers_held`, `clipboard_changed` et `restore_failed` (sondes non rejouées pendant la session verrouillée), et le son du système après avoir accordé l'autorisation « Enregistrement de l'audio du système » à Plume.

Vérifications manuelles du lot B, à faire au clavier réel dans Plume.app : changer le raccourci de réunion et vérifier que celui de dictée reste actif ; essayer un raccourci pris par le système (`Command+Espace` ou `Ctrl+Espace` selon la configuration) et vérifier le refus sans perte de l'ancien raccourci ; pendant une dictée, appuyer sur Échap nu et vérifier que l'application au premier plan ne le reçoit pas, puis appuyer sur Option+Échap et vérifier qu'elle le reçoit ; maintenir un raccourci enfoncé et vérifier l'absence de répétitions. Sous Windows, les sondes manuelles du hook clavier et d'Échap listées ci-dessus restent à exécuter sur une machine Windows.

Sondes manuelles Windows (helper `plume-native.exe`, non exécutées sur macOS) : lancer Notepad au premier plan, appeler `target.capture` et vérifier `{platform:"win", pid, bundle_id:"notepad.exe", name, hwnd}` puis `paste.text` avec cette cible et vérifier le texte collé et la restauration du presse-papiers ; répéter sur une disposition AZERTY pour vérifier que `VkKeyScanW(L'v')` envoie bien la touche V de la disposition active ; copier une image, appeler `paste.text` et vérifier que l'image d'origine est restaurée après le collage (`restored:true, left_text:false`) ; copier depuis un gestionnaire de mots de passe ou poser un format protégé (`Clipboard Viewer Ignore`, `ExcludeClipboardContentFromMonitorProcessing`, `Content Is Transient`, ou `CanUploadToCloudClipboard`/`CanIncludeInClipboardHistory` à 0) et vérifier `pasted:false, reason:"clipboard_protected"` avec presse-papiers intact ; enfiler plusieurs `paste.text` successifs avec des cibles distinctes et vérifier qu'ils s'exécutent dans l'ordre d'arrivée pendant que `ping` et les autres commandes répondent, puis saturer la file au-delà de 32 collages en attente pour obtenir `ok:false, error:"busy"`. Sondes des raccourcis et d'Échap : enregistrer une combinaison déjà prise par Windows ou une autre application (par exemple Win+E ou Ctrl+Alt+Suppr si elle est réservable) doit rendre `hotkey_taken` sans perdre l'ancienne liaison ; enregistrer la combinaison de `dictation` sur `meeting` rend `hotkey_conflict` sans perdre l'ancienne liaison ; avec `escape.monitor` actif, Échap nue au premier plan dans Notepad doit émettre `escape` `pressed:true` puis `pressed:false` (`repeat:false`) et ne pas atteindre Notepad, tandis qu'Alt+Échap passe et qu'Échap hors moniteur passe sans événement ; sur AZERTY, AltGr suivi d'une lettre ne doit jamais déclencher un raccourci Ctrl+Alt enregistré ni émettre d'événement `hotkey` ; maintenir un raccourci enfoncé ne doit émettre qu'un `pressed` puis un `released`, sans répétition malgré les répétitions clavier, et un collage automatique de Plume ne doit déclencher aucun raccourci.

La compilation Windows réelle (`./scripts/build-native-win.ps1`, clang avec le SDK Windows et l'environnement MSVC, bibliothèques dont `powrprof`) n'a pas été exécutée sur la machine macOS de la clôture ; seuls une vérification syntaxique avec des en-têtes factices et un contrôle des symboles ont été faits. Elle reste à lancer sur une machine Windows, avec les sondes suivantes.

Sondes manuelles Windows du moteur audio (helper `plume-native.exe`, non exécutées sur macOS) :

- **Sessions concurrentes** : démarrer deux sessions `m1` (micro et système) et `d1` (micro seul) avec des dossiers distincts, vérifier `ok:true`, le doublon actif `session_exists`, les `record_levels` portant des `session_id` distincts, puis arrêter `m1` seul et vérifier que `d1` continue ; rappeler `record.stop` sur `m1` doit rendre `already_stopped:true`, et `record.stop` sans identifiant doit arrêter toutes les sessions actives et décrire la dernière dans l'ordre `started_at` puis `session_id`. Vérifier les manifestes, les longueurs égales `duration_ms * 16 * 2` octets par piste active et l'archive de 16 sessions.
- **Trou et alignement** : lancer une session système seule, couper le son ou mettre le point de rendu en pause plus de 2 secondes, vérifier que `session.json` contient une entrée `gaps` et que `system.pcm` reste aligné sur `duration_ms` ; avec des sources indisponibles, vérifier un fichier creux (`SetFilePointerEx`) et les entrées `gaps` correspondantes.
- **Veille** : démarrer une session puis provoquer une suspension réelle ou envoyer `PBT_APMSUSPEND` par une sonde de test ; vérifier l'événement `record_interrupted` avec `reason:"sleep"`, `state:"interrupted"` et `reason:"sleep"` dans le manifeste, puis la reprise d'une nouvelle session après réveil.
- **Fermeture de stdin** : fermer l'entrée standard pendant une session active ; vérifier `record_interrupted` avec `reason:"exit"`, `state:"interrupted"`, `reason:"exit"` dans le manifeste, les longueurs complétées et la sortie du processus avec le code 0.
- **Micro débranché** : choisir un micro USB par `mic_uid`, démarrer une session, débrancher le micro ; vérifier l'absence de crash, la poursuite de la piste micro avec le micro par défaut, l'émission unique de `record_warning` `mic_fallback` avec le `session_id` et l'incrément de `device_changes` dans le manifeste. Rebrancher le micro ne doit pas couper la session en cours.
- **Détection limitée au micro** : `detect.start` sur une lecture vidéo ou musicale sans micro doit émettre `mic_processes` vide (aucun point `eRender` écouté), à chaque tick de 500 ms même liste inchangée ; avec Teams puis Zoom en appel, vérifier deux entrées `bundle_id` `teams.exe`/`zoom.exe` (ou `ms-teams.exe`) en minuscules sans doublon de PID ; pendant une réunion ou une dictée de Plume, vérifier que `Plume.exe` et le helper, ainsi que leurs ancêtres jusqu'à 8 générations, n'apparaissent jamais ; `detect.stop` doit arrêter les émissions. La session système (`IsSystemSoundsSession`) ne doit pas apparaître. La compilation C17 réelle (`./scripts/build-native-win.ps1`) et ces sondes restent à exécuter sur une machine Windows.
- **Notification de réunion Windows** (`Plume.exe`, processus principal, non exécutée sur macOS) : déclencher une détection de réunion et vérifier la popup sombre en bas à droite de la zone de travail, à l'échelle DPI, sans vol de focus (l'application au premier plan reste active) et avec titre, corps et boutons « Enregistrer », « Ignorer » et « Ne plus proposer » lisibles ; cliquer chaque bouton et vérifier l'action `notif:<ident>:record|ignore|never` puis la fermeture de la popup ; cliquer sur le titre ou le corps et vérifier `notif:<ident>:click` ; laisser une popup ouverte 10 secondes et vérifier sa fermeture sans action ; appeler deux fois `notify_meeting` avec le même identifiant et vérifier que l'ancienne fenêtre est remplacée, puis avec deux identifiants et vérifier l'empilement et la destruction par `notifications_clear` ; vérifier que `notify` garde l'info-bulle et qu'un échec de création du toast retombe sur l'info-bulle. La compilation Windows réelle de `pkg/app/win/app_native_win.c` (`./scripts/verify-windows.ps1`) n'a pas été lancée sur macOS ; seuls une analyse syntaxique C17 avec des en-têtes factices et un contrôle des symboles et de la table des fenêtres ont été faits. La compilation réelle et ces sondes restent à exécuter sur une machine Windows.
