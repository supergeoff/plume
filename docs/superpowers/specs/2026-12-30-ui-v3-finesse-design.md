# Interface de Plume, version 3 : ce que le dev doit changer

Cette spec complète les maquettes, réunies depuis dans `design/plume.bleed`. La maquette montre
le résultat, la spec donne la cause de chaque écart, le fichier à modifier et la valeur à écrire. En
cas de désaccord entre les deux, la spec l'emporte. Elle remplace les décisions visuelles de
`2026-12-29-ui-v2-design.md`.

## 1. Objectif et limites

L'interface actuelle paraît plus lourde que les autres applications Stack UI. Trois
demandes guident ce travail :

1. Réglages quitte la liste Réunions, Dictées et descend seul en bas de la barre latérale.
2. Les contours du thème sombre deviennent aussi discrets que dans un navigateur.
3. La police s'affiche avec les mêmes graisses et les mêmes tailles que sur les sites Stack UI.

Restent inchangés : la fenêtre fixe de 1040 × 660 points, le fil d'Ariane, les textes non cités ici,
la base SQLite, les échanges avec les serveurs, les règles d'enregistrement et d'export. `tokens.json`
et la police variable copiés depuis Stack UI ne sont jamais modifiés.

**Niveau de preuve.** Les écarts viennent de la lecture du code et de calculs. L'application n'a pas
été lancée pendant l'analyse. Les deux causes à confirmer sur l'écran sont signalées par
« à mesurer » (parties 2.1 et 2.2), et le lot 0 les mesure avant toute modification.

## 2. Pourquoi l'application diffère des sites

### 2.1 Contours trop clairs en sombre (à mesurer)

Dans Stack UI, `border` vaut blanc à 12 % et `input` blanc à 15 % en sombre. Un navigateur mélange ces
couleurs transparentes dans l'espace sRGB. La documentation de Blood indique que son moteur les mélange
en lumière linéaire, ce qui éclaircit fortement le résultat.

| Couleur transparente | Fond | Dans un navigateur | En mélange linéaire |
|---|---|---|---|
| `border` | `#151515` | `#313131`, contraste 1,40 | `#646464`, contraste 3,09 |
| `border` | `#0b0b0b` | `#292929`, contraste 1,35 | `#636363`, contraste 3,28 |
| `input` | `#242424` | `#454545`, contraste 1,62 | `#717171`, contraste 3,18 |
| fond de succès | `#151515` | `#1e3128` | `#24563d` |
| fond d'alerte | `#151515` | `#392f1b` | `#6d521f` |
| fond d'erreur | `#151515` | `#3b2524` | `#723733` |

**Correction : l'interface n'utilise plus aucune couleur transparente**, sauf le voile derrière un
dialogue. Les nouvelles couleurs sont opaques, donc le mode de mélange n'a plus d'effet. Cette
correction reste valable même si la mesure désigne une autre cause.

Deux défauts aggravent l'effet. `draw_sidebar` pose une bordure sur les quatre côtés
(`border_w: 1.0`), qui double le trait `title-div` et le bord de la fenêtre. Chaque liste, carte,
champ et état vide porte aussi son propre cadre.

### 2.2 Graisses de police décalées (à mesurer)

`register_fonts` (`pkg/app/main.blood`) charge `Figtree-Variable.ttf` quatre fois avec les index 0 à 3
pour Regular, Medium, SemiBold et Bold. Or les graisses nommées du fichier commencent à Light :

| Index | Graisse dans le fichier | Graisse attendue par Plume |
|---|---|---|
| 0 | 300 Light | 400 Regular |
| 1 | 400 Regular | 500 Medium |
| 2 | 500 Medium | 600 SemiBold |
| 3 | 600 SemiBold | 700 Bold |
| 4 | 700 Bold | non chargée |

Si Blood lit cet index comme une graisse nommée, tout le texte est trop maigre d'un cran. S'il le lit
comme un numéro de police dans une collection, les quatre graisses peuvent être identiques. La
documentation ne tranche pas. **Trois fichiers à graisse fixe suppriment la question** (partie 4.2).

Les tailles diffèrent aussi : l'application prend les tailles pleines de Stack UI (15 et 13 px), les
adresses et les modèles sont en police à chasse fixe, et la pastille utilise Consolas et Segoe UI sous
Windows, la police du système sous macOS.

