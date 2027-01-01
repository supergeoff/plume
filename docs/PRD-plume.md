# PRD : Plume, dictée et réunions connectées à son propre serveur

Date : 29 décembre 2026.

## 1. But

Plume est une petite application de bureau pour Mac et Windows. Elle enregistre une dictée ou une réunion, envoie l'audio au serveur choisi par l'utilisateur, puis range le résultat.

Elle existe pour trois raisons :

- **Garder Nemotron.** La séparation des locuteurs (savoir qui parle) se fait sur le serveur dictee, avec Nemotron 3. L'application ne contient aucun modèle et n'utilise jamais Pyannote.
- **Changer de modèle librement.** Le modèle de transcription se change sur le serveur. Les modèles de nettoyage et de résumé se choisissent dans l'application, parmi ceux du serveur de texte.
- **Rester simple.** L'application remplace OpenWhispr avec 26 fonctions, sans compte, sans abonnement et sans modèle à télécharger.

### L'utilisateur

Une personne qui dicte tous les jours, qui enchaîne les réunions en français sur Teams, Zoom ou en salle, et qui possède son serveur de transcription et son serveur de texte.

### Ce qui compterait comme un échec

- Une réunion enregistrée est perdue, quelle qu'en soit la cause.
- Un traitement des locuteurs autre que celui du serveur est utilisé sans que l'utilisateur le sache.
- Un enregistrement démarre sans un geste de l'utilisateur.
- Une clé apparaît dans un fichier, un journal ou un message d'erreur.

## 2. Périmètre

Les numéros renvoient à l'inventaire des fonctions d'OpenWhispr. La colonne « Section » dit où la fonction est décrite.

| N° | Fonction | Section |
|---|---|---|
| 1 | Raccourci global, en appui simple ou maintenu | 4.1 |
| 2 | Collage automatique dans l'application active | 4.1 |
| 3 | Copie seule, ou historique sans collage | 4.1 |
| 4 | Pastille flottante avec niveau sonore | 4.1 |
| 5 | Annulation avec Échap, audio récupérable | 4.1 |
| 6 | Choix du micro | 4.1 |
| 7 | Sons de début et de fin | 4.1 |
| 13 | Enregistrement du micro et du son du système | 4.2 |
| 14 | Démarrage d'une réunion par bouton ou raccourci | 4.2 |
| 15 | Séparation des locuteurs par le serveur | 4.4 |
| 16 | Renommage des locuteurs | 4.4 |
| 19 | Détection d'une réunion Teams, Zoom ou autre | 4.3 |
| 23 | Récupération après un plantage | 4.2 |
| 25 | Import d'un fichier audio ou vidéo | 4.5 |
| 29 | Historique des dictées, avec nouvelle transcription | 4.8 |
| 30 | Notes de réunion avec leur transcription | 4.8 |
| 31 | Conservation de l'audio pour une durée réglable | 4.8 |
| 32 | Recherche dans le texte | 4.8 |
| 33 | Export automatique en `.md` et `.vtt` | 4.7 |
| 39 | Nettoyage des dictées par un modèle au choix | 4.6 |
| 45 | Serveurs compatibles OpenAI, avec un modèle par usage | 5 |
| 46 | Test de connexion | 5 |
| 49 | Fenêtre réduite, avec icône facultative dans la barre des menus | 4.9 |
| 50 | Lancement à l'ouverture de session | 4.9 |
| 51 | Guide des autorisations | 4.9 |

Le résumé des réunions par un modèle au choix (n° 36) s'ajoute à cette liste, sans les autres actions d'IA d'OpenWhispr. Il est décrit en 4.6.

### Hors périmètre

- Transcription ou aperçu du texte en direct.
- Modèle local, accélération GPU et tout calcul de locuteurs sur l'ordinateur.
- Arrêt automatique d'une réunion, suppression de l'écho et reconnaissance d'une voix d'une réunion à l'autre.
- Agendas, dossiers, partage, synchronisation, discussion avec les notes et assistant vocal.
- Dictionnaire dans l'application : le glossaire du compte dictee s'applique déjà à chaque transcription.
- Traduction, réécriture de texte, statistiques, comptes et mises à jour automatiques.
- Linux et Mac Intel.

## 3. Approches étudiées

