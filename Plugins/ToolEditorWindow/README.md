# Collab Presence

Plugin Unreal Editor (C++) : jusqu'à 8 level designers rejoignent la même session avec un lien d'invitation. Chacun voit **où les autres regardent**, **ce qu'ils sélectionnent**, et **le niveau reste identique pour tous** (déplacements, modifications, créations, suppressions, annulations).

## Besoin

Pour travailler à plusieurs sur un niveau, Unreal propose **Multi-User Editing**. Il est puissant, mais il demande un serveur dédié et une configuration réseau : 20 minutes de mise en place, souvent ratée. Sinon, on se rabat sur Discord avec des captures d'écran et « le truc là, près du mur ».

Collab Presence : **un bouton, un lien, connecté**, même par internet. Rien à ouvrir ni à configurer chez personne.

## Installation

1. Copier `Plugins/ToolEditorWindow` dans le dossier `Plugins/` du projet.
2. Régénérer les fichiers du projet et compiler la cible Editor.
3. Le plugin `UdpMessaging` doit être actif (il l'est par défaut).

Utilisé avec Unreal Engine 5.8 sous Linux et Windows.

### Mettre à jour (Windows)

Après chaque `git pull` qui touche au plugin, il faut recompiler **éditeur fermé**. Double-clic sur `Scripts/update-and-launch.bat` : il récupère la dernière version, compile et ouvre l'éditeur, sans ouvrir Visual Studio (il faut juste ses outils de compilation C++ installés). Si le moteur n'est pas dans `C:\Program Files\Epic Games\UE_5.8`, passer son dossier en argument.

**Jamais de Live Coding** (Ctrl+Alt+F11) après une mise à jour du plugin : il ne sait pas changer la structure des classes et fait planter l'éditeur.

## Usage

Menu **Window → Collab Presence** (ou le bouton de la barre d'outils).

| Hôte | Invités |
|---|---|
| **Host a session**, puis **Copy** le lien et l'envoyer | Coller le lien, puis **Join** |

Options de l'hôte, enregistrées dans *Editor Preferences → Plugins → Collab Presence* :

- **Synchronize level edits** (activé par défaut). Le niveau reste identique pour tout le monde. Désactivé, c'est le mode **présence seule** : caméras et sélections uniquement, le niveau de personne n'est touché.
- **Connexion** (sélecteur au-dessus de *Host a session*) :
  - **Internet** (par défaut) : les deux éditeurs se connectent à un relais (`udcollab://relay@collab.impin.fr:7780/CODE`). Marche de partout, derrière n'importe quelle box ou pare-feu. Adresse du relais : *Relay Server* dans les préférences.
  - **LAN** : TCP direct vers l'hôte, `udcollab://192.168.1.12:7777/CODE` (réseau local ou VPN), avec le **Port** choisi.
  - **Message Bus** : `udcollab://bus/CODE`, sans IP, les éditeurs du réseau local se trouvent tout seuls.
- Ton **nom** (par défaut, ton nom d'utilisateur système).

L'invité n'a rien à choisir : le lien dit comment se connecter.

### Dans la session

- **Chaque participant a sa couleur.** Sa caméra (mesh + cône de vision) s'affiche avec son nom au-dessus, un texte 3D qui fait face à ta vue. Les objets qu'il sélectionne sont teintés de sa couleur.
- **Sélectionner sa caméra** affiche l'aperçu de sa vue dans un coin du viewport. Elle ne peut pas être déplacée. **Suppr** la masque pour la session et **Ctrl+Z** la fait revenir.
- **En jeu** : quand quelqu'un lance Play In Editor (ou Simulate), sa ligne affiche « ▶ in Play (PIE) » (ou « ▶ simulating ») et son nom au-dessus de sa caméra devient « Nom (playing) ».
- **Ce qui bouge dans son jeu** : pendant son Play, les objets du niveau qu'il déplace, pousse ou détruit, et les objets qui apparaissent en jeu, sont envoyés environ 5 fois par seconde (avec un état complet toutes les 3 s). Dans ton éditeur, ce qui a changé passe en rouge avec « DIRTY » au-dessus : la copie d'un objet déplacé ou apparu (« moved by … », « spawned by … »), ou l'original d'un objet détruit (« destroyed in play »). Rien n'est modifié ni sauvegardé. Si tu lances Play à ton tour, ton jeu reprend tout de suite cet état. Si vous jouez tous les deux, celui qui touche un objet avec son personnage en prend le contrôle, et l'autre le voit bouger. Quand il arrête, tout revient. Seuls les objets faits de static meshes sont copiés : les meshes procéduraux et les skeletal meshes ne suivent pas.
- **Modifier pendant que quelqu'un joue** : les déplacements, propriétés, créations et suppressions des autres arrivent aussi **dans ton PIE en cours**, en direct (pas seulement dans ton niveau d'éditeur). Dans le jeu, un objet Static déplacé devient Movable (sinon Unreal refuse de le bouger) ; le niveau, lui, n'est pas modifié. Ces changements dans le jeu ne vont pas dans l'historique Ctrl+Z.
- **Voir le playtest des autres** : pendant son PIE, son personnage (Manny, ou le mesh de son pawn) apparaît dans ton niveau et bouge en temps réel, animé, avec « Nom (playing) » au-dessus. Seule la pose du squelette circule (~15 fois par seconde, quelques Ko), pas de vidéo. Le fantôme n'est jamais sauvegardé ni synchronisé, et disparaît dès que son PIE s'arrête. **Si vous jouez tous les deux**, chacun voit le personnage de l'autre directement dans son jeu (sans collision : on se traverse) ; quand tu arrêtes ton PIE, il revient dans ton niveau d'éditeur.
- **Follow** : ta vue suit la sienne, et il voit « follows your view ». **Go to** : ta vue va une fois à sa position.
- **Pointer un endroit** : un **clic molette** (sans bouger la souris) dans le viewport pose un marqueur à ta couleur à cet endroit, pendant 6 s. Les autres voient une bulle « … pinged a spot » avec **Go there**. Seulement pendant une session et hors Play ; glisser avec la molette déplace toujours la vue.
- **Un objet à la fois** : si quelqu'un est en train de modifier un objet, tu ne peux pas le prendre en même temps : il se désélectionne chez toi, avec une bulle « Léna is editing Cube ». Si vous commencez exactement en même temps, l'hôte garde la main.
- **Modifications** (si la synchronisation est active) : tout passe par le système de transactions de l'éditeur, donc gizmo, panneau Details, création, suppression, copier-coller, **Ctrl+Z et Ctrl+Y**. Une modification reçue apparaît dans ton historique sous le nom « Collab: change by … ».
- **Seul l'hôte enregistre le niveau.** Chez un invité, la sauvegarde du niveau de la session est bloquée : deux copies du même `.umap` enregistrées chacune de son côté feraient un conflit impossible à fusionner. Les modifications des invités arrivent chez l'hôte, qui enregistre et commit.
- **Niveau qui diverge.** Toutes les 3 s, l'hôte envoie une empreinte de son niveau. Si celle d'un invité diffère deux fois de suite, l'invité voit « Your level no longer matches the host's » et un bouton **Resync from host**, qui remplace les acteurs différents par la version de l'hôte en une seule étape d'annulation.

### Workflow conseillé

1. En rejoignant, ton niveau est automatiquement remis à l'identique de celui de l'hôte (seulement les acteurs qui diffèrent). Partir du même commit reste plus rapide.
2. On travaille ensemble ; **l'hôte enregistre** et commit.
3. Les invités quittent la session puis récupèrent le commit de l'hôte (`git pull`), sans enregistrer leur copie.

## Fonctionnement

- **Messages JSON versionnés** (protocole v2) : `hello`, `welcome`, `reject`, `roster`, `state`, `edit`, `fp`, `resync`, `bye`. Une version différente est refusée avec un message clair.
- **L'hôte sert de relais** : il reçoit la présence et les modifications de chaque invité et les renvoie aux autres. Il indique lui-même l'expéditeur de chaque message, donc un invité ne peut pas se faire passer pour un autre.
- **Présence par différences** : la caméra et la sélection ne partent que si elles changent, plus un signal toutes les secondes. Sans nouvelles pendant 6 s, un participant est considéré comme déconnecté.
- **Modifications** : chaque transaction de l'éditeur devient une opération (`move`, `props`, `spawn`, `delete`).
  - Les propriétés circulent sous forme de texte exporté.
  - Les acteurs créés circulent au format copier-coller (T3D), et gardent le même nom, donc le même chemin, partout.
- **Relais** (`Relay/collab-relay.js`, Node sans dépendance) : l'hôte garde une connexion de contrôle vers le relais, qui lui annonce chaque invité ; l'hôte ouvre alors une nouvelle connexion sortante que le relais branche sur celle de l'invité. Personne n'écoute de port, donc NAT et pare-feu ne gênent pas. Le relais ne lit pas le trafic, il copie les octets ; le protocole de session passe tel quel. Si le relais tombe en cours de session, les invités déjà connectés restent.
- **Transports** :
  - **TCP** : sockets non bloquants lus à chaque frame, sans thread, avec fermeture propre pour que le dernier message arrive.
  - **Message Bus** : `UdpMessaging`, messages fiables.
- **Sécurité** :
  - Code de session aléatoire de 8 caractères.
  - Taille des messages limitée ; coordonnées NaN ou absurdes refusées.
  - Un pair ne peut toucher **que les acteurs du niveau ouvert** : ni les assets, ni les autres mondes, ni les objets de l'éditeur.
- **Rien d'affiché n'est sauvegardé** : caméras (acteurs `RF_Transient`), teintes (overlay éditeur) et noms (dessin 2D).

## Organisation du code

```
Source/ToolEditorWindow/Private/
  Protocol/  messages, liens d'invitation, connexions (TCP, relais, Message Bus)
  Session/   la session, la synchronisation du niveau, le playtest (Manny), ce qui s'affiche dans le viewport
  UI/        le panneau, les préférences, le bouton de la barre d'outils
Relay/       le serveur relais (Node, sans dépendance) et son service systemd
```

### Relais : installation sur un serveur

```bash
sudo useradd --system --no-create-home --shell /usr/sbin/nologin collabrelay
sudo install -D -m 644 Relay/collab-relay.js /opt/collab-relay/collab-relay.js
sudo install -m 644 Relay/collab-relay.service /etc/systemd/system/
sudo systemctl enable --now collab-relay && sudo ufw allow 7780/tcp
journalctl -u collab-relay -f      # sessions ouvertes, invités connectés
```


## Limites connues

- **Windows** : au premier « Host a session » en mode LAN, Windows demande d'autoriser l'éditeur dans le pare-feu (pas en mode Internet).
- **Pas de chiffrement.** Par le relais, le trafic (caméras, modifications du niveau) traverse internet en clair ; seul qui connaît le code de session peut rejoindre. Pour un projet sensible : mode LAN derrière un VPN (Tailscale, WireGuard), qui chiffre. Le Message Bus a besoin du multicast, que Tailscale ne transmet pas.
- **Relais** : jusqu'à 500 sessions, 7 invités par session. Le nom (`collab.impin.fr`) doit pointer directement sur le serveur : chez Cloudflare, enregistrement **DNS only** (nuage gris), le proxy ne laisse pas passer le port 7780.
- **Confiance** : un participant invité peut modifier tous les acteurs du niveau (c'est le but). N'invitez que vos collaborateurs.
- **Modifications trop lourdes** (landscape sculpté, gros BSP, peinture de foliage) : elles ne sont pas envoyées. Les autres voient un avertissement et peuvent se resynchroniser ou recharger le niveau après la session.
- **L'empreinte** compare l'existence, la classe et la position de chaque acteur, pas toutes ses propriétés. Un écart portant seulement sur une propriété n'est donc pas détecté.
- **Acteurs non chargés** (cellules World Partition déchargées chez l'un) : les sélections et modifications qui les visent sont ignorées chez l'autre et comptées comme « not found here ».
- **Reconnexion** : un invité dont la connexion coupe réessaie seul pendant 30 s, puis se remet à niveau. Si l'hôte perd le relais, il s'y réinscrit avec le même code pendant 2 min : le lien déjà envoyé reste bon.
- **Deux éditeurs sur le même PC** consomment beaucoup de mémoire vidéo : lancer le second avec `-ExecCmds="Scalability 0"`.
