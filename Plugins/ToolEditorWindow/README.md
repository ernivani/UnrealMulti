# Collab Presence

Plugin Unreal Editor (C++) : deux level designers connectent leurs éditeurs en 10 secondes avec un lien d'invitation, et voient en direct **où l'autre regarde**, **ce qu'il a sélectionné** et **les objets qu'il déplace**.

## Besoin

Pour travailler à deux sur un niveau, Unreal propose **Multi-User Editing**. Ce plugin synchronise tout, mais il demande un serveur dédié et une configuration réseau : 20 minutes de mise en place, souvent ratée. Sinon, on se rabat sur Discord avec des captures d'écran et « le truc là, près du mur ».

Collab Presence fait seulement l'essentiel, sans serveur : **un bouton, un lien, connecté**.

## Installation

1. Copier `Plugins/ToolEditorWindow` dans le dossier `Plugins/` du projet.
2. Régénérer les fichiers du projet, puis compiler la cible Editor.
3. Le plugin `UdpMessaging` doit être actif (il l'est par défaut).

Testé sur Unreal Engine 5.8, Linux.

## Usage

Ouvrir l'onglet **Collab Presence** : menu **Window → ToolEditorWindow**, ou le bouton du même nom dans la barre d'outils.

| Hôte | Invité |
|---|---|
| Saisir son nom, puis **Créer une session** | Saisir son nom |
| **Copier** le lien et l'envoyer | Coller le lien, puis **Rejoindre** |

Deux transports possibles, au choix de l'hôte :

- **TCP direct** (par défaut) : `udcollab://192.168.1.12:7777/K3F9`
- **Message Bus d'Unreal** (case à cocher) : `udcollab://bus/K3F9`. Pas d'IP : les éditeurs du réseau local se trouvent tout seuls.

L'invité n'a rien à choisir : c'est le lien qui indique le transport.

### Une fois connectés

- **Caméra de l'autre** : une caméra bleue avec son nom au-dessus et son cône de vision.
  - La **sélectionner** affiche l'aperçu de sa vue dans le coin du viewport.
  - Elle est verrouillée : impossible de la déplacer.
  - **Suppr** la supprime pour la session, **Ctrl+Z** la fait revenir.
- **Sélection de l'autre** : les objets sélectionnés par l'autre sont teintés en bleu.
- **Déplacements** : déplacer, tourner ou redimensionner un objet sélectionné le met à jour chez l'autre, dans les deux sens.
- **Suivre sa vue** : ta vue suit la sienne en plein écran. L'autre voit « … suit ta vue ».
- **Aller à sa caméra** : place ta vue une fois à l'endroit où il regarde.

Rien n'est sauvegardé dans le niveau : la caméra, la teinte et le nom sont temporaires. Seuls les déplacements d'objets sont de vraies modifications.

## Fonctionnement

- Les messages sont en JSON (`hello`, `welcome`, `reject`, `state`, `bye`). Un message `state` part environ 10 fois par seconde dans chaque sens, avec la caméra, la sélection et les déplacements.
- **TCP** : un socket non bloquant, lu à chaque frame de l'éditeur, sans thread. Chaque message est précédé de sa taille.
- **Message Bus** : l'enveloppe `FCollabBusMessage` porte le code de session. L'invité diffuse son `hello` jusqu'à la réponse de l'hôte, puis tout passe en messages fiables.
- Sans nouvelles de l'autre pendant 5 s, on le considère comme déconnecté.

## Limites connues

- **Réseau local uniquement.** Le plugin ne traverse ni internet ni les box (NAT). Par internet, il faut un VPN (Tailscale, ZeroTier) avec le mode TCP. Le Message Bus a besoin du multicast, que Tailscale ne transmet pas.
- **Pas chiffré.** Le code de session évite les erreurs de connexion, ce n'est pas une sécurité.
- **Deux personnes par session.**
- **Même niveau requis.** Si les niveaux diffèrent, un avertissement s'affiche et les objets introuvables sont ignorés.
- **Seuls les objets sélectionnés** sont surveillés pour les déplacements. Un Ctrl+Z sur un objet non sélectionné ne sera envoyé que quand on le resélectionnera.
- **Déplacements simultanés** du même objet : le dernier envoi l'emporte.
- **Chez celui qui reçoit**, un déplacement ne passe pas dans l'historique d'annulation : il ne peut pas le défaire avec Ctrl+Z.
- **TCP** : l'IP du lien est celle de la première carte réseau trouvée. Avec Docker ou un VPN, il peut falloir la corriger à la main.
- **Deux éditeurs sur le même PC** consomment beaucoup de mémoire vidéo : lancer le second avec `-ExecCmds="Scalability 0"`.

Tests : voir [TESTS.md](TESTS.md).