| Approche | Avantage | Limite | Décision |
|---|---|---|---|
| Remplacer le programme Pyannote dans OpenWhispr | Peu de code | À refaire à chaque mise à jour, et l'application peut encore fusionner des voix | Écartée |
| Compiler le fork de Vibe qui accepte Cohere | Existe déjà | Calcul sur chaque machine, sans lien avec dictee | Écartée |
| Écrire une application en Blood | Périmètre exact, un seul code pour les deux systèmes | Les accès au son et au clavier sont à écrire | **Retenue par l'utilisateur** |

## 4. Fonctions

### 4.1 Dictée

**Déroulé.** L'utilisateur presse le raccourci, parle, puis termine. Le texte arrive dans l'application où se trouvait son curseur.

- **Raccourci.** Il vaut `Ctrl + Option + Espace` sur Mac et `Ctrl + Alt + Espace` sur Windows, et se change dans les réglages. Deux modes existent : un appui pour démarrer et un autre pour finir, ou parler tant que la touche est maintenue. Un raccourci déjà pris par le système est refusé avec un message.
- **Pastille.** Une petite fenêtre reste au-dessus des autres pendant la dictée. Elle montre le niveau du micro, la durée, puis l'attente du serveur. Elle ne prend jamais le curseur à l'application active.
- **Sortie du texte.** L'utilisateur choisit entre coller, copier seulement, ou garder dans l'historique. Le collage remet ensuite l'ancien contenu du presse-papiers. Si le collage est impossible, le texte reste dans le presse-papiers et la pastille le dit.
- **Serveur indisponible.** La dictée est gardée et renvoyée automatiquement. Son texte va alors dans l'historique avec une notification, et n'est jamais collé en retard.
- **Annulation.** Échap arrête la dictée sans rien envoyer. L'audio reste dans l'historique, d'où il peut être transcrit. L'application n'intercepte Échap que pendant une dictée.
- **Micro.** L'utilisateur choisit le micro du système ou un micro précis. Si ce dernier est débranché, l'application prend celui du système et l'indique.
- **Sons.** Un son court marque le début et la fin. Un réglage les coupe.

### 4.2 Réunion

**Déroulé.** L'utilisateur démarre l'enregistrement par la fenêtre principale, le menu de l'icône, le raccourci ou la notification de la section 4.3. Il l'arrête lui-même. Le traitement part aussitôt.

- **Deux pistes.** Le micro et le son du système sont enregistrés séparément, avec une horloge commune. Une réunion en salle utilise le micro seul.
- **Raccourci.** Il vaut `Ctrl + Option + R` sur Mac et `Ctrl + Alt + R` sur Windows.
- **Indicateur.** Un point rouge s'affiche sur l'icône du Dock ou de la barre des tâches pendant tout l'enregistrement. Un clic droit sur l'icône montre la durée et permet d'arrêter.
- **Son absent.** Si une piste reste muette, l'application prévient et continue d'enregistrer l'autre.
- **Changement de périphérique.** L'enregistrement continue quand l'utilisateur branche ou retire un casque.
- **Une dictée pendant une réunion est possible.** Elle utilise le même micro, sans interrompre l'enregistrement.
- **Récupération.** L'audio est écrit sur le disque au fil de l'enregistrement. Après un plantage ou une coupure, l'application propose au lancement suivant de traiter ce qui a été enregistré.
- **Veille.** L'application empêche la mise en veille automatique pendant l'enregistrement. Si l'ordinateur est mis en veille à la main, l'enregistrement s'arrête proprement et reste disponible.

### 4.3 Détection d'une réunion

L'application repère qu'**une autre application utilise le micro**, puis cherche laquelle. Une application de réunion simplement ouverte ne déclenche rien.

- **Applications reconnues :** Teams, Zoom, Webex, FaceTime, Slack, Discord et les navigateurs, pour Google Meet et Teams en ligne.
- **Notification.** Elle dit par exemple « Teams utilise le micro » et propose « Enregistrer », « Ignorer » ou « Ne plus proposer ». L'enregistrement ne démarre qu'après un clic sur « Enregistrer ».
- **Répétition.** Une réunion ne donne qu'une notification. Un troisième choix permet de ne plus rien proposer pour cette application.
- **Anti-faux départ.** L'usage du micro doit durer quelques secondes. La durée exacte se règle avec les essais du palier 3.
- **Nom.** La réunion prend le nom de l'application détectée et l'heure, par exemple « Teams, 29 décembre 2026, 14 h 30 ».
- **Réglage.** La détection se désactive.

