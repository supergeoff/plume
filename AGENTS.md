# Plume

Application macOS et Windows (Blood 0.0.28) de dictée et de réunions reliée au serveur dictee et à un serveur de texte compatible OpenAI.
Le PRD fait foi : `docs/PRD-plume.md`. Maquettes : `design/plume.bleed` (s'ouvre avec [Bleed](https://github.com/anomalyco/bleed)). Le code fait foi, et un changement d'écran se reporte dans ce fichier.

## Commandes

- Toutes les vérifications macOS : `./scripts/verify.sh` (check, lint, test, build release, gouttelettes, recherche de clés).
- Vérifications Windows (PowerShell, environnement MSVC + clang) : `./scripts/verify-windows.ps1` (check, lint, test, faux serveur).
- Construire, signer et installer macOS : `./scripts/build-app.sh` (certificat local stable, `/Applications/Plume.app`).
- Construire et empaqueter Windows : `./scripts/package-windows.ps1 -Version <version>` (produit un seul `Plume-<version>-windows-x64.msi`, installé par utilisateur sans droits administrateur). `./scripts/check-msi.ps1` vérifie installation, mise à jour et désinstallation, dans la CI seulement.
- Helper natif Windows : `./scripts/build-native-win.ps1` (`native/win/*.c` vers `build\plume-native.exe`).
- Réponses du vrai helper : `python3 tools/check_helper.py <helper>` (Mac et Windows, lancé par la CI). Toute commande ou tout champ ajouté au protocole s'y ajoute : les tests Blood lisent des réponses écrites à la main et ne voient pas un écart du helper.
- Faux serveur : `./scripts/run-fake-server.sh [port]` (dictee + serveur de texte factices).
- Générer les constantes de style : `python3 tools/gen_tokens.py` (lit `design/stack-ui/tokens.json`).
- Générer les sons embarqués : `python3 tools/gen_sounds.py` (lit `design/sounds/*.wav`).

## Règle des tests

- Pendant le développement : `blood test <fichier ou paquet>` sur ce qui change, puis `blood test --skip-tag verify` pour toute la suite rapide.
- Tout test qui utilise le paquet `verify` porte `@tag("verify")`. Il se joue pendant le développement, quand on touche au code qu'il protège : `blood test --tag verify --timeout 180 <fichier ou paquet>`. L'ensemble tient en dix minutes : une comparaison avec le vrai code part d'une photo de l'état de départ, et borne le modèle si elle dépasse.
- Avant la production, un seul rejeu automatique : un tag `v*` lance les tests rapides sur macOS et Windows, et un échec arrête la publication.
- Sur une pull request, seul le contrôle de sécurité `securite` tourne (https://github.com/supergeoff/ci). Aucun test n'y est rejoué, ni ailleurs.

## Architecture

- `pkg/core` : règles pures (dictées, réunions, export, reprise, locuteurs, recherche, audio), testées sans micro ni réseau.
- `pkg/app` : interface Blood (`ui`, `ui.app`, `ui.desktop`, `bsqlite`, `flac`, `http`) et orchestration.
- `pkg/app/mac/app_native.m` et `pkg/app/win/app_native_win.c` : C ABI `plume_app_*` du processus principal (Dock/barre des menus sous macOS, zone de notification, barre des tâches, fenêtre et raccourcis sous Windows).
- `pkg/app/platform.blood` : libellés et consignes d'interface selon la plateforme.
- `native/plume-native.m` : accès système macOS en Objective-C, lancé par l'application et piloté par lignes JSON sur stdin/stdout. Aucune règle métier.
- `native/win/*.c` : helper Windows en C (WinHTTP, Gestionnaire d'identifiants, WASAPI, clavier/presse-papiers, Media Foundation), même protocole JSON lines. Aucune règle métier.
- `packaging/windows/plume.wxs` : installateur Windows (WiX 5.0.2).
- `design/stack-ui` : copie de `tokens.json` et de la police Figtree au commit noté dans `VERSION`.
- L'audio vit dans `~/Library/Application Support/Plume/audio/` sous macOS et `%APPDATA%\Plume\audio\` sous Windows ; la base SQLite et les journaux sont à côté. Le dossier d'export ne reçoit que du texte.

## Interdits

- Aucune clé dans un fichier, un journal ou un message. Les clés d'API sont enregistrées dans la table SQLite `settings` de Plume, jamais lues par l'agent.
- Aucun calcul de locuteurs hors du serveur (jamais Pyannote).
- Aucun enregistrement sans geste de l'utilisateur.
- Aucun audio dans le dossier d'export. Aucune écriture dans la configuration de dictee, du serveur de texte ou d'un autre service.
- Le cœur (`pkg/core`) n'utilise aucun appel propre à macOS ou Windows.

## Pièges de Blood rencontrés

- Le paquet `objc` de 0.0.28 est refusé en dépendance externe (`std.Unsafe`). Les accès système passent par le helper natif séparé, pas par `objc`.
- `ui.kit` utilise ses propres couleurs (`ui.Theme`), pas les jetons Stack UI : les composants de Plume sont écrits dans `pkg/app/kit.blood` à partir des constantes générées.
- `blood test` sort en code 2 si aucun test ne correspond ; `blood check --all-errors` montre toutes les erreurs.
- `std.sys.spawn_io` donne un enfant avec des pipes non bloquants (`read_stdout_within`), utilisé pour parler au helper natif sans bloquer la boucle UI.
- Les `.blood` n'ont pas de `/* */`, pas de `;`, et `region`, `recur`, `test` sont réservés.
- `ui.app.run` ouvre une fenêtre fixe ; la pastille et la notification sont des fenêtres natives du helper.
- Windows : le build Blood exige clang >= 16, lld-link et le SDK Windows dans l'environnement MSVC ; le paquet Blood 0.0.28 est `blood-0.0.28-windows-x86_64.zip`. `pkg/app/package.blood` lie `win/app_native_win.c` en sous-système Windows.
