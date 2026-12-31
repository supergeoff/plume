## Plume pour macOS

Cette version corrige des erreurs, sans nouvelle fonction. Elles concernent aussi Windows.

- **Micro** : il n'est plus jamais oublié ouvert après un refus, un texte tardif ou un arrêt du module audio.
  Un enregistrement en cours ne peut plus être supprimé avant d'être arrêté.
- **Dictées et réunions** : une dictée annulée ne part plus au serveur après une coupure. Un ancien résultat ou un
  ancien résumé ne remplace plus le nouveau, et une partie ne reçoit plus le texte d'une autre.
- **Export** : un fichier modifié à la main n'est jamais écrasé, deux réunions ne partagent plus un fichier, et un
  nouveau dossier d'export est rempli tout de suite.
- **Audio** : celui des dictées annulées est effacé après le délai de conservation choisi.
- **Détection** : une réunion n'est proposée qu'une fois, même si le micro est coupé ou si Plume redémarre.
  « Ne plus proposer » vaut pour un seul navigateur. Un choix fait avant cette version les fait tous taire.
- **Attente du serveur** : après Transcrire, Refaire ou Renvoyer, le deuxième essai part au bout de 5 secondes.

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
