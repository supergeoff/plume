## Plume pour macOS

Cette version propose une interface refondue alignée sur le style Stack UI : navigation par barre
latérale (Réunions, Dictées, Réglages), listes groupées, fils d'Ariane, réglages en lignes et
formulaires serveur en grille. Les fonctions de dictée et de réunions restent inchangées.

Téléchargez `Plume-<version>-macos-arm64.dmg`, ouvrez-le et glissez Plume dans le dossier Applications.
Le fichier `Plume-<version>-macos-arm64.zip` contient la même application, et `SHA256SUMS.txt` permet de vérifier les fichiers.

L'application est compilée et signée en ad hoc par GitHub Actions (pas d'identifiant Apple Developer pour la
notarisation). Au premier lancement, faites un clic droit sur Plume puis « Ouvrir », ou retirez la quarantaine :

```sh
xattr -dr com.apple.quarantine /Applications/Plume.app
```

Prérequis : macOS 15 ou plus récent sur Apple Silicon. Au premier lancement, Plume affiche le guide des autorisations
(micro, son du système, accessibilité, notifications) puis demande les adresses, clés et modèles des serveurs dans Réglages.

Le détail des critères, preuves et limites se trouve dans `docs/rapport-final.md` du dépôt.
