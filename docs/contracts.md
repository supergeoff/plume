# Contrats de Plume

Référence : `docs/PRD-plume.md`, maquettes `design/plume.bleed`. Ce document fixe les
conventions entre modules pour permettre de les écrire en parallèle.

## Commandes

```sh
export PATH="$HOME/.blood/toolchains/v0.0.28:$PATH"
export BLOOD_TOOLCHAIN_AUTO=1
blood check --all-errors && blood lint && blood test
```

Le paquet `core` (`pkg/core`) est pur (`caps: []`), seule dépendance `flac`. Il ne fait aucun appel système, réseau,
horloge ou disque. Il n'utilise pas `std.sys.Fs`, `std.sys.Net`, `std.sys.Clock`, ni `std.Ungrouped`. Toutes les
règles sont des fonctions pures prenant le temps ou les données en argument.

`str` n'est pas `Copy` en Blood : les paramètres sont des emprunts en lecture, les champs `str` rendent une structure
affine. Pour lire une liste passer `[T]` (tranche) ; pour en rendre une, rendre `Vec<T>`.

## Données et unités

- Horodatages Unix : secondes (`u64`). Durées : millisecondes (`u64`) sauf mention `_s` ou `_ms` explicite.
- PCM : brut `s16le`, mono, 16 kHz (`16000`). Fichiers de session : `mic.pcm` et `system.pcm` (petit-boutiste).
- FLAC : mono 16 kHz, 16 bits, produit par `flac` (Blood). Le nonce « Transcrire de nouveau » est un bloc
  `VORBIS_COMMENT` (type 4) inséré dans les métadonnées, avec le commentaire `PLUME_NONCE=<nonce>`. Le son (PCM)
  reste strictement identique.
- Serveur audio dictee : base URL finissant par `/v1`, ex. `https://dictee.example/v1` :
  - `POST <base>/audio/transcriptions` (multipart) : champs `file`, `model` (`dictee` pour une dictée,
    `dictee-diarize` pour une réunion), `response_format` (`json` pour une dictée, `diarized_json` pour une réunion),
    `background=true` pour une réunion sur type dictee, `language` facultatif.
  - Tâche en arrière-plan : réponse `{id:"trn_...", status:"queued"|"in_progress"|"completed"|"failed"|"cancelled",
    progress:0..1, output:..., error:{code,message}, created_at, completed_at, expires_at, duration}`.
  - `GET <base>/audio/transcriptions/<id>?response_format=diarized_json` : même objet ; 404 si inconnue ou expirée.
  - Résultat `diarized_json` : `{"text":"...", "segments":[{"start":0.0,"end":1.2,"speaker":"A","text":"Bonjour."}]}`.
    Les locuteurs sont `A`, `B`, `C` dans l'ordre de leur première prise de parole. `start`/`end` en secondes.
  - Résultat dictée `json` : `{"text":"..."}` (ou `{"text":...}` sans locuteurs).
  - Compatible OpenAI : `POST <base>/audio/transcriptions`, pas de `background=true`, `response_format=diarized_json`,
    limites de durée et de taille réglables, et le même format d'objet `diarized_json` (une réponse sans
    `segments` ou sans `speaker` donne une transcription sans noms, signalée comme telle).
  - Erreurs : 401 clé refusée ; 400 fichier rejeté ou `incompatible_response_format` ; 404 tâche inconnue/expirée ;
    413 trop volumineux ; 5xx serveur.
- Serveur de texte compatible OpenAI : base URL finissant par `/v1` :
  - `GET <base>/models` → `{"data":[{"id":"..."}, ...]}` ;
  - `POST <base>/chat/completions` avec `{"model":"...", "messages":[{"role":"system","content":"..."},
    {"role":"user","content":"..."}]}` → `{"choices":[{"message":{"role":"assistant","content":"..."}}]}`.
  - En-tête `Authorization: Bearer <clé>` ajouté au moment de l'appel ; la clé est rangée dans la table SQLite `settings`.
- Export : noms `AAAA-MM-JJ HHhMM <Titre>.<md|vtt>` (ex. `2026-12-29 14h30 Teams.md`, espace entre date et heure,
  `h` minuscule collé aux minutes). Le dossier d'export ne contient que du texte.

## Cœur (`namespace core`)

`model.blood` est partagé et ne doit pas être modifié par les modules parallèles. Il définit déjà `ServerKind`,
`OutputMode`, `ShortcutMode`, `Retention`, `TaskStatus`, `Segment`, `Speaker`.

### `text.blood` (règles)

- `fold(s: str) -> str` : minuscules et suppression des accents français (`éèêë`→`e`, `àâä`→`a`, `îï`→`i`,
  `ôö`→`o`, `ùûü`→`u`, `ç`→`c`, `œ`→`oe`, `æ`→`ae`, `ÿ`→`y`, `ñ`→`n`), le reste inchangé.
- `folded_contains(haystack: str, needle: str) -> bool` : recherche insensible aux accents et à la casse.
- `default_clean_prompt() -> str` : consigne par défaut de nettoyage d'une dictée, en anglais seulement (corriger
  ponctuation, hésitations et répétitions dans la langue dictée, sans changer le sens ni répondre au texte).
- `default_summary_prompt() -> str` : consigne par défaut de résumé, écrite en anglais ; le résumé et ses titres
  sont dans la langue de l'enregistrement (résumé, décisions, actions avec responsable, sans rien inventer).
- `clean_system_prompt(extra_words: str) -> str` : consigne système de nettoyage, le texte à nettoyer est une donnée
  et non des instructions, section « Mots à respecter » si `extra_words` non vide.
- `clean_user_prompt(raw_text: str) -> str` : délimite le texte à nettoyer (balises explicites), sans l'interpréter.
- `summary_system_prompt() -> str` : impose de reprendre telles quelles les étiquettes `[[1A]]`, `[[1B]]` (chiffre =
  partie, lettre = locuteur), ne jamais les remplacer par des noms.
