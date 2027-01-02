# Plume

Application de dictée et de réunions pour Mac et Windows. Plume enregistre votre voix ou une réunion, l'envoie à
**votre propre serveur** de transcription, puis colle ou range le texte. Aucun compte ni abonnement n'est nécessaire.

Il vous faut l'adresse et la clé de deux serveurs : un serveur de transcription dictee et un serveur de texte compatible
OpenAI (reformulation et résumés).

## Installer

Téléchargez le fichier de votre système depuis la [dernière version](https://github.com/supergeoff/plume/releases/latest).

### Mac (macOS 15 ou plus récent, Apple Silicon)

1. Quittez Plume s'il est ouvert.
2. Ouvrez le `.dmg` et glissez Plume dans le dossier Applications.
3. Ouvrez le Terminal et lancez cette commande :

   ```sh
   xattr -dr com.apple.quarantine /Applications/Plume.app && open /Applications/Plume.app
   ```

**La commande est à relancer après chaque nouvelle version.** Plume n'est pas validé par Apple, donc macOS bloque sinon
son ouverture. Elle retire ce blocage pour Plume seulement : ne la lancez que sur un fichier téléchargé depuis ce dépôt.
Sans elle, il faut passer par Réglages Système > Confidentialité et sécurité > « Ouvrir quand même ».

### Windows (10 ou 11, 64 bits)

1. Double-cliquez sur le `.msi`. Plume s'installe sans droits administrateur, puis s'ouvre.
2. Si SmartScreen s'affiche, choisissez « Informations complémentaires », puis « Exécuter quand même ».

Pour mettre à jour, lancez le nouveau `.msi`. Pour désinstaller, ouvrez Paramètres > Applications > Applications
installées > Plume > Désinstaller. Vos données restent dans `%APPDATA%\Plume`.

## Développer

Plume est écrit en [Blood](https://blood-lang.org) 0.0.30, avec des composants natifs en Objective-C et en C. Les commandes
et l'architecture sont dans [docs/developper.md](docs/developper.md), les fonctions dans le [PRD](docs/PRD-plume.md), et les interdits dans [AGENTS.md](AGENTS.md).

Les maquettes de l'interface sont dans `design/plume.bleed`, qui s'ouvre avec [Bleed](https://github.com/anomalyco/bleed). Le code fait foi, et un changement d'écran se reporte dans ce fichier.

Le code repris d'autres projets est cité dans [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
