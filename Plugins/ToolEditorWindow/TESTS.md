# Tests

## Automatisés (11)

`Scripts/run-tests.sh <UnrealEngine> <Projet.uproject>` lance un éditeur headless et exécute `Collab.*` :

| Test | Vérifie |
|---|---|
| `Collab.Protocol.InviteLink` | Liens TCP et bus valides ; refus des liens mal formés (schéma, code, port, nom d'hôte, caractères) |
| `Collab.Protocol.Framing` | Trames reçues octet par octet, UTF-8, tailles nulles ou énormes refusées |
| `Collab.Protocol.Validation` | JSON invalide, coordonnées NaN ou absurdes, transformations aller-retour |
| `Collab.Protocol.SessionCode` | Codes aléatoires, 8 caractères, sans caractères ambigus |
| `Collab.Session.Loopback` | Connexion TCP réelle, départ propre (`bye`) vu tout de suite |
| `Collab.Session.ThreeParticipants` | Relais par l'hôte, une couleur chacun, sauvegarde bloquée chez les invités puis débloquée, fermeture par l'hôte |
| `Collab.Session.Presence` | Caméra d'un invité : position, angle, champ de vision, verrouillée, jamais sauvegardée, invisible en jeu ; teinte sur l'objet sélectionné ; PIE sans caméra visible ; invité silencieux retiré au bout de 6 s avec sa caméra et sa teinte |
| `Collab.Session.WrongCode` | Mauvais code : refus avec un message clair |
| `Collab.Session.VersionMismatch` | Ancien protocole : refus de type `version` |
| `Collab.LevelSync.Capture` | Création, déplacement, suppression et Ctrl+Z capturés depuis de vraies transactions ; une modification reçue n'est jamais renvoyée |
| `Collab.LevelSync.SpawnDeleteProps` | Suppression, recréation sous le même chemin, propriété appliquée, asset et coordonnées absurdes refusés, empreinte et resynchronisation |

## De bout en bout (2 processus)

`Scripts/run-e2e.sh <UnrealEngine> <Projet.uproject> [--bus]` lance un hôte et un invité dans **deux éditeurs headless séparés** (aucune carte graphique nécessaire) :

1. L'invité arrive avec un acteur que l'hôte n'a pas : la divergence est détectée, la resynchronisation le retire.
2. La sauvegarde est refusée chez l'invité.
3. L'invité crée un acteur puis le déplace ; l'hôte le voit à la bonne position.
4. L'hôte le déplace ; l'invité voit ce déplacement.
5. L'invité le supprime ; l'hôte voit la suppression, puis le départ de l'invité.

| Transport | Résultat |
|---|---|
| TCP | ✅ 2026-11-13, Linux, UE 5.8.2 |
| Message Bus | ✅ 2026-11-13, Linux, UE 5.8.2 |

## Visuel (rendu réel)

`Scripts/run-visual.sh <UnrealEngine> <Projet.uproject>` ouvre un éditeur qui rend vraiment l'image (hors écran), fait jouer un participant « Alice » et enregistre des captures dans `Saved/CollabVisual/` (`*_window.png` : fenêtre entière, interface comprise). Captures relues le 2026-11-13 :

| Capture | Vérifié |
|---|---|
| `1_presence` | ✅ Caméra d'Alice et son cône de vision dans sa couleur, nom « Alice » au-dessus |
| `2_preview` | ✅ Caméra sélectionnée, aperçu « Camera of Alice » (90°) en bas à droite du viewport |
| `3_follow` | ✅ Vue identique à celle d'Alice, cube qu'elle a sélectionné teinté de sa couleur, nom masqué pendant le suivi |

Cette passe a trouvé un vrai bug : les noms, dessinés en surimpression 2D, n'apparaissaient pas dans les viewports de l'éditeur. Ils sont maintenant un texte 3D qui fait face à la vue.

## Manuels (2 machines, même réseau local)

Remplir la colonne **Résultat** avec la date. « Auto » = vérifié par les tests automatisés le 2026-11-13 sous Linux (objets et réseau). Ce qui ne se voit qu'à l'écran (rendu du mesh, du nom, de la teinte, aperçu, fluidité du suivi) reste à regarder.

| # | Cas | Étapes | Attendu | Résultat |
|---|---|---|---|---|
| 1 | Présence | A héberge (TCP), B rejoint. A bouge et sélectionne 2 objets. | Chez B : caméra de A avec son nom, 2 objets teintés de sa couleur. | Auto ✅ (Presence + capture `1_presence`) |
| 2 | Modifications | A déplace un cube, B change le matériau d'un autre, A duplique un objet, B en supprime un, A fait Ctrl+Z. | Tout apparaît chez l'autre en moins d'une seconde ; le Ctrl+Z de A aussi. | Auto ✅ (E2E création, déplacements, suppression ; Capture : Ctrl+Z) · matériau et duplication à l'œil : |
| 3 | Sauvegarde | B (invité) fait Ctrl+S. A fait Ctrl+S. | B : sauvegarde refusée avec un message. A : niveau enregistré avec les modifications de B. | Auto ✅ refus chez l'invité (E2E, ThreeParticipants) · sauvegarde chez l'hôte : |
| 4 | Message Bus | A coche Message Bus et héberge, B rejoint avec `udcollab://bus/CODE`. | Connecté en moins de 2 s. | Auto ✅ (E2E --bus) |
| 5 | 3 personnes | C rejoint aussi. | Chacun voit les deux autres, chacun avec sa couleur. | Auto ✅ (ThreeParticipants) · couleurs à l'œil : |
| 6 | **Erreur : divergence** | Avant de rejoindre, B déplace un objet sans enregistrer. Puis B rejoint. | En moins de 10 s : « Your level no longer matches the host's ». **Resync from host** remet l'objet comme chez A. | Auto ✅ (E2E : détection + resync) |
| 7 | **Erreur : départ** | B ferme son éditeur sans quitter la session. | A : « B disconnected » en moins de 6 s ; la caméra et la teinte de B disparaissent. | Auto ✅ (Presence : retrait à 6 s, caméra et teinte retirées) |
| 8 | Aperçu et suivi | B sélectionne la caméra de A, puis clique Follow. | Aperçu de la vue de A, puis la vue de B suit A ; A voit « follows your view ». | Auto ✅ (captures `2_preview`, `3_follow`) |
| 9 | PIE | A lance Play In Editor pendant la session. | Aucune caméra de participant dans le jeu, rien n'est envoyé depuis le monde du jeu. | Auto ✅ (Presence : aucune caméra visible, session conservée) |
