# Architecture du host x64

Ce document décrit la structure de `wxl-host` : un **moteur de jeu x64** qui tourne à côté du client
3.3.5a x86 et lui prend, un sous-système après l'autre, tout ce qui n'est pas câblé dans `Wow.exe`.
L'utilisateur l'a validé le 2026-11-07 (carte #159) ; ses décisions sont au § 9.

Conventions de ce document :
- **SOURCÉ** : prouvé par une adresse, un fichier, une ligne ou une documentation citée ;
- **DEVINÉ** : choisi au jugé, à confirmer par le banc ou par l'utilisateur ;
- les décisions déjà prises par l'utilisateur sont dans `.memory\chef-de-projet\host-x64-architecture.md` et ne
  sont pas rediscutées ici ;
- `[[nom]]` renvoie à une fiche de la mémoire du projet (`.memory\`).

## 1. Ce que l'on construit

Deux programmes, un seul jeu.

| | **Terminal** (x86) | **Moteur** (x64) |
|---|---|---|
| Binaire | `wxl-host.dll`, une extension WarcraftXL dans `Wow.exe` | `wxl-host64.exe`, un processus à part |
| Garde | Lua, FrameXML, polices, entrées, fenêtre, réseau, gestionnaire d'objets, mouvement et sorts (pour l'instant) | fichiers, monde, animation, collision, rendu, son |
| Du monde, il voit | des **mandataires** : une poignée, une transformation, un état d'animation par objet | les données et les instances |
| Threads | ceux du client, plus un fil de veille | un ordonnanceur multithread et quelques fils dédiés |

Le nom « host » reste celui du dépôt ; dans le code, on parle du **terminal** (le x86) et du **moteur** (le x64),
parce que c'est le rôle de chacun : le x86 devient un terminal d'affichage et d'entrées (décision du 2026-11-07).

**Aucun chemin de secours.** Sans moteur, le terminal arrête le jeu, proprement, avec un message et un rapport.
Il ne retombe jamais sur le code stock d'un sous-système déplacé (décision de l'utilisateur).

## 2. Arborescence et couches

```
wxl-host/
├─ ARCHITECTURE.md                 ce document
├─ README.md                       construire, installer, lire le log
├─ CMakeLists.txt                  racine : construit le moteur en x64, le terminal en x86
├─ CMakePresets.json               x64-release, x64-debug, x86-release
├─ cmake/WxlHostTargets.cmake           wxl_host_add_library, wxl_host_add_test, wxl_host_add_bench, options communes
├─ deps/                           bibliothèques tierces copiées à une version fixe (§7)
├─ protocol/                       COUCHE 0 — compilée dans les deux architectures, C++20, en-têtes seuls
│  ├─ schema/protocol.lua          LA définition unique : version, messages, champs
│  ├─ tools/gen_protocol.lua       générateur (LuaJIT) : en-tête, static_assert, empreinte
│  └─ include/wxl/host/
│     ├─ protocol/Types.hpp        types de taille fixe partagés (Handle…)
│     ├─ protocol/Protocol.gen.hpp GÉNÉRÉ, versionné : messages, mises en page, empreinte
│     ├─ transport/                (jalon 0, étape 2) section, anneau SPSC, réveil, cases synchrones
│     └─ cpu/Features.hpp          ce que le processeur et l'OS permettent (cpuid, XCR0), carte #752
├─ kernels/                        noyaux à une variante par jeu d'instructions, choisie au démarrage (deux arbres)
├─ engine/                         le moteur, x64 seulement, C++23
│  ├─ foundation/                  COUCHE 1 : plateforme, erreurs, log, mémoire, poignées, hachage, maths, temps
│  ├─ runtime/                     COUCHE 2 : ordonnanceur, threads, trame, cycle de vie des systèmes, réglages, profilage
│  ├─ link/                        COUCHE 2 : extrémité moteur du transport, poignée de main, battement, veille
│  ├─ systems/                     COUCHE 3 : les sous-systèmes (aucun au jalon 0)
│  │  ├─ assets/                   fichiers MPQ et patchs, DB2 retail, décodage BLP, cache, lecture asynchrone
│  │  ├─ world/                    ADT, WMO, M2 : instances, mandataires, culling, eau, brume, lumières, ombres
│  │  ├─ animation/                squelettes, séquences, os, particules
│  │  ├─ collision/                ligne de vue, hauteur du sol, sélection sous le curseur (services synchrones)
│  │  ├─ audio/                    plus tard
│  │  └─ render/                   Vulkan hors écran (conception : docs/vulkan-design.md, carte #645 ; socle :
│  │                               carte #650) ; composition des textures de personnage, modèles d'interface
│  ├─ gateway/                     COUCHE 4 : traduit les messages en commandes de systèmes ; capture et rejeu
│  └─ app/                         COUCHE 5 : racine de composition, main(), arrêt fatal
├─ terminal/                       l'extension x86 (Win32, SDK WarcraftXL 1.2, C++20)
│  ├─ wxl.json
│  └─ src/
│     ├─ Module.cpp                l'extension : démarre le lien, arrête le jeu s'il tombe
│     ├─ launch/                   lancement du moteur, objet job, poignée de main, veille du processus
│     ├─ link/                     extrémité terminal du transport
│     ├─ fatal/                    arrêt propre du jeu avec message et rapport
│     └─ bridges/                  un pont par sous-système déplacé (détours x86 → messages) ;
│        └─ gx/capture/            l'enregistreur de capture GX, un fichier par responsabilité (carte #760) :
│                                  état partagé, instruments, état du device, shaders, pools, textures, flux, relectures,
│                                  fichiers de session, puis l'API publique (session, image, dessins, événements)
├─ tests/                          doctest ; protocol/ compilé en x86 ET en x64
├─ bench/                          bancs de mesure (nanobench), chiffres écrits dans le log
└─ tools/                          plus tard : lecteur de captures, rejeu hors jeu
```

### Qui dépend de qui

Une couche ne dépend que des couches de numéro plus petit. Un sous-système ne connaît **ni le protocole ni le
lien** : il reçoit des commandes typées et publie des résultats. Seule la passerelle (`gateway/`) connaît les
deux mondes.

```
            app ──────────────► gateway ──────────► systems/* ──► runtime ──► foundation ──► deps
             │                     │                                 ▲
             └──► link ────────────┴──► protocol (couche 0)          │
                   └─────────────────────────────────────────────────┘

terminal (x86) ──► protocol (couche 0) ──► rien
terminal (x86) ──► SDK WarcraftXL (WarcraftXL::sdk, ::game, ::offsets)
```

Entre sous-systèmes, l'ordre est fixe et sans cycle :

```
assets ◄── animation
  ▲   ◄── world ◄── collision
  │          ▲  ◄── audio
  └──────────┴───── render
```

- `animation` évalue des poses sur des données (squelette, séquences) ; elle ne connaît pas le monde.
  C'est `world`, propriétaire des instances, qui lui confie ses jobs.
- `collision` lit la géométrie chargée par `world`.
- `render` lit un **instantané** de `world`, jamais ses structures vivantes (§4.4). Sa conception (point
  d'interception dans la couche GX du client, découpage en étapes, présentation par `Wow.exe` d'une image
  partagée, matériel, lots) est dans [`docs/vulkan-design.md`](docs/vulkan-design.md) (carte #645, validée par
  l'utilisateur le 2026-11-14). Le lot 0 (carte #650) y a posé le socle : le cœur repris de `Render\` de
  Vulkan RHI core, le choix du GPU, le plancher et le côté host des images partagées
  (`engine/systems/render/README.md`).

Pourquoi cette règle : chaque sous-système se teste seul, hors jeu, avec des commandes rejouées ; et le
protocole peut changer sans toucher au monde. **DEVINÉ** pour l'ordre exact entre `audio` et `world` (rien
n'est écrit), **SOURCÉ** pour la frontière x86/x64 (décision du 2026-11-07).

## 3. Les design patterns retenus

### 3.1 Racine de composition et cycle de vie explicite
- `app/` crée tous les sous-systèmes, dans l'ordre des dépendances, et leur passe ce dont ils ont besoin
  (ordonnanceur, allocateurs, réglages, accès aux assets). **Pas de singleton, pas de localisateur de
  services global** : une dépendance se voit dans le constructeur.
- Chaque sous-système suit le même cycle : `Create` (réserve, ne lit rien) → `Start` (lit ses réglages,
  démarre ses jobs de fond) → par trame `Tick(phase)` → `Stop` (finit ses jobs) → destruction, dans l'ordre
  inverse de la création.
- L'interface est une classe abstraite `ISystem` à quelques méthodes virtuelles. Le coût d'un appel virtuel
  par système et par phase est négligeable devant le travail de la phase ; le chemin chaud, lui, est à
  l'intérieur, sans virtuel. **DEVINÉ** (à confirmer par Tracy quand il y aura des systèmes).
- Pourquoi : on sait toujours qui existe, dans quel ordre, et qui s'arrête en premier ; c'est la condition
  d'un arrêt propre en cas de faute.

### 3.2 Poignées plutôt que pointeurs
- Tout objet visible hors de son propriétaire est désigné par une **poignée générationnelle** de 32 bits :
  20 bits d'index et 12 bits de génération. **DEVINÉ** : 1 048 576 cases par table, 4 096 réemplois d'une
  case avant qu'une vieille poignée puisse la confondre. Les cases libérées sont réemployées dans l'ordre où
  elles ont été libérées (file), ce qui repousse ce cas.
- La même poignée circule dans le protocole : le mandataire x86 garde la poignée, jamais une adresse.
  C'est aussi ce qui permet « aucun pointeur dans la section ».
- Une poignée périmée se détecte (génération différente) au lieu de lire une mémoire libérée : c'est la
  classe de crashs déjà vue côté x86 ([[onworldleave-deconnexion-pointeurs-perimes]],
  [[crash-hasliveparticles-emetteur-nul]]).

### 3.3 Organisation des données
- **Orientée données** : chaque sous-système range ses instances dans des tableaux denses, par champ quand
  une boucle chaude n'en lit que quelques-uns (structure de tableaux). Une table de poignées fait le lien
  entre la poignée stable et l'index dense, qui bouge.
- **Pas d'ECS générique.** Les sortes d'objets sont connues et peu nombreuses (tuile ADT, groupe WMO,
  instance M2, émetteur, lumière) ; chaque système sait ce qu'il range. EnTT est écarté (§7).
- Les données lues des fichiers sont **immuables** une fois chargées et partagées par poignée d'asset avec
  un compte de références dans la table de l'asset, pas par `shared_ptr`.

### 3.4 Flux de trame : commandes, phases, instantané
- Entrées : des **commandes** (pattern Command) tirées des messages par la passerelle, empilées dans la
  boîte d'entrée du système, à double tampon. Un système ne reçoit jamais un appel depuis un autre thread.
- Une trame est une suite fixe de **phases** ; chaque phase lance des jobs et attend leur fin avant la
  suivante (§4.3).
- Sorties : un **instantané** par trame (triple tampon), que lisent le rendu et le terminal sans jamais
  bloquer l'écrivain.
- **Capture et rejeu** : la passerelle sait écrire le flux de messages reçus dans un fichier et le rejouer
  hors jeu. C'est l'outil de la preuve de parité exigée avant chaque installation (« par capture, replay et
  tests, jamais par repli »).

### 3.5 Propriété de la mémoire
- **Un propriétaire unique** par bloc. `unique_ptr` ou valeur ; pas de `shared_ptr` dans le chemin chaud.
- Trois sortes d'allocation :
  1. le tas général, servi par mimalloc (§7) ;
  2. des **allocateurs de trame** linéaires, un par thread, remis à zéro quand la trame N−2 est retirée
     (ce qu'une trame alloue vit au plus jusqu'à ce que son instantané ne soit plus lu) ;
  3. des **réserves** de blocs de taille fixe pour les objets nombreux (instances, émetteurs).
- **La section partagée** a une mise en page fixe, écrite par le générateur ; chaque région a **un seul
  écrivain** (§5.2). Rien n'y est alloué dynamiquement au jalon 0.

### 3.6 Gestion des erreurs
- **Erreur attendue** (fichier absent, format refusé, poignée périmée) : `std::expected<T, Error>`
  (C++23, présent dans MSVC 14.51 : `__cpp_lib_expected 202211L`, `yvals_core.h`, **SOURCÉ**). Elle est
  journalisée une fois et le système continue.
- **Invariant violé** (corruption, protocole incompatible, mémoire épuisée) : `WXL_HOST_VERIFY` → **arrêt
  fatal** : une ligne de log, un minidump, la raison écrite dans la section pour le terminal, puis la sortie
  du processus. Le terminal arrête alors le jeu (§5.5).
- Le code du moteur **ne lève pas d'exception** ; `/EHsc` reste actif pour la STL, et une exception qui
  remonterait est traitée comme un invariant violé. **DEVINÉ**.
- Toute modification d'un comportement passe par un **réglage** et une **ligne de log** avant/après
  (règle du projet).

## 4. Matériel et modèle de threads

Le jeu tourne sur **plusieurs PC** : le bureau de l'utilisateur (Ryzen 9 9950X), un portable (Ryzen 9
5900HX, Zen 3, 8 cœurs et 16 threads, AVX2 sans AVX-512, environ 32 Go de DDR4) et une troisième machine
inconnue. **Rien n'est calé sur une machine** : le moteur détecte au démarrage la topologie, l'énergie, le
jeu d'instructions et la mémoire, en déduit sa configuration et l'écrit dans son log. Chaque valeur
déduite a un réglage qui la force (0 = automatique), avec une ligne de log avant/après.

### 4.1 Ce qui est détecté au démarrage
- **Topologie** : `GetLogicalProcessorInformationEx(RelationAll)` (**SOURCÉ** : documentation Microsoft) :
  - `RelationProcessorCore` : un enregistrement par cœur physique ; `Flags & LTP_PC_SMT` dit si le cœur a
    plusieurs threads logiques ; `EfficiencyClass` classe les cœurs, la plus grande valeur étant la plus
    performante. Sur un Intel hybride, les cœurs P ont la classe la plus haute ; si tous les cœurs ont la
    même classe, la machine n'est pas hybride ;
  - `RelationCache` de niveau 3 : les domaines de L3 (un par CCD sur un Ryzen à plusieurs CCD) ;
  - `RelationGroup` : les groupes de processeurs (au-delà de 64 threads logiques).
- **Groupes** : sous Windows 11, les threads d'un processus vont par défaut sur tous les groupes ; sous
  Windows 10, un processus reste dans un groupe sauf affectation explicite (`SetThreadGroupAffinity`)
  (**SOURCÉ** : documentation Microsoft « Processor Groups »). Le moteur répartit donc lui-même ses
  ouvriers entre les groupes sous Windows 10.
- **Placement** : des **CPU Sets** (`GetSystemCpuSetInformation`, `SetThreadSelectedCpuSets`), une
  préférence que l'ordonnanceur de Windows respecte sans affinité dure (**SOURCÉ** : documentation
  Microsoft « CPU Sets »). Jamais d'affinité dure.
- **Énergie** : § 4.5. **Jeu d'instructions** : § 4.6. **Mémoire** : § 4.7. **ARM** : § 4.8.
- Ligne de log : `host: topology P <n> x<t>, E <n>, L3 <n>, groups <n> -> workers <W>, background <B>,
  io <n>, request thread <spin|event>`.
- Ligne de cache : 64 octets sur x86 (**SOURCÉ** : `std::hardware_destructive_interference_size = 64`,
  `<new>` de MSVC 14.51, ligne 42). Le client est limité par **son thread principal** (CPU), pas par le
  GPU (**SOURCÉ** : [[profileur-lignes]], mesuré sur le bureau ; à revérifier sur le portable).

### 4.2 Les threads du moteur

| Thread | Rôle | Priorité Windows |
|---|---|---|
| **trame** (le thread principal du moteur) | vide les anneaux venant du x86, passe les commandes, déroule les phases, publie l'instantané | normale |
| **requêtes** | sert les cases synchrones du x86 (collision, sol, sélection) | au-dessus de la normale |
| **veille** | battement, surveillance du processus `Wow.exe`, énergie, vidage du log | normale |
| **E/S** (deux voies, § 4.2 bis) | lectures de fichiers bloquantes ; aucune autre tâche | normale |
| **ouvriers** (W) | les jobs de l'ordonnanceur | normale |
| **fond** (B, machines hybrides) | jobs de priorité moyenne et basse | normale, EcoQoS |

**La règle.** Notations : P = cœurs physiques de la classe la plus performante (tous si la machine n'est
pas hybride), E = les autres cœurs, t = threads logiques par cœur P (1 ou 2).

1. **Réserve du client** : R = 2 cœurs P si P ≥ 6, sinon 1, avec tous leurs threads logiques, laissés au
   thread principal de `Wow.exe`, aux fils du pilote D3D9 et au système. **DEVINÉ**.
2. **Trame** : un thread logique d'un cœur P.
3. **Requêtes** : il ne compte (q = 1) que s'il peut attendre activement, c'est-à-dire si la machine a des
   cœurs de reste : P − R − 1 ≥ 4 (**DEVINÉ** pour le seuil). Sinon il dort sur son Event et q = 0. Son
   attente active elle-même suit l'état du client et l'énergie (§ 4.5).
4. **Ouvriers** : W = max(2, t × (P − R) − 1 − q).
5. **Fond** : sur une machine hybride, B = E threads, marqués EcoQoS
   (`SetThreadInformation(ThreadPowerThrottling)`, qui pousse Windows 11 à les placer sur les cœurs E à
   basse fréquence : **SOURCÉ**, documentation Microsoft « Quality of Service »). Ils ne prennent que les
   priorités moyenne et basse ; c'est une seconde instance de l'ordonnanceur. Sur batterie, B est divisé
   par deux (**DEVINÉ**). Sans cœurs E, B = 0 et ces priorités passent par les ouvriers.
6. **E/S** : deux voies dont la taille vient du disque autant que du processeur (§ 4.2 bis, carte #626).
   Ces fils et la veille dorment presque tout le temps et ne sont pas comptés.
7. **Plusieurs L3** : la trame et les requêtes vont de préférence (CPU Set) sur un même domaine de L3. Y
   joindre le thread principal du client est à mesurer. **DEVINÉ**.

Valeurs sur des profils types (les processeurs nommés fixent les idées ; seuls le 9950X et le 5900HX sont
des machines de l'utilisateur) :

| Profil | P | t | E | R | q | W | B | E/S (NVMe) |
|---|---|---|---|---|---|---|---|---|
| Bureau 16 cœurs, SMT, 2 L3 (Ryzen 9 9950X) | 16 | 2 | 0 | 2 | 1 | 2×14−1−1 = **26** | 0 | 16 + 4 |
| Portable 8 cœurs, SMT, 1 L3 (Ryzen 9 5900HX) | 8 | 2 | 0 | 2 | 1 (8−2−1 = 5) | 2×6−1−1 = **10** | 0 | 8 + 4 (4 + 2 sur batterie) |
| Portable hybride 6P + 8E, SMT sur les P (Core i7-12700H) | 6 | 2 | 8 | 2 | 0 (6−2−1 = 3) | 2×4−1 = **7** | **8** (4 sur batterie) | 10 + 4 |
| Petite machine 4 cœurs sans SMT | 4 | 1 | 0 | 1 | 0 | max(2, 3−1) = **2** | 0 | 4 + 4 |
| Petite machine 4 cœurs avec SMT | 4 | 2 | 0 | 1 | 0 | 2×3−1 = **5** | 0 | 4 + 4 |

- Le nombre d'ouvriers est fixé au démarrage ; sur batterie, le thread de requêtes cesse d'attendre
  activement, mais W ne change pas (un ouvrier sans travail dort).
- Les fils dédiés sont des **threads externes** enregistrés auprès de l'ordonnanceur. **Écart (carte
  #600)** : les fils d'E/S ne prennent pas des tâches épinglées d'enkiTS mais une **file à verrou**
  (`Scheduler::SubmitIo`). Une tâche épinglée doit survivre à son exécution et être ajoutée depuis un fil
  connu d'enkiTS ; une lecture de fichier dure de dizaines de microsecondes à des millisecondes, un verrou
  par lecture ne se mesure pas, et la file prend une fermeture depuis n'importe quel fil (le fil de
  requêtes). Les fils d'E/S restent enregistrés auprès d'enkiTS pour lancer des tâches (décompression).
- Mise en œuvre : `engine/runtime` (`Topology.hpp`, `Scheduler.hpp`) ; la règle est vérifiée sur les cinq
  profils du tableau par `tests/engine/PlanTest.cpp`. Ligne de log : `host: topology P 16 x2, E 0, L3 2,
  groups 1, logical 32 -> reserve 2, workers 26, background 0, io 16+4, request thread spin; power mains`.
- Réglages : `WorkerThreads`, `BackgroundThreads`, `ClientReserveCores` (0 = automatique).

### 4.2 bis Les fils d'E/S et le disque (carte #626)

**Ce qui coûte** (**SOURCÉ**, mesuré sur le bureau, 9950X, NVMe Samsung, Windows Defender actif à l'accès,
2026-11-14, fichiers jamais lus d'un dossier `Patch-Deploy-item*.MPQ\` de D:) :

| Appel sur un fichier libre jamais touché | p50 | une 2e fois |
|---|---|---|
| `GetFileAttributesEx` | 13 µs | |
| `CreateFile` pour les seuls attributs | 23 µs | 3 µs |
| `CreateFile` pour lire | 140 à 240 µs | 10 µs |
| première lecture de 64 o à 2 Kio | 140 à 160 µs | 6 µs |
| `CloseHandle` | 130 à 140 µs | 2 µs |

Le premier contact d'un fichier coûte donc environ 0,45 ms ; c'est de l'attente (le filtre du système de
fichiers, puis le disque), pas du calcul : 1 fil ouvre environ 2 100 fichiers froids par seconde, 8 fils
16 000, 16 fils 35 000, 32 fils pas plus (20 000). **DEVINÉ** : que le filtre soit celui de Defender (une
ouverture pour les seuls attributs n'est pas freinée, une ouverture pour lire l'est ; non prouvé en coupant
l'antivirus).

**La cause de l'attente du thread principal** (**SOURCÉ** par le rejeu, `bench/FilesReplay.cpp`) : chaque
ouverture du client (`FileOpen`) demandait ses 1 960 premiers octets, que le fil de requêtes lisait sur
place, c'est-à-dire ouvrait le fichier sur le disque, le lisait et le refermait, un appel après l'autre
pour tous les appelants. Une ouverture coûtait 0,45 ms (p50, fichiers froids) et la fermeture d'un autre
fil attendait derrière (0,45 ms aussi). Trame longue du 2026-11-14 01:15:09 : 9 632 ouvertures, 1 963 ms.

**Ce que fait le moteur depuis :**
- le **fil de requêtes ne touche plus le disque** : une ouverture d'un fichier libre est répondue par
  l'index, sans ses premiers octets (`SFile::OpenEx` 0x00424B50 du client ne lit rien non plus), et le
  fichier est ouvert sur le disque en même temps dans la voie de latence (`ClientFiles::Touch`) ; une petite
  lecture reste sur le fil de requêtes seulement si la poignée du fichier est déjà ouverte ; un fichier
  entier (`OpenEx` 0x20000) vient toujours avec la réponse ;
- un fichier libre garde **une poignée** de sa première lecture à sa fermeture (avant : une ouverture et une
  fermeture sur le disque par fenêtre de 256 Kio ou morceau de 4 Mio) ; la fermeture de la poignée part dans
  la voie de masse ;
- **deux voies** : *latence* (premier contact, petites lectures, petits fichiers entiers) et *masse* (lectures
  de 1 Mio et plus, **DEVINÉ**). Un fil de masse aide la voie de latence quand la sienne est vide ; un fil de
  latence ne prend jamais de travail de masse.

**La règle** (`Storage.hpp`, `PlanIo`) ; L = fils de latence, M = fils de masse, n = threads logiques :

| Disque (détecté) | L | M | Source |
|---|---|---|---|
| NVMe | n / 2 dans [4, 16] | 4 | files profondes (NVM Express : jusqu'à 64 Ki files de 64 Ki commandes) ; le rejeu, en fils au total (latence + masse, qui aide) : 3 → 544 ms, 6 → 495 à 540, 12 → 457 à 474, 20 → 451 à 487, 36 → 448 (3 000 ouvertures froides, thread principal bloqué) |
| SSD SATA, inconnu, réseau | n / 4 dans [2, 8] | 2 | 32 commandes au plus en vol (NCQ, AHCI 1.3) ; **DEVINÉ** pour inconnu et réseau |
| HDD (pénalité de recherche) | 2 | 1 | une recherche coûte des millisecondes ; **DEVINÉ** (aucun HDD mesuré) |
| sur batterie ou en économiseur | L / 2 (au moins 2) | M / 2 (au moins 1) | **DEVINÉ** |

M = 4 garde la moitié de l'arène (32 Mio, 8 morceaux de 4 Mio du pont) libre pour la voie de latence.
Le client n'a que peu d'appelants simultanés (thread principal, `AsyncFileReadThread` 0x004BA680, le son) :
la largeur de la voie de latence sert surtout aux premiers contacts lancés à chaque ouverture.

**Détection du disque** (`DetectStorage`) : `GetVolumePathName`, `GetDriveType`, puis
`IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS` et `IOCTL_STORAGE_QUERY_PROPERTY` (adaptateur, appareil, pénalité de
recherche) sur chaque disque physique, ouvert sans droit d'accès : aucun droit d'administrateur
(**SOURCÉ** : documentation Microsoft ; vérifié sur le bureau). Un volume sur plusieurs disques prend le
plus lent.

**Décompression** : elle se fait dans le fil qui lit (StormLib, `MpqArchive::ReadInto`), donc dans les voies
d'E/S ou sur le fil de requêtes pour une petite lecture d'archive ; jamais sur les ouvriers. Les fichiers
des dossiers `Patch-*.MPQ\` ne sont pas compressés.

**Pas retenus, par le rejeu ou par principe :** IoRing et lectures superposées (le client a au plus 2 ou 3
appels à la fois : le nombre d'appels système n'est pas ce qui coûte, c'est le premier contact) ;
DirectStorage (décompression GPU vers des ressources D3D12, pas des lectures vers la mémoire du x86) ;
lectures sans cache (`--cold-reads`, pour le rejeu seulement : le client relit ses fichiers) ; lire 64 Kio
au premier contact (`--touch-kib 64` : 550 ms contre 451, le premier contact s'allonge et le fil qui lit
juste après l'attend).

Lignes de log : `host: storage D:\ NVMe SSD (bus NVMe, seek penalty no, ...) -> io threads latency 16 + bulk
4, reads of 1024 KiB and more on the bulk lane (...)` ; `files latency (periodic, 10 s, us p50/p99 ...)`.
Trace : `Logs\wxl-host.files.trace` (64 Mio au plus), rejouée par `wxl-host-files-replay-x86`.
Réglages du terminal (section `Files`, passés au moteur sur sa ligne de commande) : `OpenData` (0 comme avant,
1, 2 par défaut), `LatencyThreads`, `BulkThreads` (0 = automatique), `FileTrace`. Options du moteur (le rejeu
les passe) : `--io-latency`, `--io-bulk`,
`--io-large-kib`, `--open-data inline|lane|none`, `--touch-kib`, `--small-reads`, `--keep-handles`,
`--defer-close`, `--cold-reads`, `--file-trace`, `--file-trace-mib`.

### 4.3 L'ordonnanceur et les priorités
Trois priorités de jobs (enkiTS en permet jusqu'à 5, 3 par défaut, **SOURCÉ** : README) :
1. **haute** : ce dont la trame en cours a besoin (animation de la trame N, culling) ;
2. **moyenne** : le flux de chargement (décodage BLP, construction des tuiles) ;
3. **basse** : le fond (caches, préchargement spéculatif).

Une trame du moteur :

```
Ingest   vider les anneaux → passerelle → boîtes d'entrée des systèmes
Begin    FrameBegin(N) reçu : figer les commandes de la trame N
Simulate world : appliquer les mandataires, décisions de chargement           (jobs hauts)
Animate  animation : une tâche par lot d'instances visibles                   (jobs hauts, parallèles)
Extract  world → instantané N (transformations, os, listes visibles)          (jobs hauts)
Publish  écrire l'instantané N, barrière de libération, FrameDone(N)
         … pendant ce temps, les jobs moyens et bas continuent d'une trame à l'autre
```

### 4.4 Trame N et trame N−1
- Le terminal envoie l'état de sa trame N au début de sa trame (`FrameBegin(N)` puis les mandataires).
- Deux façons de consommer le résultat, choisies **par sous-système** :
  - **même trame** : le terminal envoie tôt, fait son travail stock (Lua, réseau, objets), puis joint le
    résultat N juste avant d'en avoir besoin. Le travail se recouvre, sans retard visible ;
  - **N−1** : le terminal lit l'instantané N−1, toujours prêt, sans jamais attendre ; un retard d'une
    trame.
- L'instantané est en **triple tampon** : le moteur écrit N, le dernier publié reste lisible, le troisième
  est celui qu'on lit encore. Personne n'attend personne.
- Au jalon 0, aucun sous-système ; seuls `FrameBegin`/`FrameDone` et le battement circulent.

### 4.5 Attente active adaptative et énergie
Chaque consommateur (le thread de trame, le thread de requêtes, un thread x86 qui attend une réponse)
attend d'abord activement (`_mm_pause`), puis sur son Event (§ 5.4). La **durée de l'attente active**
s'adapte ; elle a trois niveaux :

| Niveau | Quand | Attente active |
|---|---|---|
| **pleine** | secteur, mode d'énergie « équilibré » ou mieux, cœurs de reste (P − R − 1 ≥ 4), client dans une trame | budget du banc (**DEVINÉ** au départ : 2 000 tours) |
| **courte** | peu de cœurs de reste (1 à 3), ou batterie hors économiseur | **DEVINÉ** : 64 tours |
| **nulle** | économiseur de batterie, aucun cœur de reste, client au repos | aucune : l'Event tout de suite |

- **Client au repos** : pas de `FrameBegin` depuis 100 ms (**DEVINÉ**), écran de chargement, fenêtre
  réduite ou en arrière-plan (le terminal l'annonce par un message).
- **Thread de requêtes** (décision de l'utilisateur, § 9) : il n'attend activement **que pendant la trame
  du client** (entre `FrameBegin` et `FrameEnd`) et seulement au niveau « pleine » ; il s'endort dans les
  menus, au chargement et sur batterie.
- **Adaptation** : chaque consommateur compte les attentes actives qui ont abouti. Si moins d'une sur
  quatre aboutit, son budget est divisé par deux ; si presque toutes aboutissent, il double, sans dépasser
  celui du niveau. **DEVINÉ** (même idée que les mutex adaptatifs, qui règlent leur attente sur les
  précédentes).
- **Sources de l'énergie** (**SOURCÉ** : documentation Microsoft) :
  - `GetSystemPowerStatus` : secteur ou batterie (`ACLineStatus`), économiseur (`SystemStatusFlag`), relu
    par la veille une fois par seconde (**DEVINÉ**) ;
  - `PowerRegisterForEffectivePowerModeNotifications` (Windows 10 1809 et plus) : le mode d'énergie
    effectif (économiseur, meilleure autonomie, équilibré, performances…), par notification ;
  - `PowerRegisterSuspendResumeNotification` : mise en veille et reprise. **Pendant une veille, la
    surveillance des battements est suspendue**, et elle repart de zéro à la reprise : un portable dont on
    ferme le capot ne doit pas croire son moteur figé.
- Ligne de log à chaque changement : `host: spin <niveau> -> <niveau> (<cause>)`.

### 4.6 Jeu d'instructions
État au 2026-11-20 (carte #752). La consigne de l'utilisateur du 2026-11-14 s'applique : le host prend ce que les
machines récentes offrent, **toujours avec une variante compatible choisie à l'exécution**, et le log dit laquelle et
pourquoi.

- **Base : SSE2** (le défaut de MSVC en x86 comme en x64) pour tout le code commun. Le moteur **exige** SSE4.2, POPCNT
  et CMPXCHG16B au démarrage (`cpu::MeetsEngineFloor`, `Main.cpp`) et arrête le jeu avec « processor too old » sinon.
- **`/arch:SSE4.2` sur tout le moteur : non retenu** (décision de la carte #752). Raison, **SOURCÉ** dans le code :
  la vérification du plancher est dans `Run()` (`Main.cpp`), après `Log::Open`, `std::format`, `DetectTopology`,
  `EngineLink::Open` ; et les constructeurs globaux du moteur et son `DllMain` s'exécutent avant `Run()`. Avec
  `/arch:SSE4.2`, le compilateur peut placer des instructions SSE4.1/4.2 dans n'importe lequel de ces endroits : une
  machine sans SSE4.2 ferait alors une instruction illégale **avant** le message, au lieu de l'arrêt propre que la
  règle demande. Pour que ce soit sûr, il faudrait vérifier le plancher dans une unité SSE2 exécutée avant tout code
  compilé en SSE4.2 (le lanceur, qui ne doit jamais changer à cause de l'antivirus, ou une DLL moteur sans
  constructeur global non trivial : rien ne le garantit aujourd'hui). Gain attendu faible (**DEVINÉ** : quelques
  instructions de plus pour l'auto-vectorisation), alors que les boucles chaudes passent par les noyaux ci-dessous.
  L'ancienne phrase « vérification dans une unité `/arch:SSE2` appelée en premier, aucun constructeur global non
  trivial » décrivait une intention, pas le code.
- **Détection** : `protocol/include/wxl/host/cpu/Features.hpp`, en-tête seul, commun au terminal et au moteur : cpuid 0, 1,
  7 (sous-feuilles 0 et 1), 0x80000001, la marque, et XCR0 par `xgetbv`. AVX, AVX2 et AVX-512 ne comptent que si l'OS
  sauve leurs registres (XCR0 bits 1-2, puis 5-7) : cpuid seul ne suffit jamais (Intel SDM vol. 1, 14.3 et 15.2).
  `Topology` le garde (`topology.cpu`) ; son cpuid partiel a disparu.
- **Noyaux à variantes** : `kernels/` (bibliothèque `wxl-host-kernels`, construite dans les deux arbres). Une table de
  pointeurs de fonction, initialisée en constante avec les variantes de base, remplie une fois par `Select()` au
  démarrage. Niveaux (ceux de `/arch` de MSVC, x86-64-v4 à v1) : `avx512` (F, CD, BW, DQ, VL, ZMM sauvé) > `avx2` (AVX,
  AVX2, FMA, BMI1, BMI2, LZCNT, MOVBE, F16C, YMM sauvé) > `sse4.2` (SSE3 à SSE4.2, POPCNT) > `sse2`. Chaque noyau prend
  sa meilleure variante au plus égale au niveau choisi. Premiers noyaux : `Hash64` (XXH3-64 de `deps/xxHash`),
  `Crc32c`, `CopyStream` (écritures non temporelles). Aucun appelant n'est encore branché : la clé de pipeline est à
  la carte D (#757), la copie des texels à la carte E (#758).
- **Pourquoi pas de DLL de noyaux** : la règle ODR ([basic.def.odr]) reste la raison de la prudence, mais elle se
  tient sans DLL. Chaque variante est une unité à elle, compilée avec son `/arch` dans une bibliothèque objet par
  niveau, qui n'inclut que `Variants.hpp` (des déclarations), des en-têtes C et les intrinsèques, et garde tout le
  reste `static` (`xxhash.h` avec `XXH_INLINE_ALL`). Le test `wxl-host-kernels-odr` lit les objets au-dessus de la base
  (`dumpbin /symbols`) et échoue sur tout symbole externe défini autre que les variantes et les constantes nommées par
  leur valeur (`__ymm@…`). **SOURCÉ** : sur l'unité de base `Kernels.cpp`, le même test trouve `snprintf` et
  `vsnprintf` (fonctions inline de `<cstdio>` émises en COMDAT) : c'est exactement ce qu'une unité AVX2 ne doit pas
  émettre. Une DLL ne redevient utile que si l'on veut DirectXMath ou la STL compilés en AVX2.
- **Réglage** `[Terminal] Kernels` = `auto` (défaut), `sse2`, `sse42`, `avx2`, `avx512` : plafonne tous les noyaux,
  pour comparer ; un niveau que la machine refuse n'est jamais pris. Le terminal choisit le sien et passe le réglage
  au moteur (`--kernels`). Lignes : `terminal: kernels: …` (`wxl-core.log`) et `host: kernels: …`
  (`wxl-host.log`) : demande, niveau, pourquoi (ce qui manque au niveau du dessus), variante de chaque noyau,
  fonctions détectées, XCR0.
- **Machines** : 9950X (Zen 5) : `avx512` ; 5900HX (Zen 3) : `avx2`, refus « avx512: no avx512f » (**DEVINÉ** : profil
  synthétique du test, pas de mesure sur la machine) ; la troisième machine se dira dans son log.
- **x86 (terminal)** : mêmes noyaux, mais 8 registres vectoriels et pas d'instruction 64 bits (`_mm_crc32_u32` au lieu
  de `_u64`). L'AVX-512 y marche (ZMM0-7). Le terminal reste compilé en SSE2 : Wow.exe tourne sur la troisième
  machine, inconnue.
- **Les bibliothèques** :
  - **DirectXMath** ne déduit son chemin SSE4 que d'AVX (`DirectXMath.h`, lignes 45 à 85). Le moteur définit donc
    `_XM_SSE4_INTRINSICS_` lui-même. Elle n'est pas encore utilisée (audit #749). **SOURCÉ**.
  - **xxHash** : les noyaux `Hash64` l'incluent eux-mêmes, une unité par niveau, au lieu de `xxh_x86dispatch.c` (qui
    choisit seul et n'obéirait pas au réglage). **SOURCÉ**.
  - **mimalloc** : `MI_OPT_ARCH` reste à `OFF` (`CMakeLists.txt` de mimalloc, ligne 15). **SOURCÉ**.
  - **Tracy** demande un TSC invariant ; sinon `TRACY_TIMER_FALLBACK` (manuel v0.14.1). **SOURCÉ**.
- **Mesures** (banc `wxl-host-kernels-bench-x64`, 9950X et RTX 3060) : fiche `.memory\moteur\commun\host-noyaux-simd-752.md`.

### 4.7 Mémoire de la machine
- **La section partagée** est créée avec `SEC_RESERVE` : 64 Mio sont réservés, et seules les régions
  utilisées sont validées (`VirtualAlloc(MEM_COMMIT)` sur la vue). Avec `SEC_COMMIT`, toute la taille
  compterait tout de suite dans la charge de validation du système (**SOURCÉ** : documentation de
  `CreateFileMappingW`). Au jalon 0, environ 3 Mio sont validés (en-tête, anneaux, cases) (**DEVINÉ**).
- **Ce qui est rare, c'est l'espace d'adressage du x86**, pas la RAM : 4 Gio pour un processus 32 bits
  « large address » sous Windows 64 bits (**SOURCÉ** : documentation Microsoft « Memory Limits for Windows
  Releases »). La vue de 64 Mio en prend 1,6 %.
- **Budgets du moteur**, calculés au démarrage par `GlobalMemoryStatusEx` et révisés à chaque entrée dans
  le monde : budget des caches d'assets = 25 % de la RAM physique, borné entre 512 Mio et 8 Gio, et jamais
  plus que la mémoire disponible moins 1,5 Gio. **DEVINÉ**.

| RAM | Budget des caches | Remarque |
|---|---|---|
| 8 Go | ≈ 2 Gio, moins si la mémoire disponible est basse | les caches de priorité basse sont les premiers lâchés |
| 16 Go | ≈ 4 Gio | |
| 32 Go (le portable 5900HX) | 8 Gio (plafond) | |

- **Mémoire basse** : `CreateMemoryResourceNotification(LowMemoryResourceNotification)` (**SOURCÉ** :
  documentation Microsoft) réveille la veille ; le moteur lâche les caches de priorité basse, puis réduit
  le rayon de chargement, et l'écrit : `host: memory budget <a> -> <b> (low memory)`. mimalloc rend la
  mémoire libérée au système après son délai de purge.
- **Allocateurs de trame** : réservés grands (l'espace d'adressage x64 est vaste), validés à la demande ;
  leur coût réel suit le nombre d'ouvriers, pas un chiffre fixe.

### 4.8 Windows on ARM
**Atteignable en principe, sans engagement.**
- Le client x86 et un moteur x64 tournent tous deux sous émulation. Prism traduit AVX, AVX2, BMI, FMA et
  F16C pour les applications **64 bits** depuis Windows 11 24H2, pas pour les 32 bits ; AVX-512 n'est pas
  annoncé (**SOURCÉ** : annonce Microsoft, build Canary 27744, reprise par
  [Neowin](https://www.neowin.net/news/prism-update-unlocks-avx-avx2-support-for-windows-on-arm/)). La base
  SSE4.2 et la DLL AVX2 du § 4.6 y fonctionnent donc.
- Mieux : un **moteur ARM64 natif**, puisque c'est notre code. DirectXMath passe seul en NEON sur
  `_M_ARM64` (`DirectXMath.h`, **SOURCÉ**) ; mimalloc, enkiTS, xxHash et Tracy ont des chemins ARM.
- Ce que ça coûterait :
  - un troisième préréglage (ARM64) et ses tests ; les mises en page du protocole revérifiées par les
    mêmes `static_assert` ;
  - `_mm_pause` derrière `wxl::host::foundation::CpuRelax()` (`__yield` sur ARM64), jamais d'assembleur en ligne ;
  - **aucune dépendance à l'ordre mémoire fort du x86** : tout le transport passe par des atomiques C++ aux
    ordres explicites, ce qui est déjà la règle (§ 5.2). Entre un x86 émulé et un ARM64 natif, la tenue
    de ces ordres par l'émulateur est **à vérifier** ;
  - le code tiré de wowdecomp, s'il contient des intrinsèques x86, à porter ;
  - le client lui-même : D3D9 et les détours de WarcraftXL sous émulation, coût **inconnu**.
- Décision : on garde le code portable (règles ci-dessus), on ne construit pas d'ARM64 tant que personne
  n'en a besoin.

## 5. Le protocole entre le terminal et le moteur

### 5.1 Une seule définition
- `protocol/schema/protocol.lua` est **la** définition : version, messages, champs, sens. C'est une table
  Lua, lue par `protocol/tools/gen_protocol.lua` (LuaJIT, comme les autres nouveaux outils du projet :
  [[lua-tooling-direction]]).
- Le générateur calcule **lui-même** la mise en page (taille, alignement, position de chaque champ) et
  écrit `Protocol.gen.hpp`, compilé tel quel par les deux côtés. L'en-tête contient des `static_assert` de
  `sizeof`, `alignof` et `offsetof` avec les nombres du générateur : **trois vérifications indépendantes**
  (le générateur, MSVC x86, MSVC x64) doivent tomber d'accord.
- Règles imposées par le générateur : types de taille fixe seulement (`u8` … `u64`, `i32`, `i64`, `f32`,
  `f64`, poignées, tableaux de taille fixe) ; **aucun pointeur, aucun `size_t`, aucun `bool`, aucune
  énumération sans type** ; **aucun bourrage implicite** (un trou d'alignement doit être écrit comme un
  champ `pad`) ; taille d'un message multiple de 8.
- Une **empreinte** de 64 bits du schéma canonique (FNV-1a, simple et sans dépendance : ce n'est pas un
  chemin chaud) est générée ; la poignée de main la compare. Changer un champ change l'empreinte : un
  terminal et un moteur de schémas différents refusent de se parler.
- L'en-tête généré est **versionné** ; un test ctest régénère en mémoire et échoue si le fichier diffère.
- L'ancien core legacy (`client.git`, branche `task/lab-x64-runtime`) décrivait ses tables par des
  X-macros `.def` et un générateur Python (`core/tools/gx/generate_slots.py`) (**SOURCÉ**). Écarté ici :
  le préprocesseur ne peut pas calculer une mise en page indépendamment du compilateur, ni refuser un
  bourrage. On garde l'idée d'une liste X-macro générée (`WXL_HOST_PROTOCOL_MESSAGES(X)`) pour les tables de
  distribution.

### 5.2 La section partagée
- Créée par le terminal : `CreateFileMappingW` sur le fichier d'échange, nommée `Local\wxl-host-<pid de Wow.exe>`,
  avec un descripteur de sécurité dont la DACL ne donne l'accès qu'au SID de l'utilisateur courant. Si le
  nom existe déjà (`ERROR_ALREADY_EXISTS`), c'est une faute : arrêt fatal, on ne s'attache jamais à une
  section qu'on n'a pas créée.
- Mise en page fixe, des **décalages** depuis le début, jamais des adresses :

```
En-tête           magie, version, empreinte, taille, décalages des régions, PID des deux côtés,
                  états (terminal, moteur), battements, raison de faute (texte de taille fixe)
Table des anneaux une entrée par anneau : décalage, capacité, sens, thread producteur
Anneaux           pour chacun : ligne « tête » (écrite par le consommateur), ligne « queue »
                  (écrite par le producteur), drapeau « je dors », puis les données
Cases synchrones  une par thread x86 qui fait des requêtes
Instantanés       (plus tard) les triples tampons de résultats
```

- Taille : 64 Mio réservés (`SEC_RESERVE`), validés région par région (§ 4.7). **DEVINÉ** ; elle doit
  tenir dans l'espace d'adressage du x86, qui a le drapeau « large address » posé par `wxl-patcher`
  (**SOURCÉ** : ARCHITECTURE.md de wxl-core).
- **Un seul écrivain par champ**. Les champs partagés sont des `uint32_t` alignés, lus et écrits par
  `std::atomic_ref` (C++20, donc disponible des deux côtés). Une lecture ou une écriture alignée de 32 bits
  est atomique sur x86 (**SOURCÉ** : Intel SDM vol. 3A, « Guaranteed Atomic Operations ») ; les compteurs
  sont donc sur 32 bits, qui tournent, et non sur 64.

### 5.3 Les anneaux SPSC
- Un anneau par **thread producteur** et par sens. Côté x86 : le thread principal du client, plus un par
  autre thread qui envoie. Côté moteur : le thread de trame et les fils dédiés qui répondent ; les ouvriers
  passent par eux.
- Tête et queue sur **deux lignes de cache séparées** (64 octets, §4.1). Un écart de 128 octets
  (deux lignes, à cause du préchargement de lignes adjacentes) est **DEVINÉ** et sera mesuré par le banc.
- Un enregistrement : un en-tête de 8 octets (identifiant, taille, numéro de séquence) puis le message,
  aligné sur 8. En fin d'anneau, un enregistrement de bourrage renvoie au début. Taille maximale d'un
  message : **64 Kio** et la moitié de l'anneau (**DEVINÉ** ; écart à la valeur de 4 Kio prévue ici le
  2026-11-07 : un message groupé, une liste de fichiers ou un lot de transformations tient ainsi en un
  enregistrement, et les données de fichiers passent par l'arène, § 5.7).
- Une **sonnette** (un masque de bits par consommateur) dit quels anneaux ont des données, pour ne pas les
  parcourir tous.
- **Mise en œuvre (carte #600, mise en page 2)** : `protocol/include/wxl/host/transport/` (`Ring.hpp`,
  `Wake.hpp`, `Endpoint.hpp`, `Arena.hpp`, `Section.hpp`). Huit anneaux par sens : le premier fil qui
  poste prend l'anneau 0 (1 Mio ; le thread principal du client, qui envoie `Hello` au démarrage), les six
  suivants ont chacun un anneau de 256 Kio (1 Mio pour les fils du moteur qui renvoient des données), et
  tout fil de plus partage le dernier anneau sous un verrou (un seul écrivain à la fois, l'ordre par fil
  est gardé). Trois consommateurs ont chacun une sonnette d'une ligne dans l'en-tête : le fil d'ingestion
  du moteur, son fil de requêtes (un bit par case synchrone) et le fil récepteur du terminal.

### 5.4 Le réveil
1. Le consommateur attend activement un court moment (`_mm_pause`).
2. Puis il pose « je dors », **relit l'anneau** (barrière complète), et attend un **Event nommé**.
3. Le producteur publie la queue, barrière complète, lit « je dors » et ne fait `SetEvent` que s'il est
   posé.

La double vérification évite le réveil perdu. `WaitOnAddress` ne sert pas : il ne réveille que les threads
du même processus (**SOURCÉ** : documentation Microsoft de `WaitOnAddress`). La durée de l'attente active
s'adapte à la machine, à l'énergie et à l'état du client (§ 4.5).

**Mesures (carte #600, LinkBench, terminal x86 contre moteur x64, Ryzen 9 9950X, machine à 22-32 %,
2026-11-14)** : aller-retour d'un appel synchrone (case) et d'une paire de messages (anneaux) :

| Chemin | Attente | moyenne enchaînée | p50 | p99 | p99,9 | p99 / trame à 60 i/s |
|---|---|---|---|---|---|---|
| appel (case) | pleine (50 µs) | 111 ns | 0,1 µs | 1,4 µs | 2,1 µs | 0,008 % |
| paire de messages | pleine | 266 ns | 0,1 µs | 0,6 µs | 3,4 µs | 0,004 % |
| appel (case) | Event seul | 7,1 µs | 6,3 µs | 18,0 µs | 28,4 µs | 0,108 % |
| paire de messages | Event seul | 8,0 µs | 7,8 µs | 18,5 µs | 26,2 µs | 0,111 % |

Le réveil par Event coûte donc 6 à 8 µs de plus qu'une attente active ; les budgets de 50 et 5 µs couvrent
largement un aller-retour (0,1 à 0,3 µs) et restent **DEVINÉ** pour le reste (le temps de service d'une
vraie requête). Débit de messages de 64 octets, terminal vers moteur : 29,5 millions par seconde (34 ns
chacun, sonnette comprise). Petites lectures avec la réponse en ligne (4 à 1 900 octets) : p50 0,1 à
0,2 µs, soit 0,1 à 0,2 ms pour 1 000 lectures (le cas des champs de DBC de la carte #601).

### 5.5 Requêtes synchrones
- **Écart (carte #600)** : les cases ne sont pas attribuées à un thread mais **prises pour la durée d'un
  appel** (CAS sur `owner`, en repartant de la dernière case du thread). Les fils qui lisent des fichiers
  ne sont pas connus d'avance (thread principal, `AsyncFileReadThread` 0x004BA680, FMOD, extensions :
  carte #601) ; un fil qui meurt ne garde ainsi aucune case. 32 cases de 4 Kio (**DEVINÉ**) : 1 984 octets
  de requête (un chemin de 512 octets, des drapeaux, un jeton) et 1 984 octets de réponse en ligne (un
  petit fichier, un champ de DBC) ; au-delà, la réponse nomme un bail de l'arène (§ 5.7). Plus de 32
  appels simultanés : l'appelant attend qu'une case se libère.
- Une case : état, numéro, sorte de requête, charge utile de taille fixe, réponse.
- Le thread x86 remplit la case, publie l'état « demandé », attend activement puis sur l'Event de sa case.
- Le thread de requêtes du moteur sert les cases. Il n'attend activement que pendant la trame du client
  et seulement si la machine a des cœurs de reste ; il s'endort dans les menus, au chargement et sur
  batterie (§ 4.5, décision du § 9).
- Usage futur : ligne de vue, hauteur du sol, sélection sous le curseur, appelés au milieu de la trame x86.

### 5.6 Durée de vie
- **Lancement** : le terminal crée la section et les Events, crée le moteur **suspendu**
  (`CREATE_SUSPENDED`), l'affecte à un **objet job** `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, puis le relance.
  Quand `Wow.exe` meurt, la poignée du job se ferme et le moteur meurt avec lui.
- **Poignée de main** : le moteur ouvre la section, vérifie la magie, la version et l'empreinte, écrit les
  siennes et son état « prêt ». Le terminal attend au plus 10 s (**DEVINÉ**) ; sinon arrêt fatal :
  « moteur absent », « version incompatible » ou « moteur planté au démarrage ».
  **Mesure (carte #600)** : 17 à 22 ms de la création du processus à « prêt », dont 1 ms dans le moteur
  (ouverture de la section, ordonnanceur) ; le reste précède `main` (chargeur, analyse antivirus). Sur un
  moteur fraîchement construit, cette part avant `main` a atteint 452 ms, 1,5 s et une fois 8,4 s : le
  délai passe donc à **30 s** (**DEVINÉ**, au-dessus du pire vu). Ligne de log : `host: handshake protocol
  0.3 schema 0x… in 18.0 ms (process start to ready: main at 17.0, section open at 17.9, scheduler at
  18.0)`.
- **Démarrage à froid (carte #621, mesuré hors du jeu sur la machine de l'utilisateur, Defender temps réel et
  protection cloud actifs)** : le temps « avant `main` » n'est pas dans le moteur (CPU du processus 0 à 47 ms
  pendant une attente de 0,4 à 10 s). C'est l'antivirus qui retient **dans `CreateProcessW`** le lancement d'un
  exe qu'il ne connaît pas encore : 0,4 à 10,4 s au premier lancement (13 mesures), puis encore 0,1 à 2 s sur une
  part des lancements suivants pendant au moins 15 min. Taille, imports (WININET, dbghelp) et sous-système n'y
  changent rien (sondes de 135 Kio à 1 Mio). Une DLL nouvelle n'est retenue qu'à son premier chargement (0,4 et
  3,4 s), puis se charge en 1 à 3 ms. Les événements 2010 du journal Defender (« protection cloud ») tombent
  pendant les retenues ; le composant exact reste **DEVINÉ**.
- **Lancement au plus tôt** : `TerminalLink::Launch` crée la section, les Events et le job, puis lance le moteur
  sur un fil à lui (`CreateProcessW` compris, puisque c'est là qu'on attend) ; la poignée de main n'est attendue
  qu'au premier besoin (`WaitReady`, ou le premier `Call`/`Post`), dans le fil qui en a besoin. L'extension lance
  dès son chargement (étage `startup`) ; le premier besoin est le premier appel de fichier du client
  (`LoadCDKey`). Réglage `Terminal.EarlyLaunch` (activé) ; désactivé, l'attente se fait au chargement, comme
  avant. Aucun repli : un moteur absent, refusé, mort ou en retard arrête le jeu au premier besoin.
- **Fenêtre de recouvrement** : entre l'entrée d'`InitializeGlobal` (0x004067F0) et `LoadCDKey` (0x00406846),
  le client ne fait que `SCmdRegisterArgList`, `CmdLineProcess`, `StartupStreaming` et `GetWowInstallPath`
  (MCP `wow_x86`) ; la fenêtre réelle est la fin de l'étage `startup` plus ces appels, mesurée par la ligne
  `engine ready` (« first need at »). Elle se compte en millisecondes, pas en secondes : le lancement au plus
  tôt ne masque presque rien d'une retenue de l'antivirus.
- **Lanceur stable** : le moteur est une DLL (`wxl-host-engine64.dll`, export `EngineMain`) que charge un
  lanceur de 3 Kio sans C runtime (`wxl-host64.exe`, `Launcher.cpp`), construit à l'identique d'une
  construction à l'autre (`/Brepro`, sans répertoire de débogage). Une nouvelle construction du moteur ne change
  que la DLL : plus de retenue répétée d'un exe neuf. L'installation ne recopie le lanceur que si son SHA-256
  change, puis lance `wxl-host64.exe --version` une fois, pour que la retenue du premier chargement de
  la DLL soit payée par l'installation et non par le jeu. Code de sortie 5 : DLL du moteur absente ou sans
  `EngineMain`.
- **Réglages** : le terminal lit les réglages par le SDK (`wxl.settings`) et les envoie au moteur dans la
  poignée de main, puis à chaque changement. Une seule source de réglages pour l'utilisateur.
- **Battement** : chaque côté incrémente son compteur dans l'en-tête, depuis un fil dédié (pas depuis la
  trame, qui peut bloquer légitimement, par exemple pendant un écran de chargement du client).
- **Surveillance** : le terminal attend la poignée du processus moteur (`RegisterWaitForSingleObject`) ;
  le moteur attend celle de `Wow.exe`. Un battement figé plus de 5 s (**DEVINÉ**, réglable, 0 = désactivé
  pour un débogueur) vaut une mort.
- **Arrêt normal** : le terminal envoie `Shutdown` dans son `OnStop` ; le moteur arrête ses systèmes dans
  l'ordre inverse, vide son log et sort.
- **Arrêt fatal** : le moteur écrit sa raison dans l'en-tête et un minidump dans `Errors\` ; le terminal,
  réveillé par la mort du processus ou le battement figé, lit la raison, écrit son rapport et arrête le
  jeu par le chemin d'erreur du client (§ 9.1, point 2).
- **Log** : `C:\Games\World of Warcraft 3.3.5a\Logs\wxl-host.log`, l'ancien gardé en
  `.previous.log`, comme `wxl-core.log`. Les lignes suivent le format de `wxl-core.log`, pour que les
  mêmes outils et les mêmes agents les lisent. Une ligne périodique `frame profile host (periodic, …)`
  donne les temps des phases, comme le profileur de wxl-engine-fixes ([[profileur-lignes]]).

### 5.7 Les grosses charges utiles : l'arène de données (carte #600)
- Une région de la section (32 Mio par défaut, **DEVINÉ**) découpée en pages de 64 Kio (**DEVINÉ** : la
  granularité d'allocation de Windows). **Le moteur est le seul à allouer** : il prend une suite de pages
  contiguës (un bail), y écrit les données **en place** (la décompression ou `ReadFile` écrivent
  directement dans la section), et sa réponse nomme le bail `{décalage, octets, étiquette}`. Le terminal
  lit en place ou copie une fois dans le tampon du client, puis **rend le bail** en écrivant son étiquette
  dans la table de restitution, au mot de la première page : un seul écrivain par mot tant que le bail
  vit. Le moteur récupère paresseusement, avant chaque allocation, les baux dont le mot porte l'étiquette.
- Un appel porte au plus la taille de l'arène ; une lecture plus grande est découpée par le pont (un
  `SFileReadFile` donne déjà une taille). Arène pleine : le moteur attend (2 s), puis répond `ArenaFull`.
- Pourquoi l'arène plutôt que les anneaux ou `WriteProcessMemory` : le banc ci-dessous (LinkBench, x86
  contre le moteur x64, Ryzen 9 9950X, machine à 22-32 % d'occupation, 2026-11-14, attente active
  pleine, `bench/LinkBench.cpp`) :

| Chemin (données du moteur vers un tampon du x86) | 4 Kio | 64 Kio | 1 Mio | 16 Mio | Copies |
|---|---|---|---|---|---|
| `memcpy` dans le x86 (référence) | 0,02 µs | 0,52 µs | 13,9 µs | 660 µs | 1 |
| bail d'arène écrit en place, copié par le terminal | 0,3 µs | 1,7 µs | 23,4 µs | 785 µs | 1 |
| bail d'arène, le moteur copie dedans | 0,2 µs | 2,7 µs | 46,6 µs | 1 567 µs | 2 |
| anneau, morceaux de 32 Kio au fil récepteur | 0,3 µs | 2,2 µs | 55,6 µs | 1 439 µs | 2 + un saut de fil |
| `WriteProcessMemory` dans le tampon | 30,7 µs | 33,6 µs | 75,9 µs | 1 606 µs | 1 (noyau) |

  (médianes ; p99 dans `bench/README.md`). Le bail écrit en place coûte à peine plus qu'une seule copie
  locale ; `WriteProcessMemory` coûte 30 µs par appel, même pour 4 Kio. **Décision** : arène, données
  écrites en place par le moteur.

## 6. Le terminal x86

- Extension WarcraftXL ordinaire : `wxl_add_extension` du SDK 1.2, qui refuse tout ce qui n'est pas Win32
  et impose C++20 (**SOURCÉ** : `WarcraftXLExtension.cmake`, lignes 91 et 112). Le protocole est donc écrit
  en C++20 ; le moteur, lui, est en C++23.
- Construction comme les autres extensions ([[client-build]]) : `-A Win32`,
  `CMAKE_PREFIX_PATH` vers le SDK installé (`_build\sdk-modern`).
- Installé dans `Extensions\wxl-host\` avec le moteur à côté :
  `wxl-host.dll`, `wxl.json`, `wxl-host64.exe` (le lanceur) et
  `wxl-host-engine64.dll` (le moteur, carte #621, § 5.6).
- `bridges/` recevra un pont par sous-système déplacé : les détours x86 (par le SDK) qui remplacent le code
  stock par des messages. Le sous-système x86 correspondant est **retiré**, pas contourné.
- Si un hook générique manque dans wxl-core ou wxl-sdk, il y est ajouté sur une branche `task/` dédiée,
  sans le mot interdit et sans code tiré de wowdecomp.

## 7. Les bibliothèques

**Intégration retenue : copies dans `deps/<bibliothèque>/`**, à une version publiée, avec dans
`deps/README.md` la version, la licence, l'URL et l'empreinte de l'archive. C'est déjà la façon de wxl-core
(`deps/minhook`, copié et construit par `deps/CMakeLists.txt`, **SOURCÉ**).
- Écarté, **vcpkg en manifeste** : il demande le réseau et son registre à chaque configuration neuve, et
  deux triplets (x64 et x86) ; il est pourtant livré avec VS 18 (`VC\vcpkg`).
- Écarté, **sous-modules** : ils pointeraient vers GitHub, alors que tout le projet vit sur le Gitea local ;
  un clone dépendrait de GitHub.
- Aucune bibliothèque n'est encore copiée : elles le seront une fois cette liste validée.

Versions relevées sur GitHub le 2026-11-07 (API `releases/latest`) :

| Besoin | Choix | Licence | Pourquoi | Écartée | Côté |
|---|---|---|---|---|---|
| Allocateur | **mimalloc** v3.6.1 | MIT | tas par thread et listes libres partagées (Leijen et al., « Mimalloc: Free List Sharding in Action », MSR-TR-2019-18) ; remplace `new`/`delete` dans l'exe | rpmalloc (bon aussi, moins suivi par nous) ; le tas Windows | moteur |
| Tâches | **enkiTS** v1.12 | zlib | priorités (jusqu'à 5), tâches épinglées pour les fils d'E/S, threads externes, allocateurs à nous (README) ; petit, lisible en entier | Taskflow v4.1.0 (MIT) : centré sur les graphes de tâches, plus gros ; écrire le nôtre (possible plus tard, enkiTS servira de référence) | moteur |
| Profileur | **Tracy** v0.14.1 | BSD-3-Clause | chronologie multithread, verrous, mémoire, GPU Vulkan plus tard ; 2,25 ns par zone mesurées par son auteur (manuel v0.14.1, § « perfimpact ») ; mode à la demande (`TRACY_ON_DEMAND`) | v0.15.0, sortie le 2026-11-05, trop récente (**DEVINÉ**) ; Superluminal (commercial) ; notre seul FrameProfile (pas de chronologie) | moteur (le terminal garde son log) |
| Table de hachage | **ankerl::unordered_dense** v5.3.3 | MIT | valeurs rangées dans un tableau dense (parcours rapide), en-tête seul ; bancs de l'auteur (martin.ankerl.com, 2022-08-27) | boost::unordered_flat_map (BSL-1.0) : amène Boost ; `std::unordered_map` : un nœud alloué par élément | moteur |
| Hachage | **xxHash** v0.8.4, XXH3 | BSD-2-Clause | XXH3 64 bits à 31,5 Go/s en SSE2 contre 1,2 Go/s pour FNV64 (README de xxHash, i7-9700K, Clang 10) ; pour nos clés seulement : les formats gardent leur hachage (MPQ, Jenkins) | FNV-1a (lent, mauvaise avalanche selon le même tableau) | moteur |
| Maths | **DirectXMath** jun2026 | MIT | SIMD SSE/AVX, en-têtes seuls ; vecteur-ligne comme D3D et le client (`operator_mul_C3Vector_C44Matrix` 0x004C21B0) | glm 1.0.3 (MIT) : convention colonne de GLSL | moteur |
| Tests | **doctest** v2.5.3 | MIT | un en-tête, compilation rapide, compile en x86 et en x64 | Catch2 v3.16.1 (BSL-1.0) : bibliothèque compilée, plus lente à construire | les deux |
| Banc | **nanobench** v4.6.0 | MIT | un en-tête, mesures stables, sortie lisible | Google Benchmark v1.10.0 (Apache-2.0) : bibliothèque compilée | les deux |
| Log | **le nôtre** : `std::format`, un anneau par thread, un fil écrivain | — | même format que `wxl-core.log` ; même anneau SPSC que le transport | quill v13.1.0 (MIT) : très rapide, mais son propre format et une grosse dépendance (écarté par l'utilisateur, § 9.1) | moteur |
| ECS | **aucun** | — | sortes d'objets connues (§3.3) | EnTT v4.0.0 (MIT) : sa généralité se paie | — |
| Rapport de crash | **dbghelp** `MiniDumpWriteDump` | SDK Windows | système, aucun processus en plus | crashpad : un processus gestionnaire, gros | moteur |
| Conteneurs | **STL de MSVC 14.51** | — | `std::expected`, `std::flat_map`, `std::print` présents (`yvals_core.h`) | — | les deux |

Plus tard, au jalon des assets : lecture des MPQ (StormLib ou un lecteur à nous), décompression (zlib-ng ou
libdeflate). Hors de ce jalon.

## 8. Conventions

- **Nommage** : celui de WarcraftXL (**SOURCÉ** : `wxl-network/src/Module.cpp`) : types et
  fonctions en `PascalCase`, membres `m_nom`, constantes `kNom`, espaces de noms en minuscules. Espace
  racine `ms` : `wxl::host::foundation`, `wxl::host::runtime`, `wxl::host::link`, `wxl::host::assets`, `wxl::host::world`…, `wxl::host::protocol`,
  `wxl::host::terminal`.
- **Fichiers** : `PascalCase.hpp` / `.cpp`, un type principal par fichier ; un fichier généré finit en
  `.gen.hpp` et n'est jamais modifié à la main.
- **Dossiers** : un module = `engine/<module>/include/wxl/host/<module>/` (son interface publique) et
  `engine/<module>/src/` (le reste). Une cible CMake par module : `wxl-host-<module>`.
- **Langues** : les commentaires du code, et d'abord les commentaires de documentation (Doxygen, `///`),
  sont **en anglais** ; les `README.md` aussi. Ce document et les autres `.md` techniques restent en
  français. Les lignes de log sont en anglais, comme celles de `wxl-core.log`.
- **En-tête de fichier** : une ligne qui dit ce que fait le fichier, puis la source de chaque formule
  (adresse, fichier, ligne). Pas de licence SPDX publique : le dépôt est privé et ne sera jamais publié.
- **Tests** : `tests/<module>/<Sujet>Test.cpp`, doctest, lancés par `ctest`. Les tests de `protocol/`
  sont construits **dans les deux architectures**. Un test d'intégration x86 lancera le vrai moteur x64
  (sans `Wow.exe`) pour la poignée de main.
- **Bancs** : `bench/<Sujet>Bench.cpp`, nanobench ; chaque chiffre cité dans un document vient d'un banc
  ou d'une source citée, avec la machine.
- **Commits** : style de l'historique WarcraftXL (`feat:`, `fix:`, `build:`, `docs:`), avec le trailer
  `Co-Authored-By` des extensions. Branche d'intégration `dev`, travail sur `task/<sujet>`.

## 9. Décisions de l'utilisateur et points ouverts

### 9.1 Décidé le 2026-11-07
1. **Parité des calculs à une tolérance près**, fixée par sous-système. Le client fait ses maths en x87
   (`operator_mul_C44Matrix_C44Matrix` 0x004C1F00 : `fld`/`fmul`/`faddp`, **SOURCÉ**) ; le moteur les fait en
   SSE : pas de parité au bit.
2. **Arrêt fatal par le chemin du client** : `SErrAppDisplayFatal` (0x00772AA0) →
   `SErrDisplayAppFatalCustomV` (0x007729B0) → `StoreExitCodeAndExitProcess` (0x00773A60) (**SOURCÉ**),
   après avoir écrit notre rapport.
3. **Même trame** pour l'animation et le monde (§ 4.4) ; ce qui tolère un retard pourra passer en N−1.
4. **Thread de requêtes en attente active adaptative** : seulement pendant la trame du client, seulement si
   la machine a des cœurs de reste ; il s'endort dans les menus, au chargement et sur batterie (§ 4.5).
5. **Tracy à la demande** (`TRACY_ON_DEMAND`) dans les builds de jeu.
6. **Log maison** (§ 7).
7. **Noms** : `wxl-host.dll` (extension), `wxl-host64.exe` (moteur), espace `ms`,
   « terminal » et « moteur » dans le code.
8. **Poignées sur 32 bits** (20 bits d'index, 12 de génération).
9. **Délais et tailles par défaut, réglables** : poignée de main 10 s, battement 5 s, section 64 Mio,
   messages 4 Kio.
10. **Matériel générique** : tout se décide à l'exécution, d'après la topologie détectée (§ 4).

### 9.2 Points ouverts (propositions appliquées par défaut, toutes DEVINÉ)
1. **Constantes de la règle des threads** (§ 4.2) : réserve du client de 2 cœurs P (1 sous 6 cœurs), seuil
   de 4 cœurs de reste pour l'attente active, au moins 2 ouvriers, réserve de fond divisée par deux sur
   batterie.
2. **Niveaux d'attente active** (§ 4.5) : 2 000 et 64 tours, repos après 100 ms sans trame, adaptation
   par moitié et par double. Le banc les ajustera.
3. **Base SSE2, plancher SSE4.2 vérifié au démarrage** ; noyaux à variantes AVX-512 / AVX2 / SSE4.2 / SSE2 choisies
   à l'exécution, sans DLL (§ 4.6, carte #752).
4. **Budgets mémoire** : 25 % de la RAM, entre 512 Mio et 8 Gio, 1,5 Gio laissé libre (§ 4.7).
5. **Windows on ARM** : code gardé portable, pas de préréglage ARM64 tant que personne n'en a besoin
   (§ 4.8).
6. **Priorité du thread principal de `Wow.exe`** : le terminal pourrait lui retirer le bridage d'énergie
   (`SetThreadInformation`, qualité de service haute) pour que Windows le garde sur un cœur P d'un
   hybride. C'est un changement de comportement du client : il passerait par un réglage, éteint par
   défaut.

## 10. La suite du jalon 0

État au 2026-11-14 (carte #600) : les points 1 à 4 sont faits, ainsi que les lignes du point 5. Restent :
l'instance EcoQoS des fils de fond (B, machines hybrides), les notifications d'énergie
(`PowerRegisterForEffectivePowerModeNotifications`, veille et reprise : aujourd'hui `GetSystemPowerStatus`
relu chaque seconde, et les battements comptés en tours du fil de veille, ce qui suffit à une mise en
veille), l'activité « arrière-plan » et « chargement » annoncée par le terminal, les réglages passés par
`wxl.settings`, le contrôle de jeu d'instructions dans une unité `/arch:SSE2` avec le moteur en
`/arch:SSE4.2`, les allocateurs de trame et la passerelle avec capture et rejeu.

1. Copier les bibliothèques validées dans `deps/`.
2. `protocol/transport` : section, anneau SPSC, réveil, cases synchrones, avec leurs tests dans les deux
   architectures et le banc de latence (aller-retour, débit, réveil).
3. `engine/foundation` et `engine/runtime` : log, erreurs, poignées, allocateurs, ordonnanceur, trame vide.
4. `engine/link` et `terminal/` : lancement, job, poignée de main, battement, veille, arrêt fatal.
5. Lignes de log : `host: handshake protocol <v> schema <empreinte> in <ms> ms`, `frame profile host
   (periodic, …)`, `host: stopped (<raison>)`.