### 2.3 Barre de titre en double

La fenêtre `.Standard` a déjà une barre de titre native. `draw_app` dessine dessous une seconde barre
de 40 points avec « Plume ». Avec le logo de la barre latérale, le nom apparaît trois fois.

## 3. Structure de la fenêtre

```text
┌ barre de titre native, couleur chrome, sans texte ───────────────┐
│ chrome, 208       ╭ panneau de contenu, couleur pane ────────────│
│  logo  Plume      │  Titre                         actions       │
│                   │                                              │
│  Réunions         │  contenu                                     │
│  Dictées          │                                              │
│                   │                                              │
│  ● Serveurs…      │                                              │
│  Réglages         │                                              │
└───────────────────┴──────────────────────────────────────────────┘
```

- La barre native et la barre latérale ont la même couleur et aucun trait entre elles.
- Le panneau de contenu occupe le reste, soit 832 × 660. Seul son coin supérieur gauche est arrondi,
  à 12 points (`Style.radii`). Son arête gauche et haute mesure 1 point en clair et disparaît en sombre,
  car sa couleur y est celle du panneau. `border_w` traçant les quatre côtés, dessiner une boîte
  extérieure de couleur `edge` (rayon 12, marge de 1 point à gauche et en haut), puis le panneau dedans
  (rayon 11).
- La barre latérale contient, de haut en bas : la marque, 20 points d'écart, Réunions, Dictées, un
  espace souple, l'état des serveurs, 8 points d'écart, Réglages.
- Une page ouverte depuis Réglages garde Réglages actif, comme aujourd'hui dans `nav_active`.
- Premier lancement : pas de barre latérale ni de panneau, tout le fond est en couleur `chrome`.

## 4. Fondations

### 4.1 Couleurs

Créer `design/plume-ui.json`. Une référence entre accolades pointe vers `tokens.json`, les autres
valeurs sont les mélanges précalculés des transparences de Stack UI sur `#151515`. Le bloc `type` montre
deux exemples et reçoit tous les styles de la partie 4.3.

```json
{
  "color": {
    "chrome":            { "light": "{gray-50}",  "dark": "{gray-950}" },
    "pane":              { "light": "{gray-0}",   "dark": "{gray-900}" },
    "edge":              { "light": "{gray-150}", "dark": "{gray-900}" },
    "line":              { "light": "{gray-150}", "dark": "{gray-800}" },
    "outline":           { "light": "{gray-200}", "dark": "{gray-700}" },
    "nav-selected":      { "light": "{gray-150}", "dark": "{gray-850}" },
    "row-hover":         { "light": "{gray-50}",  "dark": "{gray-850}" },
    "control":           { "light": "{gray-100}", "dark": "{gray-800}" },
    "control-hover":     { "light": "{gray-150}", "dark": "{gray-700}" },
    "thumb":             { "light": "{gray-0}",   "dark": "{gray-700}" },
    "menu":              { "light": "{gray-0}",   "dark": "{gray-850}" },
    "switch-off":        { "light": "{gray-500}", "dark": "{gray-600}" },
    "ok-surface":        { "light": "{green-100}", "dark": "#1e3128" },
    "warn-surface":      { "light": "{amber-100}", "dark": "#392f1b" },
    "bad-surface":       { "light": "{red-100}",   "dark": "#3b2524" },
    "bad-surface-hover": { "light": "#fbd2cd",     "dark": "#502f2c" },
    "info-surface":      { "light": "{blue-100}",  "dark": "#232b3b" }
  },
  "type": {
    "welcome": { "size": 24, "weight": 600, "line": 30, "spacing": -0.3 },
    "title":   { "size": 20, "weight": 600, "line": 26, "spacing": -0.2 }
  }
}
```

| Nom | Emploi |
|---|---|
| `chrome` | barre native, barre latérale, fond du premier lancement |
| `pane` | panneau de contenu, champ actif |
| `edge` | arête gauche et haute du panneau |
| `line` | trait entre deux lignes d'une liste |
| `outline` | contour d'un menu ou d'un dialogue, jamais ailleurs |
| `nav-selected`, `row-hover` | entrée active de la barre latérale, ligne survolée |
| `control`, `control-hover` | bouton secondaire, champ, touche de clavier, fond du choix segmenté, option de menu survolée |
| `thumb` | option choisie du choix segmenté |