### 4.4 Transcription et locuteurs

- **Envoi.** L'application mélange les deux pistes en un seul fichier FLAC mono à 16 kHz, puis demande `dictee-diarize`. Les deux pistes d'origine restent sur le disque.
- **Attente.** Sur dictee, l'envoi se fait en arrière-plan (`background=true`). L'application garde l'identifiant de la tâche et suit son avancement. Elle peut être fermée pendant ce temps : elle reprend le suivi à sa réouverture. dictee garde le résultat 24 heures ; au-delà, l'application renvoie l'audio.
- **Locuteurs.** Le serveur les nomme A, B, C. L'application n'ajoute, ne fusionne et ne sépare aucun locuteur.
- **« Moi ».** L'application compare les passages de chaque locuteur aux deux pistes. Elle nomme « Moi » celui qui parle surtout quand le micro est actif et le son du système muet. Sans piste du système, ou en cas de doute, les lettres restent.
- **Renommage.** L'utilisateur donne un nom à un locuteur une fois, et ce nom s'applique à toute la réunion, au résumé affiché et aux exports. Deux locuteurs peuvent recevoir le même nom.
- **Réunion trop longue.** dictee accepte 2 heures et 300 Mo par envoi. Une réunion plus longue est découpée dans un silence, et chaque partie est traitée à part. Les locuteurs d'une partie ne correspondent pas forcément à ceux d'une autre : l'application les affiche par partie et l'utilisateur les renomme.
- **Échec.** L'audio reste sur le disque et la réunion porte l'état « En attente du serveur ». L'application réessaie seule, de moins en moins souvent, et reprend après un redémarrage. Un bouton relance l'envoi tout de suite. Une clé refusée ou un fichier rejeté arrête les essais et affiche la cause. L'application ne se rabat jamais sur un autre serveur.
- **Nouvelle transcription.** dictee rend pendant 24 heures le résultat déjà calculé d'un fichier identique. Pour obtenir un vrai nouveau calcul, l'application ajoute un numéro unique dans les métadonnées du fichier FLAC, sans toucher au son.

### 4.5 Import

L'utilisateur dépose un fichier audio ou vidéo dans la fenêtre, ou le choisit. L'application en extrait la piste sonore avec les fonctions du système, puis suit le même parcours qu'une réunion. Un fichier illisible est refusé avec le nom des formats acceptés. L'original n'est jamais modifié.

### 4.6 Nettoyage et résumé

Ces deux traitements passent par le **serveur de texte**, compatible OpenAI, et la route `POST /v1/chat/completions`. L'utilisateur choisit un modèle pour chacun. La liste vient de `GET /v1/models`, et un nom peut aussi être saisi à la main.

| | Nettoyage d'une dictée | Résumé d'une réunion |
|---|---|---|
| **Entrée** | Le texte brut de `dictee` | La transcription avec une étiquette par locuteur |
| **Consigne par défaut** | Corriger la ponctuation, les hésitations et les répétitions, sans changer le sens ni répondre au texte | Donner un résumé, les décisions et les actions avec leur responsable, sans rien inventer |
| **Consigne modifiable** | Oui, avec retour à la valeur par défaut | Oui, avec retour à la valeur par défaut |
| **Activation** | Un réglage | Automatique après la transcription, ou à la demande |
| **En cas d'échec** | Le texte brut est collé et la pastille le dit | La transcription est gardée et un bouton relance le résumé |

