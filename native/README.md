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

Le script compile tous les fichiers de `native/win/*.c` avec `clang --target=x86_64-pc-windows-msvc`, en sous-système graphique (pas de fenêtre de console), et produit `build\plume-native.exe`. Il est copié à côté de `Plume.exe` dans le paquet portable. Les bibliothèques liées sont `user32`, `gdi32`, `shell32`, `ole32`, `oleaut32`, `uuid`, `advapi32`, `winhttp`, `winmm`, `mmdevapi`, `mfplat`, `mfreadwrite`, `mfuuid`, `propsys` et `shlwapi`.

## Spécificités Windows

Le protocole, les commandes, les réponses et les événements sont les mêmes que sous macOS. Les modules C sont organisés ainsi :

| Fichier | Rôle |
| --- | --- |
| `native/win/common.c` | tampons, conversions UTF-8/UTF-16, JSON minimal, base64, sortie JSON lines verrouillée |
| `native/win/http_win.c` | `http.request` par WinHTTP, corps mémoire base64 ou multipart dans un fichier temporaire, certificat auto-signé toléré seulement sur la boucle locale |
| `native/win/keychain_win.c` | `keychain.*` dans le Gestionnaire d'informations d'identification Windows (`CredWriteW`, `CredReadW`, `CredDeleteW`) |
| `native/win/audio_win.c` | WASAPI micro et boucle locale, rééchantillonnage PCM 16 kHz mono s16le, niveaux RMS, détection des applications audio par sessions WASAPI |
| `native/win/paste_win.c` | `target.capture`, `paste.text` serialisé, presse-papiers (`clipboard.set_text`/`get_text`), protection, snapshot borné à 16 Mio, collage par `SendInput` et restauration conditionnée au compteur |
| `native/win/ui_win.c` | autorisations, `open_settings` par URI `ms-settings:`, `prevent_sleep`, sons, pastille GDI sans activation |
| `native/win/hotkey_win.c` | `hotkey.register`/`unregister` et `escape.monitor` : hook clavier bas niveau unique `WH_KEYBOARD_LL` sur un fil dédié, filtrage AltGr, injections et répétitions, enregistrement atomique et Échap nue |
| `native/win/import_win.c` | `import_audio` par Media Foundation vers PCM s16le mono 16 kHz |
| `native/win/main.c` | lecture des lignes stdin, répartition des commandes, traitements asynchrones (HTTP, import, collage) |

Différences de comportement sous Windows :

