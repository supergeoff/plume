# Micro oublié ou laissé ouvert : plan de correction

Premier groupe de corrections issu des modèles de vérification (`test/verify-regles`). Il couvre les
règles 1.1, 1.6 et 1.7, et la partie « micro » et « audio » de la règle 3.3.

## Le problème

| Situation | Effet actuel |
|---|---|
| La réponse d'une dictée A arrive pendant que B enregistre (refus, texte tardif, collage, arrêt d'un micro refusé). | Plume se croit au repos ou en collage. Le micro de B reste ouvert et B ne peut plus être arrêtée. |
| Un enregistrement en cours est supprimé. | Le micro reste ouvert, ou un fichier audio reste sans que Plume le connaisse. |
| Le helper s'arrête. | Plume ne le remarque pas. La dictée reste en « Transcription » et plus rien ne répond. |
| La touche est relâchée avant que le micro s'ouvre. | Échap reste intercepté pendant la transcription. |

## Les changements

Tout se fait dans `pkg/app`. Le code natif et le protocole du helper ne changent pas.

### 1. Une réponse ne touche que l'affichage de sa dictée

Une fonction `dict_shown(s, id)` répond vrai si `id` est la dictée affichée (`s.dict_id`) ou si aucune
dictée n'a été lancée (`s.dict_id` à 0). Sinon, la réponse met à jour sa dictée en base et la ligne
d'état, sans modifier `dict_phase`, `dict_session`, la pastille, Échap ni l'icône.

Elle garde les écritures de `dict_fail`, `dict_halt`, `dict_wait_retry`, `on_dict_stop`,
`on_dict_stop_cancel`, `request_paste`, `request_copy`, `on_paste`, `on_clip_set`, `finish_dictation` et
`notify_dict_pending`.

`on_dict_start` ne montre la pastille et n'intercepte Échap que si sa dictée est encore en phase 1.

### 2. Un enregistrement en cours ne se supprime pas

`ask_delete_dictation`, `ask_delete_meeting` et `confirm_delete` refusent tant que le micro de cet élément
est ouvert, démarre ou s'arrête. Le message est « Arrête d'abord l'enregistrement. ». La garde est
répétée dans `confirm_delete`, car l'enregistrement peut changer pendant que la confirmation est affichée.

Solution écartée : arrêter le micro puis supprimer. Il faudrait suivre une suppression en attente, gérer
le helper qui recrée le dossier au démarrage, et effacer une seconde fois à la réponse d'arrêt.

### 3. L'arrêt du helper est remarqué, et le helper relancé

À chaque tour, `on_tick` demande si le processus vit encore (`IoChild.try_wait`). S'il est arrêté :

1. la dictée en cours d'enregistrement ou d'arrêt garde son audio et repart à l'envoi. Une dictée annulée
   reste annulée et n'est jamais envoyée ;
2. la réunion en cours est close avec son audio et la cause « Enregistrement interrompu. », puis Plume propose de la reprendre, comme après une mise en veille ;
3. chaque autre demande en attente reçoit une réponse d'échec, et les délais habituels s'appliquent. Un
   collage en route est abandonné, car le texte est déjà dans l'historique ;
4. le helper est relancé, avec 5 s au moins entre deux relances. Les raccourcis et la détection sont
   enregistrés de nouveau.

Aucun enregistrement ne redémarre seul.

## Vérification

Pour chaque changement, le test rouge existant doit passer au vert sans être modifié :

- 1.1 : 4 tests ; 1.6 : 2 tests ; 1.7 : 1 test ;
- 3.3 : les 4 tests « micro ouvert » et « laisse son audio ».

Les défauts correspondants sont ensuite retirés de `DIC_CODE` et du modèle de conservation. Les comparaisons au vrai
code sont relancées et doivent rester conformes. Le modèle de conservation remplace « supprimer arrête le
micro » par « supprimer est refusé pendant l'enregistrement », et sa preuve est refaite. De nouveaux tests
couvrent la réunion en cours et la relance du helper, que les modèles ne suivent pas.

À essayer sur le Mac et sous Windows : tuer le helper pendant une dictée, puis pendant une réunion.

## Hors de ce groupe

- 1.4 (dictée annulée envoyée après un redémarrage) et le texte rangé après une suppression : groupe 2.
- L'icône de la barre des menus, qu'une dictée peut remettre au repos pendant une réunion : le micro n'est
  pas oublié, seul l'affichage est faux. C'est une lecture du code, non reproduite.