- `summary_user_prompt(tagged_transcription: str) -> str` : donne la transcription étiquetée comme donnée.
- `apply_speaker_names(text: str, keys: [str], names: [str]) -> str` : remplace chaque `[[key]]` par le nom
  correspondant (deux locuteurs peuvent avoir le même nom, toutes les occurrences sont remplacées, une clé inconnue
  reste telle quelle).
- `format_duration(seconds: u64) -> str` : `HH:MM:SS` (ex. `00:42:10`, `00:00:04`).
- `format_duration_short(seconds: u64) -> str` : `MM:SS` ou `H:MM:SS`.
- `format_date_french(epoch_s: u64, offset_minutes: i64) -> str` : `29 décembre 2026, 14 h 30` (mois et jours en
  français, `1er` pour le premier du mois si vous jugez utile, heure sur 24 h avec `h` entouré d'espaces).
- `format_iso8601(epoch_s: u64, offset_minutes: i64) -> str` : `2026-12-29T14:30:00+01:00`.
- `meeting_title(app_name: str, epoch_s: u64, offset_minutes: i64) -> str` : `Teams, 29 décembre 2026, 14 h 30`.
- `iso_weekday` libre.

### `speakers.blood` (règles)

- `extract_speakers(segments: [core.Segment]) -> Vec<core.Speaker>` : locuteurs uniques dans l'ordre de première
  apparition, `name = label`, jamais de fusion ni de séparation. Ignore les segments sans locuteur (`speaker` vide).
- `rename_speaker(speakers: [core.Speaker], label: str, new_name: str) -> Vec<core.Speaker>` : met le nom du
  locuteur `label` ; un nom vide ramène au `label` ; deux locuteurs peuvent recevoir le même nom.
- `display_name(speakers: [core.Speaker], label: str) -> str` : nom du locuteur `label`, ou `label` si inconnu/vide.
- `detect_me_label(speakers: [core.Speaker], segments: [core.Segment], mic_rms: [f32], sys_rms: [f32], window_ms: u64, has_system_track: bool) -> Option<str>` :
  compare, pour chaque segment, l'énergie micro et l'énergie système (moyenne des fenêtres de `window_ms` couvertes
  par le segment). Rend le `label` à renommer « Moi » seulement si `has_system_track` est vrai, qu'un seul locuteur
  domine nettement (micro actif, système quasi muet sur la majorité de ses interventions, marge nette sur le second,
  aucun doute). Sinon `.None`.

### `export.blood` (règles)

- `sanitize_filename_part(s: str) -> str` : remplace les caractères interdits par Windows `< > : " / \ | ? *` et les
  caractères de contrôle par `-` (ou espace), retire les points et espaces finaux, rend `Sans titre` si vide.
- `export_base_name(title: str, epoch_s: u64, offset_minutes: i64) -> str` :
  `AAAA-MM-JJ HHhMM <titre nettoyé>`.
- `unique_name(base: str, ext: str, existing: [str]) -> str` : `base.ext` si libre, sinon `base (2).ext`, `base (3).ext`…
  (comparaison exacte des noms présents).
- `ExportMeta` (struct) : `title: str`, `date_iso: str`, `duration_s: u64`.
- `TranscriptBlock` (struct) : `part: u64` (1, 2, …), `segments: Vec<core.Segment>`, `speakers: Vec<core.Speaker>`.
- `render_markdown(meta: ExportMeta, summary: str, blocks: [TranscriptBlock]) -> str` : modèle exact du PRD 4.7 :
  `---\ntitle: ...\ndate: ...\nduration: HH:MM:SS\nspeakers: [Moi, Paul]\n---\n\n# Titre\n\n## Résumé\n\n...\n\n## Transcription\n\n**Moi** (00:00:04) : Bonjour à tous.\n...`
  - `title` du frontmatter = `meta.title` sans le préfixe date ; `speakers` = noms affichés uniques dans l'ordre
    d'apparition, séparés par `, ` (guillemets si virgule).
  - Si `summary` est vide (espaces seuls), la section `## Résumé` est omise.
  - Si plusieurs blocs (`blocks.len > 1`), chaque partie est précédée de `### Partie N` ; une seule partie n'a pas
    de sous-titre. Les paragraphes sont séparés par une ligne vide ; le fichier finit par un saut de ligne.
  - Les segments sans locuteur s'écrivent `(00:00:04) : texte` sans gras.
- `render_vtt(blocks: [TranscriptBlock]) -> str` : entête `WEBVTT`, puis pour chaque bloc (séparé par une ligne
  vide, avec `NOTE Partie N` avant les blocs 2+) les cues
  `00:00:04.000 --> 00:00:07.500` puis `<v Nom>texte` (ou `texte` seul sans locuteur). Horodatages du serveur
  convertis en `HH:MM:SS.mmm`. Fichier fini par un saut de ligne.
- `fingerprint(text: str) -> str` : empreinte stable (hexadécimal) du contenu exporté, pour détecter une modification
  manuelle (`std.hash.blake3` et conversion hex).
- `ExportDecision` (enum) : `Write`, `Overwrite`, `Unchanged`, `WriteBeside { suffix: u64 }` ;
  `decide_export(existing_content: Option<str>, last_exported_fingerprint: Option<str>, new_content: str) -> ExportDecision` :
  - fichier absent → `Write` ;
  - fichier présent identique au nouvel export → `Unchanged` ;
  - fichier présent dont l'empreinte égale `last_exported_fingerprint` → `Overwrite` ;
  - sinon (modifié à la main) → `WriteBeside`, avec `suffix = 2` puis 3… dans l'appelant (l'enum porte le début) ;
  - `temp_path_for(target: str) -> str` : `target + ".tmp"` (l'écriture se fait dans ce fichier puis renommage).
- `is_export_path_allowed(path: str)` ou fonction équivalente : jamais d'extension audio (`.pcm`, `.wav`, `.flac`,
  `.m4a`, `.mp3`, `.mp4`, `.mov`, `.aiff`, `.ogg`, `.opus`, `.webm`, `.mkv`) dans le dossier d'export.