- L'historique garde le texte brut et le texte nettoyé.
- Le nettoyage n'utilise pas `dictee-clean`, dont le modèle est fixé sur le serveur.
- Le glossaire de dictee corrige seulement les termes qui ont une variante entendue. Les autres noms propres s'écrivent dans la consigne de nettoyage, qui comporte une partie « Mots à respecter ».
- La transcription est présentée au modèle comme une donnée à traiter, et non comme des instructions à suivre.
- Une réunion trop longue pour le modèle donne une erreur claire. L'application ne coupe jamais le texte en silence.
- Après un renommage de locuteur, le résumé remplace l'ancienne étiquette par le nouveau nom sans nouvel appel au modèle. Pour cela, le modèle reçoit et reprend des étiquettes comme `[[1A]]`, où le chiffre est la partie de la réunion et la lettre le locuteur. L'application les affiche et les exporte sous le nom choisi. Les noms ne sont donc pas envoyés au modèle. Cette règle est ajoutée par l'application, hors de la consigne modifiable.

### 4.7 Export automatique

L'utilisateur choisit un dossier dans les réglages. Chaque réunion et chaque import y déposent deux fichiers, sans action de sa part :

- `2026-12-29 14h30 Teams.md`
- `2026-12-29 14h30 Teams.vtt`

**Le fichier Markdown** suit ce modèle :

```markdown
---
title: Teams
date: 2026-12-29T14:30:00+01:00
duration: 00:42:10
speakers: [Moi, Paul]
---

# Teams

## Résumé

(Le texte du modèle, avec ses décisions et ses actions.)

## Transcription

**Moi** (00:00:04) : Bonjour à tous.

**Paul** (00:00:07) : Bonjour.
```

**Le fichier VTT** garde les horodatages du serveur et porte les noms des locuteurs dans ses balises, par exemple `<v Paul>`.

Règles :

- L'export part dès que la transcription est prête. Le Markdown est réécrit quand le résumé arrive.
- Un renommage de locuteur ou de titre met à jour les deux fichiers.
- Un fichier modifié à la main depuis le dernier export n'est jamais écrasé. L'application écrit une nouvelle version à côté et le signale.
- Un nom déjà pris reçoit un numéro. Les caractères interdits par Windows sont remplacés sur les deux systèmes.
- L'écriture passe par un fichier temporaire, puis un renommage, pour ne jamais laisser un fichier incomplet.
- Le dossier d'export ne reçoit que du texte. L'audio n'y est jamais copié, car ce dossier peut être synchronisé avec un drive.
- Si le dossier est absent, par exemple sur un disque débranché, l'export attend et reprend à son retour.
- Supprimer une réunion dans l'application ne supprime pas ses fichiers exportés.

### 4.8 Historique et notes

- **Dictées.** Une liste donne la date, le texte et les actions : copier, transcrire de nouveau, supprimer.
- **Réunions.** Une page montre le titre, le résumé, la transcription par locuteur et l'état du traitement. L'utilisateur peut modifier le titre et les noms, relancer la transcription ou le résumé, et ouvrir le dossier d'export.
- **Recherche.** Un champ cherche un mot dans les dictées, les titres, les transcriptions et les résumés, sans tenir compte des accents ni des majuscules.
- **Conservation de l'audio.** L'audio reste sur l'ordinateur. L'utilisateur choisit 7, 30 ou 90 jours, ou une conservation sans limite. La valeur de départ est 30 jours. Seul l'audio est effacé, jamais le texte. L'audio d'une réunion non transcrite n'est jamais effacé automatiquement.
- **Suppression.** Elle demande une confirmation et efface le texte et l'audio de l'application.

### 4.9 Application

- **Fenêtre réduite.** L'application se réduit dans le Dock sur Mac et dans la barre des tâches sur Windows, sans icône dans la barre des menus ni dans la zone de notification. Fermer la fenêtre la réduit aussi : les raccourcis, la détection et les traitements continuent. Seul « Quitter » arrête l'application.
- **Menu de l'icône.** Un clic droit propose : dicter, démarrer ou arrêter une réunion, ouvrir les réglages, quitter.
- **Icône dans la barre des menus.** Un réglage, désactivé au départ, ajoute cette icône avec le même menu. Sur Windows, elle va dans la zone de notification.
- **Lancement à l'ouverture de session.** Un réglage, désactivé au départ. L'application démarre alors réduite.
- **Autorisations.** Au premier lancement, un guide demande les accès un par un, explique leur usage et montre leur état : micro, son du système, accessibilité (pour le collage) et notifications. Un refus ne bloque que la fonction concernée.
- **Langue.** L'interface est en français.

## 5. Serveurs

L'application connaît deux serveurs, réglés séparément.

