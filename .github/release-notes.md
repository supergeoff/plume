## Plume pour macOS

Cette version corrige l'autorisation Accessibilité et le raccourci sur Mac. La reformulation est améliorée partout.

- **Une seule autorisation** : seul Plume est à autoriser, même s'il a été lancé par une autre application.
- **Raccourci** : il marche dès que l'autorisation est donnée, sans redémarrer Plume.
- **Écoute du raccourci** : elle est contrôlée toutes les cinq secondes et relancée si macOS l'a coupée.
- **État affiché** : « Accordé » apparaît dès que Plume est autorisé, et seulement dans ce cas.
- **Reformulation** : la consigne par défaut retire les hésitations, les répétitions et les faux départs. Une consigne que vous avez écrite est gardée.
- **Reformulation impossible** : le texte brut est collé et Plume dit pourquoi (aucun modèle choisi, clé refusée, serveur injoignable).
- **Dictée vide** : le micro ne redémarre plus en boucle, ce qui n'enregistrait que du silence sur certains Mac.
- **Micro** : son accès est demandé à la première dictée, et une dictée sans aucun son est signalée comme telle.
- **Mises à jour** : l'autorisation est conservée pour les versions suivantes.

**À faire une fois après l'installation** : dans Plume, ouvrez Autorisations, cliquez sur « Autoriser » à côté
d'Accessibilité, puis activez Plume dans Réglages Système. L'ancienne autorisation, devenue inutile, est effacée.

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