Les textes et les accents gardent les noms actuels : `foreground`, `muted_foreground`, `primary`,
`primary_foreground`, `button_primary_bg_hover`, `success`, `warning`, `destructive`, `info`, `focus`,
`overlay`.

**`tools/gen_tokens.py`** : lire ce second fichier, résoudre ses références avec `resolve`, et ajouter
ses noms à `Palette`. Le script s'arrête avec une erreur si une couleur de `plume-ui.json` n'est pas
opaque ou si un nom existe déjà. Retirer de la liste `semantic` les noms qui ne servent plus :
`background`, `card`, `card-foreground`, `muted`, `border`, `input`, `accent`, `accent-foreground`, les
quatre `*-surface` de Stack UI, `button-secondary-*`, `button-danger-*`, `switch-bg-off`, `field-bg*`.
Le compilateur signale alors tout emploi oublié.

**`scripts/check-droplets.sh`** : ajouter `design/plume-ui.json` aux ressources obligatoires. La
comparaison de `tokens.json` avec Stack UI reste identique.

### 4.2 Police

Produire trois fichiers dans `design/plume-fonts/`, avec une copie de `OFL.txt` :

```bash
for g in 400:Regular 500:Medium 600:SemiBold; do fonttools varLib.instancer design/stack-ui/fonts/Figtree-Variable.ttf wght=${g%%:*} --static --update-name-table -o design/plume-fonts/Figtree-${g##*:}.ttf; done
```

Cette conversion a été essayée avec fonttools 4.69.1 : chaque fichier pèse environ 40 Ko, porte la bonne
graisse et conserve les chiffres de largeur égale (`tnum`).

| Fichier | Changement |
|---|---|
| `pkg/app/paths.blood`, `font_file` | Prend le nom du fichier en paramètre et cherche dans `fonts/` des ressources, puis dans `design/plume-fonts/` en développement. |
| `pkg/app/main.blood`, `register_fonts` | Enregistre Regular, Medium et SemiBold, chacun avec l'index `0u8`. `FACE_BOLD` reçoit aussi SemiBold, pour qu'un oubli ne retombe pas sur une autre police. Un fichier absent s'écrit dans le journal. |
| `scripts/build-app.sh`, `scripts/package-windows.ps1` | Copient les trois fichiers et `OFL.txt` à la place de la police variable. |
| `scripts/check-droplets.sh` | Exige la présence des trois fichiers. |

### 4.3 Styles de texte

Aucun texte n'est en graisse 700 ni en police à chasse fixe. Ces styles remplacent toutes les fonctions
de police de `kit.blood`.

| Fonction | Taille / graisse | Hauteur de ligne | Emploi |
|---|---|---|---|
| `welcome_font` | 24 / 600, espacement −0,3 | 30 | titre du premier lancement |
| `title_font` | 20 / 600, espacement −0,2 | 26 | titre de page et dernier niveau du fil d'Ariane |
| `crumb_font` | 20 / 500, espacement −0,2 | 26 | premier niveau du fil d'Ariane, en `muted_foreground` |
| `dialog_title_font` | 16 / 600 | 22 | titre de dialogue |
| `section_font` | 14 / 600 | 20 | Locuteurs, Décisions, nom « Plume » |
| `body_font` | 14 / 400 | 22, ou 20 dans une dictée | résumé, transcription, dictée |
| `row_font` | 14 / 500 | 19 | titre de ligne, navigation, nom d'un locuteur |
| `control_font` | 13 / 500 | 18 | bouton, option, libellé de champ |
| `field_font` | 13 / 400 | 18, ou 20 sur plusieurs lignes | valeur d'un champ, encart, texte de dialogue |
| `caption_font` | 12 / 400 | 17 | sous-titre de ligne, aide |
| `label_font` | 12 / 500 | 17 | titre de groupe, état, touche de clavier |

Les tailles viennent du bloc `type` de `plume-ui.json`, donc du générateur, comme les couleurs. Les durées,
les heures et les pourcentages utilisent `tabular_digits`. `letter_spacing` n'est documenté que pour
Android : si l'option n'a pas d'effet sur ordinateur, garder un espacement nul.

### 4.4 Dimensions

