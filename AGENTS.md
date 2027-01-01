# plume : interdits propres au dépôt

Ce fichier ne garde que ce que la lecture du dépôt ne montre pas.

- Ne lis jamais les clés d'API enregistrées dans la table `settings` de Plume.
- Ne calcule jamais les locuteurs dans l'application : le serveur s'en charge.
- Ne déclenche aucun enregistrement sans geste de l'utilisateur.
- N'écris aucun audio dans le dossier d'export, et rien dans la configuration de dictee, du serveur de texte ou d'un autre service.
- Ne mets aucun appel propre à un système dans `pkg/core`.
- Ne change pas le PRD pour l'aligner sur le code : pour les fonctions, c'est le PRD qui fait foi.
- Ne lance pas `scripts/check-msi.ps1` hors de la CI : il installe et désinstalle Plume.

## Pièges de Blood 0.0.28

- N'utilise pas le paquet `objc` : il est refusé en dépendance externe. Passe par le helper natif.
- N'utilise pas les composants de `ui.kit` : ils ignorent les jetons de Stack UI. Passe par le paquet `stack_ui`, puis par `pkg/app/kit.blood` pour ce qui est propre à Plume.
- N'attends pas d'une fenêtre `ui.app.run` qu'elle change de taille : la pastille et la notification sont des fenêtres du helper.
- Ne lis pas la sortie d'un enfant de `std.sys.spawn_io` comme un pipe bloquant : utilise `read_stdout_within`.
- N'écris ni `/* */` ni `;`, et ne nomme rien `region`, `recur` ou `test`.
- Ne prends pas le code de sortie 2 de `blood test` pour un échec : aucun test ne correspond au filtre.
- Ne compile pas sous Windows sans clang 16 ou plus récent, `lld-link` et le SDK Windows dans l'environnement MSVC.