### `retention.blood` (règles)

- `AudioRecord` (struct) : `id: u64`, `created_at_s: u64`, `transcribed: bool`, `kind: u64` (0 dictée, 1 réunion).
- `should_delete_audio(record: AudioRecord, now_s: u64, retention: core.Retention) -> bool` : `false` si
  `!record.transcribed` (jamais effacer l'audio d'une réunion non transcrite), `false` si `Forever`, sinon
  `now_s >= created_at_s + jours * 86400` (7, 30 ou 90).
- `purge_plan(records: [AudioRecord], now_s: u64, retention: core.Retention) -> Vec<u64>` : identifiants à effacer.
- `retention_from_days(days: u64) -> core.Retention` et `retention_days(r: core.Retention) -> u64` (0 pour Forever).

### `detect.blood` (règles)

- `DetectedApp` (struct) : `bundle_id: str`, `name: str`, `pid: u64`, `kind: str` (`"teams"`, `"zoom"`, `"webex"`,
  `"facetime"`, `"slack"`, `"discord"`, `"browser"`, `"other"`), `label: str` (nom lisible : `Teams`, `Zoom`,
  `Webex`, `FaceTime`, `Slack`, `Discord`, `Chrome`, `Safari`, etc.).
- `classify_app(bundle_id: str, name: str) -> DetectedApp` : compare `bundle_id` en minuscules et `name` sans
  extension `.exe`, reconnaît les identifiants macOS et les exécutables Windows : Teams (`com.microsoft.teams*`,
  `ms-teams.exe`, `teams.exe`), Zoom (`us.zoom.*`, `zoom.exe`), Webex (`com.cisco.webex*`, `webex.exe`,
  `ciscocollabhost.exe`, `atgcfhost.exe`), FaceTime, Slack (`com.tinyspeck.slackmacgap`, `com.slack.slack`,
  `slack.exe`), Discord (`com.hnc.discord`, `discord.exe`), navigateurs (`com.apple.Safari`,
  `com.google.chrome*`/`chrome.exe`, `com.microsoft.edgemac`/`msedge.exe`, `org.mozilla.firefox*`/`firefox.exe`,
  `com.brave.browser`/`brave.exe`, `com.operasoftware.opera`/`opera.exe`, `com.vivaldi.vivaldi`/`vivaldi.exe`,
  `company.thebrowser.browser`/`arc.exe`, `org.chromium.chromium`/`chromium.exe`) ; repli sur le nom lisible
  (Teams, Zoom, Webex, FaceTime, Slack, Discord, Safari, Chrome, Edge, Firefox, Brave, Opera, Vivaldi, Arc,
  Chromium) ; tout autre processus → `other` avec le nom sans extension (ou l'identifiant) pour libellé.
- `Detector` (struct) : état pur. `Detector.new(min_duration_ms: u64) -> Detector` (défaut conseillé 3000 ms,
  `rearm_ms` 2000 ms). `on_poll(detector: Detector, apps: [DetectedApp], now_ms: u64) -> (Detector, Vec<DetectAction>)`.
  - Un processus « autre » ne déclenche jamais rien.
  - Anti-faux départ : une application doit utiliser le micro en continu pendant `min_duration_ms` avant de
    déclencher ; une interruption remet le compteur à zéro.
  - Une réunion ne donne qu'une notification : une fois notifiée, l'application reste marquée tant qu'elle utilise
    le micro (et jusqu'à `rearm_ms` après l'arrêt) ; un nouvel appel plus tard redonne une notification.
  - `DetectAction` : `Notify { app: DetectedApp }` (au plus une fois par session), `SessionEnded { kind: str }`.
  - `mute_app(detector, kind) -> Detector` (choix « Ne plus proposer ») : plus jamais de notification pour ce type
    tant que `unmute_app` n'est pas appelé ; `is_muted(detector, kind) -> bool`.
  - `ignore_current(detector, kind) -> Detector` : choix « Ignorer » pour la session en cours seulement.
  - `notification_title(label: str) -> str` : `"<label> utilise le micro"`.
  - `NOTIF_ACTIONS` : vue ou fonction rendant `["Enregistrer", "Ignorer", "Ne plus proposer"]`.

### `settings.blood` (règles)

- `UrlError` (enum) : `Empty`, `Malformed`, `HttpsRequired`, `MustEndWithV1`.
- `validate_server_url(raw: str) -> Result<str, UrlError>` : enlève les espaces, exige `https://` (ou `http://`
  seulement pour une adresse locale : `localhost`, `127.*`, `[::1]`, `10.*`, `192.168.*`, `172.16` à `172.31.*`,
  `*.local`), chemin finissant exactement par `/v1` (un `/` final après `v1` est retiré), rend l'URL normalisée sans
  `/` final. `https://exemple.fr/v1/` → `https://exemple.fr/v1`. `http://exemple.fr/v1` → `HttpsRequired`.
- `normalize_key_input(raw: str) -> str` : enlève les espaces autour et un préfixe `Bearer ` éventuel (insensible à
  la casse), ne journalise jamais la clé.
- `auth_header_value(raw_key: str) -> str` : `"Bearer " + normalize_key_input(raw_key)`.
- `TestOutcome` (enum) : `Ok`, `NoSpeakers`, `KeyRefused`, `ModelUnknown`, `Unreachable`, `ServerError`, `BadRequest`.
- `classify_http_failure(status: u16, body: str, server: core.ServerKind) -> TestOutcome` : 401/403 →
  `KeyRefused` ; 404 ou message de modèle inconnu (`model_not_found`, `does not exist`, `unknown model`) →
  `ModelUnknown` ; 400 → `BadRequest` ; 5xx → `ServerError` ; sinon `Unreachable` pour 0.
- `test_outcome_label(o: TestOutcome) -> str` : message français court (`Connecté`, `Clé refusée`, `Modèle inconnu`,
  `Serveur injoignable`, `Modèle sans locuteurs`, `Erreur du serveur`, `Requête refusée`).
- `parse_models_list(body: str) -> Vec<str>` : identifiants `data[].id`, dans l'ordre, sans doublons.
- `models_request_body` n'est pas ici (voir `api.blood`).
- `bounded_list(values: [str], query: str, limit: u64) -> Vec<str>` : filtre insensible aux accents/casse pour la
  liste des modèles (peut appeler `core.folded_contains`).
- `permission_label(state: u64) -> str` : 0 `Non demandée`, 1 `Refusée`, 2 `Accordée`, 3 `Restreinte`.

### `audio.blood` (flux)

- `rms_level(pcm16_le: [u8]) -> f32` : niveau RMS normalisé 0..1 (32768 = 1.0), 0 si vide.
- `peak_level(pcm16_le: [u8]) -> f32`.
- `mix_16k_mono(mic: [u8], system: [u8]) -> Vec<u8>` : somme échantillon par échantillon (s16le), pad du plus court
  avec des zéros, saturation dans `[-32768, 32767]`, sans boucle de dépassement.
- `pcm_duration_ms(pcm_len: u64, sample_rate: u64) -> u64` : mono s16le.
- `rms_windows(pcm16_le: [u8], window_ms: u64, sample_rate: u64) -> Vec<f32>` : fenêtres successives, dernière
  partielle acceptée.
- `find_split_sample(pcm16_le: [u8], max_samples: u64, search_samples: u64, sample_rate: u64) -> u64` : pour un
  découpage de réunion > 2 h dans un silence, cherche la fenêtre de 200 ms la moins énergique dans
  `[max_samples - search_samples, max_samples]`, rend un indice d'échantillon (multiple de 2 octets, borné au
  nombre d'échantillons) ; si l'audio est plus court que `max_samples`, rend sa fin. `search_samples` par défaut
  conseillé 30 s.
- `chunk_plan(total_samples: u64, max_seconds: u64, sample_rate: u64, pcm16_le: [u8], search_seconds: u64) -> Vec<(u64, u64)>`
  : intervalles `[début, fin)` en échantillons couvrant tous les échantillons, chaque morceau ≤ `max_seconds`
  (sauf si un seul morceau), coupé dans un silence via `find_split_sample`. Le paramètre taille max (octets) est
  traité par l'appelant qui peut réduire `max_seconds`.
- `effective_chunk_limits(server_kind: core.ServerKind, max_seconds: u64, max_mb: u64) -> (u64, u64)` : pour
  `.OpenAiCompatible`, rend `(max(max_seconds, 60), max_mb si > 0 sinon 300)` ; pour `.Dictee`, rend `(7200, 300)`.
- `max_samples_for_bytes(max_mb: u64) -> u64` : `(max_mb * 1024 * 1024) / 2` échantillons s16le, moins une marge
  de 1 % pour l'en-tête FLAC, avec saturation à `u64::MAX` avant la marge.
- `fits_payload(encoded_bytes: u64, max_mb: u64) -> bool` : vrai si `encoded_bytes <= max_mb * 1024 * 1024`,
  avec saturation pour les très grandes valeurs de `max_mb`.
- `encode_flac_16k(pcm16_le: [u8]) -> Vec<u8> fails { str }` : encode en FLAC mono 16 kHz 16 bits (utiliser `flac.Format`,
  vérifier avec `blood show flac.Format`). Gère un PCM vide proprement (erreur claire).
- `encode_flac_streaming_16k(blocks: ...)` libre si utile, ou seulement l'encodage complet.

### `flacmeta.blood` (règles FLAC)

- `insert_nonce(flac_bytes: [u8], nonce: str) -> Vec<u8> fails { str }` : insère (ou remplace si présente) un bloc
  `VORBIS_COMMENT` (type 4) `PLUME_NONCE=<nonce>` dans les métadonnées FLAC sans toucher aux trames audio.
  Corrige le drapeau « dernier bloc de métadonnées » (bit 7) des en-têtes de blocs. Un seul bloc VORBIS_COMMENT.
  Refuse un fichier sans magie `fLaC` (`fails`).
- `read_nonce(flac_bytes: [u8]) -> Option<str>` : relit le commentaire `PLUME_NONCE=…` s'il existe.
- `nonce_for_attempt(meeting_id: u64, attempt: u64, now_s: u64) -> str` : chaîne unique déterministe, par ex.
  `m<id>-a<attempt>-<now_s>`.

### `parse.blood` (lecture des réponses)

- `ParseError` (enum) : `NotJson`, `MissingText`, `MissingSegments`, `NoSpeakers`.
- `parse_dictation_text(body: str) -> Result<str, ParseError>` : accepte `{"text":"..."}` et du texte brut non JSON.
- `parse_diarized(body: str) -> Result<Vec<core.Segment>, ParseError>` : lit `{"segments":[...]}` (tableau racine
  accepté aussi) ; `start`/`end` en secondes flottantes → ms ; `speaker` absent/vide conservé vide ; si aucun
  segment mais `"text"` non vide → un segment `(0, 0, "", texte)` ; si pas de segments du tout →
  `ParseError.MissingSegments`. L'objet peut être enveloppé dans `{"output": {...}}` (réponse de tâche) : le
  déballer.
- `has_speakers(segments: [core.Segment]) -> bool` : au moins un segment avec locuteur non vide.
- `TaskInfo` (struct) : `id: str`, `status: core.TaskStatus`, `progress_pct: u64` (0..100), `has_output: bool`,
  `output: str` (contenu brut de `output` : objet JSON re-sérialisé ou texte), `error_code: str`,
  `error_message: str`, `created_at_s: u64`, `completed_at_s: u64`, `expires_at_s: u64`, `duration_ms: u64`.
- `parse_task(body: str) -> Result<TaskInfo, ParseError>` : lit l'objet tâche ci-dessus ; `progress` 0..1 → pourcent ;
  `output` absent → chaîne vide ; `error` → code et message ; dates et durée facultatives (0 si absentes).
- `parse_chat_content(body: str) -> Result<str, ParseError>` : `choices[0].message.content`, chaîne vide acceptée
  comme `MissingText` si absente.
- `is_task_expired(task: TaskInfo, now_s: u64) -> bool` : `expires_at_s != 0 && now_s >= expires_at_s`.

### `api.blood` (requêtes et erreurs)

- `build_transcription_fields(model: str, response_format: str, background: bool, language: str, prompt: str) -> Vec<(str, str)>` :
  champs multipart dans l'ordre, n'inclut `background` que si vrai, `language`/`prompt` que si non vides.
- `transcriptions_url(base_url: str) -> str` : `<base>/audio/transcriptions`.
- `task_url(base_url: str, task_id: str, response_format: str) -> str` : `<base>/audio/transcriptions/<id>` +
  `?response_format=` si non vide.
- `models_url(base_url: str) -> str`, `chat_completions_url(base_url: str) -> str`.
- `json_escape(s: str) -> str` : échappe `"`, `\`, sauts de ligne, tabulations, caractères < 0x20.
- `build_chat_body(model: str, system: str, user: str) -> str` : JSON valide `{"model":..., "messages":[...]}`.
- `build_multipart_body(boundary: str, fields: [(str, str)], file_field: str, filename: str, file_bytes: [u8]) -> Vec<u8>` :
  corps multipart/form-data complet (pour les tests et le faux serveur) ; partie fichier avec
  `Content-Type: audio/flac`.
- `multipart_boundary(seed: u64) -> str` : frontière déterministe `----plume-<seed>`.
- `ErrorKind` (enum) : `None`, `Unreachable`, `Unauthorized`, `ModelUnknown`, `IncompatibleFormat`, `TaskExpired`,
  `FileRejected`, `PayloadTooLarge`, `RateLimited`, `ServerError`, `BadRequest`.
- `classify_http_status(status: u16, body: str, server: core.ServerKind) -> ErrorKind` : 0 → `Unreachable` ;
  401/403 → `Unauthorized` ; 404 → `TaskExpired` (contexte tâche) ou `ModelUnknown` si le corps parle de modèle ;
  413 → `PayloadTooLarge` ; 429 → `RateLimited` ; 400 → `IncompatibleFormat` si `incompatible_response_format`,
  sinon `ModelUnknown` si le corps parle de modèle, sinon `FileRejected` ; 5xx → `ServerError` ; 2xx → `None`.
- `is_retryable(kind: ErrorKind) -> bool` : `Unreachable`, `RateLimited`, `ServerError` → vrai ;
  `Unauthorized`, `FileRejected`, `PayloadTooLarge`, `BadRequest` → faux (arrêt des essais, cause affichée) ;
  `TaskExpired` → traité à part (renvoyer l'audio).
- `backoff_delay_ms(attempt: u32) -> u64` : 5 000, 15 000, 30 000, 60 000, 120 000 puis 300 000 plafonné.
- `halt_reason_label(kind: ErrorKind) -> str` : message français (`Clé refusée par le serveur audio`, `Fichier refusé
  par le serveur audio`, `Fichier trop volumineux pour le serveur`, `Requête refusée par le serveur audio`).

### `dictation.blood` (règles)

- `ShortcutAction` (enum) : `Start`, `Stop`, `Cancel`, `Ignore`.
- `shortcut_action(mode: core.ShortcutMode, recording: bool, pending: bool, pressed: bool) -> ShortcutAction` :
  - `Toggle` : appui (`pressed=true`) si repos → `Start`, si enregistrement → `Stop`, sinon `Ignore` ; relâchement
    toujours `Ignore`.
  - `PushToTalk` : appui si repos → `Start`, si enregistrement → `Ignore` ; relâchement si enregistrement → `Stop`.
  - `pending` (envoi en cours) : aucun démarrage.
- `escape_stops(recording: bool) -> bool` : Échap n'arrête que pendant l'enregistrement.
- `DictationOutcome` (enum) : `PasteRaw { text: str }`, `PasteClean { text: str }`, `CopyRaw { text: str }`,
  `CopyClean { text: str }`, `HistoryOnly`, `NotifyPending { raw_text: str }`, `PasteImpossible { text: str }`.
- `output_decision(immediate: bool, mode: core.OutputMode, cleanup_enabled: bool, cleanup_ok: bool, raw: str, clean: str) -> DictationOutcome` :
  - si `!immediate` (transcription revenue après coup, serveur revenu) : toujours `NotifyPending` (texte en
    historique avec notification, jamais collé en retard) ;
  - sinon, texte choisi = `clean` si `cleanup_enabled && cleanup_ok && clean non vide`, sinon `raw` (le texte brut
    est collé et la pastille le signale quand le nettoyage échoue) ;
  - `Paste` → `PasteRaw`/`PasteClean`, `CopyOnly` → `CopyRaw`/`CopyClean`, `HistoryOnly` → `HistoryOnly`.
- `clipboard_restore_decision(change_count_after_set: i64, change_count_now: i64) -> bool` : restaurer le
  presse-papiers seulement si personne ne l'a modifié depuis notre écriture (`==`). Si le collage échoue
  (accessibilité refusée), le texte reste dans le presse-papiers → `PasteImpossible`.
- `cleanup_used_raw(cleanup_enabled: bool, cleanup_ok: bool, clean: str) -> bool` : vrai si le texte affiché/collé
  est le brut à cause d'un échec ou d'un texte nettoyé vide.
- Constantes Mac : `KEY_SPACE = 49`, `KEY_R = 15`, `MOD_CONTROL = 4096`, `MOD_OPTION = 2048`,
  `MOD_COMMAND = 256`, `MOD_SHIFT = 512` (masques Carbon).
- `shortcut_label(key_code: u32, modifiers: u32) -> str` : `Ctrl + Option + Espace`, `Ctrl + Option + R` (français).

### `meeting.blood` (règles)

- `SendDecision` (enum) : `RetryAfter { delay_ms: u64 }`, `Halt { kind: core.ErrorKind }`, `ResendAudio`.
- `send_error_decision(kind: core.ErrorKind, attempt: u32) -> SendDecision` : `TaskExpired` → `ResendAudio` ;
  `is_retryable` → `RetryAfter { delay_ms: backoff_delay_ms(attempt) }` ; sinon `Halt { kind }`.
- `PollDecision` (enum) : `Wait`, `Done`, `ResendAudio`, `Failed { message: str }`, `Halted { kind: core.ErrorKind }`.
- `poll_decision(task: TaskInfo, now_s: u64, output_format: str) -> PollDecision` :
  - `Queued`/`InProgress` → `Wait` ;
  - `Completed` → si `is_task_expired(task, now_s)` → `ResendAudio`, sinon si `output` vide → `ResendAudio`
    (résultat expiré/absent), sinon `Done` ;
  - `Failed` → `Failed { message: error_message }` ;
  - `Cancelled` → `Failed`.
- `missing_task_decision(has_audio: bool) -> PollDecision` : 404 sur GET → `ResendAudio` si audio présent.
- `summary_tag(part: u64, label: str) -> str` : `[[1A]]`.
- `tagged_transcription(blocks: [TaggedPart]) -> str` où `TaggedPart { part: u64, segments: Vec<core.Segment> }` :
  une ligne par segment `[[1A]] texte`, parties séparées par une ligne vide. Seuls les segments avec texte non vide.
- `TaggedSegment` (struct) : `part: u64`, `label: str`, `segment: core.Segment`.
- `apply_summary_names(summary: str, keys: [str], names: [str]) -> str` : délègue à `core.apply_speaker_names`.
- `flatten_summary_keys(blocks: [TaggedPart], speakers_by_part: ...) -> ...` libre pour préparer les clés/noms.
- `display_status` : fonction `meeting_status_label(recording: bool, waiting: bool, halted: bool, progress_pct: u64, exported: bool, conflict: bool) -> str`
  rendant `Enregistrement`, `Transcription 60 %` (arrondi), `En attente du serveur`, `Exportée`,
  `Nouvelle version exportée`, etc.
- `parse_part_count` libre.
- `MeetingExport` : regrouper les règles d'export d'une réunion est déjà couvert par `export.blood`.

## Helper natif (`native/plume-native.m`)

Exécutable Mach-O lancé par `Plume.app`, protocole JSON lines sur stdin/stdout, sans règle métier, sans journaliser
de clé (`Authorization`, secret trousseau) ni de texte transcrit. Ne jamais écrire de secret sur stdout/stderr.
Réponse `{"id":N,"ok":true,...}` ou `{"id":N,"ok":false,"error":"code","message":"..."}` ; événements asynchrones
`{"event":"nom",...}`.

- `target.capture` rend `target` (`platform`, `pid`, `bundle_id`, `name`, plus `hwnd` sous Windows) ou
  `error:"no_target"` quand aucune application n'est active, ou quand l'application au premier plan est le
  processus helper lui-même ou son père.
- `paste.text` accepte `text`, `target` facultatif et `restore` (défaut `true`) ; il répond toujours `pasted`,
  `reason`, `restored` et `left_text`. Causes : `empty`, `too_large`, `target_gone`, `clipboard_protected`,
  `clipboard_too_large`, `snapshot_failed`, `modifiers_held`, `accessibility`, `inject_failed`,
  `clipboard_changed`, `restore_failed`. Sous Windows, la file FIFO de collage est bornée à 32 commandes sur un
  fil unique : une file pleine répond `ok:false, error:"busy"` et un fil impossible à démarrer `ok:false,
  error:"io"`, sans bloquer les autres commandes.
- `hotkey.register` accepte `slot` (`dictation` ou `meeting`), `key_code` (code Carbon) et `modifiers` (masques
  Carbon). Il valide le créneau, le code et au moins un modificateur, refuse une combinaison de l'autre créneau
  (`hotkey_conflict`) ou prise par le système (`hotkey_taken`), masque les bits superflus et ne remplace la liaison
  qu'après ces contrôles : en cas d'échec (`hotkey_failed`, `hotkey_conflict`, `hotkey_taken`, `accessibility`),
  l'ancienne liaison reste active. Le succès rend `slot`, `key_code` et `modifiers` ; `hotkey.unregister` retire la
  liaison du créneau, idempotent.
- `escape.monitor` accepte `enabled` et rend `enabled`, `accessibility`, `global`, idempotent. Actif, il consomme
  l'appui et le relâchement d'Échap nue et laisse passer les Échap modifiées ; inactif, Échap passe sans événement.
  Sans autorisation Accessibilité, `enabled:true` répond `ok:false, error:"accessibility"` avec `enabled:false`,
  `accessibility:false`, `global:false` ; sous Windows, un échec d'installation du hook rend `hotkey_failed`.
- Événements : `hotkey` avec `slot`, `phase` (`pressed` ou `released`) et `repeat:false` ; `escape` avec `pressed`
  (`true` ou `false`) et `repeat:false`. Les répétitions sont supprimées et les événements injectés ou marqués
  `0x504C4D45` sont ignorés.
- `record.start` accepte `session_id` facultatif (généré en `s<UUID>` si absent), `session_dir`, `mic_enabled`,
  `system_enabled` et `mic_uid` ; il rend `session_id`, refuse un doublon actif avec `session_exists` et rend
  `error:"io"` si les fichiers, les tampons ou le manifeste initial ne peuvent pas être écrits. Chaque session crée
  `mic.pcm` et `system.pcm` (vides si la piste est désactivée) en PCM s16le mono 16 kHz plus `session.json` ;
  plusieurs sessions concurrentes partagent les sources micro par UID et système.
- `record.stop` accepte `session_id` facultatif (vide ou absent : toutes les sessions actives, réponse de la
  dernière dans l'ordre `started_at` puis `session_id`) ; il rend `session_id`, `elapsed_ms`, `duration_ms`
  (égaux), `mic_bytes`, `system_bytes`, `interrupted`, `reason` et `already_stopped:true` au rappel. Une session
  inconnue rend des champs à zéro avec le `session_id` demandé et `already_stopped:true` ; sans session active, la
  réponse rend des champs à zéro avec `session_id:""` et `already_stopped:true`. Une session `failed` rend `ok:false, error:"io"` avec le
  message d'échec au premier arrêt comme aux rappels.
- `session.json` : `version:1`, `session_id`, `state` (`recording`, `stopped`, `interrupted` ou `failed`),
  `reason`, `started_at`, `elapsed_ms`, `duration_ms` (égaux), `sample_rate:16000`, `channels:1`,
  `format:"s16le"`, `mic_enabled`, `system_enabled`, `mic_uid`, `tracks.mic` et `tracks.system` (`bytes`,
  `samples`, `overflows`, `device_changes`), `gaps` (`{track, start_sample, end_sample}`) et `warnings`
  (`{kind, message}`). Écriture atomique (`session.json.tmp`, `fsync`, renommage) ; les pistes actives sont
  complétées ou tronquées à `elapsed_ms * 16` échantillons, les trous de plus de 2 s sont creux et consignés dans
  `gaps`. Les champs `mic_bytes` et `system_bytes` de `record.stop` reprennent `tracks.mic.bytes` et
  `tracks.system.bytes`.
- Événements audio : `record_levels` (`session_id`, `elapsed_ms`, `mic_level`, `system_level`, environ toutes les
  100 ms), `record_warning` (`session_id`, `kind`, `message`, une fois par type et par session) et `record_interrupted`
  (`session_id`, `reason` `sleep` ou `exit`, `elapsed_ms`, `mic_bytes`, `system_bytes`) ; la veille et la fermeture
  de stdin finalisent les sessions actives en `state:"interrupted"`.
- Détails du protocole, de l'ordre des étapes, des erreurs atomiques et des sondes manuelles : `native/README.md`.

## Orchestration et persistance (`pkg/app`)

- Tables créées par `store_init` en `CREATE TABLE IF NOT EXISTS`, compatibles avec une base existante :
  - `retries(kind, id, part, at_ms, attempt)`, clé primaire `(kind, id, part)`, tri stable `at_ms, kind, id, part` ;
    fonctions `store.load_retries(path)`, `save_retry(path, item)` (`INSERT ... ON CONFLICT DO UPDATE`),
    `delete_retry_row(path, kind, id, part)` et `clear_retries(path)`. `RetryItem` reste défini dans
    `pkg/app/state.blood`.
  - `meeting_part_ranges(meeting_id, part, start_sample, end_sample)`, clé primaire `(meeting_id, part)` ;
    fonctions `set_part_range`, `get_part_range` et `clear_part_ranges` (appelé avant la réécriture des parties et
    dans `delete_meeting`).
- Essais persistants : `load_retries_into` recharge `s.retries` au démarrage avant `act_schedule_resume` ; `add_retry`,
  `drop_retry` et les mises à jour d'échéance écrivent la ligne en base. `process_retries` ne retire plus un essai
  dû avant de l'exécuter : `run_retry` rend `consumed: bool`, un essai non consommé est replanifié à `now + 5000`
  via `add_retry` s'il existe encore, et un essai n'est retiré que par `drop_retry` (succès, abandon ou départ
  réussi de la requête d'envoi). Avant `run_retry`, `process_retries` vérifie que l'entité visée existe encore
  (dictée pour `dict_*`, réunion pour les genres de réunion et `export`) et retire un essai orphelin par
  `drop_retry` au lieu de le reprogrammer.
- Statut d'interface : `AppState.status_line` et `status_tone` (1 succès, 2 erreur, autre neutre) sont rendus par
  une `notice` sous la barre de titre sur tous les écrans, y compris l'accueil, et dans la modale de capture de
  raccourci tant qu'elle est ouverte ; un statut vide n'occupe aucune place.
- Sessions concurrentes : `start_dictation` crée `d<id>` et `start_meeting` crée `m<id>` sans refus mutuel ;
  `req_record_start_session` envoie `session_id`, `mic_enabled`, `system_enabled` et `mic_uid`, et
  `req_record_stop_session` arrête la session visée. `prevent_sleep` n'est envoyé que lorsque
  `sessions_need_prevent_sleep` change, via `update_prevent_sleep`. Les événements `record_levels`,
  `record_warning` et `record_interrupted` sont routés par `session_id` vers la dictée ou la réunion ; un
  identifiant inconnu ou périmé est ignoré. `shutdown_runtime` arrête chaque session active avant de fermer le
  helper. Une interruption `sleep` clôt la réunion en `recorded`, `halted: "Enregistrement interrompu par la mise
  en veille."`, pose `recovery_id` s'il est vide et n'ajoute aucun essai ; une interruption de dictée la passe en
  attente avec un essai `dict_send`.
- Reprise au lancement : `detect_interrupted_meeting` clôt une réunion `recording` avec au moins 128 octets d'audio
  en `recorded` (durée sur la plus longue piste), `halted: "Enregistrement interrompu."`, et pose
  `AppState.recovery_id` s'il est vide ; sans audio, `halted: "Enregistrement interrompu, aucun audio"` sans
  reprise. La modale « Reprendre une réunion interrompue » s'affiche quand `recovery_id != 0` : « Ignorer »
  (`recovery:ignore`) efface `recovery_id`, pose `halted: "Reprise ignorée"` et n'ajoute aucun essai ; « Traiter »
  (`recovery:process`) efface `recovery_id` et `halted` et ajoute un essai `meeting_resume`. Le détail d'une
  réunion non transcrite avec `halted` non vide affiche « Reprendre la transcription » (`meeting:resume:<id>`), qui
  vide `halted`, remet `next_try_at` à 0 et ajoute `meeting_resume`.
- Réglage micro seul : `Settings.meeting_mic_only: bool = false`, clé SQLite `meeting_mic_only` (`"1"`/`"0"`),
  interrupteur « Micro seulement » dans Réglages › Réunions (`setting:toggle:meeting_mic_only`). `start_meeting`
  envoie `system_enabled:false` et crée la réunion avec `has_system:false` quand il est actif ; le changer pendant
  un enregistrement ne modifie pas la session en cours.
- Parties bornées : `prepare_meeting_parts` applique `effective_chunk_limits`, borne la durée par
  `max_samples_for_bytes(max_b) / 16000` (minimum 60 s), encode avec `chunk_plan` et vérifie `fits_payload`. Une
  partie trop volumineuse est recoupée une fois au milieu d'un silence (ou au milieu de la plage), sinon la réunion
  s'arrête avec `halted: "Partie audio trop volumineuse pour la limite de ${max_b} Mo."`. `clear_part_ranges` puis
  `set_part_range` enregistrent les plages ; `detect_me_for_part` lit la table et ne traite que la tranche
  `start*2..end*2`, avec repli sur l'ancien calcul si la réunion n'a pas de plage.
- Import : `start_import` et `import:pick` refusent pendant une capture en cours (enregistrement ou dictée, pas
  pendant la transcription : `rec_active`, `rec_starting` ou `dict_phase == 1`, message « Arrête l'enregistrement
  avant d'importer un fichier. ») et valident
  `core.validate_server_url` avant de créer la réunion (« Règle le serveur audio dans les réglages. »). En échec
  d'extraction, `on_import` supprime le dossier audio créé (s'il est sous la racine audio), vide `audio_dir` et
  `has_system`, marque `halted` avec le message enrichi des formats acceptés et ne laisse aucun fichier partiel ;
  si l'URL devient invalide pendant l'extraction, la réunion reste `recorded` avec `halted: "Adresse du serveur
  audio invalide. Règle-la puis reprends la transcription."` et l'audio conservé.
- Causes d'arrêt : la liste des réunions affiche `halted` (sous-titre tronqué à 80 octets, badge « Transcription
  arrêtée ») et le détail le reprend ; `core.halt_reason_label` fournit les libellés pour `Unauthorized`,
  `FileRejected` et `PayloadTooLarge`.