| Élément | Valeur |
|---|---|
| Barre latérale | largeur 208, marge intérieure 12 |
| Panneau | 20 en haut, 32 à gauche et à droite |
| En-tête de page | hauteur 32, puis 20 d'écart |
| Bouton et champ | hauteur 32, rayon 8, marge 12 (bouton) ou 10 (champ) |
| Petit bouton, dans une ligne | hauteur 28, rayon 8, marge 10 |
| Bouton icône | 28 × 28, rayon 6, icône 16 |
| Ligne de liste | hauteur minimale 56, marge 9 × 12, rayon 8, écart 14 |
| Titre de groupe | 20 au-dessus, 4 au-dessous ; 16 au-dessus du premier sous une recherche ; 0 sous l'en-tête |
| Choix segmenté | hauteur 32, rayon 8, marge 3, option de rayon 6 |
| Interrupteur | 36 × 20, bouton de 16 à 2 du bord |
| Zone de texte | hauteur 96, marge 8 × 10 |
| Menu | rayon 10, marge 4, option de 30 et rayon 6 |
| Dialogue | largeur 400, rayon 12, marge 20 |
| Icônes | 18 dans une ligne, 16 en navigation, 14 dans un bouton |

## 5. Composants (`pkg/app/kit.blood`)

| Composant | Changement |
|---|---|
| `nav_item` | Ligne de 32, rayon 8, marge 10, écart 10. L'icône de 16 perd sa tuile. Repos : texte et icône `muted_foreground`. Survol : `foreground`, sans fond. Actif : `foreground` sur `nav-selected`. La graisse reste 500 dans tous les états. |
| `brand_mark` | 22 dans la barre latérale, 40 au premier lancement. Le tracé passe à une épaisseur de 7 et une échelle de 0,72 pour rester lisible. |
| `button`, `button_icon`, `button_disabled` | Hauteur 32. Secondaire : `control` puis `control-hover`. Fantôme : texte `muted_foreground`, puis `foreground` sur `row-hover`. Danger : `bad-surface` puis `bad-surface-hover`. Désactivé : opacité 40 %. |
| `button_small` | Nouveau, hauteur 28, pour toute action placée dans une ligne. |
| `icon_button` | 28 × 28, survol `control`. L'icône passe en `foreground` au survol. |
| `field`, `field_compact`, `field_inline`, `search_field` | Hauteur 32, aucune bordure au repos ni au survol. Actif : fond `pane` et contour `primary` de 1,5. Le paramètre `mono` disparaît. Libellé à 6 du champ. |
| `text_area` | Nouveau, bâti sur `v.editor` et `ui.SharedDocument`. Hauteur 96, défilement interne, mêmes états que `field`. |
| `secret_input` | Le bouton Remplacer (ou Saisir) devient un texte de 12 / 500 à l'intérieur du champ, à droite. En saisie, le champ est suivi de deux boutons de 32 : « Enregistrer » (principal, à la place de « Ranger ») et « Annuler ». La clé reste masquée. |
| `select` | Nouveau. Au repos, un champ avec un chevron bas. Ouvert, un menu à 4 sous le champ, de même largeur, fond `menu`, contour `outline`, ombre. L'option choisie porte une coche. Huit options visibles au plus, puis défilement. Le menu s'ouvre vers le haut si la place manque en bas. Clic extérieur et Échap ferment, flèches et Entrée choisissent. |
| `combo_field` | Nouveau. Un champ modifiable avec le même chevron et le même menu, pour les modèles. |
| `switch_control` | 36 × 20, sans ombre. Bouton `primary_foreground` si activé, blanc sinon. Toute la piste est cliquable, alors que seul le bouton rond l'est aujourd'hui. |
| `segmented_at` | Hauteur 32, fond `control`, option choisie sur `thumb`. Aujourd'hui l'option choisie utilise `card`, plus sombre que son fond en sombre. Les libellés passent à 500. Largeurs : 210 (mode), 270 (fin de dictée), 340 (conservation). Les onglets d'une réunion prennent la largeur de leur texte plus 14 de chaque côté. |
| `status` | Remplace `badge`. Un point de 6 et un texte de 12 / 500, sans fond. Voir le tableau suivant. |
| `notice` | Fond de couleur, texte `foreground`, rayon 8, marge 8 × 12, sans bordure. La bordure à 28 % d'opacité disparaît. |
| `progress_at` | Largeur 180, hauteur 2, piste `control-hover`, remplissage `primary`. |
| `list_group`, `list_divider`, `list_row` | Le groupe perd fond, cadre et ombre. Le trait `line` commence et finit à 12 des bords de la ligne, donc aligné sur le texte. Le survol arrondi dépasse de 12 de chaque côté du texte. |
| `group_title` | Nouveau : titre de groupe en `label_font`, `muted_foreground`. |
| `empty_state` | Sans cadre. Icône de 24, titre de 14 / 600 et texte de 13, centrés dans l'espace restant. |
| `modal` | Fond `menu`, contour `outline`, dimensions de la partie 4.4. |
| `key_cap` | Hauteur 24, rayon 6, marge 8, fond `control`, écart de 4 entre deux touches. |
| `card`, `card_style`, `scroll_card_style`, `icon_tile`, `page_header`, `switch_row`, `mono_font` | Supprimés, ainsi que les fonctions restées sans appel. |

