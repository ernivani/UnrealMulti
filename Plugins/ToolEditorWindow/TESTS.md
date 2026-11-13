# Checklist de tests

Configuration : 2 éditeurs sur le même niveau (de préférence 2 machines du même réseau local).
Remplir la colonne **Résultat** pendant le test, avec la date.

| # | Cas | Étapes | Attendu | Résultat |
|---|---|---|---|---|
| 1 | Connexion et présence | A crée une session TCP, B colle le lien et rejoint. A bouge sa vue et sélectionne 2 objets. | Chez B : « Connecté avec A », la caméra bleue de A suit ses mouvements avec son nom au-dessus, les 2 objets sont teintés en bleu. | |
| 2 | Déplacement dans les deux sens | A déplace un cube sélectionné. Puis B en tourne un autre. | Chaque déplacement apparaît chez l'autre en moins d'une seconde, sans boucle ni tremblement. | |
| 3 | Message Bus sans IP | A coche « Message Bus » et crée la session. B rejoint avec `udcollab://bus/CODE`. | Connecté en moins de 2 s, même comportement que le cas 1. | |
| 4 | **Erreur : mauvais lien ou code** | B rejoint avec `udcollab://bus/ZZZZ`, puis avec `udcollab://abc`. | Message clair (« Aucune session ZZZZ trouvée… », « Lien invalide… »), pas de crash, B peut réessayer. | |
| 5 | **Erreur : l'autre part** | A et B connectés. B clique « Déconnecter ». Puis B se reconnecte et ferme son éditeur. | A affiche tout de suite « B s'est déconnecté », puis au bout d'environ 5 s quand l'éditeur de B est fermé. La caméra et la teinte de B disparaissent, A reste en attente avec le même lien. | |

## Vérifications complémentaires

- Sélectionner la caméra de l'autre : l'aperçu de sa vue s'affiche, la caméra ne peut pas être déplacée.
- Suppr sur sa caméra : elle disparaît et ne revient pas. Ctrl+Z la fait revenir.
- « Suivre sa vue » : la vue suit en douceur, l'autre voit « … suit ta vue ».
- Après la session, enregistrer le niveau : aucune caméra en trop dans l'Outliner à la réouverture.
- Niveaux différents : l'avertissement s'affiche, aucun crash.
