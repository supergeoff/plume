# Plan et preuves

Version de Blood épinglée : `0.0.27` (`workspace.blood`). Une branche par palier, fusionnée dans `main` quand
`./scripts/verify.sh` passe.

## Critères d'acceptation

| # | Critère | Preuve | État |
|---|---|---|---|
| 1 | Une dictée arrive dans l'application active, sans toucher durablement au presse-papiers | Test du cœur (ordre coller/restaurer, jamais coller en retard) et du helper natif (collage CGEvent, presse-papiers restauré) ; dictée par bouton et par `Ctrl+Option+Espace` dans Plume ; collage réel dans Teams/TextEdit à confirmer (accessibilité) | prouvé (tests + app), geste réel à confirmer |
| 2 | Un serveur de texte arrêté n'empêche ni la dictée ni l'export de la transcription | Faux serveur `text_mode=error500` : dictée nette en échec mais texte brut collé et enregistré ; import de réunion `done`, `transcribed=1`, `summary_error` renseigné, export `.md`/`.vtt` sans section Résumé | prouvé |
| 3 | Un serveur audio arrêté ne fait perdre aucun enregistrement, l'envoi repart seul | Tests du cœur (attente, backoff, reprise) ; serveur audio coupé pendant une dictée : statut `pending`, puis `done` seul au retour, audio conservé ; réunion coupée puis renvoyée par « Renvoyer » | prouvé |
| 4 | Un appel Teams déclenche une seule notification, rien n'est enregistré sans clic | Tests du détecteur (anti-faux départ, doublon, « Ne plus proposer », fin de session, deux applications) ; liste des processus micro lue par le helper ; notification à boutons du helper ; vrai appel Teams/Zoom à confirmer | prouvé (tests), vrai appel à confirmer |
| 5 | Les locuteurs affichés sont ceux du serveur, au nom près | Aucune fusion ni séparation locale ; « Moi » seulement si la piste système n'est pas silencieuse et que le micro domine nettement (`detect_me_label` testé) ; réunion importée : locuteurs A/B du serveur, renommés à la main sur la page, dans `.md` et `.vtt` | prouvé |
| 6 | Renommer un locuteur met à jour la page, le `.md` et le `.vtt` | Renommage A → `Moi`, B → `Paul` : base, page, `.md` et `.vtt` mis à jour, aucune requête au modèle (les balises `[[1A]]` du résumé sont résolues à l'affichage et à l'export) | prouvé |
| 7 | Un `.md` modifié à la main n'est pas écrasé | `.md` édité à la main puis renommage : nouveau fichier `... 2.md`/`... 2.vtt`, `export_conflict=1`, ancien `.md` intact | prouvé |
| 8 | Fermer l'application pendant une transcription ne perd pas le résultat | `kill -9` pendant le suivi d'une réunion : reprise par `GET` de la tâche existante sans double envoi ; tâche expirée : renvoi automatique avec un nouveau nonce puis « Renvoyer » ; `kill -9` pendant l'enregistrement : réunion marquée arrêtée sans audio | prouvé |
| 9 | Changer le modèle de résumé s'applique au résumé suivant, sans redémarrage | Passage à `modele-b` puis « Refaire » : requête au nouveau modèle et résumé enregistré avec `summary_model=modele-b`, sans relancer Plume ; consigne personnalisée envoyée puis « Retour à la consigne par défaut » | prouvé |
| 10 | Aucune clé `dk_`/`sk-` dans les fichiers, la base et les journaux | `scripts/find-secrets.sh` exécuté par `verify.sh` sur le dépôt et un dossier de données ; clés saisies uniquement dans l'interface, stockées dans le trousseau (comptes `audio_key`/`text_key`) et gardées en mémoire | prouvé |
| 11 | « Transcrire de nouveau » lance un vrai nouveau calcul sur dictee | Nonce dans les métadonnées FLAC (octets PCM inchangés) ; dictée transcrite de nouveau : nonce différent, `compute_count` du faux serveur incrémenté, texte portant la nouvelle référence | prouvé |
| 12 | La copie de Stack UI est identique au commit noté dans `VERSION` | `design/stack-ui/manifest.sha256` + comparaison avec le commit noté dans `VERSION` (téléchargement vérifié dans `verify.sh`) | prouvé |

