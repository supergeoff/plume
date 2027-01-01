# Faux serveur Plume

`tools/fake_server.py` imite sur une même adresse locale le serveur audio `dictee` et un serveur de texte compatible OpenAI. Il n'utilise que la bibliothèque standard Python 3, sans aucune dépendance externe, et sert aux preuves et aux tests de l'application. Aucune vraie clé n'est utilisée : les clés sont factices et le journal ne contient jamais l'en-tête `Authorization` ni le corps d'une clé.

## Lancement

```sh
python3 tools/fake_server.py --port 18080 --state-dir /tmp/plume-fake-server-18080
```

Ou avec le script fourni, qui lance le serveur en avant-plan :

```sh
scripts/run-fake-server.sh 18080
```

Le script utilise `FAKE_STATE_DIR` s'il est défini, sinon `/tmp/plume-fake-server-<port>`.

Options du serveur :

| Option | Défaut | Rôle |
|---|---|---|
| `--port` | requis | Port d'écoute (`0` choisit un port éphémère) |
| `--host` | `127.0.0.1` | Adresse d'écoute |
| `--state-dir` | dossier temporaire | Dossier de l'état JSON et de `server.log` |
| `--tls-cert`, `--tls-key` | aucun | Active HTTPS avec un certificat et une clé PEM |
| `--ttl-seconds` | `86400` | Durée de vie des tâches et des résultats |
| `--polls` | `2` | Nombre de `GET` d'une tâche avant complétion |
| `--delay-ms` | `0` | Délai minimal de traitement d'une tâche (`slow` ajoute aussi ce délai) |

L'état est enregistré dans `<state-dir>/state.json` après chaque requête : tâches, résultats dédupliqués, compteurs, journaux et configuration survivent à un redémarrage. Le journal est écrit à la fois sur la sortie standard et dans `<state-dir>/server.log`.

## Clés factices