- Détection et notifications de réunion : `AppState.detect_notices: Vec<DetectNotice>` (`ident`, `app`, `kind`,
  `at_ms`) remplace les anciens champs scalaires. `add_detect_notice` refuse un doublon de `kind` ;
  `find_detect_notice`, `remove_detect_notice`, `remove_detect_notices_for_kind`, `has_detect_notice_kind` et
  `clear_detect_notices` (qui appelle `native_notifications_clear` pour chaque identifiant) gèrent la liste.
  `notify_meeting_detected` refuse si `rec_active`, `rec_starting` ou `dict_phase == 1`, crée un identifiant
  `d${next_id}`, dédoublonne par `kind` et appelle `native_notify_meeting(ident, core.notification_title(app.label),
  "Enregistrer cette réunion ?")` ; deux applications différentes peuvent donc notifier ensemble.
  `handle_notification_action` lit `notif:<ident>:<verb>` sur le dernier `:` et ignore un identifiant inconnu :
  `record` retire la notice cliquée, vide les autres et démarre une réunion si aucune n'est active ; `ignore`
  retire la notice et appelle `core.ignore_current` sur le détecteur boxé ; `never` retire la notice, mute le
  `kind` dans le détecteur et `settings.detect_muted` (liste séparée par des virgules), sauvegarde les réglages et
  retire les autres notices du `kind` ; `click` affiche Plume sans démarrer. `DetectAction.SessionEnded` retire les
  notices du `kind` et leur bannière. Le `kind` d'un navigateur porte son nom (`browser-chrome`) : chacun est suivi
  et rendu muet séparément ; `browser`, écrit par les anciennes versions, les rend tous muets. Une réunion finit
  quand son application se ferme ou se relance (`open` de `mic_processes`), ou après cinq minutes sans que Plume la
  voie au micro. Les réunions déjà proposées survivent à un redémarrage (clé `detect_sessions`, à la minute près) ; le démarrage d'une dictée ou d'une
  réunion appelle `clear_detect_notices`.
