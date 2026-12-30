## Plume pour macOS

Cette version installe l'hôte natif et l'orchestration version 2, avec l'interface version 3. Le
collage vise l'application où la dictée a été lancée, refuse d'écraser un presse-papiers protégé et
restaure le contenu d'origine s'il n'a pas changé. Chaque raccourci s'enregistre par créneau après
vérification, sans perdre l'ancien en cas de conflit, et Échap nu est détecté de façon fiable. Une
dictée et une réunion peuvent tourner en même temps, avec des pistes alignées, une reprise proposée
au lancement et des essais persistants. L'import audio est validé avant extraction, la détection des
réunions se limite aux applications qui utilisent le micro, et Windows affiche des notifications avec
boutons sans voler le focus.

Téléchargez `Plume-<version>-macos-arm64.dmg`, ouvrez-le et glissez Plume dans le dossier Applications.
Le fichier `Plume-<version>-macos-arm64.zip` contient la même application, et `SHA256SUMS.txt` permet de vérifier les fichiers.

L'application est compilée et signée en ad hoc par GitHub Actions (pas d'identifiant Apple Developer pour la
notarisation). Au premier lancement, faites un clic droit sur Plume puis « Ouvrir », ou retirez la quarantaine :

```sh
xattr -dr com.apple.quarantine /Applications/Plume.app
```

Prérequis : macOS 15 ou plus récent sur Apple Silicon. Au premier lancement, Plume affiche le guide des autorisations
(micro, son du système, accessibilité, notifications) puis demande les adresses, clés et modèles des serveurs dans Réglages.

## Plume pour Windows

Téléchargez `Plume-<version>-windows-x64.zip` et décompressez-le dans un dossier. Lancez ensuite dans
PowerShell, depuis ce dossier :

```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1
```

L'installation est portable et réservée à l'utilisateur courant, sans droits administrateur : Plume est copié
dans `%LOCALAPPDATA%\Programs\Plume`, avec un raccourci dans le menu Démarrer et un raccourci sur le bureau.
Les données (base SQLite, audio, journaux) sont dans `%APPDATA%\Plume`. Le paquet n'étant pas signé par un
certificat commercial, Windows SmartScreen peut demander de confirmer le lancement. `uninstall.ps1`, dans le
dossier installé, retire les raccourcis et l'application ; `-RemoveData` supprime aussi les données.

Prérequis : Windows 10 ou Windows 11 en 64 bits. Le dossier `resources` contient la police Figtree et les
ressources de l'interface ; `plume-native.exe` doit rester à côté de `Plume.exe`.

Le détail des critères, preuves et limites se trouve dans `docs/rapport-final.md` du dépôt.
