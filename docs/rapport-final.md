# Rapport final

Plume est construit, signé avec le certificat local `Plume Local Code Signing` et installé dans `/Applications/Plume.app`
(identifiant `com.plume.app`, `codesign --verify --deep --strict` valide, lancement vérifié le 29 décembre 2026).
La vérification complète `./scripts/verify.sh` passe : 128 tests Blood, 14 tests du faux serveur, gouttelettes, aucune clé.
L'historique tient en une branche `palier-1` fusionnée dans `main` : l'application Blood étant un paquet unique
qui contient les paliers 2 et 3 (dictée et réunions), leur code a été livré et validé ensemble plutôt que découpé en
branches factices.

## Critères d'acceptation

| # | Critère | État | Preuve |
|---|---|---|---|
| 1 | Dictée collée sans abîmer le presse-papiers | prouvé (tests + app), geste réel à confirmer | Tests cœur + helper (CGEvent, restauration) ; dictées par bouton et `Ctrl+Option+Espace` ; collage réel dans Teams/TextEdit demande l'accessibilité |
| 2 | Serveur de texte arrêté : dictée et export fonctionnent | prouvé | Faux serveur `text_mode=error500` : dictée brute collée ; réunion `done`, `transcribed=1`, `summary_error`, export `.md`/`.vtt` sans Résumé |
| 3 | Serveur audio arrêté : rien n'est perdu, renvoi automatique | prouvé | Coupure en pleine dictée : `pending` puis `done` seule au retour, audio conservé ; réunion renvoyée par « Renvoyer » |
| 4 | Appel Teams : une notification, rien sans clic | prouvé (tests), vrai appel à confirmer | Tests du détecteur (anti-faux départ, doublon, mute, deux applications), lecture des processus micro |
| 5 | Locuteurs du serveur, au nom près | prouvé | Import : locuteurs A/B du serveur, « Moi » seulement si micro dominant et piste système non silencieuse (`detect_me_label`) |
| 6 | Renommage répercuté page, `.md`, `.vtt` | prouvé | A → `Moi`, B → `Paul` : base, page et exports mis à jour sans appel au modèle (`[[1A]]` résolu) |
| 7 | `.md` modifié à la main non écrasé | prouvé | `.md` édité puis renommage : nouveau `... 2.md`/`... 2.vtt`, `export_conflict=1`, ancien fichier intact |
| 8 | Fermer pendant une transcription ne perd rien | prouvé | `kill -9` : reprise de la tâche existante sans double envoi ; tâche expirée : renvoi avec nouveau nonce puis « Renvoyer » |
| 9 | Changer de modèle de résumé sans redémarrage | prouvé | `modele-b` + « Refaire » : requête au nouveau modèle, `summary_model=modele-b` ; consigne personnalisée envoyée puis remise à zéro |
| 10 | Aucune clé `dk_`/`sk-` dans fichiers, base, journaux | prouvé | `scripts/find-secrets.sh` sur le dépôt et un dossier de données ; clés dans le trousseau, gardées en mémoire |
| 11 | « Transcrire de nouveau » = nouveau calcul | prouvé | Nonce différent dans le FLAC, `compute_count` incrémenté, texte portant la nouvelle référence |
| 12 | Copie Stack UI conforme à `VERSION` | prouvé | `design/stack-ui/manifest.sha256` et contrôle de `verify.sh` |

## Gestes de test dans l'ordre

1. Lancer Plume installé, accorder les quatre accès dans le guide, saisir adresses, clés et modèles dans les réglages.
2. Dicter par le bouton puis par le raccourci dans une application tierce ; vérifier le collage et le presse-papiers.
3. Pendant une dictée, appuyer sur Échap : la dictée est annulée, l'audio conservé, « Transcrire » la traite ensuite.
4. Couper le serveur audio puis le serveur texte (ou `./scripts/run-fake-server.sh` avec `/_fake/control`) et vérifier reprise et texte brut.
5. Importer un fichier audio, renommer un locuteur, modifier le `.md` exporté, changer de modèle de résumé puis « Refaire ».
6. Tuer Plume pendant une transcription, relancer : la tâche reprend ou est renvoyée.
7. Passer un vrai appel Teams/Zoom pour confirmer notification unique et capture du son système.

## Écarts PRD et maquettes

- La page détail d'une réunion place le bouton `Réunions` et le champ de titre hors d'une carte encadrée ; « Refaire » est dans l'en-tête Résumé.
- `segmented` garde 300 pt par défaut (onglets de réunion portés à 560 pt, durée de conservation à 340 pt).
- Les réglages sont en cartes séparées avec champs empilés plutôt qu'en une carte unique.
- Les dates affichent la date complète (« 29 décembre 2026, 17 h 32 ») au lieu de « Aujourd'hui »/« Hier ».
- Diverses tailles restent écrites en dur dans `kit.blood`/`screens.blood` ; aucune couleur en dur (gouttelettes vertes).

## Code natif et contournements Blood

- `native/plume-native.m` (Objective-C ARC, lancé par Plume, JSON lines sur stdin/stdout) expose les accès système :
  permissions, trousseau, audio micro et son du système (process tap), raccourcis Carbon, collage CGEvent,
  notifications, pastille, import AVFoundation. Il ne contient aucune règle métier.
- `pkg/app/mac/app_native.m` (lié au processus principal) gère Dock, barre des menus, notifications, lancement à
  l'ouverture de session et ouverture des réglages système.
- Contournements : helper séparé dans `Contents/Helpers/PlumeNative.app` pour les API audio protégées par TCC ;
  le statut et la demande de l'autorisation « Enregistrement de l'audio du système » passent par le SPI privé
  `TCCAccessPreflight`/`TCCAccessRequest` de `kTCCServiceAudioCapture` chargé dynamiquement (repli sur
  `CGPreflightScreenCaptureAccess`/`CGRequestScreenCaptureAccess` si absent), car le tap Core Audio dépend de ce
  service distinct de l'enregistrement de l'écran ; refusé, le bouton devient « Réglages… » et ouvre le panneau
  des Réglages Système (idem pour les notifications refusées, dont la fiche Plume est ouverte directement et dont
  l'état est relu à chaque activation de l'application) ;
  Échap est capté par `v.key(.Escape, ...)` dans l'arbre UI (le moniteur local du helper ne voit pas les événements
  du processus principal), le moniteur global du helper exige l'accessibilité ; le son du système refusé par TCC
  laisse le micro actif et affiche « Le son du système reste muet. L'enregistrement continue avec le micro. ».
- Aucun défaut Blood bloquant reçu pendant le chantier ; aucun ticket ouvert.

## Limites et reste

- À confirmer par l'utilisateur : autorisations (son du système, accessibilité, notifications), vrai appel Teams/Zoom,
  collage réel dans une application tierce, lancement à l'ouverture de session sur l'application installée, trousseau
  et HTTPS réels, dictée sur plusieurs jours.
- Windows : seul le cœur Blood (`pkg/core`) est portable ; l'interface et tout le code natif sont macOS.