- `permissions.status` et `permissions.request` répondent toujours `microphone: "authorized"`, `accessibility: true` et `system_audio: "authorized"` : Windows ne fournit pas d'API d'état équivalente pour le micro ou la capture système ; l'autorisation micro est demandée par le système au premier accès au périphérique.
- `open_settings` ouvre `ms-settings:privacy-microphone`, `ms-settings:sound`, `ms-settings:easeofaccess` ou `ms-settings:notifications`.
- Les masques de modificateurs et les codes de touches restent ceux de Carbon côté Blood (`key_code` 49 pour Espace, 15 pour R, `modifiers` 4096 Ctrl, 2048 Alt, 256 Windows, 512 Maj) ; le helper les traduit en touches virtuelles Windows. Un seul hook clavier bas niveau `WH_KEYBOARD_LL` tourne sur un fil dédié dès le premier raccourci ou `escape.monitor` actif et s'arrête quand plus rien n'est demandé, y compris à la fermeture de l'entrée standard. Il émet `hotkey` (`pressed` puis `released` avec `repeat:false`) et `escape` (`pressed:true` puis `pressed:false` avec `repeat:false`), ignore les événements injectés (`LLKHF_INJECTED`, `LLKHF_LOWER_IL_INJECTED`, marqueur `0x504C4D45` du collage), supprime les répétitions, filtre AltGr et ne consomme qu'Échap nue. `hotkey.register` valide le créneau, la touche et les modificateurs, refuse un conflit avec l'autre créneau (`hotkey_conflict`), essaie `RegisterHotKey` avec un identifiant temporaire `0xF000 + index` puis le libère immédiatement (`hotkey_taken` en cas d'échec) et ne remplace la liaison qu'après ces contrôles ; un échec conserve l'ancienne liaison. Si le hook ne s'installe pas, `hotkey.register` et `escape.monitor` répondent `error:"hotkey_failed"`.
- `target.capture` lit `GetForegroundWindow`, refuse la fenêtre nulle, le processus courant ou son père, puis rend `{platform:"win", pid, bundle_id, name, hwnd}` avec le nom d'exécutable en minuscules, son nom sans extension et `hwnd` au format hexadécimal (`"0x%llX"`). `paste.text` s'exécute sur un fil asynchrone sérialisé par un verrou : il applique la même séquence et les mêmes causes que macOS, avec un presse-papiers protégé par les formats `Clipboard Viewer Ignore`, `ExcludeClipboardContentFromMonitorProcessing`, `Content Is Transient`, `CanUploadToCloudClipboard` et `CanIncludeInClipboardHistory` (refus si l'un des trois premiers est présent, si l'un des deux `DWORD` vaut autre chose que 1, ou si `GetClipboardData` rend NULL pour une promesse non satisfaite), un snapshot des formats globaux borné à 16 Mio, une écriture `CF_UNICODETEXT` avec réessai d'ouverture 200 ms, une attente des modificateurs `GetAsyncKeyState` de 400 ms, une injection de quatre entrées `SendInput` (Ctrl, V par `VkKeyScanW` et `MapVirtualKeyW` en `KEYEVENTF_SCANCODE`, puis relâchements, `dwExtraInfo` `0x504C4D45`), un délai de 180 ms puis une restauration si `GetClipboardSequenceNumber` n'a pas changé.
- `detect.*` émet `mic_processes` avec le nom du processus et son identifiant comme `bundle_id`, pour les sessions audio actives autres que le helper.
- `record.start` crée le dossier de session si besoin ; le micro choisi par UID est recherché parmi les points de capture actifs, avec repli sur le micro par défaut et `record_warning` `mic_fallback` ; le son du système utilise le point de rendu par défaut en mode boucle locale.
- `import_audio` accepte les formats décodés par Media Foundation et échoue avec `unsupported_media` sans laisser de fichier de sortie partiel.
- Les scripts d'installation et CI Windows sont `scripts/verify-windows.ps1`, `scripts/build-native-win.ps1` et `scripts/package-windows.ps1` ; le paquet `Plume-<version>-windows-x64.zip` contient `install.ps1`, `uninstall.ps1` et `LISEZ-MOI.txt`.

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
| `audio.inputs` | | `devices`: `[{uid, name, is_default}]` (périphériques ayant une entrée) |
| `record.start` | `session_dir`, `mic_enabled`, `system_enabled`, `mic_uid` | `{}` ; crée `mic.pcm` et `system.pcm` (PCM s16le mono 16 kHz), puis démarre les pistes |
| `record.stop` | | `elapsed_ms`, `mic_bytes`, `system_bytes` ; idempotent |
| `detect.start` / `detect.stop` | | `{}` ; sonde les processus qui utilisent l'entrée audio toutes les 500 ms |
| `hotkey.register` | `slot`: `dictation` ou `meeting`, `key_code`, `modifiers` (masques Carbon : control 4096, option 2048, command 256, shift 512) | `slot`, `key_code`, `modifiers` masqués ou erreur `hotkey_failed`, `hotkey_conflict`, `hotkey_taken`, `accessibility` |
| `hotkey.unregister` | `slot` | `{}` |
| `escape.monitor` | `enabled` | `enabled`, `accessibility`, `global` ; sans accessibilité pour `enabled:true`, erreur `accessibility` avec `enabled:false`, `accessibility:false`, `global:false` ; sous Windows, erreur `hotkey_failed` si le hook ne s'installe pas |
| `target.capture` | | `target`: `{platform, pid, bundle_id, name}` (plus `hwnd` sous Windows) ou erreur `no_target` |
| `paste.text` | `text`, `target` (facultatif), `restore` (facultatif, `true` par défaut) | `pasted`, `reason`, `restored`, `left_text` |
| `clipboard.set_text` | `text` | `change_count` ou erreur `clipboard_failed` |
| `clipboard.get_text` | | `text` |
| `pill.show` | | `{}` |
| `pill.update` | `level` (0..1), `duration_ms`, `text` | `{}` |
| `pill.hide` | | `{}` |
| `prevent_sleep` | `enabled` | `enabled` |
| `import_audio` | `src_path`, `dst_pcm_path` | `duration_ms`, `bytes`, ou erreur `unsupported_media` sans toucher l'original |
| `sound.play` | `kind`: `start` ou `stop` | `played` |