| Serveur | Clé par défaut | Variable d'environnement |
|---|---|---|
| Audio `dictee` | `plume-fake-audio-key` (ou toute valeur `FAKE_AUDIO_KEY` ; les tests construisent une clé préfixée `dk_` à l'exécution) | `FAKE_AUDIO_KEY` |
| Texte | `plume-fake-text-key` (ou toute valeur `FAKE_TEXT_KEY`) | `FAKE_TEXT_KEY` |

Toute autre clé, une clé absente ou une clé d'un autre serveur reçoit `401` avec `{"error":{"code":"invalid_api_key",...}}`. La clé est attendue dans `Authorization: Bearer <clé>` et n'est jamais écrite dans l'état ni dans les journaux.

## Serveur audio dictee

Base : `/v1`.

### `POST /v1/audio/transcriptions`

Corps `multipart/form-data` en flux avec les champs `file`, `model`, `response_format`, `background`, `language` et `prompt`.

- Un fichier vide ou sans magie `fLaC` est refusé en `400` (`invalid_file`).
- Le serveur calcule le `sha256` des octets et lit un éventuel commentaire `PLUME_NONCE=<nonce>` dans le bloc FLAC `VORBIS_COMMENT`.
- `model` vaut `dictee` pour une dictée, `dictee-diarize` pour une réunion, ou `gpt-4o-transcribe-diarize` ; `response_format` vaut `json`, `text`, `diarized_json` ou `verbose_json`.
- En `diarized_json` ou `verbose_json` avec un modèle de réunion (ou avec `response_format=diarized_json`), la réponse contient des segments horodatés en secondes avec les locuteurs `A` et `B`.
- Réponse synchrone (`background` absent ou faux) : `{"text":"..."}` en `json`, texte brut en `text`, segments avec locuteurs en `diarized_json`/`verbose_json`. La dictée factice est une phrase française déterministe. En réunion, trois segments alternent `A`, `B`, `A` ; si un nonce est présent, le dernier segment le mentionne.
- Avec `background=true`, la réponse immédiate est un objet tâche :

```json
{
  "id": "trn_1",
  "object": "transcription",
  "status": "queued",
  "progress": 0,
  "created_at": 1767000000,
  "expires_at": 1767086400,
  "duration": 8.0
}
```

La tâche passe à `in_progress` puis `completed` après `polls` requêtes `GET` et le délai `delay_ms`. Avec `polls=0`, elle est complétée dès que le délai est écoulé (immédiatement si `delay_ms=0`). L'objet complété porte `output` dans le format demandé.

Déduplication : un fichier identique (même `sha256`, même modèle/mode, même langue, même prompt) rejoint la tâche en cours ou le résultat réussi sans nouveau calcul. Un nonce différent change les octets, donc le `sha256`, et déclenche un nouveau calcul. Le compteur `compute_count` de l'état compte les calculs réellement effectués.

### `GET /v1/audio/transcriptions/<id>?response_format=...`

Rend l'objet tâche, avec `output` dans le format demandé par la requête ou, à défaut, celui de la création.

- Tâche inconnue, annulée, expirée ou purgée : `404` (`task_not_found`).
- Format incompatible avec la tâche (par exemple tâche de dictée demandée en `diarized_json`, format `vtt`, etc.) : `400` avec `{"error":{"code":"incompatible_response_format",...}}`.
- Une tâche expirée (`now >= expires_at`) est purgée et devient `404`. Le résultat dédupliqué associé expire aussi.

### `POST /v1/audio/transcriptions/<id>/cancel`

Annule une tâche non terminée : elle passe à `cancelled` avec `completed_at`, sans `output`. Une tâche inconnue ou expirée répond `404`.

## Serveur de texte

Base : `/v1`, authentification `Authorization: Bearer <clé texte>`.

### `GET /v1/models`

Renvoie la liste des modèles disponibles :

```json
{"object":"list","data":[{"id":"plume-clean"},{"id":"plume-summary"},{"id":"modele-b"}]}
```

La liste se modifie par le contrôle (`{"models":["plume-clean","autre-modele"]}`).

### `POST /v1/chat/completions`

Corps JSON `{"model":"...","messages":[...]}`. La requête complète (modèle et messages) est enregistrée dans l'état.

- Clé refusée ou absente : `401`.
- Modèle absent de la liste : `404` avec `{"error":{"code":"model_not_found",...}}`.
- Réponse déterministe : `choices[0].message.content` vaut `Résumé factice par <model>.` suivi, pour chaque étiquette `[[1A]]`, `[[1B]]`, etc. trouvée dans les messages utilisateur, de `<étiquette> : point factice.`. Le nom du modèle figure donc dans le texte et les étiquettes de locuteurs sont conservées telles quelles.

## Contrôle des pannes

### `POST /_fake/control`

Corps JSON, sans authentification. Toutes les clés sont facultatives :

| Clé | Valeurs | Effet |
|---|---|---|
| `audio_mode` | `normal`, `error500`, `reject401`, `no_speakers`, `unknown_model`, `incompatible`, `task_fail`, `slow` | Mode du serveur audio |
| `text_mode` | `normal`, `error500`, `reject401`, `unknown_model`, `incompatible`, `slow` | Mode du serveur texte |
| `delay_ms` | nombre >= 0 | Délai de traitement et délai ajouté par `slow` |
| `polls` | entier >= 0 | Nombre de `GET` avant complétion |
| `ttl_seconds` | nombre >= 0 | Durée de vie des nouvelles tâches et des nouveaux résultats |
| `models` | liste de chaînes ou d'objets `{"id":...}` | Liste renvoyée par `GET /v1/models` |
| `expire_tasks_now` | `true` | Expire et purge immédiatement toutes les tâches et résultats |
| `reset` | `true` | Remet compteurs, tâches, journaux et modes à zéro (réglages CLI conservés) |

Effets des modes :

- `error500` : toute requête du serveur concerné répond `500`.
- `reject401` : même une clé valide reçoit `401`.
- `unknown_model` : le serveur répond `404` avec `model_not_found`.
- `no_speakers` (audio) : les segments de réunion sont rendus sans champ `speaker`, le `text` reste présent.
- `incompatible` : le serveur répond `400` avec `incompatible_response_format`.
- `task_fail` (audio) : les tâches en arrière-plan finissent en `failed` avec `error: {code, message}` et sans `output`.
- `slow` : ajoute `delay_ms` millisecondes avant de répondre.

### `GET /_fake/state`

Renvoie l'état complet, sans secrets : compteurs (`compute_count`, `requests`, `requests_audio`, `requests_text` et leur objet `counters`), configuration publique, tâches sans champs internes, journal des envois audio (`model`, `response_format`, `background`, `sha256`, `nonce`, `status`), journal des requêtes texte (`model`, `messages` complets, `status`) et réponses envoyées.

## Exemples curl

```sh
# Clés factices
AUDIO_KEY=plume-fake-audio-key
TEXT_KEY=plume-fake-text-key

# Dictée synchrone avec un fichier FLAC
curl -s -X POST http://127.0.0.1:18080/v1/audio/transcriptions \
  -H "Authorization: Bearer $AUDIO_KEY" \
  -F "file=@audio.flac" \
  -F "model=dictee" \
  -F "response_format=json"

# Réunion en arrière-plan
curl -s -X POST http://127.0.0.1:18080/v1/audio/transcriptions \
  -H "Authorization: Bearer $AUDIO_KEY" \
  -F "file=@reunion.flac" \
  -F "model=dictee-diarize" \
  -F "response_format=diarized_json" \
  -F "background=true"

# Suivi de la tâche et demande en verbose_json
curl -s "http://127.0.0.1:18080/v1/audio/transcriptions/trn_1?response_format=verbose_json" \
  -H "Authorization: Bearer $AUDIO_KEY"

# Annulation
curl -s -X POST http://127.0.0.1:18080/v1/audio/transcriptions/trn_1/cancel \
  -H "Authorization: Bearer $AUDIO_KEY"

# Liste des modèles et nettoyage/résumé
curl -s http://127.0.0.1:18080/v1/models \
  -H "Authorization: Bearer $TEXT_KEY"

curl -s -X POST http://127.0.0.1:18080/v1/chat/completions \
  -H "Authorization: Bearer $TEXT_KEY" \
  -H "Content-Type: application/json" \
  -d '{"model":"plume-summary","messages":[{"role":"system","content":"Résume."},{"role":"user","content":"[[1A]] Bonjour\n[[1B]] Salut"}]}'

# Contrôle d'une panne et lecture de l'état
curl -s -X POST http://127.0.0.1:18080/_fake/control \
  -H "Content-Type: application/json" \
  -d '{"audio_mode":"error500"}'
curl -s http://127.0.0.1:18080/_fake/state
```

## Auto-test

```sh
python3 tools/test_fake_server.py
```

Le test lance le serveur dans un sous-processus sur un port éphémère et vérifie l'authentification, la dictée synchrone, les tâches en arrière-plan et leur polling, la déduplication, le nonce, l'expiration, les formats incompatibles, l'annulation, `no_speakers`, `task_fail`, les pannes contrôlées, le serveur de texte, la persistance après redémarrage et l'absence de clés dans `server.log`, la sortie standard et l'état.
