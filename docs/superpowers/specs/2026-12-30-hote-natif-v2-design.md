# Hôte natif et orchestration de Plume, version 2 : lots A à D

Cette spec fixe le comportement attendu de l'hôte natif (`native/plume-native.m`, `native/win/*.c`) et de son orchestration Blood (`pkg/core`, `pkg/app`) après comparaison avec le dépôt de référence `hex` (branche `blood`, licence MIT). Le PRD `docs/PRD-plume.md` reste la référence fonctionnelle. En cas de désaccord, le PRD et cette spec l'emportent sur le code actuel.

## 1. Objectif et limites

Quatre lots sont traités, sans refonte générale de l'interface :

| Lot | Sujet | Résultat attendu |
| --- | --- | --- |
| A | Collage sûr | Coller dans l'application visée par la dictée, sans écraser le presse-papiers, avec un résultat et une cause fiables. |
| B | Raccourci et Échap | Détection fiable des deux raccourcis et d'Échap nu, remplacement d'un raccourci seulement après validation, sans perdre l'ancien. |
| C | Audio et réunion | Dictée et réunion simultanées, pistes alignées sur une horloge commune, réveil et veille propres, reprise proposée au lancement, essais persistés, taille d'envoi bornée, import validé avant extraction. |
| D | Détection | Détection Windows limitée au micro, classification complète des exécutables, notifications concurrentes gérées et actionnables sous Windows. |

Restent hors périmètre : tout modèle local, tout calcul de locuteurs hors du serveur, la suppression d'écho, le démarrage automatique d'un enregistrement sans geste de l'utilisateur, l'arrêt automatique sur silence, la lecture du calendrier et la capsule Windows de `hex` (Plume garde sa pastille).

Le travail est vérifié par les commandes existantes : `./scripts/verify.sh` sous macOS (avec `./scripts/verify.sh --fast` pour les boucles intermédiaires) et `./scripts/verify-windows.ps1` sous Windows. `blood check --all-errors`, `blood lint` et `blood test` précèdent chaque commit. Le helper natif se compile par `./scripts/build-native.sh` et `./scripts/build-native-win.ps1`.

Aujourd'hui `./scripts/verify.sh` échoue à sa dernière étape sur une machine où Plume est installé : `scripts/find-secrets.sh` scanne toujours le dossier réel `~/Library/Application Support/Plume` en plus de `PLUME_DATA_DIR`, et y trouve les clés légitimes de la base. Le lot 0 corrige ce script : quand `PLUME_DATA_DIR` est défini, seuls ce dossier et les arguments explicites sont scannés, jamais le dossier réel de l'utilisateur. La vérification complète passe alors sans exception.

**Niveau de preuve.** Les défauts cités viennent de la lecture du code et des rapports d'analyse. Aucun geste réel (collage dans une application, capture micro avec autorisation, réveil système, notification Windows) n'a été rejoué pendant la rédaction. Chaque lot indique les vérifications manuelles à faire sur machine avant de clore le chantier.

## 2. Principes d'architecture

1. **Le helper exécute, Blood décide.** Le helper ne contient aucune règle métier : il expose des primitives système (capture, collage, audio, raccourcis, détection) et rend des faits. Blood applique le PRD (persistance SQLite, textes, enchaînements, notifications).
2. **Une seule voie de protocole.** Les commandes et événements restent des lignes JSON sur stdin et stdout du helper. Les ajouts gardent les noms existants quand le sens ne change pas. Les réponses rendent un identifiant `id` et un booléen `ok` ; une erreur porte `error` (code stable) et `message` (texte affichable). Les événements n'ont pas d'`id`.
3. **Aucun traitement long sur la boucle UI.** Toute attente ou injection (collage, audio, HTTP, import) s'exécute sur un fil ou une file dédiée. La boucle Blood poll le helper sans bloquer.
4. **Deux plateformes, un contrat.** macOS et Windows implémentent les mêmes commandes, les mêmes champs et les mêmes codes d'erreur. Les différences système (autorisations TCC, API audio, notifications) restent dans le helper ou dans `pkg/app/native.blood`.
5. **Compatibilité des installations existantes.** Les bases SQLite déjà créées ne sont pas réécrites. Les nouvelles données vivent dans des tables créées par `CREATE TABLE IF NOT EXISTS` ou dans la table `settings`. Aucune colonne n'est ajoutée à une table existante.
6. **Vie privée.** Le helper n'écrit jamais de texte dicté, de contenu de presse-papiers ni de clé dans un journal ou sur stderr. Les journaux de Blood ne contiennent pas non plus ces contenus.

## 3. Lot A : collage sûr

### 3.1 Défauts actuels

- Le collage attend un délai fixe de 250 ms et vise l'application active au moment de l'injection, pas celle où la dictée a été lancée. Changer de fenêtre pendant la transcription fait coller au mauvais endroit.
- `SendInput` sous Windows et `CGEventCreateKeyboardEvent` sous macOS n'étaient pas vérifiés : un échec d'injection était annoncé comme une réussite.
- La sauvegarde et la restauration du presse-papiers ne sont pas bornées en taille. Un presse-papiers énorme ou protégé (gestionnaire de mots de passe, contenu transitoire, promesse de fichier) est écrasé puis restauré sans contrôle.
- `on_paste` ignore les champs `pasted`, `reason` et `restored` ; `on_clip_set` ignore `ok`. Un collage impossible n'affiche pas la bonne cause et peut laisser croire que le texte est resté dans le presse-papiers alors qu'il n'y a pas été écrit.
- Le libellé de sortie « Coller » n'a pas de repli commun : selon le chemin, le texte est perdu ou collé deux fois.

### 3.2 Nouvelles commandes helper

#### `target.capture`

Capture l'application active au moment de l'appel, pour la cibler plus tard.

Requête : `{"id":1,"cmd":"target.capture"}`.

Réponse positive :

```json
{"id":1,"ok":true,"target":{"platform":"mac","pid":1234,"bundle_id":"com.apple.TextEdit","name":"TextEdit"}}
```

Sous Windows, `platform` vaut `"win"`, `hwnd` porte la fenêtre au format hexadécimal (`"0x001A2B3C"`), `bundle_id` porte le nom d'exécutable en minuscules (`"notepad.exe"`), `pid` son processus et `name` le nom lisible. Sous macOS, `hwnd` est absent ou vide.

Si aucune application n'est active ou si la capture échoue : `{"id":1,"ok":false,"error":"no_target","message":"Aucune application active."}`.

La cible est un objet opaque pour Blood : Blood le conserve tel quel et le renvoie dans `paste.text`. Le helper retrouve la fenêtre par `pid` (macOS) ou `hwnd` puis `pid` (Windows), et vérifie qu'elle existe encore avant d'agir.

#### `paste.text` avec cible

Requête :

```json
{"id":2,"cmd":"paste.text","text":"Bonjour.","target":{...},"restore":true}
```

`target` est facultatif. Absent, le helper vise l'application active au moment de l'injection, comme aujourd'hui. `restore` vaut `true` par défaut ; `false` laisse le texte dans le presse-papiers après le collage réussi.