### `http.request`

Session `NSURLSession` éphémère (pas de cache, pas de cookies, pas de stockage). Les en-têtes fournis sont posés tels quels, dont `Authorization`. Un corps `multipart` (`boundary` et `parts` avec `{name, value}` ou `{name, filename, path, content_type}`) est assemblé dans un fichier temporaire de `NSTemporaryDirectory()` puis envoyé par `uploadTaskWithRequest:fromFile:`, sans charger le fichier joint en RAM ; le fichier temporaire est supprimé ensuite. Il n'est jamais écrit dans le dossier d'export. Une erreur réseau donne `error: "network"` avec un message générique qui ne contient ni en-tête ni corps. Un certificat auto-signé n'est accepté que pour un hôte de boucle locale (`localhost`, `127.0.0.1`, `127.*`, `::1`) ; sinon la validation système normale s'applique. Le corps est rendu en UTF-8 s'il est valide, sinon en base64 dans `body` et `body_base64`.

### Enregistrement (`record.start` / `record.stop`)

- Micro : `AVAudioEngine` sur l'entrée, choix du périphérique par UID via `kAudioOutputUnitProperty_CurrentDevice`, tap sur le bus 0 et conversion `AVAudioConverter` vers 16 kHz mono Int16. Si le micro choisi est absent ou débranché, le micro système prend le relais et l'événement `record_warning` de type `mic_fallback` est émis. Si l'autorisation micro n'est pas accordée, `record_warning` de type `mic_unavailable` est émis et la piste micro reste vide. Un changement de configuration de l'`AVAudioEngine` reconstruit le micro sans arrêter la session.
- Son du système : `AudioHardwareCreateProcessTap` avec un `CATapDescription` stéréo global (privé, non muet), agrégat privé et IOProc. Si le tap ou l'agrégat échoue, `record_warning` de type `system_unavailable` est émis et l'enregistrement continue avec le micro. Un changement de périphérique de sortie par défaut détruit puis reconstruit le tap et l'agrégat sans fermer les fichiers.
- Les octets PCM sont accumulés par les callbacks audio puis écrits sur disque toutes les 100 ms environ, avec `fsync` toutes les 500 ms. Chaque tick émet `record_levels {elapsed_ms, mic_level, system_level}` (niveaux RMS 0..1). `record.stop` vide les tampons, fait `fsync` et ferme les fichiers ; rappelé sans session active, il rend les dernières valeurs.

### Cible et collage (`target.capture`, `paste.text`)

`target.capture` lit l'application au premier plan sur le fil principal et rend `target: {platform:"mac", pid, bundle_id, name}` ; aucune application active ou le processus helper lui-même donne `ok:false, error:"no_target"`. La cible est un objet opaque que Blood conserve et renvoie tel quel.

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

