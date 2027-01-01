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
- Générer les constantes de style : `python3 tools/gen_tokens.py` (lit `design/stack-ui/tokens.json`).
- Générer les sons embarqués : `python3 tools/gen_sounds.py` (lit `design/sounds/*.wav`).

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