**Dépassement des lignes.** Une zone défilante coupe ce qui dépasse d'elle. Le panneau prend donc une
marge horizontale de 20, les lignes gardent leur marge intérieure de 12, et l'en-tête, la recherche, les
titres de groupe et les formulaires sont placés dans une boîte de marge horizontale 12. Le texte est
ainsi toujours à 32 du bord et le survol n'est jamais coupé.

**Focus clavier.** Un bouton atteint au clavier reçoit un contour `focus` de 2, à 2 de son bord. Un clic
de souris ne l'affiche pas. Si Blood n'expose pas la différence, conserver son anneau de focus par
défaut avec la couleur `focus`.

**États.** Une situation normale reste grise, la couleur signale ce qui demande de l'attention.

| Situation | Point | Texte |
|---|---|---|
| Exportée | aucun | `muted_foreground` |
| Connecté, Accordé, Toutes accordées, Serveurs joignables | `success` | `muted_foreground` |
| En attente du serveur, Nouvelle version exportée, À vérifier, serveur injoignable | `warning` | `warning` |
| Enregistrement, Transcription arrêtée, Échec, Refusé | `destructive` | `destructive` |
| Traitement, Résumé en cours, Transcription terminée | `info` | `info` |
| À régler, En attente, Annulée | aucun | `muted_foreground` |

**Icônes.** Le code utilise des noms de symboles Apple. Vérifier sur Windows que chaque nom affiche une
icône. Tout symbole absent est remplacé par un tracé dessiné avec `v.canvas_static`, comme
`brand_mark`, à partir des formes de la maquette (épaisseur 1,6 pour une grille de 24).

## 6. Écrans (`pkg/app/screens.blood`)

### 6.1 Coquille

- **`draw_app`** : supprimer `titlebar` et `title-div`, puis appliquer la partie 3.
- **`draw_sidebar`** : largeur 208, fond `chrome`, sans bordure. Déplacer `nav-settings` après l'espace
  souple et l'état des serveurs.
- **`page_bar`, `crumb_bar`, `crumb_trail`, `crumb_parent`** : hauteur 32, polices `title_font` et
  `crumb_font`. L'accueil des réglages utilise `page_bar` au lieu de son en-tête séparé.

L'état des serveurs dépend de l'adresse, de la clé et du dernier test. La première ligne vraie du
tableau s'applique.

| Condition | Texte |
|---|---|
| Une adresse est vide ou une clé manque | « Serveurs à régler » |
| Un test est en cours ou n'a pas encore eu lieu | « Vérification des serveurs », gris sans point |
| Les deux tests ont échoué | « Serveurs injoignables » |
| Le test audio a échoué | « Serveur audio injoignable » |
| Le test texte a échoué | « Serveur de texte injoignable » |
| Les deux serveurs répondent | « Serveurs joignables » |

### 6.2 Réunions (`draw_meetings`)

- Regrouper les réunions par jour local, de la plus récente à la plus ancienne. Le titre de groupe vaut
  « Aujourd'hui », « Hier » ou la date (« 21 décembre 2026 »). Un groupe vide après une recherche n'est
  pas affiché.