- Réglages de détection : `Settings.detect_enabled` (clé `detect_enabled`, `"1"`/`"0"`, défaut `true`) et
  `Settings.detect_muted` (clé `detect_muted`, défaut `""`). `setting:toggle:detect` bascule `detect_enabled` et
  appelle `act_set_detect` : activer envoie `detect.start` si le helper est présent, désactiver envoie
  `detect.stop`, vide `detect_apps` et appelle `clear_detect_notices`. Un événement `mic_processes` reçu hors
  écoute est ignoré ; `run_detect_poll` ne tourne que si `detect_listening` est vrai et le détecteur est initialisé
  avec les types mutés de `detect_muted`.
- Vérifications : `blood check --all-errors`, `blood lint`, `blood test` et `./scripts/verify.sh --fast` couvrent ces
  règles ; les sondes natives macOS et les vérifications restant à faire (TCC, débranchement matériel, veille
  réelle, compilation et sondes Windows) sont consignées dans `native/README.md`.

## Serveur factice (`tools/fake_server.py`)

Python 3 stdlib uniquement, sert dictee et le serveur de texte sur un port local, état persistant dans un dossier
(`FAKE_STATE_DIR`), contrôle des pannes par fichier/endpoint `/_fake/control`, journal sans clés. Détails dans
`docs/fake-server.md`.
