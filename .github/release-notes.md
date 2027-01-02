Un seul fichier par système : le `.dmg` pour Mac, le `.msi` pour Windows.

## Nouveautés de la 4.0.9

- **Réglages plus simples** : le choix « Type de serveur » et les limites par envoi disparaissent. Plume ne demande plus que l'adresse, la clé et les modèles du serveur audio.
- **Serveur audio arrêté** : quand le serveur répond « introuvable », Plume espace ses essais au lieu de renvoyer l'audio chaque seconde. L'envoi repart seul à son retour.

## Plume pour Windows

- **Installation** : double-cliquez sur `Plume-<version>-windows-x64.msi`. Plume s'installe sans droits administrateur, puis s'ouvre.
- **Mise à jour** : lancez le nouveau `.msi`. Il ferme Plume et remplace l'ancienne version, y compris l'ancienne installation par script.
- **Désinstallation** : Paramètres > Applications > Applications installées > Plume > Désinstaller.
- **Données** : vos dictées, réunions et réglages restent dans `%APPDATA%\Plume`, même après une désinstallation. Supprimez ce dossier pour tout effacer.

L'installateur n'est pas signé par un certificat commercial. Si Windows SmartScreen s'affiche, choisissez
« Informations complémentaires », puis « Exécuter quand même ».

Prérequis : Windows 10 ou Windows 11 en 64 bits.

## Plume pour macOS

Ouvrez `Plume-<version>-macos-arm64.dmg` et glissez Plume dans le dossier Applications.

Lancez ensuite cette commande dans le Terminal, **à chaque nouvelle version** :

```sh
xattr -dr com.apple.quarantine /Applications/Plume.app && open /Applications/Plume.app
```

Plume n'est pas validé par Apple : sans elle, macOS bloque son ouverture et il faut passer par Réglages Système >
Confidentialité et sécurité > « Ouvrir quand même ».

Les accords donnés depuis la 4.0.2 (micro, accessibilité) sont prévus pour rester d'une version à l'autre.

Prérequis : macOS 15 ou plus récent sur Apple Silicon.