- Ajouter dans `pkg/core/text.blood` deux fonctions pures : `day_label_french(epoch_s, now_s,
  offset_minutes)` et `format_time_french(epoch_s, offset_minutes)`, qui renvoie « 14 h 30 ».
  `format_date_french` réutilise la seconde. Tester minuit, le changement d'année et le premier du mois.
- Le sous-titre contient l'application, l'heure et la durée : « Teams, 14 h 00, 42 min ». La date est
  déjà dans le titre du groupe.
- Icônes sans tuile : `person.2` pour une réunion, `doc` pour un fichier importé.
- Pendant un enregistrement, l'état affiche « Enregistrement, 12 min 04 s » et le sous-titre omet la
  durée. Supprimer le bouton `stop-row`, car « Arrêter » est déjà dans l'en-tête.
- « Renvoyer » devient un petit bouton. Un clic dessus ne doit pas ouvrir la réunion.
- Supprimer la zone `drop`. Elle annonce un dépôt de fichier, mais ne fait qu'ouvrir le sélecteur, comme
  « Importer un fichier ». Le dépôt demandé par le PRD (4.5) reste à développer séparément.
- Liste vide : masquer la recherche et afficher « Aucune réunion », puis « Enregistre une réunion ou
  importe un fichier audio ou vidéo. » Pour une recherche sans résultat, garder la recherche et
  afficher « Aucune réunion trouvée », puis « Essaie un autre mot. »

### 6.3 Page d'une réunion (`draw_meeting_detail`)

- Le titre modifiable reste sur place, en `title_font`, avec un crayon de 14. Il se tronque avant les
  boutons si la place manque.
- **Résumé** : retirer la carte. Largeur de lecture 640, date en légende, texte en `body_font` avec
  22 de hauteur de ligne. Une ligne qui commence par `#` s'affiche en `section_font` avec 20 au-dessus
  et 4 au-dessous. Une ligne qui commence par `- ` ou `* ` devient une puce. Les autres marques Markdown
  restent du texte. Le découpage est une fonction pure et testée de `pkg/core`. Le fichier exporté ne
  change pas.
- **Transcription** : retirer la carte et les traits. Chaque prise de parole a l'horodatage dans une
  colonne de 56, puis le nom et le texte. Largeur maximale 720, écart de 18.
- **Locuteurs et fichiers** : retirer les trois cartes, garder deux colonnes séparées par 48. La lettre
  du locuteur est un texte gris dans une colonne de 20. Un fichier exporté affiche son nom, et son
  chemin complet au survol si Blood fournit une infobulle.

### 6.4 Dictées (`draw_dictations`, `dictation_row_body`)

- Même regroupement par jour. Le sous-titre commence par l'heure : « 14 h 12, 8 s, nettoyée ».
- Le texte brut perd son encadré. Il reste sous la dictée, à 8, avec le titre « Texte brut » en 12 / 500
  et le contenu en 13 / 400 gris.
- Toutes les lignes sont alignées en haut, avec une marge verticale de 11.
- « Copier » n'apparaît que si la dictée contient du texte.
- L'erreur éventuelle s'affiche sous le sous-titre, sur plusieurs lignes si nécessaire.

### 6.5 Accueil des réglages (`draw_settings_home`)

| Groupe | Lignes |
|---|---|
| Serveurs | Serveur audio, Serveur de texte |
| Utilisation | Dictée, Réunions |
| Cet ordinateur | Export et données, Application |

Les icônes de 18 n'ont plus de tuile. Les textes et les destinations ne changent pas.

### 6.6 Pages de réglages

Aucune page ne défile en taille normale, comme le demande le PRD.

| Page | Changement |
|---|---|
| Serveur audio | Retirer la carte. Grille de deux colonnes, 32 entre colonnes et 20 entre rangées. Le choix du type prend toute la largeur de sa colonne. |
| Serveur de texte | Même grille. Les deux modèles deviennent des `combo_field` remplis par `text_models`. Supprimer les lignes « Nettoyage : » et « Résumé : » et leurs liens. Les deux consignes deviennent des `text_area`. Le lien devient « Revenir à la consigne par défaut », en 12 gris souligné. |
| Dictée | Le crayon devient un petit bouton « Modifier ». Le micro devient un `select` de 240. |
| Réunions | Champs de limite de 100 de large, sans police à chasse fixe. Le raccourci reste non modifiable, comme aujourd'hui. |
| Export et données | Le chemin passe en `caption_font`, tronqué au milieu, avec `~` pour le dossier personnel. « Changer » devient un petit bouton. Les deux badges deviennent le texte « .md et .vtt ». |
| Application | Seule la mise en forme change. La ligne Autorisations n'a pas de tuile d'icône. |
| Autorisations | « Réglages… » devient « Ouvrir les réglages » sur une ligne refusée. Supprimer les quatre boutons du bas, déjà couverts par les lignes. |