Réponse positive (la commande s'est exécutée, le résultat est dans les champs) :

```json
{"id":2,"ok":true,"pasted":true,"reason":"","restored":true,"left_text":false}
```

Réponse avec échec d'injection ou de cible :

```json
{"id":2,"ok":true,"pasted":false,"reason":"target_gone","restored":false,"left_text":false}
```

Règles de comportement, dans cet ordre, sur un fil de travail dédié (les autres commandes du helper restent servies) :

1. **Texte vide.** `ok:true, pasted:false, reason:"empty", restored:false, left_text:false`, sans toucher au presse-papiers ni injecter.
2. **Texte trop grand.** Un texte UTF-8 de plus de 16 Mio (16 777 216 octets) est refusé : `pasted:false, reason:"too_large"`, presse-papiers intact.
3. **Cible.** Si `target` est fourni, retrouver la fenêtre. Si elle n'existe plus, `pasted:false, reason:"target_gone"`, presse-papiers intact. Sinon réactiver la cible (macOS : `NSRunningApplication activateWithOptions:NSApplicationActivateIgnoringOtherApps` ; Windows : `ShowWindow` si réduite puis `SetForegroundWindow`) et attendre qu'elle soit au premier plan, au plus 500 ms. Si elle ne le devient pas, `reason:"target_gone"`.
4. **Presse-papiers protégé ou promesse.** Avant toute écriture, lire les types ou formats présents. Refuser sans écrire le texte si un type protégé est présent : macOS `org.nspasteboard.ConcealedType`, `org.nspasteboard.TransientType`, `org.nspasteboard.AutoGeneratedType`, un type dont l'identifiant contient `onepassword` ou `password`, ou un type de promesse de fichier (`NSFilesPromisePboardType`, `com.apple.pasteboard.promised-file-url`, `com.apple.pasteboard.promised-file-content-type`). Windows : format enregistré `Clipboard Viewer Ignore`, `ExcludeClipboardContentFromMonitorProcessing`, `Content Is Transient`, `CanUploadToCloudClipboard` ou `CanIncludeInClipboardHistory` présent avec un `DWORD` différent de `1` ; format dont les données ne sont pas encore rendues (promesse de rendu différé). Résultat : `pasted:false, reason:"clipboard_protected"`, presse-papiers intact, `left_text:false`. Le presse-papiers reste alors intact, le texte dicté n'y est pas écrit.
5. **Sauvegarde.** Lire tous les éléments et tous les types du presse-papiers (données binaires comprises) dans une structure interne bornée à 16 Mio au total. Sur macOS, `NSPasteboardItem` peut exposer des données paresseuses : lire `dataForType:` et refuser (`reason:"clipboard_too_large"` ou `"snapshot_failed"`) dès que la taille cumulée dépasse la borne ou que la lecture échoue. Sur Windows, `EnumClipboardFormats` et `GetClipboardData` (avec `GlobalSize` contrôlée avant copie) pour tous les formats globaux, bornés de la même façon. En cas de refus, ne pas écrire le texte, `left_text:false`, `restored:false`.
6. **Écriture du texte.** Vider le presse-papiers puis y écrire le texte comme une chaîne Unicode (macOS `NSPasteboardTypeString` ; Windows `CF_UNICODETEXT`), en réessayant l'ouverture Windows jusqu'à 200 ms si un autre programme la retient. Relever ensuite le compteur de changement (macOS `changeCount` ; Windows `GetClipboardSequenceNumber`) dans `set_count`.
7. **Injection.** Attendre la libération des modificateurs physiques (Command, Control, Option/Alt, Shift) au plus 400 ms : sur macOS lire les modificateurs de l'événement courant (`CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState)`), sous Windows `GetAsyncKeyState` pour les touches de modificateur. Si un modificateur reste enfoncé, `pasted:false, reason:"modifiers_held", restored:false, left_text:true` (le texte reste dans le presse-papiers pour un collage manuel). Sinon envoyer le raccourci de collage :
   - macOS : `CGEventCreateKeyboardEvent` avec le code de la touche V (`kVK_ANSI_V`, 9) et le drapeau `kCGEventFlagMaskCommand`, événement posté dans la session (`CGEventPost(kCGSessionEventTap, ...)`) avec `kCGEventSourceUserData` égal au marqueur `0x504C4D45` pour que le tap de Plume ignore son propre événement. Vérifier que les deux créations d'événement réussissent et que la source est valide.
   - Windows : `VkKeyScanW(L'v')` donne le code virtuel selon la disposition active ; `MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)` donne `wScan`. Envoyer `SendInput` avec quatre entrées (Control bas, V bas avec `KEYEVENTF_SCANCODE`, V haut avec `KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP`, Control haut, `dwExtraInfo` égal à `0x504C4D45`). Vérifier que `SendInput` rend 4. Sinon `pasted:false, reason:"inject_failed", restored:false, left_text:true` : le texte écrit reste dans le presse-papiers.
8. **Délai de collage.** Après injection réussie, attendre 180 ms avant de rendre la main, pour que l'application cible lise le presse-papiers.
9. **Restauration.** Si `restore` vaut `true`, relire le compteur de changement. S'il est égal à `set_count`, réécrire le snapshot d'origine (tous les éléments et types) et effacer le texte. Sinon un autre programme a modifié le presse-papiers entre-temps : ne pas restaurer. Résultat final :
   - succès et restauration faite : `pasted:true, restored:true, left_text:false, reason:""` ;
   - succès et compteur changé : `pasted:true, restored:false, left_text:false, reason:"clipboard_changed"` ;
   - succès et `restore:false` : `pasted:true, restored:false, left_text:true, reason:""` ;
   - succès mais échec d'écriture du snapshot : `pasted:true, restored:false, left_text:false, reason:"restore_failed"`.
10. **Autorisation.** Sans autorisation Accessibilité (macOS), rester cohérent avec le comportement actuel : pas d'injection, texte laissé dans le presse-papiers, `pasted:false, reason:"accessibility", restored:false, left_text:true`. La sauvegarde du presse-papiers n'est pas restaurée puisqu'on laisse le texte.

Le choix du texte et les bordures sont les mêmes sur les deux plateformes. Toute la séquence est sérialisée (une seule opération de collage à la fois) et dure moins de 6 secondes dans le pire cas.

`clipboard.set_text` garde sa requête et sa réponse ; il ajoute `ok` (déjà présent sur toutes les réponses) et n'échoue plus silencieusement. `clipboard.get_text` est inchangé.

### 3.3 Orchestration Blood

- `pkg/app/helper.blood` ajoute :
  - `pub fn req_target_capture(id: u64) -> str` ;
  - `pub fn req_paste_text_target(id: u64, text: str, target: str, restore: bool) -> str`, où `target` est le JSON brut déjà capturé (champ `target` omis quand la chaîne est vide) et où `restore` est toujours présent ;
  - `pub fn req_record_start_session(...)` (voir lot C) ;
  - `pub fn resp_raw_value(line: str, key: str) -> str`, qui rend la sous-chaîne JSON brute de la valeur d'une clé (objet, tableau ou scalaire) ou `""` si la clé manque. Les fonctions existantes `resp_str`, `resp_u64` et `resp_bool` s'appuient sur `std.json.Value` et ne conservent pas l'objet `target` brut, donc `resp_raw_value` est nécessaire et testée.
  `req_paste_text(id, text)` garde sa forme actuelle `{"id":..,"cmd":"paste.text","text":...}`, sans `target` ni `restore`, pour ne pas casser les tests et appels existants ; le helper y applique ses valeurs par défaut (aucune cible, `restore:true`).
- `pkg/app/state.blood` ajoute `pub clip_target: str = ""` et `pub clip_target_at_ms: u64 = 0u64`.
- Au démarrage d'une dictée (`start_dictation`) et juste avant l'envoi final si le texte est fourni par un autre chemin (transcription différée relancée par notification, `paste_pending_dictation`), Blood capture la cible active par `target.capture` avec un `PendingReq` de genre `"target_capture"` et `extra` égal à la destination (`"dict"`, `"pending:<id>"`). La réponse stocke `clip_target` et `clip_target_at_ms` pour cette dictée. Un seul `clip_target` suffit car une seule dictée est active à la fois ; la dictée différée capture la cible au moment du clic sur la notification.
- `paste_text(mut s, id, text)` utilise `clip_target` s'il est non vide et vieux de moins de 30 minutes, sinon appelle `target.capture` puis enchaîne le collage. En cas d'échec de capture (`no_target`), l'injection se fait sans cible, comme avant.
- `pkg/core/paste.blood` (nouveau, pur) contient :
  - `pub enum PasteOutcome { Pasted { restored: bool, reason: str }, LeftInClipboard { reason: str }, Impossible { reason: str } }` ;
  - `pub fn paste_outcome(ok: bool, pasted: bool, reason: str, restored: bool, left_text: bool) -> PasteOutcome` : rend `.Pasted { restored, reason }` seulement si `ok && pasted`, sinon `.LeftInClipboard { reason }` si `left_text` est vrai, sinon `.Impossible { reason }` ;
  - `pub fn paste_needs_clipboard_set(outcome: PasteOutcome) -> bool` : faux pour `Pasted` et pour `LeftInClipboard` (le helper a déjà laissé ou écrit le texte), faux pour `Impossible` quand la cause est `clipboard_protected`, `clipboard_too_large`, `snapshot_failed`, `too_large` ou `empty` (le presse-papiers ne doit jamais être écrasé dans ces cas), vrai pour les autres causes `Impossible` (par exemple `target_gone` ou une erreur de protocole) où le texte n'a pas été écrit ;
  - `pub fn paste_reason_label(reason: str) -> str` (table ci-dessous).
  Le parsing tolère les champs absents (ancienne réponse du helper) : `pasted` absent vaut faux, `restored` absent vaut faux, `left_text` absent vaut faux, `reason` absent vaut `""`.

| Cause | Libellé affiché |
| --- | --- |
| `accessibility` | « Autorise l'accessibilité pour coller automatiquement. » |
| `target_gone` | « L'application visée n'est plus là. » |
| `clipboard_protected` | « Le presse-papiers contient un contenu protégé, il n'a pas été touché. » |
| `clipboard_too_large` | « Le presse-papiers est trop volumineux pour être sauvegardé. » |
| `snapshot_failed` | « Le presse-papiers n'a pas pu être sauvegardé. » |
| `modifiers_held` | « Relâche les touches de modification, le texte est dans le presse-papiers. » |
| `inject_failed` | « Le collage automatique a échoué, le texte est dans le presse-papiers. » |
| `too_large` | « Le texte dépasse la taille du presse-papiers. » |
| `clipboard_changed` | « Le presse-papiers a changé pendant le collage, il n'a pas été restauré. » |
| `restore_failed` | « Le presse-papiers n'a pas pu être restauré. » |
| autre ou vide | « Le collage automatique a échoué. » |

- `on_paste` (`kind == "paste"`) applique `core.paste_outcome` :
  - `Pasted { restored, reason }` : marque la dictée terminée ; si `!restored` et `reason` non vide (`clipboard_changed` ou `restore_failed`), affiche une notice discrète (statut, ton 2) « Presse-papiers non restauré : ${label} » ; si `reason` est vide, aucune notice ; pas de nouvelle écriture du texte.
  - `LeftInClipboard { reason }` : le helper a déjà laissé (ou écrit) le texte dans le presse-papiers (`left_text:true`). Blood n'envoie jamais `clipboard.set_text` dans ce cas ; il met à jour la dictée (`output` inchangé, statut done) et affiche via `pill_result` « Texte copié : ${label} » pour un collage manuel.
  - `Impossible { reason }` : si `paste_needs_clipboard_set` est vrai, écrit le texte par `clipboard.set_text` (c'est le repli de `PasteImpossible`), puis affiche « Collage impossible : ${label} » ; sinon (`clipboard_protected`, `clipboard_too_large`, `snapshot_failed`, `too_large`, `empty`) affiche directement la cause sans jamais réécrire le presse-papiers.
- `on_clip_set` lit `ok`. Si `ok` est faux, affiche un statut d'erreur « Le texte n'a pas pu être copié dans le presse-papiers. » (ton 0) et ne marque pas la dictée comme prête. Si `ok` est vrai, applique la suite (`pill_result` ou statut) prévue par l'`extra` du `PendingReq` (`"pill-impossible"`, `"pill"`, `"history"`).
- Le mode de sortie « Copier » (`CopyOnly`) n'utilise que `clipboard.set_text` et vérifie `ok`. Le mode « Coller » utilise `paste.text`. Le mode « Historique » n'écrit rien dans le presse-papiers.
- `PasteImpossible` dans `core.output_decision` reste rendu quand le serveur du nettoyage échoue avec un texte brut disponible : il passe désormais par le même chemin `paste.text` (la cause `paste_reason_label` s'affiche) au lieu d'un collage sans cible.

### 3.4 Vérification du lot A

- Tests Blood : `paste_outcome` pour chaque combinaison ; `paste_needs_clipboard_set` faux pour `Pasted`, `LeftInClipboard` et `Impossible` avec une cause de protection ou de taille (`clipboard_protected`, `clipboard_too_large`, `snapshot_failed`, `too_large`, `empty`), vrai pour `Impossible { reason: "target_gone" }` ; `paste_reason_label` pour les codes listés ; `req_target_capture`, `req_paste_text_target` avec cible brute et `restore:true` puis `restore:false`, `req_paste_text` sans champ `restore`, et `resp_raw_value` sur un objet `target` ; `on_clip_set` faux ne conclut pas ; `on_paste` avec `pasted:false, left_text:true` n'appelle pas `clipboard.set_text` ; `on_paste` avec `reason:"clipboard_protected"` n'appelle pas `clipboard.set_text` et n'efface pas le presse-papiers.
- Compilation native : `./scripts/build-native.sh` sans avertissement nouveau.
- Manuel macOS : dicter dans TextEdit puis cliquer ailleurs pendant la transcription, vérifier que le texte arrive dans TextEdit ; copier une image puis dicter, vérifier que l'image revient dans le presse-papiers ; copier depuis un gestionnaire de mots de passe, vérifier le refus et le message ; couper l'accessibilité, vérifier le repli presse-papiers.
- Manuel Windows : même scénario dans Notepad et dans un navigateur ; vérifier le collage Ctrl+V sur une disposition AZERTY.

## 4. Lot B : raccourci et Échap

### 4.1 Défauts actuels

- macOS utilise `RegisterEventHotKey` (Carbon) et Windows `RegisterHotKey`, ce qui ne laisse aucune place à une machine à états (Échap pendant le maintien, répétition ignorée) et produit des événements différents selon la plateforme.
- `act_register_hotkey` envoie le nouveau raccourci sans vérifier le conflit avec l'autre créneau ni avec les raccourcis système ; le helper remplace l'ancien avant de savoir si le nouveau est accepté, et Blood persiste le réglage avant la réponse.
- La capture de raccourci (`keycap:`) écrit toujours `dict_key` et `dict_mods`, même depuis la ligne du raccourci de réunion.
- Windows surveille Échap par `GetAsyncKeyState` dans un fil séparé, sans filtrer les événements injectés, AltGr ou les répétitions.

### 4.2 Tap et hook uniques

Le helper garde un seul tap clavier actif dès `hotkey.register` ou `escape.monitor`, dans un fil dédié avec sa boucle d'événements.

- **macOS** : `CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault, maskKeyDown | maskKeyUp | maskFlagsChanged | maskTapDisabledByTimeout | maskTapDisabledByUserInput, callback, contexte)` sur le fil dédié avec `CFRunLoopRun`. Sur `kCGEventTapDisabledByTimeout` et `kCGEventTapDisabledByUserInput`, réactiver le tap par `CGEventTapEnable(tap, true)`. Le tap ne bloque jamais la boucle principale de l'application. Il exige l'autorisation Accessibilité ; sans elle, `hotkey.register` et `escape.monitor` répondent `ok:false, error:"accessibility"`, et Blood affiche « Autorise l'accessibilité pour utiliser le raccourci global. ».
- **Windows** : `SetWindowsHookExW(WH_KEYBOARD_LL, hook, GetModuleHandleW(NULL), 0)` sur un fil dédié avec `GetMessageW`. Le hook est conservé tant qu'un raccourci ou Échap est demandé. Aucun appel bloquant dans le callback.
- **Filtrage commun** :
  - ignorer les événements injectés : macOS événement dont le champ `kCGEventSourceUserData` vaut `0x504C4D45` ou dont le pid source (`kCGEventSourceUnixProcessID`) vaut celui du helper ; Windows `LLKHF_INJECTED` ou `LLKHF_LOWER_IL_INJECTED` ou `dwExtraInfo == 0x504C4D45` ;
  - ignorer les répétitions : seul le premier appui d'une touche émet `pressed`, le relâchement émet `released` ; sur les modificateurs, `maskFlagsChanged` / `WM_KEYUP` ne produisent pas d'événement `hotkey` ;
  - AltGr : sous Windows, un appui avec `LLKHF_ALTDOWN` et le scan code de la touche Alt droite (0x38 étendu) n'est jamais interprété comme Ctrl+Alt ; sous macOS, Option n'est pas Control.
- **Événements `hotkey`** : `{"event":"hotkey","slot":"dictation","phase":"pressed","repeat":false}` puis `"phase":"released"`. L'événement n'est émis que si l'ensemble exact des modificateurs physiquement enfoncés correspond aux modificateurs enregistrés pour ce créneau (un modificateur en trop annule la correspondance) et si la touche principale correspond au `key_code` enregistré (comparaison par code physique : `keyCode` mac ; `wScan` Windows dérivé de `MapVirtualKeyW` du code virtuel traduit, ou le code virtuel pour les lettres et chiffres). Deux créneaux ne peuvent pas partager la même combinaison (voir 4.3).
- **Événements `escape`** : `{"event":"escape","pressed":true,"repeat":false}` puis `{"event":"escape","pressed":false,"repeat":false}`. Seule la touche Échap **nue** (aucun modificateur) est concernée. Quand `escape.monitor` est actif, l'appui et le relâchement d'Échap nue sont consommés (non transmis à l'application au premier plan) ; les Échap modifiées (par exemple Option+Échap ou Ctrl+Échap) passent toujours. Quand `escape.monitor` est inactif, Échap passe normalement et aucun événement n'est émis. `escape.monitor` reste idempotent et sa réponse garde `enabled`, `accessibility` et `global`.

`escape.monitor` et `hotkey.register` partagent le même tap. Le dernier désenregistrement de tout raccourci et la désactivation d'Échap libèrent le tap.

### 4.3 Enregistrement sans perte de l'ancien raccourci

`hotkey.register` garde sa requête (`slot`, `key_code`, `modifiers`) et ajoute un comportement atomique :

1. Valider `slot` (`dictation` ou `meeting`), `key_code` (connu de la table de traduction de la plateforme) et `modifiers` (au moins un modificateur parmi `256` Command/Windows, `512` Shift, `2048` Option/Alt, `4096` Control). Un code inconnu rend `ok:false, error:"hotkey_failed"` ; aucun modificateur rend `ok:false, error:"hotkey_failed"`.
2. Vérifier le conflit avec l'autre créneau déjà enregistré dans le helper : même combinaison, `ok:false, error:"hotkey_conflict"`, `message` nomme l'autre créneau (« Ce raccourci est déjà utilisé pour la dictée. » / « pour les réunions. »).
3. Vérifier le conflit avec le système sans modifier l'existant :
   - macOS : lire la table `AppleSymbolicHotKeys` de `com.apple.symbolichotkeys` (via `CFPreferencesCopyAppValue` ou `defaults` en lecture seule) et comparer les raccourcis activés (paramètres `{ASCII, keyCode, modifiers}` convertis au masque Carbon) ; essayer ensuite `RegisterEventHotKey` avec un identifiant temporaire puis le libérer immédiatement. Échec ou correspondance : `ok:false, error:"hotkey_taken"`, `message:"Ce raccourci est déjà utilisé par le système."`.
   - Windows : `RegisterHotKey(NULL, id_temporaire, mods | MOD_NOREPEAT, vk)` puis `UnregisterHotKey` ; échec : `ok:false, error:"hotkey_taken"`.
4. Seulement si les trois étapes réussissent, remplacer la liaison du créneau dans le tap (l'ancienne liaison du même créneau cesse d'émettre) et répondre `{"ok":true,"slot":...,"key_code":...,"modifiers":...}`. En cas d'échec, la liaison précédente du créneau reste inchangée et continue d'émettre.

`hotkey.unregister` garde son contrat et retire la liaison du créneau.

### 4.4 Capture d'un raccourci côté Blood

- Le dialogue de capture connaît le créneau qu'il modifie. `AppState` ajoute `pub hotkey_slot: str = ""` (`"dictation"` ou `"meeting"`). Les actions deviennent `hotkey:capture:dictation` et `hotkey:capture:meeting` ; l'ancienne action `hotkey:capture` vaut `dictation` pour compatibilité. Le libellé du dialogue indique le créneau (« Raccourci de la dictée » ou « Raccourci des réunions ») et le raccourci actuel correspondant.
- À la réception de `keycap:<key>:<mods>` (ou de la variante `keycap_invalid` / `keycap_unavailable`), Blood ne modifie aucun réglage. Il vérifie la forme, puis envoie `hotkey.register` pour le créneau capturé avec un `PendingReq` de genre `"hotkey_reg"`, `extra` égal à `"<slot>:<key>:<mods>"`, sans fermer tout de suite le dialogue. Une combinaison identique au réglage actuel du créneau ferme le dialogue sans appel.
- `on_hotkey_reg` (réponse à `hotkey.register` lancé par la capture) :
  - succès : écrit `dict_key`/`dict_mods` si `slot == "dictation"`, `meet_key`/`meet_mods` si `slot == "meeting"`, appelle `save_settings` (persistance seulement maintenant), ferme le dialogue (`hotkey_capture = false`, `native_capture_hotkey(false)`), efface `hotkey_slot` et affiche « Raccourci enregistré. » (ton 1). Si `save_settings` rend faux, affiche « Raccourci actif, réglage non enregistré. » (ton 2) : le helper a déjà la liaison.
  - `hotkey_taken` ou `hotkey_conflict` : ne change aucun réglage, laisse le dialogue ouvert avec le nouveau message `core.hotkey_error_label(error)` (« Ce raccourci est déjà utilisé par le système. » / « Ce raccourci est déjà utilisé par l'autre fonction. » / « Ce raccourci n'est pas pris en charge. » / « Autorise l'accessibilité pour utiliser le raccourci global. ») et le ton 2.
- Au démarrage, `act_register_hotkeys` enregistre les deux créneaux comme aujourd'hui, mais si l'un échoue (`hotkey_taken`, `hotkey_conflict`, `accessibility`), Blood affiche un statut unique listant le créneau en cause (`${hotkey_capture_title(slot)} indisponible : ${label}`, par exemple « Raccourci des réunions indisponible : Ce raccourci est déjà utilisé par le système. ») et laisse l'ancien réglage en base sans le modifier.
- `pkg/core/dictation.blood` (ou `pkg/core/shortcuts.blood`) ajoute `pub fn hotkey_error_label(code: str) -> str` et `pub fn hotkey_capture_title(slot: str) -> str`, testés.

### 4.5 Machine à états côté Blood

- `handle_hotkey` tient compte de `repeat` (les répétitions sont ignorées même si le helper en émettait un jour) et conserve le comportement « Toggle » et « Push-to-talk » défini par `core.shortcut_action`.
- Échap : `handle_helper_event` lit `pressed` et `repeat`. Seul un appui (`pressed:true`, `repeat:false`) déclenche `cancel_dictation` si une dictée est en cours (`core.escape_stops`). Le relâchement n'a aucun effet. Pendant une réunion sans dictée, Échap est consommé par le helper quand `escape.monitor` est actif, mais Blood n'annule pas la réunion (le PRD ne prévoit pas d'annulation de réunion par Échap) ; `escape.monitor` n'est donc activé que lorsqu'une dictée est en cours, comme aujourd'hui. Si l'utilisateur maintient le raccourci de dictée en push-to-talk puis appuie sur Échap, la dictée est annulée et le relâchement du raccourci est ignoré par la machine à états (phase déjà revenue à 0).

### 4.6 Vérification du lot B

- Tests Blood : `hotkey_error_label`, `hotkey_capture_title`, `parse_keycap_hotkey` inchangé ; nouveau test `on_hotkey_reg` succès (réglage écrit et sauvé) et échec `hotkey_taken` (réglage intact, ancien conservé), sur les deux créneaux ; test que le relâchement Échap n'annule pas.
- Compilation native et vérification manuelle : changer le raccourci de réunion, vérifier que celui de dictée reste actif ; essayer `Command+Espace` (ou `Ctrl+Espace`) sous macOS et `Ctrl+Maj+Échap` réservé sous Windows, vérifier le refus et que l'ancien raccourci fonctionne toujours ; appuyer sur Échap nu pendant une dictée (l'application au premier plan ne reçoit pas Échap), appuyer sur Option+Échap (elle le reçoit) ; maintenir Ctrl+Option+R et vérifier l'absence de répétitions.

## 5. Lot C : audio et réunion

### 5.1 Défauts actuels

- Une seule session d'enregistrement à la fois : `start_dictation` et `start_meeting` refusent pendant une réunion ou une dictée, ou se bloquent mutuellement (`already_recording`). Le PRD demande une dictée possible pendant une réunion (piste micro seule).
- Les pistes micro et système sont écrites séparément sans horloge commune : un démarrage tardif du tap, un trou de WASAPI ou un changement de périphérique décale les deux pistes et fausse le mélange et la détection de « Moi ».
- L'arrêt sur veille n'est pas géré : le système suspend les fils, les fichiers restent sans fin propre et la réunion n'est pas clôturée proprement.
- `shutdown_runtime` n'envoie pas `record.stop` : quitter pendant un enregistrement laisse le helper terminer sur la fermeture de stdin sans garantie de `fsync` ni de manifeste.
- Les essais (`AppState.retries`) vivent seulement en mémoire : un redémarrage perd les envois en attente et le compteur de tentatives. `process_retries` retire l'essai avant de l'exécuter : une sortie anticipée (helper occupé, condition non remplie) le perd définitivement.
- Une réunion interrompue est relancée automatiquement au démarrage, sans proposition. Le PRD demande de proposer de traiter l'audio interrompu.
- `max_mb` est affiché dans les réglages mais n'est jamais contrôlé : une réunion longue peut produire une partie au-delà de la limite du serveur. `detect_me_for_part` relit et mélange toute la réunion pour chaque partie, ce qui sature la mémoire et le disque.
- L'import vérifie l'URL audio trop tard (après extraction), peut démarrer pendant un enregistrement, et laisse le dossier créé si l'extraction échoue.
- Aucun réglage ne permet d'enregistrer une réunion avec le micro seul (sans piste système).
- La pastille et la liste ne montrent pas la cause d'arrêt précise quand le serveur refuse la clé, le format ou la taille (`Unauthorized`, `FileRejected`, `PayloadTooLarge`).

### 5.2 Sous-système audio du helper

Le helper remplace l'enregistreur unique (`PlumeRecorder` mac, `g_rec` Windows) par un moteur audio (`PlumeAudioEngine` mac ; `audio_engine` Windows) qui gère plusieurs sessions concurrentes.

#### Sessions

- `record.start` accepte un champ `session_id` (chaîne non vide fournie par Blood, par exemple `"m12"`, `"d34"`). Sans `session_id`, le helper en génère un et le rend dans la réponse. Deux `record.start` avec le même `session_id` actif : le second répond `ok:false, error:"session_exists"`.
- Champs de `record.start` : `session_dir`, `mic_enabled`, `system_enabled`, `mic_uid`, `session_id` (facultatif). La réponse rend `{"ok":true,"session_id":"..."}`.
- Plusieurs sessions peuvent être actives en même temps, avec des combinaisons différentes : réunion (micro + système), dictée (micro seul), import (aucune des deux, seulement `import_audio`). Le micro peut alimenter plusieurs sessions en parallèle à partir d'une seule capture physique par périphérique (comptage de références par UID de micro et par source système).
- Chaque session crée dans `session_dir` : `mic.pcm` (vide si `mic_enabled` faux) et `system.pcm` (vide si `system_enabled` faux), en PCM s16le mono 16 kHz, et un manifeste `session.json`.
- `record.stop` accepte `session_id`. Vide ou absent : arrête toutes les sessions actives (comportement de fermeture). Il est idempotent par session : un second appel pour la même session rend les dernières valeurs sans erreur. Réponse : `{"ok":true,"session_id":...,"elapsed_ms":...,"duration_ms":...,"mic_bytes":...,"system_bytes":...,"interrupted":false,"reason":""}`. Le helper émet `duration_ms` et `elapsed_ms` avec la même durée commune ; Blood lit `elapsed_ms`.
- `record.stop` pour une session déjà finalisée rend ses dernières valeurs avec `"already_stopped":true` ; pour une session inconnue (ou oubliée au-delà des 16 sessions archivées), il rend zéro avec le `session_id` demandé et `"already_stopped":true`, et sans session active il rend zéro avec `session_id:""` et `"already_stopped":true`, sans erreur.
- À la fermeture de stdin (EOF), le helper finalise toutes les sessions actives (comme sur interruption), écrit le manifeste, relâche les assertions de veille et quitte. Aucune réponse n'est attendue.

#### Horloge commune et pistes alignées

- Chaque session a une origine temporelle monotone (`mach_continuous_time` mac ; `QueryPerformanceCounter` Windows) prise au démarrage accepté.
- La position d'échantillon d'une session à l'instant `t` est `floor((t - origine) * 16000 / 1e9)`. Chaque source audio horodate ses blocs à partir de son horloge matérielle (Core Audio `AudioTimeStamp` / WASAPI `pu64QPCPosition`) convertie sur la même base monotone.
- L'écriture de chaque piste suit sa position cible :
  - un trou en début de piste (source ouverte en retard) est comblé par du silence pour amener le fichier à la position d'échantillon du premier bloc ;
  - un trou entre deux blocs inférieur ou égal à 2 secondes est comblé par du silence synthétique ;
  - un trou supérieur à 2 secondes est enregistré dans le manifeste (`gaps`: liste `{track, start_sample, end_sample}`) et le fichier est étendu par un trou creux (`lseek`/`SetFilePointerEx` puis écriture à la position cible) sans remplir le disque de zéros ;
  - à l'arrêt, chaque piste active est complétée jusqu'à la position d'échantillon commune finale par du silence ou un trou creux, pour que `mic.pcm` et `system.pcm` aient exactement la même longueur. Une piste désactivée reste vide (longueur zéro) et n'est pas complétée.
- Les données arrivent dans un anneau sans verrou (SPSC) alimenté par le callback audio sans allocation ni verrou. Un compteur de dépassements (`overflows`) est tenu par piste et écrit dans le manifeste ; un dépassement émet `record_warning` avec `kind:"audio_overflow"`.
- La conversion légère de format d'échantillon (float ou entier vers s16) et le mélange stéréo vers mono s'exécutent sur la pile dans les callbacks audio, sans allocation ni verrou (l'écriture disque reste hors callback). Le rééchantillonnage à état vers 16 kHz mono s16le s'exécute sur le fil d'écriture de la session, avec un rééchantillonneur conservé d'un bloc à l'autre (pas de réinitialisation entre callbacks, pas de clic). Si la source fournit déjà 16 kHz mono s16le, la conversion est une copie directe. Sous Windows, le callback pousse les octets bruts horodatés dans l'anneau et la conversion stéréo/fréquence rejoint le rééchantillonnage sur le fil d'écriture.
- `record_levels` porte désormais `session_id` en plus de `elapsed_ms`, `mic_level`, `system_level`, émis toutes les 100 ms par session active. Blood ne confond plus les niveaux de deux sessions.

#### Manifeste `session.json`

Écrit dans `session_dir`, format JSON UTF-8 :

```json
{
  "version": 1,
  "session_id": "m12",
  "state": "recording",
  "reason": "",
  "started_at": 1798551000,
  "elapsed_ms": 12340,
  "duration_ms": 12340,
  "sample_rate": 16000,
  "channels": 1,
  "format": "s16le",
  "mic_enabled": true,
  "system_enabled": true,
  "mic_uid": "",
  "tracks": {
    "mic": {"bytes": 394880, "samples": 197440, "overflows": 0, "device_changes": 0},
    "system": {"bytes": 394880, "samples": 197440, "overflows": 0, "device_changes": 0}
  },
  "gaps": [{"track": "system", "start_sample": 16000, "end_sample": 24000}],
  "warnings": []
}
```

`state` vaut `recording`, `stopped`, `interrupted` ou `failed`. L'écriture est atomique : écrire `session.json.tmp`, `fsync`, renommer. Le manifeste est réécrit à chaque changement d'état, à chaque avertissement, et au moins une fois par seconde pendant l'enregistrement (avec `fsync` des fichiers PCM au même moment, période 500 ms à 1 s). `started_at` est l'heure epoch en secondes pour la reprise au lancement, `elapsed_ms` la durée vécue. Le helper ne lit pas le manifeste pour décider quoi que ce soit : Blood s'en sert pour la reprise et le diagnostic.

#### Capture micro

- **macOS** : HAL Core Audio sur le périphérique choisi (`AudioDeviceCreateIOProcIDWithBlock` et `AudioDeviceStart`, format natif du périphérique converti par le rééchantillonneur). Écoute des changements de périphériques (`kAudioHardwarePropertyDevices`, `kAudioHardwarePropertyDefaultInputDevice`) sur une file dédiée. Si le micro choisi disparaît ou si le démarrage échoue, la capture bascule sur le micro par défaut sans arrêter la session, incrémente `device_changes` et émet une fois par session `record_warning {kind:"mic_fallback", message:"Le micro choisi n'est plus disponible, le micro du système prend le relais."}`. Sans autorisation micro, `record_warning {kind:"mic_unavailable"}` et la piste micro reste du silence aligné (ou vide si `mic_enabled` faux). Revenir au micro choisi s'il réapparaît n'est pas exigé.
- **Windows** : WASAPI en mode partagé événementiel (`IAudioClient::Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, ...)`, poignée d'événement, fil de capture `WaitForSingleObject`). Format mixte du périphérique converti par le rééchantillonneur. Un `IMMNotificationClient` suit les changements de périphérique : si le périphérique choisi est débranché ou invalide, bascule sur le micro par défaut sans arrêter la session, `device_changes` incrémenté et `mic_fallback` émis une fois. Le choix par UID reste prioritaire, avec repli immédiat sur le défaut.

#### Capture du son du système

- **macOS** : `AudioHardwareCreateProcessTap` avec `CATapDescription` stéréo global privé non muet (comme aujourd'hui), agrégat privé et IOProc, mais alimenté par l'horloge commune de la session et rattaché aux sessions qui demandent `system_enabled`. En cas de changement de sortie par défaut, détruire et recréer le tap et l'agrégat sans fermer les fichiers ; le trou de la reconstruction est comblé par la règle des trous. Sans autorisation, `system_unavailable` et piste système vide de silence aligné.
- **Windows** : boucle locale par processus en excluant l'arbre de processus de Plume (`AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK` avec `PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE`) quand le système l'expose (Windows 11 20348 et plus), sinon repli sur la boucle locale du point de rendu par défaut (`AUDCLNT_STREAMFLAGS_LOOPBACK`). Un fil de lecture attend les paquets avec un délai de 20 ms ; quand le point de rendu ne fournit plus de paquets (silence système), le fil synthétise du silence à partir de l'horloge QPC pour tenir l'alignement, dans la limite de 30 secondes consécutives sans paquet, puis note un trou dans le manifeste. Si aucun périphérique de rendu n'existe ou si l'ouverture échoue, `system_unavailable` et piste système vide de silence aligné. Les paquets restent horodatés par `pu64QPCPosition`.

#### Veille, interruption et prévention

- `prevent_sleep` garde son contrat (`enabled`). macOS : `IOPMAssertionCreateWithName` de type `kIOPMAssertionTypePreventUserIdleSystemSleep` (nom « Plume enregistre »), libéré sur `false` ou à la sortie. Windows : `SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED)` sur `true`, `ES_CONTINUOUS` sur `false`. Blood l'active dès qu'au moins une session d'enregistrement (dictée ou réunion) est active et le relâche quand il ne reste plus aucune session.
- **Veille manuelle** (menu Pomme, fermeture du capot, menu Windows) : le helper écoute `NSWorkspaceWillSleepNotification` sous macOS et `PowerRegisterSuspendResumeNotification` (notification `DEVICE_NOTIFY_CALLBACK`, événement `PBT_APMSUSPEND` signalé au moteur) sous Windows, avec `powrprof` ajouté à `scripts/build-native-win.ps1` ; une fenêtre de message cachée ne reçoit pas les diffusions `WM_POWERBROADCAST`. Pour chaque session active : arrêter les sources, vider les files, `fsync`, compléter les pistes sur la même longueur, écrire le manifeste avec `state:"interrupted"`, `reason:"sleep"`, puis émettre `{"event":"record_interrupted","session_id":"...","reason":"sleep","elapsed_ms":...,"mic_bytes":...,"system_bytes":...}`. La session est ensuite considérée finalisée : `record.stop` sur son identifiant rend les dernières valeurs (`interrupted:true, reason:"sleep"`). Blood route l'événement vers la session concernée et clôt la dictée ou la réunion avec une notice « Enregistrement interrompu par la mise en veille. », en conservant l'audio. Pour une réunion, Blood la passe en `recorded` avec un `halted` non vide (« Enregistrement interrompu par la mise en veille. ») et pose `recovery_id` si aucun n'est déjà en attente ; aucun essai `meeting_resume` n'est ajouté automatiquement, la transcription suit la modale ou le bouton « Reprendre la transcription ».
- **Sortie normale** : `shutdown_runtime` envoie `record.stop` pour chaque session active avant de fermer le helper. Si la fermeture de stdin précède la réponse, le helper finalise comme une interruption avec `reason:"exit"` et écrit le manifeste avant de quitter.

#### Dictée pendant une réunion et mode micro seul

- Blood supprime le refus mutuel entre dictée et réunion : `start_dictation` fonctionne quand `rec_active` est vrai (session `d<id>`), et `start_meeting` fonctionne quand `dict_phase == 1` (session `m<id>`). Les états Blood restent distincts (`dict_phase` et `rec_active`) ; `escape_monitor` reste lié à la dictée ; `prevent_sleep` est piloté par une fonction unique `update_prevent_sleep(mut s)` appelée après chaque démarrage et arrêt, y compris dans `on_dict_start` et `on_meet_start` quand la réponse positive arrive, et comparée à `s.prevent_sleep_on` pour n'envoyer la commande qu'au changement.
- Les événements `record_levels` et `record_warning` sont routés par `session_id` : `d<id>` vers la dictée, `m<id>` vers la réunion. Un avertissement sans identifiant connu tombe dans le statut général.
- `pkg/app/settings.blood` ajoute `pub meeting_mic_only: bool = false`, lu et écrit sous la clé `meeting_mic_only` (`"1"`/`"0"`, défaut `false`). `start_meeting` envoie `system_enabled = !s.settings.meeting_mic_only` et crée la réunion avec `has_system: !s.settings.meeting_mic_only`. `on_meet_start` conserve ce choix. Le réglage apparaît dans Réglages › Réunions, ligne « Micro seulement », description « N'enregistre que le micro, sans le son du système. », avec un interrupteur (`setting:toggle:meeting_mic_only`) ; le changer pendant un enregistrement ne modifie pas la session en cours.
- Le message d'erreur `already_recording` n'est plus utilisé. Le helper répond `session_exists` seulement pour un doublon exact de `session_id`.

### 5.3 Reprises et essais persistés

#### Table `retries`

Nouvelle table créée par `store_init` dans `SCHEMA` :

```sql
CREATE TABLE IF NOT EXISTS retries (
  kind TEXT NOT NULL,
  id INTEGER NOT NULL,
  part INTEGER NOT NULL DEFAULT 0,
  at_ms INTEGER NOT NULL DEFAULT 0,
  attempt INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (kind, id, part)
);
```

Fonctions dans `pkg/app/store.blood` :

- `pub fn load_retries(path: str) -> Vec<RetryItem>` (ordre stable : `at_ms`, `kind`, `id`, `part`) ;
- `pub fn save_retry(path: str, item: RetryItem) -> bool` (`INSERT ... ON CONFLICT DO UPDATE`) ;
- `pub fn delete_retry_row(path: str, kind: str, id: u64, part: u64) -> bool` ;
- `pub fn clear_retries(path: str) -> bool`.

`RetryItem` reste défini dans `pkg/app/state.blood`, dans le même namespace `app` que `store.blood`. `state.blood` ne dépend pas de `store.blood`, donc il n'y a pas de cycle d'import ; `store.blood` ne doit pas dépendre d'`actions.blood`.

- `add_retry`, `drop_retry` et toute mise à jour d'`at_ms`/`attempt` écrivent la ligne en base (les fonctions reçoivent déjà `mut s: AppState` ; `add_retry`/`drop_retry` prennent `needs { std.sys.Fs }`). `add_retry` fait un `save_retry`, `drop_retry` un `delete_retry_row`.
- Au démarrage, `initialize_runtime` charge `s.retries = load_retries(s.db)` avant `act_schedule_resume` (qui complète avec les essais déduits de l'état des dictées et réunions).
- `process_retries` ne retire plus les essais dus avant de les exécuter. Il sélectionne les essais dus, les laisse dans `s.retries`, appelle `run_retry`. Un essai est retiré seulement par `drop_retry` (succès, abandon) ou remplacé par un `add_retry` avec une nouvelle échéance (échec temporaire, nouvelle tentative). Si `run_retry` ne consomme pas l'essai (condition non remplie, helper absent), `process_retries` replace son échéance à `now + 5000` par `add_retry` pour éviter une boucle serrée, sans le perdre. Un essai consommé par un envoi (`dict_send`, `meeting_send`, `meeting_poll`, `summary`, `export`) est retiré au moment où la requête part, car la réponse ajoute le nouvel essai ; si la requête ne part pas, l'essai reste.
- Pour rendre la règle testable, `run_retry` rend un booléen `consumed: bool` (vrai si l'essai a été traité ou reprogrammé explicitement ; faux si rien n'a été fait). `process_retries` applique la règle ci-dessus selon ce booléen.

#### Reprise proposée au lancement

- Au démarrage, une réunion laissée `status == "recording"` avec de l'audio (`mic.pcm` et `system.pcm` totalisant au moins 128 octets, `mic_len + sys_len >= 128`) n'est plus relancée automatiquement. `act_schedule_resume` traite d'abord ces réunions (`status == "recording"`) par `detect_interrupted_meeting`, sans ajouter d'essai automatique et sans les faire retomber dans la branche `recorded`. `finalize_interrupted_meeting` devient `detect_interrupted_meeting` : elle clôt la réunion (`status: "recorded"`, `duration_ms` calculé sur la plus longue piste, `halted: "Enregistrement interrompu."`) et mémorise l'identifiant dans `AppState.recovery_id` s'il est encore vide (premier trouvé ; les autres, s'il y en a, portent le même `halted` et restent accessibles par le bouton « Reprendre la transcription »). Une réunion `recording` sans audio reçoit `halted: "Enregistrement interrompu, aucun audio"`, sans reprise proposée.
- `AppState` ajoute `pub recovery_id: u64 = 0u64`. Dans `shell_plume`/`draw_app`, si `recovery_id != 0` et que l'identifiant existe, une modale de reprise s'affiche au-dessus de l'écran courant : titre « Reprendre une réunion interrompue », texte « La réunion « ${titre} » s'est arrêtée sans se terminer (${durée} d'audio). Veux-tu la transcrire maintenant ? », boutons secondaires « Ignorer » (`recovery:ignore`) et primaire « Traiter » (`recovery:process`).
  - `recovery:process` : efface `recovery_id`, efface `halted` de la réunion, ajoute `meeting_resume` pour la réunion (`now`) et affiche « Transcription de la réunion en cours… ».
  - `recovery:ignore` : efface `recovery_id`, écrit `halted: "Reprise ignorée"` sur la réunion, sans nouvel essai. L'utilisateur peut ensuite la relancer depuis le détail.
- Une réunion `recorded` non transcrite avec `halted` vide (reprise classique après arrêt propre ou import) garde le comportement actuel de reprise automatique ; une réunion interrompue passée par `recovery:ignore` porte `halted`, donc n'est pas relancée.
- Le détail d'une réunion non transcrite avec `halted` non vide affiche un bouton « Reprendre la transcription » (`meeting:resume:<id>`) : il vide `halted`, remet `next_try_at` à 0 et ajoute `meeting_resume` à `now`. La liste des réunions garde son bouton « Renvoyer » pour les réunions en attente ou arrêtées.

#### `max_mb` et découpage

- `pkg/core/audio.blood` ajoute des fonctions pures :
  - `pub fn effective_chunk_limits(server_kind: core.ServerKind, max_seconds: u64, max_mb: u64) -> (u64, u64)` : pour `.OpenAiCompatible`, rend `(max(max_seconds, 60), max_mb si > 0 sinon 300)` ; pour `.Dictee`, rend `(7200, 300)` (limites déclarées par le serveur) ;
  - `pub fn max_samples_for_bytes(max_mb: u64) -> u64` : `(max_mb * 1024 * 1024) / 2` (deux octets par échantillon s16le), moins une marge de 1 % pour l'en-tête FLAC ;
  - `pub fn fits_payload(encoded_bytes: u64, max_mb: u64) -> bool`.
- `prepare_meeting_parts` calcule `max_s` et `max_b` par `effective_chunk_limits`, borne la durée de chaque partie par `max_samples_for_bytes(max_b) / 16000` (arrondi inférieur, minimum 60 secondes), appelle `chunk_plan`, encode chaque partie en FLAC, puis vérifie `fits_payload(enc.len(), max_b)`. Si une partie dépasse malgré la borne (cas rare d'un FLAC peu compressible), recoupe cette plage en deux au milieu d'un silence via `chunk_plan` sur la plage, ou à défaut au milieu de la plage, et réessaie une fois ; si elle dépasse encore, arrête la réunion avec `halted: "Partie audio trop volumineuse pour la limite de ${max_b} Mo."`.
- Pour éviter de relire et mélanger toute la réunion dans `detect_me_for_part`, une nouvelle table créée dans `SCHEMA` mémorise les bornes de chaque partie :

```sql
CREATE TABLE IF NOT EXISTS meeting_part_ranges (
  meeting_id INTEGER NOT NULL,
  part INTEGER NOT NULL,
  start_sample INTEGER NOT NULL,
  end_sample INTEGER NOT NULL,
  PRIMARY KEY (meeting_id, part)
);
```

  `store.blood` ajoute `pub fn set_part_range(path, meeting_id, part, start_sample, end_sample) -> bool`, `pub fn get_part_range(path, meeting_id, part) -> Option<(u64, u64)>`, `pub fn clear_part_ranges(path, meeting_id) -> bool` (appelé quand on efface les parties d'une réunion, dans `delete_meeting` et avant une nouvelle préparation). `prepare_meeting_parts` appelle `clear_part_ranges` avant de réécrire les parties puis enregistre la plage de chaque partie. `detect_me_for_part` lit la plage dans la table et ne lit que les octets `start*2..end*2` des deux fichiers ; si la table n'a pas de plage pour cette réunion (ancienne réunion), elle garde l'ancien calcul en repli. `detect_me_windows` reçoit les tranches et calcule les fenêtres RMS sur ces tranches, sans mélange de la réunion entière ; la règle de `core.detect_me_label` ne change pas.

#### Import

- `start_import` vérifie `core.validate_server_url(s.settings.audio_url.trim())` avant de créer la réunion et d'appeler le helper. Si l'URL est invalide, elle n'ôte rien, n'extrait rien et affiche « Règle le serveur audio dans les réglages. » (ton 2).
- `start_import` refuse si `s.rec_active || s.rec_starting || s.dict_phase == 1` : affiche « Arrête l'enregistrement avant d'importer un fichier. » (ton 2) et ne crée pas de réunion.
- `on_import` : en cas d'échec (`ok` faux), supprime le dossier audio créé (`meeting_audio_dir`), vide `audio_dir` et `has_system` de la réunion, marque `halted` avec le message existant enrichi de la liste des formats acceptés (« Format non reconnu. Utilise un fichier audio ou vidéo courant (WAV, M4A, MP3, MP4, MOV, FLAC). »), et ne laisse aucun fichier partiel. En cas de succès, vérifie encore l'URL audio : si elle est devenue invalide pendant l'extraction, la réunion reste `recorded` avec `halted: "Adresse du serveur audio invalide. Règle-la puis reprends la transcription."` (l'audio est conservé) au lieu de lancer un essai.
- `on_import` ne relance pas d'extraction et ne crée pas de doublon de réunion.
- La zone de dépôt et le bouton Importer sont désactivés visuellement et refusent l'action pendant un enregistrement (même garde dans `handle_action` et `start_import`).

#### Causes d'arrêt explicites

- Les libellés `core.halt_reason_label` couvrent déjà `Unauthorized`, `FileRejected` et `PayloadTooLarge`. La liste des réunions affiche désormais la cause sous le titre quand `m.halted` n'est pas vide (ligne secondaire tronquée à 80 octets sur frontière UTF-8, suivie du badge « Transcription arrêtée ») et le détail l'affiche dans la notice existante. Un test Blood vérifie que `halt_reason_label(.Unauthorized)`, `.FileRejected` et `.PayloadTooLarge` sont non vides et repris tels quels par `on_meeting_send` et `on_meeting_poll` (test sur la fonction pure `core.halt_reason_label` et sur l'écriture de `halted` par `halt_meeting`).
- Le message générique `.Failed` d'une tâche distante n'écrase pas la cause : il est affiché tel quel s'il est présent, sinon « Échec de la transcription ».

### 5.4 Vérification du lot C

- Tests Blood : `effective_chunk_limits`, `max_samples_for_bytes`, `fits_payload` ; `load_retries`/`save_retry`/`delete_retry_row` (base temporaire, aller-retour, remplacement d'une ligne existante) ; `process_retries` conserve un essai non consommé et le reprogramme ; `detect_interrupted_meeting` remplit `recovery_id` sans ajouter d'essai ; `recovery:process` et `recovery:ignore` ; `meeting_mic_only` défaut et sauvegarde ; `start_import` refuse URL invalide et enregistrement en cours ; `on_import` échec nettoie le dossier ; `detect_me_for_part` lit seulement la tranche enregistrée (vérifié par des tailles de fichiers factices et une table de plages) ; `on_clip_set` et `on_paste` du lot A restent verts.
- Tests manuels natifs (script JSON lines comme dans `native/README.md`) :
  - deux `record.start` concurrents (réunion et dictée), vérifier deux dossiers avec `session.json`, `record.stop` par `session_id`, `record_levels` distincts ;
  - trou forcé en suspendant le périphérique ou en débranchant le micro pendant un enregistrement, vérifier longueurs égales de `mic.pcm` et `system.pcm` et présence du trou dans le manifeste ;
  - mise en veille pendant un enregistrement, vérifier `record_interrupted` et `state:"interrupted"` ;
  - fermeture de stdin en pleine session, vérifier `session.json` finalisé et fichiers `fsync` ;
  - deux sessions micro simultanées sur la même machine (réunion + dictée) sans émission `already_recording` ;
  - option micro seul dans Réglages › Réunions, vérifier `system.pcm` vide et absence d'avertissement système.
- Geste dans Plume.app : dicter pendant une réunion, vérifier que la dictée est transcrite et collée sans toucher à la réunion ; quitter pendant un enregistrement puis relancer, vérifier la modale de reprise.

## 6. Lot D : détection

### 6.1 Défauts actuels

- Sous Windows, la détection enumère aussi les sessions des points de rendu (`eRender`) : un lecteur vidéo ou un jeu qui émet du son déclenche une notification de réunion.
- `classify_app` ne reconnaît que les identifiants de bundle macOS et quelques noms nus : `Teams.exe`, `ms-teams.exe`, `Zoom.exe`, `CiscoCollabHost.exe`, `brave.exe`, `vivaldi.exe`, `opera.exe` tombent en `kind: "other"` et ne sont jamais détectés.
- Une seule notification à la fois (`detect_ident` scalaire) : si Teams puis Zoom sollicitent le micro ensemble, la seconde est ignorée. `detect_ident` n'est pas vidé quand la session se termine (`SessionEnded`), donc une notification morte bloque toutes les suivantes.
- La notification Windows est une info-bulle de zone de notification sans boutons : impossible de choisir « Enregistrer », « Ignorer » ou « Ne plus demander » sans ouvrir l'application.
- Le polling de détection continue même quand la détection est désactivée si un événement tardif arrive ; les réglages qui désactivent la détection ne coupent pas immédiatement le détecteur.

### 6.2 Hôte Windows : détection limitée au micro et arbre exclu

- `list_audio_apps_json` n'énumère que les points de capture actifs (`EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE)` et le point de capture par défaut), plus aucun point `eRender`.
- Sur un point de capture, `collect_sessions_on_endpoint` ne retient que les sessions dont l'état est `AudioSessionStateActive`, dont le PID n'appartient pas à l'arbre de Plume, et qui ne sont pas la session système (`IAudioSessionControl2::IsSystemSoundsSession` vrai est exclu). L'arbre de Plume comprend le PID du helper, son père (Plume.exe), et jusqu'à 8 générations de parents via `CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)`.
- `bundle_id` reste le nom d'exécutable en minuscules (`"teams.exe"`, avec extension), `name` le nom sans extension (« Teams »), `pid` le PID.
- Sous macOS, `listMicProcesses` exclut déjà le helper ; ajouter l'exclusion de la chaîne des processus parents du helper (remontée des PID parents par `sysctl` avec `KERN_PROC_PID`, jusqu'à 8 générations) pour ne pas détecter Plume elle-même si l'application utilisait le micro. Windows fait de même avec `CreateToolhelp32Snapshot`.
- Tant que `detect.start` est actif, les helpers macOS et Windows émettent `mic_processes` à chaque tick de 500 ms, même si la liste n'a pas changé, pour que le seuil `min_duration_ms` de Blood puisse déclencher sans dépendre d'un autre événement ; `detect.stop` arrête le tick et aucune émission n'a lieu quand la détection est inactive.

### 6.3 Classification des exécutables Windows

`core.classify_app(bundle_id, name)` (dans `pkg/core/detect.blood`) compare `bid` (minuscules, sans espace) et `nm` (minuscules) :

| Application | `bundle_id` reconnus (préfixe ou égal) | `name` reconnus | `kind` | `label` |
| --- | --- | --- | --- | --- |
| Teams | `com.microsoft.teams`, `ms-teams.exe`, `teams.exe` | `teams`, `microsoft teams` | `teams` | Teams |
| Zoom | `us.zoom.`, `zoom.exe` | `zoom` | `zoom` | Zoom |
| Webex | `com.cisco.webex`, `webex.exe`, `ciscocollabhost.exe`, `atgcfhost.exe` | `webex`, `ciscocollabhost`, `atgcfhost` | `webex` | Webex |
| Slack | `com.tinyspeck.slackmacgap`, `com.slack.slack`, `slack.exe` | `slack` | `slack` | Slack |
| Discord | `com.hnc.discord`, `discord.exe` | `discord` | `discord` | Discord |
| Chrome | `com.google.chrome`, `chrome.exe` | `chrome`, `google chrome` | `browser` | Chrome |
| Edge | `com.microsoft.edgemac`, `msedge.exe` | `edge`, `microsoft edge` | `browser` | Edge |
| Firefox | `org.mozilla.firefox`, `firefox.exe` | `firefox`, `mozilla firefox` | `browser` | Firefox |
| Brave | `com.brave.browser`, `brave.exe` | `brave`, `brave browser` | `browser` | Brave |
| Opera | `com.operasoftware.opera`, `opera.exe` | `opera` | `browser` | Opera |
| Vivaldi | `com.vivaldi.vivaldi`, `vivaldi.exe` | `vivaldi` | `browser` | Vivaldi |
| Arc | `company.thebrowser.browser`, `arc.exe` | `arc` | `browser` | Arc |
| Chromium | `org.chromium.chromium`, `chromium.exe` | `chromium` | `browser` | Chromium |
| Safari | `com.apple.safari` | `safari` | `browser` | Safari |
| FaceTime | `com.apple.facetime` | `facetime` | `facetime` | FaceTime |

Les règles existantes non citées (par exemple les préfixes de bundle actuels) restent valables. Une application inconnue garde `kind:"other"` et pour libellé le nom sans extension, ou l'identifiant si le nom est vide.

### 6.4 Notifications concurrentes et actionnables

- `pkg/app/state.blood` remplace les cinq champs `detect_ident`, `detect_app`, `detect_kind`, `detect_body`, `detect_at_ms` par :

```blood
pub struct DetectNotice {
    pub ident: str = ""
    pub app: str = ""
    pub kind: str = ""
    pub at_ms: u64 = 0u64
}
```

  et `pub detect_notices: Vec<DetectNotice> = []` dans `AppState`. Toutes les références aux anciens champs sont retirées.
- Fonctions d'orchestration (dans `actions.blood`, publiques pour les tests) :
  - `pub fn add_detect_notice(mut s: AppState, ident: str, app: str, kind: str, at_ms: u64) -> bool` : refuse (« rend faux ») si une notification du même `kind` est déjà présente, sinon l'ajoute et rend vrai ;
  - `pub fn find_detect_notice(s: AppState, ident: str) -> Option<DetectNotice>` ;
  - `pub fn remove_detect_notice(mut s: AppState, ident: str) -> Option<DetectNotice>` ;
  - `pub fn remove_detect_notices_for_kind(mut s: AppState, kind: str)` ;
  - `pub fn clear_detect_notices(mut s: AppState)` (appelle `native_notifications_clear` pour chaque identifiant puis vide la liste) ;
  - `pub fn has_detect_notice_kind(s: AppState, kind: str) -> bool`.
- `notify_meeting_detected` : un appel par action `DetectAction.Notify`. Elle refuse seulement si une réunion ou une dictée est en cours (`rec_active || rec_starting || dict_phase == 1`). Sinon elle crée un identifiant unique `d${next_id}`, appelle `add_detect_notice` (ignore si le même `kind` est déjà notifié), et appelle `native_notify_meeting(ident, core.notification_title(app.label), "Enregistrer cette réunion ?")`. Aucun plafond arbitraire n'est imposé : deux applications différentes présentes en même temps produisent deux notifications distinctes.
- `handle_native_action` pour `notif:<ident>:<verb>` cherche la notification par `ident` avec `find_detect_notice`. Si elle est inconnue ou expirée, ignore l'action. Sinon :
  - `record` : retire la notification cliquée, appelle `clear_detect_notices` pour solder les autres (l'enregistrement démarre), et lance `start_meeting(app)` si aucune réunion n'est active.
  - `ignore` : retire la notification cliquée, appelle `core.ignore_current(det, kind)` sur le détecteur boxé.
  - `never` : retire la notification cliquée, mute le `kind` dans le détecteur et dans `settings.detect_muted`, sauvegarde les réglages, et retire toute autre notification du même `kind`.
  - `click` : retire la notification cliquée et affiche Plume (`act_show_plume`), sans lancer d'enregistrement.
- À `DetectAction.SessionEnded { kind }`, Blood appelle `remove_detect_notices_for_kind` et réinitialise `ignored` dans le cœur comme aujourd'hui, si bien qu'une notification dont la session est finie disparaît de la liste (l'utilisateur peut encore cliquer la bannière système, l'action sera ignorée proprement) et ne bloque plus une future session.
- Quand une session d'enregistrement démarre (réunion ou dictée), Blood appelle `clear_detect_notices` car les notifications de réunion ne sont plus pertinentes.
- Côté Blood, la désactivation de la détection (`setting:toggle:detect`, chargement des réglages) appelle `act_set_detect(mut s, false)` qui envoie `detect.stop`, vide `detect_apps` et appelle `clear_detect_notices` ; un événement `mic_processes` reçu après coup est ignoré (`if !s.detect_listening { return }` dans le gestionnaire d'événement) et `run_detect_poll` ne tourne que si `s.detect_listening` est vrai. La réactivation repart d'un détecteur neuf et vide `detect_apps`.

### 6.5 Notification Windows avec boutons

Dans `pkg/app/win/app_native_win.c`, `plume_app_notify_meeting` n'utilise plus l'info-bulle de la zone de notification : elle affiche une fenêtre native sans activation (`WS_POPUP`, `WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST`, sans vol de focus), placée en bas à droite de l'écran de travail, avec le titre, le corps et trois boutons « Enregistrer », « Ignorer », « Ne plus demander », plus un clic sur le corps qui vaut « click ». La fenêtre se ferme au bouton, après 10 secondes sans action, ou lors d'un nouvel appel pour le même identifiant. Chaque action pousse la même chaîne que macOS (`notif:<ident>:record`, `notif:<ident>:ignore`, `notif:<ident>:never`, `notif:<ident>:click`) via `plume_push_action`, puis se ferme. Les couleurs et la police reprennent celles de la pastille Windows (fond sombre, texte clair, police Segoe UI). `plume_app_notify` (notifications simples) et `plume_app_notify_meeting` restent appelables sans fenêtre principale visible. En cas d'échec de création de la fenêtre, repli sur l'info-bulle existante pour ne pas perdre le message. La fenêtre ne doit pas apparaître dans la barre des tâches et ne doit pas prendre le focus (l'utilisateur peut continuer à taper).

### 6.6 Vérification du lot D

- Tests Blood : `classify_app` pour chaque ligne du tableau Windows et les cas macOS existants, inconnu en `other` ; `add_detect_notice` dédoublonne par `kind`, `remove_detect_notice`, `remove_detect_notices_for_kind`, `clear_detect_notices`, `has_detect_notice_kind` ; scénario à deux applications (deux notices distinctes, `record` sur l'une efface l'autre) ; `SessionEnded` retire la notice ; action sur un identifiant inconnu ignorée ; `act_set_detect(false)` vide la liste et ignore un événement tardif.
- Manuel Windows : lancer Teams puis Zoom en appel simultané, vérifier deux fenêtres de notification avec boutons, cliquer « Enregistrer » sur l'une, vérifier que l'autre se ferme et que la réunion démarre ; lire une vidéo sans micro, vérifier l'absence de notification ; cliquer « Ne plus demander », vérifier que l'application n'est plus proposée ; vérifier que la fenêtre ne prend pas le focus.
- Manuel macOS : même scénario de notifications concurrentes et d'actions.

## 7. Contrats JSON récapitulatifs

| Commande | Champs ajoutés ou modifiés | Réponse |
| --- | --- | --- |
| `target.capture` | nouvelle commande | `target` opaque ou `error:"no_target"` |
| `paste.text` | `target` (facultatif), `restore` (défaut vrai) | `pasted`, `reason`, `restored`, `left_text` |
| `clipboard.set_text` | inchangé | `ok`, `change_count` |
| `hotkey.register` | comportement atomique, conflits `hotkey_conflict` / `hotkey_taken`, erreur `accessibility` | `slot`, `key_code`, `modifiers` |
| `escape.monitor` | Échap nue consommée seulement si actif | `enabled`, `accessibility`, `global` |
| `record.start` | `session_id` (facultatif), sessions concurrentes | `session_id` |
| `record.stop` | `session_id` (facultatif, vide = toutes) | `session_id`, `elapsed_ms`, `duration_ms`, `mic_bytes`, `system_bytes`, `interrupted`, `reason`, `already_stopped` |
| `record_levels` (événement) | `session_id` | |
| `record_warning` (événement) | `session_id` (facultatif), `kind` inclut `audio_overflow` | |
| `record_interrupted` (événement) | nouveau | `session_id`, `reason`, `elapsed_ms`, `mic_bytes`, `system_bytes` |
| `detect.start` / `detect.stop` | Windows : micro seul, arbre Plume exclu | `{}` |
| `mic_processes` (événement) | `bundle_id` = exécutable minuscule Windows ; exclut Plume | |

Aucune variable d'environnement supplémentaire n'est posée par Blood au lancement du helper : le protocole JSON lines reste la seule voie d'échange.

## 8. Fichiers touchés et ordre de livraison

| Fichier | Lots | Nature |
| --- | --- | --- |
| `pkg/core/paste.blood` (nouveau) | A | décision de collage et libellés |
| `pkg/core/audio.blood`, `pkg/core/audio_tests.blood` | C | limites de découpage |
| `pkg/core/detect.blood`, `pkg/core/detect_tests.blood` | D | classification Windows |
| `pkg/core/dictation.blood`, `pkg/core/dictation_tests.blood` | B | libellés d'erreur de raccourci, titre de capture |
| `pkg/app/helper.blood`, `pkg/app/helper_tests` (dans `helper.blood`) | A, B, C | requêtes JSON, sérialisation cible |
| `pkg/app/state.blood` | A, B, C, D | `clip_target`, `hotkey_slot`, `recovery_id`, `detect_notices`, sessions |
| `pkg/app/store.blood` | C | tables `retries`, `meeting_part_ranges`, fonctions |
| `pkg/app/settings.blood` | C | `meeting_mic_only` |
| `pkg/app/actions.blood`, `pkg/app/actions_tests.blood` | A, B, C, D | orchestration et tests |
| `pkg/app/screens.blood` | A (modale reprise), B, C, D | libellés, bouton Reprendre, ligne cause, interrupteur micro seul |
| `pkg/app/platform.blood` | B, C, D | textes selon plateforme |
| `pkg/app/native.blood`, `pkg/app/mac/app_native.m`, `pkg/app/win/app_native_win.c` | D | toast Windows avec boutons |
| `native/plume-native.m` | A, B, C | cible/collage, tap, moteur audio, veille, détection |
| `native/win/paste_win.c` (extrait de `ui_win.c`), `native/win/hotkey_win.c` (extrait), `native/win/audio_win.c` (moteur audio), `native/win/main.c`, `native/win/common.*` si besoin | A, B, C, D | mêmes primitives Windows |
| `scripts/build-native.sh`, `scripts/build-native-win.ps1` | A, B, C | framework `CoreAudio` déjà lié, ajout `powrprof` pour la veille Windows, liste des sources `native/win/*.c` |
| `native/README.md` | A, B, C, D | protocole et vérifications manuelles |
| `docs/contracts.md`, `docs/app-native.md` | A, B, C, D | contrats mis à jour |
| `THIRD_PARTY_NOTICES.md` (nouveau) | tous | avis MIT de `hex` |
| `scripts/find-secrets.sh`, `scripts/verify.sh` | 0 | recherche de clés limitée à `PLUME_DATA_DIR` quand il est défini |

L'ordre conseillé est A, B, C, D, chaque lot en commit séparé et vérifié avant le suivant, car C et D s'appuient sur les fils dédiés et le filtrage d'événements introduits en A et B. Les lots restent indépendants sur le plan des réglages et des tables.

## 9. Avis de licence tierce

Plume reprend des idées et des portions de code de `hex` (`https://github.com/anomalyco/hex`, branche `blood`), publié sous licence MIT, copyright 2026 Christopher Langton. Un fichier `THIRD_PARTY_NOTICES.md` est ajouté à la racine du dépôt avec :

- le texte complet de la licence MIT de `hex`, y compris la ligne de copyright ;
- l'indication des fichiers de Plume adaptés (`native/plume-native.m`, `native/win/audio_win.c`, `native/win/paste_win.c`, `native/win/hotkey_win.c`, `pkg/core/paste.blood`, règles de détection et de raccourci) et la nature de l'adaptation ;
- une note indiquant que les fichiers concernés restent distribués sous la licence de Plume et que l'avis s'applique aux portions reprises ;
- le lien vers le dépôt de `hex` et la référence de licence.

Le dépôt n'a pas de `README.md` à la racine : l'avis est mentionné dans `docs/app-native.md` (une ligne de renvoi) et dans `THIRD_PARTY_NOTICES.md`. Aucun en-tête de licence n'est ajouté dans les fichiers de code pour ne pas alourdir les sources ; l'avis fichier suffit.

## 10. Critères d'acceptation

1. Une dictée se colle dans l'application où elle a été lancée même si l'utilisateur change de fenêtre ; le presse-papiers d'origine est restauré quand il n'a pas changé ; un presse-papiers protégé ou trop grand n'est jamais touché ; chaque échec affiche sa cause.
2. Les deux raccourcis fonctionnent, un refus n'écrase jamais l'ancien, un changement ne concerne que le créneau choisi, Échap nu n'arrête que la dictée en cours et n'est consommé que pendant ce temps.
3. Une dictée micro seul peut tourner pendant une réunion ; les pistes micro et système de chaque session ont la même longueur et une horloge commune ; la veille et la fermeture de stdin laissent des fichiers et un manifeste propres ; la reprise d'une réunion interrompue est proposée au lancement ; les essais survivent à un redémarrage ; `max_mb` borne réellement chaque partie ; l'import valide avant d'extraire et ne laisse pas de dossier vide ; le réglage micro seul est disponible.
4. Sous Windows, la détection ne réagit qu'au micro, exclut Plume, reconnaît tous les exécutables listés et affiche des notifications avec boutons ; sous macOS et Windows, plusieurs applications concurrentes sont notifiées sans perte et une session terminée retire sa notification.
5. `./scripts/verify.sh` (macOS) et `./scripts/verify-windows.ps1` (Windows) passent intégralement, y compris la recherche de clés sur le dossier de test. Les vérifications manuelles de chaque lot sont consignées dans `native/README.md` et dans la synthèse de livraison.
6. `THIRD_PARTY_NOTICES.md` contient la licence MIT de `hex` avec le copyright 2026 Christopher Langton.

## 11. Ce qui n'est pas repris de hex

- ASR local, modèles embarqués et suppression d'écho.
- Enregistrement automatique sans geste de l'utilisateur, arrêt automatique sur silence, lecture du calendrier.
- Six essais WASAPI successifs sans retour ni lecture du registre.
- Sondage à tampon d'une seconde comme chemin principal.
- Injection retardée pour le protocole RDP.
- Table spéciale de quatre terminaux pour la classification.
- Capsule Windows séparée : Plume garde sa pastille et sa fenêtre principale.