## Paliers

### Palier 1 : preuve technique

- [x] Application Blood minimale signée : point rouge et menu du Dock (`pkg/app/mac/app_native.m`), icône de barre des menus, lancement à l'ouverture de session (SMAppService ; à confirmer sur l'application installée).
- [x] Pastille non activante (`NSPanel`) avec niveau micro et durée.
- [x] Raccourci global avec appui et relâchement (`RegisterEventHotKey`), refus des raccourcis pris (`hotkey_taken`, testé sur le helper).
- [x] Micro Core Audio (`AVAudioEngine`) ; son du système par processus (`AudioHardwareCreateProcessTap`) avec statut et demande `kTCCServiceAudioCapture` (« Enregistrement de l'audio du système ») et bouton « Réglages… » après refus : le refus TCC du son du système laisse le micro fonctionner et affiche l'avertissement « Le son du système reste muet » ; capture réelle du son système à confirmer.
- [x] Détection de l'application qui utilise le micro (processus audio Core Audio, événement `mic_processes`).
- [x] Notification à boutons (`UNUserNotificationCenter`), autorisation à confirmer par l'utilisateur.
- [x] Collage (CGEvent) avec restauration du presse-papiers (à confirmer par un geste réel avec accessibilité accordée).
- [x] Trousseau (Keychain) et HTTPS (NSURLSession + serveur factice local).
- [x] Règle de décision appliquée : helper natif séparé `native/plume-native.m` (JSON lines sur stdin/stdout), livré dans `Contents/Helpers/PlumeNative.app` et signé `com.plume.app`.

### Palier 2 : dictée

- [x] Cœur : dictée, nettoyage, historique, recherche, conservation (7/30/90 jours ou sans limite), export `.md`/`.vtt`.
- [x] Constantes générées depuis `tokens.json` (`tools/gen_tokens.py`), aucune couleur à la main (`check-droplets.sh`).
- [x] Fenêtre fixe 1040 × 660 points, fil d'Ariane, réglages sans défilement.
- [x] Écrans : Dictées, Réglages, Serveur audio, Serveur de texte, Dictée, Réunions, Export et données, Application, Autorisations.
- [x] Captures clair et sombre comparées aux maquettes (écarts de mise en page mineurs notés dans le rapport).
- [x] Premier lancement : guide des autorisations.
- [x] Preuves : dictée par bouton et raccourci, modes Coller/Copier/Historique, Échap annule (`cancelled`, audio conservé, aucun envoi), « Transcrire » après annulation, « Transcrire de nouveau », recherche, pannes audio et texte, consignes personnalisées et retour à la consigne par défaut, modification d'un `.md` exporté.

### Palier 3 : réunions

- [x] Cœur : enregistrement deux pistes, reprise après plantage, envoi `dictee-diarize` en arrière-plan, suivi de tâche, découpage > 2 h / 300 Mo (`chunk_plan`), « Moi », renommage, résumé, export.
- [x] Import audio/vidéo (AVFoundation dans le helper natif, `unsupported_media` pour un fichier illisible).
- [x] Détection Teams/Zoom/Webex/FaceTime/Slack/Discord/navigateurs (tests du cœur, lecture des processus micro).
- [x] Écrans : Réunions, page réunion (Résumé, Transcription, Locuteurs), réglages Réunions et Export, bureau (pastille, notification, menu du Dock).
- [x] Essais de reprise : plantage pendant l'enregistrement, pendant l'envoi, pendant l'attente ; serveur coupé/revenu ; dossier d'export absent/revenu ; `.md` modifié à la main ; suppression d'une réunion (audio supprimé, exports conservés).
- [x] Relecture du diff par un sous-agent neuf.

## Ce qui dépend de l'utilisateur (marqué « à confirmer »)

1. Accorder micro, enregistrement de l'audio du système, accessibilité, notifications dans Réglages Système (guide au premier lancement).
2. Confirmer l'accès au trousseau pour le certificat local lors du premier `./scripts/build-app.sh`.
3. Saisir les adresses, clés et modèles dans l'application (jamais dans la conversation).
4. Passer un vrai appel Teams ou Zoom et vérifier la notification unique, l'enregistrement après clic et la capture du son système, puis dicter plusieurs jours dans ses applications.