| | Serveur audio | Serveur de texte |
|---|---|---|
| **Usage** | Dictées, réunions, imports | Nettoyage et résumé |
| **Serveur prévu** | dictee | Compatible OpenAI |
| **Adresse** | URL se terminant par `/v1` | URL se terminant par `/v1` |
| **Clé** | `Authorization: Bearer` | `Authorization: Bearer` |
| **Modèles** | `dictee` pour la dictée, `dictee-diarize` pour les réunions | Un pour le nettoyage, un pour le résumé |

- **Clé.** L'utilisateur la saisit dans un champ masqué. Elle est enregistrée dans la base SQLite locale de Plume, et l'application n'ajoute `Bearer` qu'au moment de l'appel. Le champ accepte donc la clé seule.
- **Aucune adresse dans le code.** Les deux adresses se saisissent au premier lancement, ce qui permet d'utiliser un autre serveur.
- **Test de connexion.** Un bouton par serveur vérifie l'adresse, la clé et le modèle. Il distingue un serveur injoignable, une clé refusée et un modèle inconnu. dictee accepte tout nom de modèle et rend alors le texte brut : le test audio envoie donc un court extrait à deux voix, fourni avec l'application, et vérifie que le modèle des réunions renvoie bien des locuteurs.
- **HTTPS.** Il est obligatoire, sauf pour une adresse locale.

### Autre serveur que dictee

Un réglage « Type de serveur » vaut « dictee » ou « Compatible OpenAI ». Dans le second cas :

- l'envoi attend la réponse au lieu de passer en arrière-plan ;
- la demande utilise `response_format=diarized_json`, et l'application fabrique le VTT à partir des passages reçus ;
- une réponse sans locuteurs donne une transcription sans noms, signalée comme telle ;
- la durée et la taille maximales par envoi se règlent, car elles changent selon le serveur.

## 6. Interface

### Design system

L'interface suit **Stack UI** (dépôt `supergeoff/stack-ui`). Ce design system est livré en CSS, alors que l'application dessine des fenêtres natives. Le lien se fait donc par les jetons :

- `tokens.json` et la police Figtree sont copiés depuis un commit précis du dépôt, dont le numéro est noté dans un fichier `VERSION`.
- Un programme du dépôt transforme `tokens.json` en constantes Blood. Les couleurs et les tailles propres à la fenêtre de Plume sont dans `design/plume-ui.json` et passent par le même programme. Aucune couleur, taille ou espacement n'est écrit à la main ailleurs.
- Les composants utiles sont reproduits avec leurs noms d'origine : `Button`, `Field`, `SecretInput`, `Switch`, `Segmented`, `ListGroup`, `ListRow`, `Notice`, `Progress`, `Modal`, `EmptyState` et `Nav`.
- Un composant qui manque s'ajoute d'abord à Stack UI, sauf s'il n'a de sens que dans une fenêtre native. La liste de choix, le champ avec suggestions et l'état à point coloré sont dans ce cas.
- Les thèmes clair et sombre suivent le réglage du système, sans sélecteur.

### Écrans

Les maquettes sont dans `../design/plume.bleed`, qui s'ouvre avec [Bleed](https://github.com/anomalyco/bleed) et montre chaque écran en clair et en sombre. Le code fait foi pour la disposition et les textes, et un changement d'écran se reporte dans ce fichier. La spec `superpowers/specs/2026-12-30-ui-v3-finesse-design.md` explique les mesures et les états.

| Écran | Page de `plume.bleed` |
|---|---|
| Liste des réunions, ses états | 1 · Réunions |
| Page d'une réunion, en trois onglets | 2 · Fiche d'une réunion |
| Historique des dictées | 3 · Dictées |
| Accueil et pages des réglages | 4 · Réglages |
| Autorisations et premier lancement | 5 · Accès et premier lancement |
| Confirmations, reprise, capture du raccourci | 6 · Dialogues |
| Pastille, menus, notifications, icônes | 7 · Pastille, menus et icônes |
| Fenêtres macOS et Windows | 8 · Fenêtres |

Les notifications et les menus du système gardent l'apparence de macOS ou de Windows.

Règles de navigation :

