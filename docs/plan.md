# Plan et preuves

Version de Blood épinglée : `0.0.26` (`workspace.blood`). Une branche par palier, fusionnée dans `main` quand
`./scripts/verify.sh` passe.

## Critères d'acceptation

| # | Critère | Preuve prévue | État |
|---|---|---|---|
| 1 | Une dictée arrive dans l'application active, sans toucher durablement au presse-papiers | Test du helper natif (collage simulé + restauration du presse-papiers), test du cœur sur l'ordre coller/restaurer, preuve d'application signée (à confirmer par un geste réel dans Teams/TextEdit) | à confirmer (geste) + test |
| 2 | Un serveur de texte arrêté n'empêche ni la dictée ni l'export de la transcription | Test d'intégration avec faux serveur en panne : dictée brute collée, `.md`/`.vtt` exportés sans résumé | test |
| 3 | Un serveur audio arrêté ne fait perdre aucun enregistrement, l'envoi repart seul | Tests du cœur (état En attente, backoff, reprise après redémarrage) + test d'intégration avec faux serveur coupé puis revenu + fichier audio conservé | test |
| 4 | Un appel Teams déclenche une seule notification, rien n'est enregistré sans clic | Test du détecteur (anti-faux départ, répétition, « Ne plus proposer »), test du helper natif sur événement micro simulé, preuve sur vrai appel Teams | à confirmer (geste) + test |
| 5 | Les locuteurs affichés sont ceux du serveur, au nom près | Test cœur (aucune fusion/séparation, « Moi » seulement en cas de doute nul) + test d'intégration faux serveur (`dictee-diarize`) | test |
| 6 | Renommer un locuteur met à jour la page, le `.md` et le `.vtt` | Test cœur du renommage (y compris balises `[[1A]]` du résumé) + test d'export | test |
| 7 | Un `.md` modifié à la main n'est pas écrasé | Test cœur (empreinte du dernier export, nouvelle version à côté) + test d'intégration disque | test |
| 8 | Fermer l'application pendant une transcription ne perd pas le résultat | Test cœur du suivi de tâche (`background=true`, identifiant gardé en base, reprise à la réouverture, renvoi si résultat expiré) + test d'intégration `kill -9` | test |
| 9 | Changer le modèle de résumé s'applique au résumé suivant, sans redémarrage | Test d'intégration : deux résumés successifs avec deux modèles sur le faux serveur | test |
| 10 | Aucune clé `dk_`/`sk-` dans les fichiers, la base et les journaux | `scripts/find-secrets.sh` exécuté par `verify.sh` sur le dossier de données de test et le dépôt | test |
| 11 | « Transcrire de nouveau » lance un vrai nouveau calcul sur dictee | Test cœur (numéro unique dans les métadonnées FLAC, audio inchangé) + test intégration : deux nonces différents, deux calculs | test |
| 12 | La copie de Stack UI est identique au commit noté dans `VERSION` | `design/stack-ui/manifest.sha256` + comparaison avec le commit `44cf377...` (téléchargement vérifié dans `verify.sh`) | test |

## Paliers

### Palier 1 : preuve technique

- [ ] Application Blood minimale signée : point rouge et menu du Dock.
- [ ] Pastille non activante (`NSPanel`) avec niveau micro et durée.
- [ ] Raccourci global avec appui et relâchement (`RegisterEventHotKey`), refus des raccourcis pris.
- [ ] Micro Core Audio (AVAudioEngine) et son du système (Core Audio process tap), preuve par son connu joué puis retrouvé.
- [ ] Détection de l'application qui utilise le micro (processus audio Core Audio).
- [ ] Notification à boutons (`UNUserNotificationCenter`).
- [ ] Collage (CGEvent) avec restauration du presse-papiers.
- [ ] Trousseau (Keychain) et HTTPS (NSURLSession + serveur factice local).
- [ ] Règle de décision : si un accès est impossible depuis Blood, helper natif séparé (appliquée d'emblée pour tous les accès système).

### Palier 2 : dictée

- [ ] Cœur : dictée, nettoyage, historique, recherche, conservation, export `.md`/`.vtt`.
- [ ] Constantes générées depuis `tokens.json` (aucune couleur ni taille à la main).
- [ ] Fenêtre fixe 1040 × 660 points, fil d'Ariane, réglages sans défilement.
- [ ] Écrans : Dictées, Réglages, Serveur audio, Serveur de texte, Dictée, Application, Autorisations.
- [ ] Captures clair et sombre, comparaison au clair avec `6-dictees.png`, `7-reglages.png`, `8` à `14`.
- [ ] Premier lancement : guide des autorisations.

### Palier 3 : réunions

- [ ] Cœur : enregistrement deux pistes, reprise après plantage, envoi `dictee-diarize` en arrière-plan, suivi de tâche, découpage > 2 h, « Moi », renommage, résumé, export.
- [ ] Import audio/vidéo (AVFoundation dans le helper natif).
- [ ] Détection Teams/Zoom/Webex/FaceTime/Slack/Discord/navigateurs.
- [ ] Écrans : Réunions, page réunion (Résumé, Transcription, Locuteurs), réglages Réunions et Export, bureau (pastille, notification, menu du Dock).
- [ ] Essais de reprise : plantage pendant l'enregistrement, pendant l'envoi, pendant l'attente ; serveur coupé/revenu ; casque branché/retiré ; réunion > 2 h ; disque presque plein ; dossier d'export absent/revenu ; `.md` modifié à la main.
- [ ] Relecture Opus du diff de chaque palier.

## Ce qui dépend de l'utilisateur (marqué « à confirmer »)

1. Accorder micro, enregistrement de l'audio du système, accessibilité, notifications dans Réglages Système (guide au premier lancement).
2. Confirmer l'accès au trousseau pour le certificat local lors du premier `./scripts/build-app.sh`.
3. Saisir les adresses, clés et modèles dans l'application (jamais dans la conversation).
4. Passer un vrai appel Teams ou Zoom et vérifier la notification unique, l'enregistrement après clic, puis dicter plusieurs jours dans ses applications.
