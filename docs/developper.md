# Développer Plume

## Commandes

- Suite rapide : `blood test --skip-tag verify`.
- Tests longs : tout test qui utilise le paquet `verify` porte `@tag("verify")`. Il se joue quand on touche au code qu'il protège : `blood test --tag verify --timeout 180 <fichier ou paquet>`.
- Toutes les vérifications macOS : `./scripts/verify.sh` (check, lint, test, build release, gouttelettes, recherche de clés).
- Vérifications Windows (PowerShell, environnement MSVC + clang) : `./scripts/verify-windows.ps1` (check, lint, test, faux serveur).
- Construire, signer et installer macOS : `./scripts/build-app.sh` (certificat local stable, `/Applications/Plume.app`).
- Construire et empaqueter Windows : `./scripts/package-windows.ps1 -Version <version>` (produit un seul `Plume-<version>-windows-x64.msi`, installé par utilisateur sans droits administrateur). `./scripts/check-msi.ps1` vérifie installation, mise à jour et désinstallation, dans la CI seulement.
- Helper natif Windows : `./scripts/build-native-win.ps1` (`native/win/*.c` vers `build\plume-native.exe`).
- Réponses du vrai helper : `python3 tools/check_helper.py <helper>` (Mac et Windows, lancé par la CI). Toute commande ou tout champ ajouté au protocole s'y ajoute : les tests Blood lisent des réponses écrites à la main et ne voient pas un écart du helper.
- Faux serveur : `./scripts/run-fake-server.sh [port]` (dictee + serveur de texte factices).
- Changer de version de Stack UI : modifier le `tag` de `stack_ui` dans `pkg/app/package.blood`, puis lancer `blood pkg update stack_ui`. Si un test signale la pastille, reporter les couleurs dans `native/plume_tokens.h`.
- Générer les sons embarqués : `python3 tools/gen_sounds.py` (lit `design/sounds/*.wav`).

## Architecture

- `pkg/core` : règles pures (dictées, réunions, export, reprise, locuteurs, recherche, audio), testées sans micro ni réseau.
- `pkg/app` : interface Blood (`ui`, `ui.app`, `ui.desktop`, `bsqlite`, `flac`, `http`) et orchestration.
- `pkg/app/mac/app_native.m` et `pkg/app/win/app_native_win.c` : C ABI `plume_app_*` du processus principal (Dock/barre des menus sous macOS, zone de notification, barre des tâches, fenêtre et raccourcis sous Windows).
- `pkg/app/platform.blood` : libellés et consignes d'interface selon la plateforme.
- `native/plume-native.m` : accès système macOS en Objective-C, lancé par l'application et piloté par lignes JSON sur stdin/stdout. Aucune règle métier.
- `native/win/*.c` : helper Windows en C (WinHTTP, Gestionnaire d'identifiants, WASAPI, clavier/presse-papiers, Media Foundation), même protocole JSON lines. Aucune règle métier.
- `packaging/windows/plume.wxs` : installateur Windows (WiX 5.0.2).
- `pkg/app/kit.blood` : composants propres à Plume. Les couleurs, les mesures et les composants communs viennent du paquet `stack_ui`.
- `design/stack-ui` : copie de la police Figtree de la version épinglée de Stack UI, source des trois graisses de `design/plume-fonts`.
- L'audio vit dans `~/Library/Application Support/Plume/audio/` sous macOS et `%APPDATA%\Plume\audio\` sous Windows ; la base SQLite et les journaux sont à côté. Le dossier d'export ne reçoit que du texte.