**Choix du micro.** L'application demande déjà la liste au démarrage (`audio.inputs`, requête
`mic_list`), mais ne lit jamais la réponse.

1. Ajouter à l'état une liste `{ uid, name, is_default }` remplie par la réponse `mic_list`.
2. Redemander la liste à chaque ouverture de la page Dictée.
3. La première option est « Micro du système » et enregistre une valeur vide.
4. Choisir un micro enregistre son `uid` dans `mic_uid`, comme le champ actuel.
5. Si le `uid` enregistré n'est plus dans la liste, afficher « Micro débranché » sans effacer le choix.

### 6.7 Premier lancement (`draw_onboarding`)

Colonne de 560 centrée, à 56 du haut. Logo de 40, titre de 24, puis la liste sans cadre. « Continuer »
devient le bouton principal. Une permission refusée suit la règle de la page Autorisations.

## 7. Code natif

### 7.1 Barre de titre

Ajouter `plume_app_set_chrome(unsigned int chrome, unsigned int outline, int dark)` dans les deux fichiers natifs et l'appeler
après l'ouverture de la fenêtre, puis à chaque changement de thème. Blood transmet les deux couleurs, donc aucune
n'est écrite dans le code natif.

| Système | Fichier | Réglage |
|---|---|---|
| macOS | `pkg/app/mac/app_native.m` | `titlebarAppearsTransparent = YES`, `titleVisibility = NSWindowTitleHidden`, `backgroundColor` égal à `chrome`. Ne pas ajouter `NSWindowStyleMaskFullSizeContentView`, qui changerait la hauteur utile. |
| Windows 11 | `pkg/app/win/app_native_win.c` | `DwmSetWindowAttribute` avec `DWMWA_USE_IMMERSIVE_DARK_MODE` (20), `DWMWA_CAPTION_COLOR` (35), `DWMWA_BORDER_COLOR` (34, valeur `outline`) et `DWMWA_TEXT_COLOR` (36, égal à `chrome` pour masquer le titre). `dwmapi` est déjà lié. Convertir RGB en `COLORREF`. |
| Windows 10 | même fichier | Seul le mode sombre s'applique. Les autres appels échouent sans effet et leur erreur est ignorée. |

La fenêtre garde son nom « Plume » pour la barre des tâches, le Dock et les lecteurs d'écran.

### 7.2 Pastille de dictée

| Point | Aujourd'hui | À obtenir |
|---|---|---|
| Forme | 150 × 56, ou 64 de haut avec un texte | capsule de 40 de haut, largeur selon le contenu, marge 16, écart 10 |
| Couleurs | noir bleuté transparent | fond `#151515`, contour `#2f2f2f`, contenu `#ececec`, dans les deux thèmes |
| Police | Consolas et Segoe UI, ou police système | Figtree Medium 13, chiffres de largeur égale |
| Contenu | niveau et durée toujours visibles, texte au-dessus | une icône et un texte, selon l'état |
| Durée | « 00:07 » | « 0:07 » |

| État | Icône | Texte |
|---|---|---|
| Écoute | cinq barres animées par le niveau, 3 de large, 6 à 18 de haut | durée |
| Transcription, collage | trois points | « Transcription » |
| Attente du serveur | trois points | « Attente du serveur » |
| Texte collé | coche | « Texte collé » |
| Texte copié à la demande | copie | « Texte copié » |
| Collage impossible | copie | « Collage impossible » |
| Annulé, erreur ou autre message | aucune | message reçu |

- `pill.update` reçoit un champ facultatif `state` : `listening`, `working`, `done`, `copied` ou
  `message`. Sans ce champ, le helper affiche la durée et le texte reçu. `native/README.md` documente le
  champ. `actions.blood` envoie l'état à chaque endroit où il change `dict_pill_text`, y compris les
  messages composés, qui utilisent `message`.