Un seul tap clavier `CGEventTap` (`kCGSessionEventTap`, `kCGHeadInsertEventTap`, `kCGEventTapOptionDefault`) tourne sur un fil dédié avec sa boucle `CFRunLoop`, dès le premier `hotkey.register` ou `escape.monitor`. Il écoute les appuis, relâchements et changements de modificateurs ; les événements `kCGEventTapDisabledByTimeout` et `kCGEventTapDisabledByUserInput`, reçus directement par le callback, réactivent le tap et rendent l'événement. Le callback ignore les événements portant `kCGEventSourceUserData` égal à `0x504C4D45` (collage automatique de Plume) ou dont le processus source est le helper lui-même. Les répétitions (`kCGKeyboardEventAutorepeat` ou touche principale déjà enfoncée) n'émettent pas de nouvel événement. Le tap s'arrête proprement (`CFRunLoopStop`, attente de fin du fil) quand plus aucun raccourci n'est enregistré et que `escape.monitor` est inactif, ainsi qu'à la fermeture de l'entrée standard.

- **Raccourcis** : à l'appui non répété, les modificateurs physiques sont lus par `CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState)` et masqués (Command, Shift, Option, Control), puis comparés exactement aux modificateurs de la liaison et à son code physique. Un modificateur en trop annule la correspondance et l'événement passe. Une correspondance émet `hotkey {"slot","phase":"pressed","repeat":false}` et consomme l'événement ; le relâchement de la touche principale émet `phase:"released"` et est consommé, même si les modificateurs ont changé entre-temps.
- **Codes de touches** : les codes `key_code` Blood sont les codes virtuels Carbon, identiques aux codes physiques `kCGKeyboardEventKeycode` pour les touches ANSI constantes (49 Espace, 15 R). La table accepte les codes Carbon courants (0 à 50, 51 supprimer, 53 Échap, pavé numérique, flèches, F1 à F20/Fonction, touches JIS et volume) et refuse les codes inconnus avec `hotkey_failed`. Les modificateurs sont masqués à `256 | 512 | 2048 | 4096` ; aucun modificateur donne `hotkey_failed`.
- **Échap** : quand `escape.monitor` est actif, seule la touche Échap nue (aucun modificateur physique ni drapeau d'événement) est consommée : l'appui non répété émet `escape {"pressed":true,"repeat":false}`, le relâchement de cet appui consommé émet `{"pressed":false,"repeat":false}` seulement si `escape.monitor` est encore actif à ce moment ; s'il a été désactivé entre l'appui et le relâchement, le relâchement reste consommé mais aucun événement n'est émis. Les répétitions sont consommées sans événement. Option+Échap, Ctrl+Échap et les autres Échap modifiées passent toujours ; quand le moniteur est inactif, Échap passe et aucun événement n'est émis. Le callback du tap s'exécute dans un `@autoreleasepool` local pour ne pas accumuler les objets temporaires créés par les événements.
- **Enregistrement atomique** : `hotkey.register` valide le créneau, le code et les modificateurs, refuse une combinaison déjà prise par l'autre créneau (`hotkey_conflict`, message nommant la dictée ou les réunions), vérifie les raccourcis système activés de `AppleSymbolicHotKeys` (`com.apple.symbolichotkeys`, paramètres `{ASCII, keyCode, modificateurs NSEvent}` normalisés en masque Carbon) puis essaie `RegisterEventHotKey` avec un identifiant temporaire immédiatement libéré (`hotkey_taken` si échec ou correspondance). Seulement après ces contrôles, la liaison du créneau est remplacée sous verrou et la réponse rend `{slot, key_code, modifiers}` ; en cas d'échec, l'ancienne liaison reste intacte et continue d'émettre.
- **Accessibilité** : sans `AXIsProcessTrusted()`, aucun tap n'est créé ; `hotkey.register` répond `ok:false, error:"accessibility"` et `escape.monitor` avec `enabled:true` répond `ok:false, error:"accessibility"` avec `enabled:false`, `accessibility:false`, `global:false`. Désactiver `escape.monitor` reste possible sans autorisation.
- **Windows** : un seul hook `WH_KEYBOARD_LL` installé sur un fil dédié avec `GetMessageW` remplace `RegisterHotKey` pour la détection et s'arrête par `PostThreadMessageW(threadId, WM_QUIT, 0, 0)` puis `UnhookWindowsHookEx`. Le callback lit les modificateurs physiques par `GetAsyncKeyState`, traduit le scan code via `MapVirtualKeyW` (`MAPVK_VK_TO_VSC_EX`) vers les codes Carbon de la disposition active, ignore les événements injectés ou marqués `0x504C4D45`, ignore les répétitions et n'interprète jamais AltGr (Alt droit avec Ctrl synthétique) comme Ctrl+Alt. Échap nue n'est consommée que si `escape.monitor` est actif ou si un appui consommé se relâche ; le relâchement d'un appui consommé est reconnu même si un modificateur a été enfoncé entre-temps, et reste consommé sans émettre d'événement si le moniteur a été désactivé. Le verrou protège les liaisons et l'état des appuis entre le callback et les requêtes. `escape.monitor` répond `accessibility:true` et `global` vaut `enabled && hook actif`.

### Pastille (`pill.*`)

`NSPanel` non activant, sans cadre, au niveau `NSStatusWindowLevel`, visible sur tous les espaces et en plein écran, `ignoresMouseEvents`, qui ne devient jamais key ni main (`canBecomeKeyWindow` et `canBecomeMainWindow` rendent `NO`). Elle est placée en bas au centre de l'écran principal, à 80 pt du bas : fond sombre arrondi (22 pt), cinq barres de niveau, durée `MM:SS` et texte d'état facultatif. Elle n'active jamais Plume.

## Événements

| Événement | Champs | Quand |
| --- | --- | --- |
| `record_levels` | `elapsed_ms`, `mic_level`, `system_level` | toutes les ~100 ms pendant un enregistrement |
| `record_warning` | `kind` (`mic_fallback`, `mic_unavailable`, `system_unavailable`), `message` | micro choisi indisponible, micro refusé, ou son du système indisponible |
| `mic_processes` | `apps`: `[{bundle_id, name, pid}]` | au démarrage de `detect.start` puis à chaque changement (processus autres que le helper utilisant l'entrée audio) |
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

## Tester le son du système avec un son connu

1. Générer un son de 440 Hz et le jouer avec `afplay` pendant un enregistrement piloté par un petit script Python :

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
call({'id': 1, 'cmd': 'record.start', 'session_dir': '/tmp/plume-session', 'mic_enabled': False, 'system_enabled': True})
time.sleep(0.4)
af = subprocess.Popen(['afplay', '/tmp/plume-ton.wav'])
time.sleep(2.3); af.wait()
call({'id': 2, 'cmd': 'record.stop'})
p.stdin.close(); p.wait()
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

Le son de 440 Hz à l'amplitude 9000 donne un RMS d'environ 0,14 à 0,19 et un pic proche de 9000. Les événements `record_levels` montrent aussi `system_level` non nul pendant la lecture. Pour vérifier le changement de périphérique, brancher ou retirer un casque pendant l'enregistrement : les fichiers restent ouverts et le tap est reconstruit.

## Tests manuels effectués

Les tests ont été lancés sur macOS 26.7.3 (arm64) avec un serveur HTTP/HTTPS local en Python dans `/tmp` : `ping`, lignes partielles et très longues (texte UTF-8 de 200 000 caractères), `permissions.status`, `clipboard.set_text`/`get_text`, `keychain.set`/`get`/`delete` avec une valeur factice, `http.request` (GET, POST base64, multipart avec fichier de 300 Ko, corps binaire non UTF-8, erreur de connexion, délai dépassé, HTTPS auto-signé sur `localhost`), `audio.inputs`, `import_audio` (WAV et M4A, fichier illisible refusé sans sortie résiduelle), `sound.play`, `prevent_sleep`, `pill.show`/`update`/`hide` (capture d'écran vérifiée), `hotkey.register`/`unregister` avec événements `pressed` et `released`, `escape.monitor` avec événement `escape`, `detect.start`/`stop`, `record.start`/`stop` avec le son du système (ton de 440 Hz retrouvé dans `system.pcm`) et sans autorisation micro (`mic_unavailable`, réponse propre), `record.start` en double et `record.stop` répété. Aucun secret n'est apparu sur stdout ou stderr.

Sondes du collage et de la cible (helper macOS) : `clipboard.set_text` avec une chaîne factice rend `ok:true` et `change_count`, et `clipboard.get_text` relit la chaîne ; `target.capture` rend `{platform:"mac", pid, bundle_id, name}` ; `paste.text` vide rend `empty`, un texte de 16 Mio + 1 octet rend `too_large`, un texte de 16 Mio pile n'est pas rejeté pour la taille, une cible absente ou malformée rend `target_gone` immédiatement et une application existante qui ne devient pas au premier plan rend `target_gone` après environ 0,5 s, chaque fois sans modifier le presse-papiers ; un presse-papiers `org.nspasteboard.ConcealedType`, un type `com.example.onepassword` ou un type promesse `com.apple.pasteboard.promised-file-url` est refusé avec `clipboard_protected`, contenu et `changeCount` intacts ; un presse-papiers de 17 Mio est refusé avec `clipboard_too_large`, contenu et `changeCount` intacts ; sans autorisation Accessibilité (helper lancé hors de l'arbre TCC du terminal par `launchctl submit`), `paste.text` rend `pasted:false, reason:"accessibility", restored:false, left_text:true` et laisse le texte dans le presse-papiers ; un `ping` envoyé pendant un collage en attente répond immédiatement et deux collages en attente s'exécutent l'un après l'autre (environ 0,5 s puis 1,1 s).

Sondes des raccourcis et d'Échap (helper macOS) : depuis le terminal avec autorisation Accessibilité, `hotkey.register` refuse un créneau inconnu (`bad_request`), un code 127 (`hotkey_failed`), zéro modificateur (`hotkey_failed`) et masque les bits superflus (`modifiers:6145` rend `6144`) ; enregistrer `meeting` sur la combinaison de `dictation` rend `hotkey_conflict` avec « Ce raccourci est déjà utilisé pour la dictée. » sans perdre l'ancienne liaison ; `hotkey.unregister` répété rend `ok:true` ; `escape.monitor` activé deux fois est idempotent et rend `enabled:true, accessibility:true, global:true`, puis `enabled:false, accessibility:true, global:false` à la désactivation. Les raccourcis système actifs de `AppleSymbolicHotKeys` (Cmd+Option+Espace `49/2304`, Ctrl+F1 `122/4096`, Ctrl+F5 `96/4096`) rendent `hotkey_taken` avec « Ce raccourci est déjà utilisé par le système. » ; Command+Espace (`49/256`) a été accepté sur cette machine car l'entrée Spotlight 64 est désactivée dans `AppleSymbolicHotKeys` (seuls les raccourcis marqués `enabled` sont refusés, et `RegisterEventHotKey` temporaire a réussi). Une sonde synthétique par événements `CGEvent` a émis `hotkey` `pressed` puis `released` (`repeat:false`) pour `dictation` (F13, `105`, Ctrl+Option) et `meeting` (F14, `107`, Ctrl+Option), supprimé la répétition d'un raccourci maintenu, émis `released` après relâchement avec des drapeaux de modificateurs à zéro, ignoré un appui avec un modificateur en trop (Maj en plus) et un événement portant le marqueur `0x504C4D45`, puis vérifié qu'après remplacement de `dictation` par Cmd+R (`15/256`) l'ancien F13 n'émet plus et que le nouveau émet `pressed`/`released`. Avec `escape.monitor`, la sonde a émis `escape` `pressed:true` puis `pressed:false` (`repeat:false`) pour Échap nue, supprimé la répétition d'Échap, laissé passer Option+Échap sans événement et laissé Échap passer sans événement moniteur inactif ; elle a aussi vérifié qu'un appui d'Échap consommé suivi d'une désactivation de `escape.monitor` avant le relâchement, avec un raccourci enregistré qui maintient le tap actif, n'émet aucun événement au relâchement, puis que la réactivation fonctionne à nouveau normalement. La non-réception d'Échap dans TextEdit reste à confirmer par un geste réel dans une application au premier plan, car la sonde synthétique ne vérifie que les événements et la consommation dans le tap. Sans autorisation Accessibilité (helper lancé hors de l'arbre TCC du terminal par `launchctl submit`), `permissions.status` rend `accessibility:false`, `hotkey.register` valide rend `ok:false, error:"accessibility"`, `escape.monitor` activé rend `ok:false, error:"accessibility"` avec `enabled:false, accessibility:false, global:false`, et sa désactivation rend `ok:true, enabled:false, accessibility:false, global:false`.

Restent à confirmer par un geste utilisateur dans Plume.app : l'enregistrement micro avec autorisation accordée (le choix du micro par UID et le repli `mic_fallback`), le collage réel Cmd+V dans une application active avec restauration d'une image, les causes `modifiers_held`, `clipboard_changed` et `restore_failed` (sondes non rejouées pendant la session verrouillée), et le son du système après avoir accordé l'autorisation « Enregistrement de l'audio du système » à Plume.

Vérifications manuelles du lot B, à faire au clavier réel dans Plume.app : changer le raccourci de réunion et vérifier que celui de dictée reste actif ; essayer un raccourci pris par le système (`Command+Espace` ou `Ctrl+Espace` selon la configuration) et vérifier le refus sans perte de l'ancien raccourci ; pendant une dictée, appuyer sur Échap nu et vérifier que l'application au premier plan ne le reçoit pas, puis appuyer sur Option+Échap et vérifier qu'elle le reçoit ; maintenir un raccourci enfoncé et vérifier l'absence de répétitions. Sous Windows, les sondes manuelles du hook clavier et d'Échap listées ci-dessus restent à exécuter sur une machine Windows.

Sondes manuelles Windows (helper `plume-native.exe`, non exécutées sur macOS) : lancer Notepad au premier plan, appeler `target.capture` et vérifier `{platform:"win", pid, bundle_id:"notepad.exe", name, hwnd}` puis `paste.text` avec cette cible et vérifier le texte collé et la restauration du presse-papiers ; répéter sur une disposition AZERTY pour vérifier que `VkKeyScanW(L'v')` envoie bien la touche V de la disposition active ; copier une image, appeler `paste.text` et vérifier que l'image d'origine est restaurée après le collage (`restored:true, left_text:false`) ; copier depuis un gestionnaire de mots de passe ou poser un format protégé (`Clipboard Viewer Ignore`, `ExcludeClipboardContentFromMonitorProcessing`, `Content Is Transient`, ou `CanUploadToCloudClipboard`/`CanIncludeInClipboardHistory` à 0) et vérifier `pasted:false, reason:"clipboard_protected"` avec presse-papiers intact. Sondes des raccourcis et d'Échap : enregistrer une combinaison déjà prise par Windows ou une autre application (par exemple Win+E ou Ctrl+Alt+Suppr si elle est réservable) doit rendre `hotkey_taken` sans perdre l'ancienne liaison ; enregistrer la combinaison de `dictation` sur `meeting` rend `hotkey_conflict` sans perdre l'ancienne liaison ; avec `escape.monitor` actif, Échap nue au premier plan dans Notepad doit émettre `escape` `pressed:true` puis `pressed:false` (`repeat:false`) et ne pas atteindre Notepad, tandis qu'Alt+Échap passe et qu'Échap hors moniteur passe sans événement ; sur AZERTY, AltGr suivi d'une lettre ne doit jamais déclencher un raccourci Ctrl+Alt enregistré ni émettre d'événement `hotkey` ; maintenir un raccourci enfoncé ne doit émettre qu'un `pressed` puis un `released`, sans répétition malgré les répétitions clavier, et un collage automatique de Plume ne doit déclencher aucun raccourci.