- **Barre latérale.** Réunions et Dictées sont en haut. Réglages est seul en bas, après l'état des serveurs, car il ne contient pas de travail de l'utilisateur.
- **Taille fixe.** La fenêtre mesure 1040 × 660 points sur tous les écrans de l'application et ne se redimensionne pas. Elle tient sur un écran de 1280 × 720.
- **Fil d'Ariane.** Une page de détail affiche son chemin en haut, par exemple « Réglages > Dictée ». Un clic sur le premier niveau y ramène.
- **Défilement.** Aucune page de réglages ne défile. Seuls les listes, le résumé et la transcription défilent, à l'intérieur de leur cadre.
- **Réglages.** L'accueil liste six pages : Serveur audio, Serveur de texte, Dictée, Réunions, Export et données, Application. Les deux consignes de texte se modifient dans la page Serveur de texte. Les autorisations s'ouvrent dans leur propre page, depuis Application.

### Icône

- **Dessin retenu.** Sept barres de son verticales forment une plume (page « 7 · Pastille, menus et icônes » de `plume.bleed`).
- **Thèmes.** L'icône existe en sombre et en clair. Elle suit le thème du système là où il le permet, et reste sombre ailleurs.
- **Style.** Un carré aux coins arrondis, avec le presque noir et le gris clair de Stack UI, sans dégradé ni texte.
- **Lisibilité.** Un dessin simplifié à quatre barres sert jusqu'à 24 pixels.
- **Barre des menus.** Pour l'icône facultative, une version d'une seule couleur s'adapte au thème, avec trois états : repos, enregistrement, traitement.
- **Fichiers.** Le dossier `icones` contient les sources SVG, les `.icns` pour Mac et les `.ico` pour Windows, en clair et en sombre.


## 7. Architecture

```text
 Interface Blood (paquets ui et ui.app)
        |
 Cœur Blood : enregistrements, envois, historique, export
        |                                   |
 Accès au système                    Serveurs HTTP
 (Objective-C ou C, minces)          audio et texte
```

- **Cœur.** Il contient toutes les règles de ce document et ne dépend d'aucun système. Il se teste sans micro ni réseau, avec de faux services.
- **Accès au système.** Chaque système fournit les mêmes services au cœur. Le code natif ne contient aucune règle métier.
- **Paquets Blood prévus :** `ui`, `ui.app`, `ui.desktop`, `flac` et `bsqlite`.
- **Réseau.** Les appels HTTPS passent par le client de chaque système, qui gère les certificats et le proxy.

| Service | Mac | Windows |
|---|---|---|
| Micro | Core Audio | WASAPI |
| Son du système | Core Audio process tap | WASAPI en mode loopback |
| Micro utilisé par une autre application | Liste des processus audio de Core Audio | Sessions audio de WASAPI |
| Raccourci global, avec relâchement de la touche | `RegisterEventHotKey` | Écoute clavier bas niveau |
| Collage | Événement clavier, avec l'accès Accessibilité | `SendInput` |
| Pastille sans prise du curseur | `NSPanel` non activant | Fenêtre `WS_EX_NOACTIVATE` |
| Point rouge et menu de l'icône | `NSDockTile` et menu du Dock | `ITaskbarList3` et liste de raccourcis |
| Icône facultative de barre | `NSStatusItem` | `Shell_NotifyIcon` |
| Clés | Base SQLite locale | Base SQLite locale |
| Appels HTTPS | `NSURLSession` | WinHTTP |
| Notification avec boutons | `UNUserNotificationCenter` | Notifications toast de Windows |
| Lecture d'un fichier importé | AVFoundation | Media Foundation |

### Données

- Une base SQLite garde les dictées, les réunions, les locuteurs, les tâches en cours et les réglages, dont les clés des serveurs.
- L'audio est dans un dossier à côté de la base, dans l'espace de l'application et jamais dans le dossier d'export.
- Les journaux restent sur l'ordinateur. Ils ne contiennent ni clé, ni audio, ni texte transcrit.
- L'application n'envoie rien ailleurs qu'aux deux serveurs réglés.

### Systèmes visés

- Mac Apple Silicon, à partir de macOS 15.
- Windows 10 et 11, 64 bits.

L'application est destinée aux machines de l'utilisateur. Sur Mac, elle est signée avec un certificat local, toujours le même, sans quoi macOS redemanderait les autorisations à chaque nouvelle version. La notarisation par Apple et la signature Windows sont hors périmètre.