- `gen_tokens.py` écrit les trois couleurs de la pastille dans `native/plume_tokens.h`, inclus par les deux
  helpers. Le protocole reste ainsi inchangé sur ce point. `check-droplets.sh` vérifie que ce fichier est
  à jour, comme `tokens.blood`.
- **macOS** : charger Figtree avec `CTFontManagerRegisterFontsForURL` et la portée du processus.
- **Windows** : charger Figtree avec `AddFontResourceExW` et `FR_PRIVATE`. `CreateRoundRectRgn` crée des
  bords en escalier, donc dessiner dans une image 32 bits avec transparence et l'afficher avec
  `UpdateLayeredWindow`. Dessiner à quatre fois la taille puis réduire suffit à lisser les bords, sans
  nouvelle bibliothèque. Retirer `SetLayeredWindowAttributes`, incompatible avec cette méthode.
- **Échelle Windows** : aucun réglage DPI n'a été trouvé dans `native/win`. Activer le mode
  « par écran, version 2 » au démarrage du helper et multiplier les dimensions par `DPI / 96`.
- Le comportement ne change pas : la pastille reste au-dessus, ne prend pas le focus et laisse passer
  les clics.

Les notifications et les menus de la zone de notification restent dessinés par le système.

## 8. Ordre de travail

| Lot | Contenu | Terminé quand |
|---|---|---|
| 0. Mesure | Captures de l'application actuelle, clair et sombre, sur Mac et PC. Relever la couleur d'un cadre sombre et comparer les graisses. | Les deux points « à mesurer » ont une réponse notée dans la demande de fusion. |
| 1. Fondations | Parties 4.1 à 4.4. | Le générateur est stable et les trois graisses se distinguent. |
| 2. Coquille | Parties 3, 6.1 et 7.1. | Réglages est en bas, une seule barre de titre, chrome d'une seule couleur. |
| 3. Composants | Partie 5. | Chaque composant correspond à `16-composants`. |
| 4. Écrans | Partie 6. | Chaque écran correspond à son image. |
| 5. Pastille | Partie 7.2. | Les états sont corrects à 100 %, 125 % et 150 % sous Windows. |

Les lots 1 et 2 répondent aux trois demandes de l'utilisateur et peuvent être livrés seuls. Pour que
l'application compile entre les lots 1 et 3, retirer les anciens noms de couleurs à la fin du lot 3.

## 9. Recette

Chaque contrôle se fait sur l'application construite, en clair et en sombre, sur les deux systèmes.

1. Sur une capture sombre sans redimensionnement, le trait entre deux lignes mesure `#242424`, le
   panneau `#151515` et la barre latérale `#0b0b0b`, avec un écart maximal de 2 par canal après
   conversion de la capture en sRGB.
2. Aucun cadre n'entoure une liste, un champ au repos, un état vide ou la barre latérale.
3. Une phrase en graisses 400, 500 et 600, affichée dans Plume et dans un navigateur à 14 px, montre la
   même largeur à 1 pixel près et les mêmes graisses à l'œil.
4. Réglages est la dernière entrée de la barre latérale et s'atteint au clavier après Dictées.
5. Le nom « Plume » n'apparaît qu'une fois dans la fenêtre.
6. La liste des micros affiche les appareils branchés. Un micro débranché est signalé.
7. Une consigne de cinq lignes se lit et se modifie, et reste identique après redémarrage.
8. Le changement de thème du système met à jour la fenêtre et la barre native sans redémarrage.
9. Aucune page de réglages ne défile, encart de test affiché compris.
10. À 125 % et 150 % sous Windows, aucun texte n'est coupé et la pastille a des bords lisses.
11. `./scripts/verify.sh` et `./scripts/verify-windows.ps1` passent.
12. `grep -nE "FACE_MONO|FACE_BOLD|with_alpha" pkg/app/kit.blood pkg/app/screens.blood` ne renvoie rien.

Joindre à la demande de fusion les captures de Réunions, Réglages, Serveur de texte et Dictée, à côté des
écrans correspondants de `design/plume.bleed`.

## 10. Images de référence

Les images ont été réunies dans `design/plume.bleed`, qui montre chaque écran en clair et en sombre. Les noms de
serveurs, de réunions et de personnes sont fictifs.
