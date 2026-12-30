# Barre de titre Windows et icônes des boutons : brief pour le dev

Maquette : `docs/maquettes/17-fenetre-windows.html` (ajouter `#clair` ou `#sombre` à l'adresse), avec les
captures `17-fenetre-windows.png` et `17-fenetre-windows-sombre.png`. L'écran Réunions sert d'exemple, et
la correction vaut pour toutes les pages. Base de travail : `main`, version 3.0.0 ou suivante.

## Le problème

Sous Windows, le logo apparaît dans la barre native puis à nouveau juste dessous, dans la barre latérale.
La capture de l'utilisateur, prise à 150 %, montre aussi une bande grise `#202020` de 11 pixels à gauche,
à droite et en bas. Sur Mac, la barre native ne contient que les boutons et se fond dans la fenêtre.

## Le résultat attendu

| Élément | Attendu |
|---|---|
| Barre native | Couleur `chrome`, sans icône ni texte. Il ne reste que les boutons Windows à droite. |
| Barre latérale | Inchangée : elle porte seule le logo et le nom. |
| Contour | Aucune bande grise : le contenu touche les bords, avec les coins arrondis et l'ombre de Windows 11. |
| Barre des tâches, Alt+Tab, zone de notification | Icône et nom « Plume » conservés. |
| Agrandir | Reste grisé, car la fenêtre a une taille fixe et Windows ne sait pas masquer ce bouton seul. |

## Ce que permet Blood

Dans Blood 0.0.28, `ui.app.WindowSpec` ne propose rien pour l'icône, la couleur de la barre ou une zone de
déplacement. L'option `toolbar: .Unified` existe, mais la documentation ne décrit pas son effet sous
Windows. La correction se fait donc dans `pkg/app/win/app_native_win.c`, où `plume_app_set_chrome` colore
déjà la barre. Seule la correction 3, sur les icônes, touche du code Blood.

## Les changements

### 1. Masquer l'icône et le texte de la barre

Dans `plume_app_set_chrome`, après les appels à `DwmSetWindowAttribute` :

```c
#include <uxtheme.h>

WTA_OPTIONS opts = {0};
opts.dwFlags = WTNCA_NODRAWCAPTION | WTNCA_NODRAWICON;
opts.dwMask = opts.dwFlags;
(void)SetWindowThemeAttribute(main, WTA_NONCLIENT, &opts, sizeof(opts));
```

Ajouter `"uxtheme"` à `libs` dans la partie `windows` de `pkg/app/package.blood`.

Cet appel agit seulement sur le dessin de la barre. **Ne pas** retirer l'icône avec `WM_SETICON`, ne pas
vider le titre « Plume » et ne pas ajouter `WS_EX_TOOLWINDOW` : la barre des tâches utilise cette icône et
ce titre, et `WS_EX_TOOLWINDOW` en retire la fenêtre.

### 2. Supprimer les bandes grises

Cause probable, à confirmer sur le PC : `plume_apply_pin` retire `WS_THICKFRAME`, et Windows dessine alors
un cadre fixe opaque au lieu de ses bords invisibles.

- Conserver `WS_THICKFRAME` et continuer à retirer `WS_MAXIMIZEBOX`.
- Bloquer le redimensionnement avec `SetWindowSubclass` (bibliothèque `comctl32`), posé depuis le fil qui
  possède la fenêtre. Sur `WM_NCHITTEST`, appeler `DefSubclassProc`, puis renvoyer `HTBORDER` à la place des
  huit valeurs de bord et de coin (`HTLEFT` à `HTBOTTOMRIGHT`).
- Sur `WM_SYSCOMMAND`, ignorer `SC_SIZE` pour bloquer aussi le redimensionnement au clavier.
- Garder le calcul de taille actuel : la zone de contenu reste à 1040 × 660 points.

### 3. Rendre visible l'icône des boutons, sur Mac et Windows

Le micro du bouton « Enregistrer » est invisible en sombre sur les deux systèmes : il est presque blanc sur
un bouton presque blanc. Dans `pkg/app/kit.blood`, `button_icon` dessine l'icône avec
`ui.IconTint.StyleInk` sans lui donner de style. Cause probable : l'icône prend la couleur de texte par
défaut du thème, et non celle du bouton. L'icône « Dictées » de la barre latérale, plus claire que son
libellé, va dans le même sens.

Dans `button_icon`, donner à l'icône le style déjà utilisé par le libellé :

```blood
v.icon_styled("ico", symbol, ui.Size.new(14.0, 14.0), ui.IconSpec { pt_size: 14.0, tint: ui.IconTint.StyleInk }, text_st)
```

La correction vaut pour tous les boutons à icône : « Enregistrer », « Dicter », « Arrêter », « Supprimer ».
Appliquer le même principe à `nav_item` et à `icon_button`, avec un style qui reprend la couleur normale et
la couleur de survol du composant.

## Approche écartée

Dessiner toute la barre dans Blood ferait remonter le contenu jusqu'en haut. Il faudrait alors refaire le
déplacement de la fenêtre et les boutons, sans aide de Blood, pour un résultat proche du Mac dans les deux cas.

## Recette sur Windows 11

À vérifier à 100 % et à 150 %, en clair et en sombre :

1. La barre ne montre ni icône ni texte, y compris après un changement de thème et après une réduction.
2. Plume garde son icône et son nom dans la barre des tâches et dans Alt+Tab. Le point rouge apparaît
   toujours sur l'icône pendant un enregistrement.
3. Aucune bande grise n'est visible et aucun bord ne permet de redimensionner la fenêtre.
4. Déplacer, réduire et fermer fonctionnent. Un double-clic dans le coin gauche vide ne ferme pas la
   fenêtre. S'il la ferme, renvoyer `HTCAPTION` à la place de `HTSYSMENU` dans `WM_NCHITTEST`.

Sur Mac et sur Windows, en clair et en sombre :

5. Le micro de « Enregistrer » et de « Dicter » a la même couleur que le libellé, au repos et au survol.
6. L'icône d'une entrée inactive de la barre latérale a la même couleur que son libellé.

Windows 10 ignore la couleur de barre demandée : la barre y garde la couleur du système, sans icône ni texte.