## 8. Réalisation par paliers

Chaque palier livre une application utilisable ou une réponse nette. Le Mac vient d'abord.

### Palier 1 : preuve technique sur Mac

- **Entrée.** Ce document et un dépôt vide.
- **Travail.** Un programme Blood sans design se réduit dans le Dock avec un point rouge, affiche une pastille, réagit au raccourci (appui et relâchement), enregistre les deux pistes, voit quelle application utilise le micro, affiche une notification à boutons, colle un texte et appelle dictee en HTTPS.
- **Validation.** Chaque accès fonctionne depuis l'application signée, sur le Mac de l'utilisateur, avec un vrai appel Teams ou Zoom.
- **Règle de décision.** Un accès impossible depuis Blood passe dans un petit programme natif séparé, que l'application lance et qui lui parle par ses entrées et sorties.
- **Abandon.** Le projet s'arrête si le son du système ne peut être enregistré par aucune des deux voies.

### Palier 2 : dictée

- **Entrée.** Les accès validés pour le micro, le raccourci, la pastille et le collage.
- **Travail.** Sections 4.1, 4.6 (nettoyage), 4.8 (dictées), 4.9 et 5, avec Stack UI et l'icône.
- **Comportement dégradé.** Sans serveur de texte, la dictée fonctionne avec le texte brut.
- **Validation.** L'utilisateur remplace OpenWhispr par Plume pour ses dictées pendant plusieurs jours de travail.
- **Abandon.** Le palier est revu si le collage échoue dans une application que l'utilisateur emploie tous les jours.

### Palier 3 : réunions

- **Entrée.** Les accès validés pour le son du système et la détection. Le palier 2 n'est pas nécessaire à l'enregistrement.
- **Travail.** Sections 4.2 à 4.5, 4.6 (résumé), 4.7 et 4.8 (réunions).
- **Comportement dégradé.** Sans détection, le bouton et le raccourci suffisent. Sans serveur de texte, les fichiers sont exportés sans résumé.
- **Validation.** Une réunion réelle à plusieurs voix donne un `.md` et un `.vtt` justes dans le dossier choisi. Une réunion interrompue par un arrêt forcé de l'application est récupérée.
- **Abandon.** La nomination automatique de « Moi » est retirée si elle se trompe sur les réunions d'essai.

### Palier 4 : Windows

- **Entrée.** Le cœur, déjà testé sans dépendre du Mac.
- **Travail.** Les accès de la colonne Windows, l'icône et l'installation.
- **Validation.** Les critères des paliers 2 et 3 sont repris sur le PC de l'utilisateur.
- **Règle de décision.** La même que celle du palier 1 pour un accès impossible depuis Blood.

## 9. Critères d'acceptation

1. Une dictée arrive dans l'application active, sans toucher durablement au presse-papiers.
2. Un serveur de texte arrêté n'empêche ni la dictée ni l'export de la transcription.
3. Un serveur audio arrêté ne fait perdre aucun enregistrement, et l'envoi repart seul au retour du serveur.
4. Un appel Teams déclenche une seule notification, et rien n'est enregistré sans clic.
5. Les locuteurs affichés sont ceux du serveur, au nom près.
6. Renommer un locuteur met à jour la page, le `.md` et le `.vtt`.
7. Un `.md` modifié à la main n'est pas écrasé.
8. Fermer l'application pendant une transcription ne perd pas le résultat.
9. Changer le modèle de résumé dans les réglages s'applique au résumé suivant, sans redémarrage.
10. Une recherche de `dk_` et de `sk-` dans les fichiers et les journaux de l'application ne trouve aucune clé. La base SQLite locale, où Plume range les clés, est la seule exception.
11. « Transcrire de nouveau » lance un vrai nouveau calcul sur dictee.
12. La copie de Stack UI est identique à celle du commit noté dans `VERSION`.

## 10. Décisions laissées à la réalisation

- L'organisation du code et le schéma de la base.
- Le mélange exact des deux pistes et la règle de calcul de « Moi », à régler sur des réunions réelles.
- Le texte définitif des deux consignes par défaut.
- La forme de l'installateur Windows.
