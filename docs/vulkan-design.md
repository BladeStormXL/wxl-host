# Conception de la pile de rendu Vulkan du host (carte #645)

**Statut : proposition, à valider par l'utilisateur avant tout code** (règle du 2026-11-07). Rien de ce qui suit
n'est construit dans le moteur. Les essais de faisabilité sont du code jetable dans `spikes/vulkan/` ; leurs
journaux sont dans `spikes/vulkan/results/2026-11-14/`.

**Retrait du 2026-11-20 (décision de l'utilisateur, carte #756) : le mode switch Vulkan fonctionne, et les deux outils
de comparaison avec D3D9 sont retirés du code.** Le **lot 1** (le badge : `Render.HostBadge`, `HostBadgeCorner`,
`HostBadge`, `HostImage`, `D3dQuad`, la voie « copie dans la section » `SectionCopy`) et le **lot 4** (le miroir en
jeu : `Render.Mirror`, `MirrorMode`, `MirrorSync`, `GxMirrorGateway`, le miroir du terminal, l'incrustation, l'écran
scindé et la touche Insert) n'existent plus. Les passages qui les décrivent (§ 4.5, tableau des lots, § 8.2, décision
11) restent comme **historique de conception**. Gardés : le flux GX (`Gx.Stream`), la capture (`Gx.Capture`,
`Gx.CaptureMirror`, `wxl-host-gx-replay`) et la session de rejeu persistante du switch, qui s'appelle `GxSession` depuis la carte #759
(avant : `GxMirrorSession`).

Conventions : celles d'`ARCHITECTURE.md`.
- **SOURCÉ** : prouvé par une adresse, un fichier, une ligne de log ou une mesure citée.
- **DEVINÉ** : choisi au jugé.
- `[[nom]]` : une fiche de `.memory\`.

Consignes de l'utilisateur reçues pendant l'étude (2026-11-14). Elles cadrent tout le document :
1. la stratégie est **un mélange par étapes** (option C du brief) : on compare les découpages et l'ordre des
   sous-systèmes, pas A contre B ;
2. on se place **avant D3D9**, dans la couche GX du client (`CGxDevice`), pas au niveau de l'API D3D9 ;
3. la cible finale : « le mieux serait que le wow.exe ne serve qu'à afficher des trucs, c'est tout » ;
4. **« notre host n'affichera rien »** : le host n'a ni fenêtre, ni console, ni swapchain. Il dessine hors écran
   dans une image partagée, et c'est `Wow.exe` qui la met à l'écran, dans sa fenêtre, avec son device.

## 0. La recommandation en bref

1. **Intercepter la vtable de `CGxDevice`** (84 slots ; vtable D3d à 0x00A2E718), pas les fonctions `Gx*`, qui
   sont en grande partie inlinées, ni D3D9. À l'entrée de `Draw` (slot 42, 0x006A3620), tout l'état du dessin
   est dans la mémoire du device, et rien n'est encore parti vers D3D (§ 2).
2. **Découpage D1, « le flux GX d'abord »** (§ 3) :
   - on capture d'abord **toute** la trame GX (monde et interface), que le host rejoue en Vulkan hors écran ;
   - puis vient la **bascule** : le device D3D9 du client n'est plus créé, et `Wow.exe` ne garde qu'un petit
     device qui affiche l'image du host ;
   - enfin, un sous-système à la fois, le host remplace un morceau du flux par son propre rendu, en lisant
     lui-même ADT, WMO et M2.
3. **Pourquoi D1** : la pile du pilote graphique occupe **environ 1 Gio** de l'espace d'adressage du x86 (§ 1.2).
   Un device qui ne fait qu'afficher en coûte environ 0,3 Gio (mesuré, § 4.3). La bascule rend donc
   **≈ 0,7 Gio** dès la première étape qui touche le jeu (**DEVINÉ** pour le pilote NVIDIA, voir § 4.3). Elle
   retire aussi du thread principal le coût de D3D9 : 6,4 ms pour une trame de Terremine sur cette machine,
   contre 0,2 ms pour écrire la même trame en paquets (§ 3.2).
4. **Présentation** (§ 4, essais chiffrés) :
   - **un D3D9 non-Ex ne peut ni créer ni ouvrir une texture partagée** : `D3DERR_INVALIDCALL` (**prouvé**) ;
   - le device d'affichage du x86 après la bascule est un **petit D3D11 avec une swap chain « flip »**, qui
     ouvre l'image du host par handle NT avec un **mutex à clé**. La synchronisation reste sur le GPU, et le x86
     ne paie que **0,20 ms par trame** (1080p comme 1440p) ;
   - avant la bascule, le D3D9 non-Ex du client montre l'image du host par **copie dans la section** :
     environ 1,4 ms par trame à 1080p (lots 1 et 4) ;
   - le passage du device du client en D3D9Ex n'est pas nécessaire. Il marche (0,7 ms par trame), mais il
     coûte des correctifs dans le client et les extensions (§ 4.5).
5. **Matériel** : Vulkan 1.3 avec un plancher de features vérifié au démarrage, et les extensions récentes en
   variantes détectées (§ 6). Le GPU de rendu du host et celui du device d'affichage du x86 doivent être **le
   même** pour partager l'image (prouvé, § 4.3).
6. **Premier résultat visible en jeu** (lot 1) : un petit cadre rendu par le host en Vulkan, affiché dans un coin
   de la fenêtre du jeu par le D3D9 du client. Ensuite, une trame de Terremine rejouée par le host hors du jeu
   (lot 3), puis le miroir en jeu (lot 4).

## 1. Le point de départ, mesuré

### 1.1 Ce que coûte une trame au thread principal

**SOURCÉ** : `C:\Games\World of Warcraft 3.3.5a\Logs\wxl-core.previous.log`, résumé de 02:28:39 (2026-11-14),
Terremine (carte 2706), 60 s, 3 205 trames, 54,1 i/s, rendu sur la RTX 3060 :

| Poste | ms par trame | Part |
|---|---|---|
| trame | 18,48 | 100 % |
| dont plafond d'images (attente volontaire) | 3,53 | 19,1 % |
| attente du GPU et de la synchro verticale | 0,74 | 4,0 % |
| **rendu de la scène** | **7,52** | **40,7 %** |
| dont dessin M2, dessin WMO, scène M2, dessin du terrain | 2,15 ; 2,08 ; 1,23 ; 0,47 | |
| dont `DrawIndexedPrimitive` du monde seuls | 1,06 | 5,7 % |
| animation M2 (8 ouvriers et le thread principal) | 1,63 | 8,8 % |
| interface et Lua | 1,83 | 9,9 % |
| mise à jour du monde, culling, particules | 0,98 ; 0,81 ; 0,45 | |

Par trame (`frame profile d3d`) :
- 5 449 dessins, dont 4 807 pour le monde ;
- 4,64 M de primitives ;
- 13 216 `SetTexture`, 1 103 `SetVertexShader`, 1 329 `SetPixelShader` et 765 `SetRenderState`.

Répartition des dessins (`draws by bucket`) : M2 1 818, WMO 1 738, interface 642, ombres WMO 603, ombres M2 332,
terrain 159, petits décors 126.

Le client est limité par son thread principal : le GPU n'attend que 0,74 ms par trame ([[profileur-lignes]]).

### 1.2 Qui tient l'espace d'adressage du x86

**SOURCÉ** : même log, lignes `address space … at the summary` (02:28:39). La liste des modules vient du
`Wow.exe` qui tournait pendant l'étude (PowerShell 32 bits, `Get-Process … .Modules`, 2026-11-14).

État de l'espace : 2 458 Mio engagés, 1 065 Mio réservés, **572 Mio libres, dont un plus grand bloc libre de
362 Mio**.

| Occupant | Engagé | Réservé en plus | Remarque |
|---|---|---|---|
| allocateur du jeu (mimalloc, 11 arènes) | 1 379 | 370 | dont FMOD 337,8, les WMO (`MapObjRead.cpp`, sous wxl-modern-wmo) 266,4, les M2 (`M2Shared.cpp`) 92,9 et les ADT (`MapMem.cpp`) 17,7 Mio |
| **pile du pilote graphique** | **≈ 438** | **≈ 405** | détail ci-dessous |
| images des modules (124) | 286 | | **dont ≈ 181 Mio de pilotes** : `nvgpucomp32.dll` 88,8, `nvd3dum.dll` 44,7, `AMDXN32.DLL` 34,7, `nvapi_impl.dll` 5,1, `d3d9.dll` 1,5, `dxgi.dll` 1,0, autres ≈ 5 |
| tas des extensions (db2, adt, wmo, m2, host…) | ≈ 150 | | |

Détail de la pile du pilote (engagé + réservé) :
- `system (no call seen)` : 309,3 + 254,1 Mio, dont 17 blocs de 32 Mio `rw+wc`. C'est de la mémoire combinée en
  écriture que le noyau mappe pour le pilote ([[espace-adressage-proprietaires]]) ;
- tas : `nvd3dum.dll` 58,0 + 39,4, `d3d9.dll` 26,5 + 1,5, `AMDXN32.DLL` 20,0 + 0,7, `nvgpucomp32.dll` 14,4 + 10,2
  (+ 3,2), et ≈ 6 Mio de petits tas (`nvd3dum`, `d3d9`, `nvapi`) ;
- 97,7 Mio réservés en direct par `AMDXN32.DLL` ;
- les copies système du pool MANAGED : 84,9 Mio de tampons statiques (`address space device`).

**Total : environ 1 Gio d'espace d'adressage** (438 Mio engagés, 405 réservés, 181 d'images). **DEVINÉ** : que
les blocs `system` appartiennent tous au pilote. Leur signature le dit, mais leur contenu n'est pas établi.

Pourquoi les deux pilotes, AMD et NVIDIA, sont chargés dans le jeu (**SOURCÉ**) :
- sur cette machine, l'écran est branché sur le GPU intégré AMD du 9950X. `Win32_VideoController` donne
  « AMD Radeon(TM) Graphics » en 1920x1080 à 75 Hz, et la RTX 3060 sans résolution courante ;
- `Wow.exe` est envoyé sur la RTX 3060 par une préférence de Windows, dans
  `HKCU\Software\Microsoft\DirectX\UserGpuPreferences` :
  `C:\Games\World of Warcraft 3.3.5a\Wow.exe = SpecificAdapter=10DE&2504&…;GpuPreference=1073741824`.

Le jeu rend donc sur un GPU et s'affiche par l'autre. Le choix du GPU (§ 6.3) doit en tenir compte.

## 2. Où l'on s'intercale : la couche GX du client

Les adresses ont été vérifiées par `wow_x86` et lues dans le source du fork (`client\Engine\Source\Gx\`) pour
cette carte (**SOURCÉ**). Le slot 42 a été revérifié : `bytes` 0x00A2E7B8 donne 0x006A9B40, 0x006A9E00,
0x006A3620.

### 2.1 Le device et sa vtable
- **Création.** `g_theGxDevicePtr` (0x00C5DF88) n'est créé qu'une fois, par `GxDevCreate` 0x00681290, appelé par
  `ConsoleDeviceInitialize` 0x0076AB80.
  - `GxDevCreate` choisit `CGxDevice__NewD3d` 0x00689EF0 (un objet de 0x3EA4 octets), `NewOpenGl` 0x0068BF20 ou
    `NewD3d9Ex` 0x0068C220.
  - Il appelle ensuite `DeviceCreate` (slot 10, `[vtbl+0x28]`).
- **Vtables.** Celle de D3d est à 0x00A2E718, avec 84 slots (0x150 octets). Celle de D3d9Ex est à 0x00A2F500 et
  diffère sur 26 slots. Toutes les virtuelles sont `__thiscall`.
- **Seul point de contact avec D3D9.** Le client n'appelle D3D9 que depuis `CGxDeviceD3d` et `ILoadD3dLib`
  0x0068ED80 (`LoadLibraryA("d3d9.dll")`, `Direct3DCreate9(0x20)`). Aucun site de rendu du jeu n'appelle D3D
  directement.

| Groupe | Slots (index : nom, adresse D3d) |
|---|---|
| Dessin | 42 `Draw(CGxBatch*, int)` 0x006A3620 ; 43 à 50, mode immédiat (aucun appelant hors Gx) |
| Tampons | 52 `PoolSizeSet` 0x0069FF80, 53 `PoolDestroy` 0x0068E720, 54 `BufLock` 0x0068FCE0, 55 `BufUnlock` 0x0068FAE0, 56 `BufData` 0x0068FD00 |
| Textures | 0 `ITexMarkAsUpdated` 0x006A3070 (création et envoi paresseux), 57 `TexCreate` 0x00685C60 (n'alloue que le `CGxTex`), 58 `TexDestroy` 0x006A2BB0, 14 `DeviceSetBaseMipLevel` |
| Cibles | 23 `DeviceSetRenderTarget` 0x0068F770, 24 à 26 profondeur, 27 `DeviceCopyTex` 0x0068F950, 59 `TexCopy` 0x006A30D0, 60 `TexStretch` 0x006A31E0 |
| Shaders | 68 `ShaderCreate` 0x006AA130 (`.bls`), 69, 70 `ShaderConstantsSet` 0x006833E0 (constantes fantômes), 71, 72 `IShaderCreate` 0x006A5E10 |
| État | 1 `IRsSendToHw` 0x006A4C30, 40 `XformSetProjection` 0x006A9B40, 41 `XformSetView` 0x006A9E00, 51 `MasterEnableSet` |
| Trame | 38 `ScenePresent` 0x006A3450, 39 `SceneClear` 0x006A74B0. Il n'y a pas de « SceneBegin » : `ISceneBegin` 0x006A3350 est appelé à la fin de `ScenePresent` |
| Requêtes | 62 à 67, de `QueryCreate` à `QueryGetData` |
| Fenêtre et mode | 9 à 13 `DeviceCreate`, `DeviceDestroy`, `DeviceSetFormat` 0x006904D0 ; 15 à 17 gamma et fenêtre ; 22 `DeviceWM` 0x00690230 ; 35 et 36 taille |
| Capture d'écran | 18 à 21 (`DeviceReadPixels` 0x0068FED0 ; `DeviceReadDepths` 0x006A1950 n'a pas d'appelant) |
| Divers | curseur 2 à 4 et 73 à 75 ; stéréo 7, 33, 34, 76 à 80 ; 81 à 83 vides |

### 2.2 Pourquoi la vtable et pas les fonctions `Gx*`
Les `xrefs` x86 le montrent (**SOURCÉ**) :
- `GxRsSet(int)` est presque entièrement inlinée : 641 références à `IRsDirty` 0x00685970, contre 100 à `GxRsSet`
  0x00408BF0 ;
- `CGxDevice::BufStream` 0x00684850 a 111 appels directs, contre un seul pour `GxBufStream` ;
- `GxDraw` 0x00482A40 n'a que 3 appelants : les autres appellent `[vtbl+0xA8]` directement.

Détourner les `Gx*` raterait donc presque tout. Tout converge en revanche vers les slots de la vtable.

### 2.3 Un dessin = un instantané complet, lu à l'entrée de `Draw`
- **États.** Ils sont différés. `RsSet` écrit dans `m_appRenderStates` (+0x28F4 : **86 états** de 0x18 octets,
  `IRsInit` 0x00686120) et marque l'état sale. Rien ne part vers D3D avant `Draw`, qui appelle `IStateSync`
  0x006A5940 (constantes, états, lumières, matériau, transformations, plans de coupe, ciseaux, flux de sommets,
  index, viewport), puis `DrawIndexedPrimitive`.
- **Constantes de shader.** Ce sont des tableaux fantômes statiques de 256 vec4 : pixel à 0x00C5DFE0, vertex à
  0x00C5EFE8, avec la plage sale (`dirtyMin`, `dirtyMax`). `ISceneBegin` les remet à FLT_MAX à chaque trame.
- **Textures liées.** Les états 21 à 36 portent des `CGxTex*`. Le filtre, le wrap et l'anisotropie sont dans
  `CGxTex::m_flags` (+0x2C).
- **Tampons liés.**
  - `m_primVertexFormatBuf` (+0x2870) et `m_primIndexBuf` (+0x28BC) ;
  - `CGxBuf::m_index` (+0x18) est le décalage dans le pool ;
  - `CGxBatch` : primitive +0, début +4, nombre +8, index min +0xC, max +0xE.

La capture lit `m_appRenderStates`, jamais `m_hwRenderStates`, qui est en retard. Elle lit aussi la plage sale
des constantes, les matrices, les tampons et les textures liés. Elle n'écrit que **la différence avec le dessin
précédent**.

### 2.4 Tampons et textures
- **Tampons de flux.** `Stream_vtx` fait 2,75 Mio et `Stream_idx` 256 Kio (**SOURCÉ** : `bytes` 0x00AD8BAC).
  - `BufStream` rend le tampon unique du pool. `BufLock` (slot 54) avance en `NOOVERWRITE`, ou repart à 0 en
    `DISCARD`.
  - Cette sémantique d'anneau se transpose telle quelle : le `BufLock` du terminal rend un pointeur **dans la
    section partagée**. Le host lit ces octets sur place (`VK_EXT_external_memory_host`, § 6.1) ou les copie.
- **Tampons statiques** (M2, terrain, WMO : `CM2Shared::SetVertices` 0x008362B0, `CMapChunkBuf::CreateBuf`
  0x007CEFD0, `VBBList::AllocVBB` 0x007CBBC0…).
  - Ils sont créés par `PoolCreate` 0x006876D0 et `BufCreate` 0x00687660, puis remplis par `BufLock`/`BufUnlock`
    ou par `BufData`.
  - Le terminal les écrit dans un bail d'arène. Le host les copie dans son tampon GPU, puis le bail est rendu.
  - **Le x86 n'en garde aucune copie** : les 84,9 Mio du pool MANAGED partent.
- **Textures.**
  - `TexCreate` n'alloue que le `CGxTex` (0x60 octets).
  - La texture D3D naît à la première liaison : `ISetTexture` 0x006A4900 → `ITexMarkAsUpdated` → `ITexCreate`
    0x006A2C00 → `ITexUpload` 0x006A2D80.
  - `ITexUpload` rappelle `m_userFunc` (+0x34) avec Lock, puis Latch pour chaque mip et chaque face, puis
    Unlock.
  - Callbacks connus : `TextureCallback` 0x006C9F50 (fichiers BLP), `MinimapTextureCallback` 0x00581CD0,
    `World::ProjectTextureCallback` 0x0077F500 et le curseur.

### 2.5 La trame et la frontière entre monde et interface
- **Couches.** `OnPaint` 0x004A8720 (événement 0x17) parcourt les couches d'écran. L'interface est la couche
  `CSimpleTop` : `OnLayerRender` 0x00495410 parcourt 9 strates, puis `CFrameStrata::RenderBatch` 0x00494F30 →
  `CSimpleRender::DrawBatch` 0x00484B00.
- **Le monde est un callback de rendu, à l'intérieur d'un lot de l'interface.** La chaîne :
  - `CGWorldFrame::OnFrameRender` 0x004FB080 met en file `CGWorldFrame::RenderWorld` 0x004FAF90 ;
  - `RenderWorld` appelle `OnWorldRender` 0x004F8EA0 → `World::Render` 0x0077EFF0 → `CWorldScene::Render`
    0x0079A870.

  Il n'y a donc pas de frontière nette dans les appels GX. La frontière utilisable est **l'entrée et la sortie
  de `RenderWorld`**.
- **Fin de trame.** `GxScenePresent` 0x00682A00 vide la file différée (`GxuFlushDrawList(2)`), puis appelle le
  slot 38.

### 2.6 Ce qui se capture où, étape par étape

| Étape (lots du § 8) | Point de capture | Ce qui passe au host |
|---|---|---|
| affichage d'une image du host (lot 1) | slot 38, avant le `Present` du client | rien : on reçoit une image |
| observation (lot 2) | vtable copiée, dont les slots appellent l'original | des compteurs seulement |
| capture, rejeu et miroir (lots 3 à 5) | entrée de `Draw` (42) ; 52 à 58 ; 23 à 27, 59, 60 ; 38, 39 ; 68 à 72 | tout le flux ; le x86 dessine encore en D3D9 |
| bascule (lot 6) | **notre vtable** posée sur l'objet que construit `NewD3d` 0x00689EF0. Le constructeur stock initialise les membres de base, mais `DeviceCreate` ne crée plus de device D3D9 | tout le flux ; plus de D3D9 dans le x86 |
| textures lues par le host (lot 7) | slot 57 et `TextureAllocGxTex` 0x004B6760 : le chemin du BLP au lieu des texels | un nom de fichier ; le host lit le BLP |
| monde natif, sous-système X (lots 8 à 13) | les points d'entrée de X (§ 3.3) ; ses dessins disparaissent du flux | les mandataires de X (poignée, transformation, état) |
| fin (lot 14) | la marque `RenderWorld`, `DrawBatch` 0x00484B00 et les polices | le flux de l'interface seul |

## 3. La stratégie : quel découpage en étapes

### 3.1 Trois découpages comparés

- **D1, « le flux GX d'abord »** :
  - on capture toute la trame GX, que le host rejoue hors écran ;
  - puis vient la bascule : le client ne crée plus de device D3D9, et le x86 n'affiche plus que l'image ;
  - enfin le monde passe en natif, un sous-système à la fois, en retirant ses dessins du flux.
- **D2, « le monde natif d'abord, l'interface en D3D9 »** :
  - le client garde son device D3D9 pour l'interface et pour les sous-systèmes pas encore déplacés ;
  - le host rend un premier sous-système (le terrain, par exemple), et son image est composée dans le D3D9 du
    client.
- **D3, « le monde capturé, l'interface en D3D9 »** :
  - seuls les appels GX passés dans `RenderWorld` vont au host ;
  - le client dessine l'interface en D3D9 par-dessus l'image du host.

| Critère | D1 | D2 | D3 |
|---|---|---|---|
| Mémoire x86 rendue par la première étape qui touche le jeu | **≈ 0,7 Gio** à la bascule : le pilote du rendu, le runtime, les copies MANAGED, moins le device d'affichage (§ 4.3) | la part du premier sous-système (terrain : `MapMem`, 17,7 Mio) ; le pilote reste | ≈ 85 Mio (copies MANAGED du monde) ; le pilote reste |
| Mémoire x86 rendue à la fin | tout le rendu et le monde | idem, mais le pilote ne part qu'à la dernière étape | idem D2 |
| Délai jusqu'au premier résultat **en jeu** | long pour la bascule : il faut tout le flux (84 slots, 13 formats, pipeline fixe, shaders, cibles). Les lots 1 et 4 montrent un résultat en jeu bien avant | court pour un sous-système isolé, mais chaque sous-système natif est un moteur entier à écrire | moyen |
| Premier résultat **visible** | lot 1 (une image du host dans le jeu), lot 3 (une trame rejouée), lot 4 (miroir en jeu) | le terrain du host sous l'interface du client | le monde du host sous l'interface du client |
| Risque de parité | faible au départ : mêmes dessins, mêmes shaders `.bls` traduits (2 749 programmes, 0 refus, [[wxl-hostclient-rendu-inventaire]]), prouvés par rejeu et diff d'image | fort à chaque sous-système : on réécrit son rendu, et deux profondeurs se mélangent (host et client) à chaque étape | moyen ; la profondeur du monde doit revenir au client pour l'interface 3D (plaques de nom, modèles d'interface) |
| Composition entre deux API | **jamais** : une seule image, montrée telle quelle | à chaque étape, jusqu'à la fin, **par copie seulement** : le D3D9 non-Ex du client ne partage rien (§ 4.3) | idem D2 |
| Charge du transport | le flux complet (≈ 1,6 Mo par trame, § 3.2) | des mandataires (petits), plus une image par trame (8,3 Mo à 1080p) | le flux du monde, plus une image par trame |
| CPU du thread principal | − D3D9 et le pilote, + l'écriture du flux (§ 3.2), + 0,2 ms d'affichage ; puis − chaque sous-système | − le sous-système déplacé, + 1,4 ms de copie à 1080p (§ 4.3) | − D3D9 du monde, + 1,4 ms de copie |
| Extensions qui appellent D3D9 (§ 3.4) | à reprendre **avant** la bascule | peuvent rester en D3D9 longtemps | à reprendre pour le monde |

**Recommandation : D1.**
- C'est le seul découpage où la plus grosse part de la mémoire (le pilote du rendu) part tôt.
- L'affichage y est le moins cher : 0,2 ms par trame pour le x86, contre 1,4 ms de copie pour D2 et D3, qui
  restent attachés au D3D9 non-Ex du client.
- Chaque étape suivante se prouve par le même outil : capture, rejeu et diff d'image.

Son défaut est le délai avant la bascule. Les lots 1 et 4 (§ 8) donnent un résultat visible en jeu bien avant,
sans jamais servir de repli.

### 3.2 Ce que le flux coûte au thread principal du x86

Essai `spikes/vulkan/calls/D3d9Calls86.cpp`. On rejoue la trame de Terremine (5 449 dessins, 13 216
`SetTexture`, etc., avec 3 appels de constantes par dessin, **DEVINÉ**) de deux façons :
- envoyée à D3D9 par un device fait comme celui de `CGxDeviceD3d` (`HARDWARE_VERTEXPROCESSING`, `PUREDEVICE`,
  `FPU_PRESERVE`) ;
- écrite en paquets dans un anneau de 4 Mio d'une section partagée.

**SOURCÉ** : `results/2026-11-14/calls.txt`, 200 trames, GPU intégré AMD (le seul que D3D9 voit pour un exe sans
préférence de Windows).

| Chemin | Thread principal, par trame (p50 ; p99) | Volume |
|---|---|---|
| appels D3D9 jusqu'à `EndScene` | **6,4 ms ; 11,9 ms** | |
| les mêmes dessins écrits en paquets | **0,2 ms ; 0,2 ms** | 1 613 432 octets par trame, soit 296 par dessin |

Réserves :
- c'est le pilote D3D9 d'AMD, pas celui de NVIDIA que le jeu utilise. Le profileur du jeu mesure 1,06 ms pour
  les seuls `DrawIndexedPrimitive` du monde, mais il ne compte ni les `Set*`, ni `IStateSync`. **DEVINÉ** : sur
  NVIDIA, le gain est de plusieurs millisecondes, et non de 6 ;
- les paquets ne comptent pas la lecture de l'état du device à l'entrée de `Draw` (§ 2.3). **DEVINÉ** : 1 à
  3 µs par dessin si l'on ne lit que les états sales, soit environ 1 ms pour 5 449 dessins ;
- le volume réel se mesurera au lot 2 (ligne `gx stream`).

À 1,6 Mo par trame et 60 i/s, le flux fait 97 Mo/s. L'anneau du transport tient 29,5 millions de messages de
64 octets par seconde, soit 1,9 Go/s (`ARCHITECTURE.md` § 5.4).

### 3.3 L'ordre dans lequel le monde passe en natif, après la bascule

Chaque sous-système natif lit ses fichiers lui-même (le host sert déjà toutes les lectures), garde ses données
dans le x64 et ne laisse au x86 que des mandataires. Ce qui lie ces sous-systèmes au jeu (**SOURCÉ** par la
lecture des appelants, **DEVINÉ** pour l'ampleur) :
- la collision, la ligne de vue et la hauteur du sol lisent la géométrie du terrain et des WMO (`MapObjRead`
  contient l'arbre BSP de collision). Déplacer ces données impose les services synchrones de collision
  (`ARCHITECTURE.md` § 5.5 : aller-retour mesuré à 0,1 µs en attente active, 7 µs par Event) ;
- les M2 des unités portent des attaches que le jeu lit (effets de sorts, plaques de nom, sélection) ;
- les ombres ont besoin de tous les lanceurs d'ombre : elles ne passent qu'après le terrain, les WMO et les M2.

| Ordre proposé | Gain x86 en mémoire (**SOURCÉ**, § 1.2) | Gain CPU (**SOURCÉ**, § 1.1) | Dépendances |
|---|---|---|---|
| 1. terrain et horizon (ADT, WDL, `_lod.adt`) | 17,7 Mio, plus les pools de chunks | dessin du terrain, 0,47 ms | service de hauteur du sol |
| 2. eau, brume, ciel, météo | petits | liquides, ≈ 0,3 ms | lumières du jour (DayNight) : données en mandataires |
| 3. WMO (groupes, portails, LOD) | **266,4 Mio**, plus VBBList 79 Mio | dessin WMO, 2,08 ms | services de collision et de ligne de vue |
| 4. M2 de décor (doodads, petits décors) | une part des 92,9 Mio | une part des 2,15 + 1,23 ms | |
| 5. M2 animés (unités, objets), animation, particules, rubans | le reste des M2 | animation 1,63 + particules 0,45 ms | attaches renvoyées au x86 dans la même trame (`ARCHITECTURE.md` § 4.4) |
| 6. ombres, post-traitement (glow, FFX), effets de sorts | | ombres, ≈ 1,3 ms | tous les lanceurs dans le host |

Ordres écartés :
- **les M2 d'abord** (le plus gros gain CPU) : c'est le sous-système le plus lié au jeu (unités, attaches,
  sélection). Le premier pas natif doit être le plus simple, pour poser le chemin des données (**DEVINÉ**) ;
- **les WMO d'abord** (le plus gros gain mémoire) : ils imposent le service de collision dès le premier pas. Ils
  viennent en troisième, une fois faits le chemin des données et le service de hauteur du sol (terrain).

### 3.4 Les extensions x86 qui dessinent directement en D3D9
Une capture au niveau GX ne voit pas les appels D3D9 que font les extensions (**SOURCÉ**, inventaire de cette
carte) :
- `wxl-modern-scene` : profondeur INTZ, normales, Hi-Z et requêtes d'occlusion (`GetRenderTargetData`, avec
  plusieurs trames de retard tolérées) ;
- `wxl-modern-adt` : brume retail, brume volumétrique (textures de volume), étalonnage des couleurs, eau (ATI2,
  en pool MANAGED) et 2 requêtes d'occlusion ;
- `wxl-engine-fixes` : `GpuTextures` (textures en DEFAULT, plus `UpdateSurface`) et les détours du profileur sur
  la vtable D3D9 ;
- `wxl-interface-extended` : deux shaders (`MaskDraw.cpp`) ;
- `wxl-modern-wmo` : deux appels par numéro de slot (`SetRenderState` 57, `GetSamplerState` 68) ;
- `wxl-core` : les détours de Reset, Present et EndScene, d'où partent `OnFrame`, `OnDeviceLost` et
  `OnDeviceReset`.

`wxl-modern-m2`, lui, passe entièrement par le GX du client.

Deux façons de reprendre ces appels avant la bascule (décision 3, § 9) :
- **(a) un enregistreur fourni par wxl-core.** Les extensions reçoivent leur device par `gx::RawDevice()`. Le core
  leur donnerait un objet qui offre les méthodes D3D9 qu'elles utilisent (environ 50) et les écrit dans le même
  flux, au bon endroit. C'est temporaire : chaque effet a une ligne « Disparaît quand » (son sous-système passe
  en natif) ;
- **(b) porter chaque effet dans le host avant la bascule** (brume, eau, étalonnage, profondeur de scène), en
  recompilant ses `.hlsl` en SPIR-V ou en traduisant son bytecode fxc (le traducteur accepte `vs_3_0` et
  `ps_3_0`).

Les événements de trame du core (`OnFrame`, `OnDeviceLost`, `OnDeviceReset`) doivent naître des slots 38 et 13
du GX, et non plus de la vtable D3D9. Il faut pour cela un hook générique dans wxl-core (dépôt public, sans le
mot interdit).

## 4. La présentation : le host dessine, `Wow.exe` affiche

### 4.1 Qui possède quoi
- **Le host** n'a ni fenêtre, ni console, ni swapchain. Il rend chaque trame dans une **image partagée hors
  écran**, dans un anneau de 2 ou 3 images (**DEVINÉ** : 2 dans les essais, 3 si l'on vise « N−1 sans
  attente »).
- **`Wow.exe`** garde sa fenêtre (`WindowProcD3d`, entrées, focus) et un device qui ne fait que montrer l'image
  du host, à la fin de sa trame (slot 38). Ce device dépend de l'étape :
  - avant la bascule, c'est le D3D9 non-Ex du client lui-même ;
  - après la bascule, c'est un petit device d'affichage choisi par nous (§ 4.4).

### 4.2 Les essais
Trois programmes de `spikes/vulkan/compose` :
- `Compose64.exe` (x64, Vulkan) rend des images dont la couleur encode le numéro de trame ;
- `Compose86.exe` (x86) tient lieu de `Wow.exe` : un D3D9 non-Ex fait comme `CGxDeviceD3d`, ou un D3D9Ex
  (`--ex`). Il reçoit l'image, la dessine en plein écran (là où viendrait l'interface) et présente ;
- `ComposeKm86.exe` (x86) fait de même avec un petit D3D11 et une swap chain « flip ».

Chaque essai dure 600 trames. Tous les 16 trames, le x86 relit le centre de son back buffer et vérifie que le
numéro est celui de l'image reçue. À la trame 300, il fait un Reset (ou un `ResizeBuffers`) vers 1600x900.

`Footprint86.exe` mesure ce qu'un device d'affichage seul coûte à un processus 32 bits.

Machine : bureau de l'utilisateur, Windows 11 26300, 2026-11-14, avec le jeu fermé (les scripts attendent la fin
de `Wow` et `WowError`). L'écran est sur le GPU intégré AMD. D3D9, sans préférence de Windows, n'y voit que ce
GPU, et c'est donc lui qui affiche dans tous les essais.

### 4.3 Les chiffres (**SOURCÉ** : `spikes/vulkan/results/2026-11-14/`)

**Le D3D9 non-Ex ne partage pas.** `IDirect3DDevice9::CreateTexture(…, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
D3DPOOL_DEFAULT, &tex, &handle)` sur un device créé par `Direct3DCreate9` répond `0x8876086C`
(`D3DERR_INVALIDCALL`) dans les deux cas :
- quand il crée la texture partagée (`handle = NULL`), en 1080p comme en 1440p
  (`compose-share9-*.d3d9.txt`) ;
- quand il ouvre le handle KMT d'une texture D3D11 du host (`compose-share11-*.d3d9.txt`).

Le même appel réussit sur un device D3D9Ex (`ex-share*.d3d9.txt`). La documentation de Microsoft est
ambiguë : « Reserved… can be used in Direct3D 9 for Windows Vista to share resources ». La mesure tranche : le
partage, c'est D3D9Ex. **DEVINÉ** : le refus vient du runtime `d3d9.dll`, et non du pilote AMD. Il vaudrait donc
aussi pour NVIDIA (pas d'essai possible sans changer une préférence de Windows).

**Vulkan importe les textures D3D11** : `D3D11_TEXTURE_KMT` et `D3D11_TEXTURE` (NT) sont importables, et en
allocation dédiée seulement (`dedicated-only 1`), sur la RTX 3060 comme sur le GPU intégré AMD.

Par trame, en 1080p (1440p entre parenthèses), en p50 :

| Voie | Device du x86 | Juste ? | CPU du x86 par trame | Attente du x86 sur le GPU | Âge de l'image : publication du host → `Present` rendu | Reset ou redimensionnement |
|---|---|---|---|---|---|---|
| partage, D3D9 non-Ex | `Direct3DCreate9` | **refusé** (`D3DERR_INVALIDCALL`) | — | — | — | — |
| copie : le GPU du host écrit **dans la section** (`VK_EXT_external_memory_host`), le x86 la recopie dans une texture dynamique | D3D9 non-Ex | oui, 37 sur 37 | envoi 0,80 + dessin et `Present` 0,63 = **1,43 ms** (1,25 + 0,66 = 1,91) | aucune | 1,55 ms (2,06) | Reset 11,3 ms (29,6) |
| copie, puis `memcpy` du host dans la section | D3D9 non-Ex | oui | 0,73 + 0,56 = 1,29 ms (1,18 + 0,60) | aucune | 1,42 ms (1,89) | 9,7 ms (12,3) |
| copie, host sur la RTX 3060 et D3D9 sur l'AMD | D3D9 non-Ex | oui | 0,76 + 0,67 = 1,43 ms (1,54 + 0,70) | aucune | 1,85 ms (3,00) | 11,0 ms (17,6) |
| copie | D3D9Ex | oui | 0,69 + 0,52 = 1,21 ms (1,32 + 0,60) | aucune | 1,25 ms (2,02) | 4,5 ms (11,1) |
| partage KMT : texture D3D11 du host, ouverte par D3D9Ex | D3D9Ex | oui, 37 sur 37 | dessin et `Present` **0,34 ms** (0,38) | 0,37 ms (0,85) par requête d'événement, avant de rendre l'image | 0,56 ms (0,85) | Reset et réouverture : 3,0 ms (3,6) |
| partage KMT créé par D3D9Ex, importé par Vulkan | D3D9Ex | oui, 18 sur 18 | 0,39 ms (0,49) | 0,39 ms (1,29) | 0,64 ms (1,15) | 1,9 ms (2,9), avec de nouveaux handles à réimporter |
| partage KMT, host sur la RTX 3060 et D3D9Ex sur l'AMD | D3D9Ex | **refusé** (`E_INVALIDARG`, 0x80070057) | — | — | — | — |
| **partage NT avec mutex à clé** : le x86 crée deux textures D3D11 (`SHARED_NTHANDLE`, `SHARED_KEYEDMUTEX`) et duplique les handles dans le host ; le host les importe et soumet avec `VK_KHR_win32_keyed_mutex` | **D3D11, swap chain « flip »** | oui, 37 sur 37 | copie et `Present` **0,20 ms** (0,21) | `AcquireSync` 0,03 ms (0,03) : l'ordre est tenu sur le GPU | **0,26 ms** (0,26), mesuré dès la soumission du host | `ResizeBuffers` 2,0 ms (1,3), textures partagées intactes |

Autres constats :
- **le partage demande un seul GPU.** Avec le host sur la RTX 3060 et le device du x86 sur le GPU intégré AMD,
  l'ouverture échoue (ligne « refusé » ci-dessus) ; seule la copie passe d'un GPU à l'autre ;
- **la copie coûte au thread principal du x86** 1,2 à 1,9 ms par trame, soit 7 à 11 % d'une trame à 60 i/s.
  Elle consomme aussi **2 images de 8,3 Mio** (15,8 Mio en 1440p) dans la section, donc dans l'espace d'adressage
  du x86 ;
- **la copie pèse sur le GPU qui écrit en mémoire système** : 5,0 ms par trame sur le GPU intégré AMD, contre
  0,67 ms sur la RTX 3060 (`compose-copy-*.host.txt`, rendu, soumission et attente) ;
- **D3D9Ex** : l'attente de 0,37 ms par requête d'événement est une attente active de l'essai. En pratique, on
  relit la requête à la trame suivante au lieu d'attendre (**DEVINÉ** : le coût tombe alors à celui du dessin) ;
- **D3D11 et le mutex à clé** : le host publie dès sa soumission, sans attendre son GPU, et le x86 ne bloque que
  dans `AcquireSync` (30 µs). C'est la seule voie où aucun des deux côtés n'attend le GPU de l'autre sur le CPU.

**Ce que coûte un device d'affichage seul** à un processus 32 bits (`footprint-*.txt`, GPU intégré AMD, back
buffer et une texture de 1920x1080, 60 `Present`). Espace libre avant : 1 967,8 Mio.

| Device | Privé engagé + réservé | Images de modules en plus | Espace libre consommé | Modules du pilote chargés |
|---|---|---|---|---|
| aucun | 0,8 + 18,1 Mio | — | 0 | — |
| D3D9 non-Ex | +53,7 + 217,3 Mio | +56,3 Mio | **328,9 Mio** | `AMDXN32.DLL` 34,7 |
| D3D9Ex | +45,1 + 224,9 Mio | +58,0 Mio | **329,6 Mio** | `AMDXN32.DLL` 34,7 |
| D3D11 et swap chain « flip » | +18,5 + 219,8 Mio | +66,9 Mio | **307,0 Mio** | `amdxx32.dll` 42,4, `amdenc32.dll` 1,2 |

Un device d'affichage coûte donc environ 0,3 Gio, surtout en réserve du pilote. Dans le jeu, la pile du pilote
fait environ 1 Gio (§ 1.2). La bascule rend donc environ 0,7 Gio. **DEVINÉ** pour NVIDIA, que l'essai n'a pas pu
mesurer : le jeu chargeait 181 Mio d'images de pilotes NVIDIA et AMD. La ligne `address space` du lot 6 donnera
le vrai chiffre.

### 4.4 Le device d'affichage du x86 après la bascule
**Recommandation : D3D11, swap chain « flip », images du host partagées par handle NT avec un mutex à clé**
(décision 4, § 9). Les raisons :
- c'est la voie la moins chère pour le thread principal (0,20 ms par trame) et la plus courte (image âgée de
  0,26 ms) ;
- c'est la seule où l'ordre entre les deux GPU tient sans attente CPU ;
- elle supporte un redimensionnement sans rien rouvrir ;
- `D3D11CreateDevice` **choisit son adaptateur** (par LUID). Le x86 peut donc se mettre sur le GPU où rend le
  host, qui est la condition du partage, sans dépendre de la liste des adaptateurs de D3D9 ;
- elle pèse le moins sur l'espace d'adressage (307 Mio contre 329).

Variante compatible, détectée à l'exécution : sans `VK_KHR_win32_keyed_mutex`, le host importe les mêmes
textures sans mutex. Il attend alors sa barrière de fin, puis publie, et le x86 relit une requête d'événement
avant de rendre l'image (comme la voie D3D9Ex, 0,4 à 0,6 ms). Les deux GPU de l'utilisateur ont l'extension
(`vulkaninfo`, § 6.2). Si l'écran est sur un autre GPU que celui du rendu (le bureau de l'utilisateur), le
partage se fait sur le GPU du rendu. DXGI porte ensuite l'image vers l'écran, comme il le fait aujourd'hui pour
`Wow.exe` (**DEVINÉ** : pas encore mesuré dans ce cas, à mesurer au lot 6).

Pourquoi pas D3D9Ex pour ce device :
- il marche, mais il coûte plus (0,34 ms, plus la relecture de la requête) ;
- il ne choisit son adaptateur que parmi ceux de D3D9 (sur le bureau, seulement le GPU qui porte l'écran, sauf
  préférence de Windows) ;
- sa synchronisation est forcément sur le CPU (pas de mutex à clé en D3D9).

### 4.5 Ce que coûterait le passage du device du client en D3D9Ex
*(Retiré le 2026-11-20 : la voie « copie dans la section » des lots 1 et 4 n'existe plus, le switch partage par D3D11.)*
D1 n'en a pas besoin : le device D3D9 du client disparaît à la bascule. Le passage ne servirait qu'à partager
l'image **avant** la bascule (lots 1 et 4), au lieu de la copier, ou à un découpage D2 ou D3. Ce qu'il
coûterait (**SOURCÉ**, sauf mention) :
- **le client a déjà une classe D3d9Ex** (`NewD3d9Ex` 0x0068C220, vtable 0x00A2F500), choisie par l'API GX.
  Mais `CGxDeviceD3d::ICreateD3dVB` 0x0069FB00 passe **le pool 1 (MANAGED)** pour tout tampon statique, et le
  slot 52 (`PoolSizeSet`) est commun aux deux vtables : sous D3D9Ex, ces créations échoueraient, puisque D3D9Ex
  refuse MANAGED. **DEVINÉ** : le même cas existe dans `ICreateD3dIB` et dans les textures qui ne passent pas par
  `GpuTextures`. Il faudrait les corriger dans `wxl-engine-fixes`, par un réglage ;
- **les extensions** : l'eau de `wxl-modern-adt` crée une texture ATI2 en pool MANAGED, à passer en DEFAULT,
  avec sa recréation au reset. `GpuTextures` est déjà en DEFAULT ;
- **wxl-core** : `CGxDeviceD3d9Ex_ScenePresent` 0x006A7610 appelle `Present` par `[vtbl+0x44]` (slot 17), et non
  `PresentEx`. Les détours de Reset et Present du core restent donc valables. `Rearm` n'accepte qu'une fonction
  de `d3d9.dll`, ce qui reste vrai pour un device Ex ;
- **reset et perte du device** : D3D9Ex ne perd pas son device sur Alt+Tab (`D3DERR_DEVICELOST` disparaît ; seul
  `D3DERR_DEVICEREMOVED` reste possible). Le Reset reste nécessaire pour redimensionner. Les ressources DEFAULT
  doivent toujours être libérées avant (fiches [[cgxtex-apres-reset]], [[reset-cgxtex-recreation]]). Mesuré :
  Reset de 4,5 ms en D3D9Ex contre 11,3 ms en D3D9 non-Ex dans l'essai de copie ;
- **le gain** : 1,2 ms de copie remplacés par environ 0,4 ms de partage, mais seulement si le host rend sur le
  même GPU que le client.

**Alternative retenue** pour les étapes d'avant la bascule : la **copie dans la section**, que le D3D9 non-Ex
accepte et qui passe d'un GPU à l'autre (1,4 ms par trame à 1080p). Elle ne sert qu'aux lots 1 et 4, qui sont
des instruments : le jeu normal n'en paie rien.

### 4.6 Plein écran, Alt+Tab, reset
- **Pas de plein écran exclusif.** Le client de test tourne en fenêtré agrandi (`gxMaximize 1`, `Config.wtf`).
  Le device d'affichage du x86 garde une swap chain « flip » en fenêtré sans bordure (décision 5).
- **Après la bascule, il n'y a plus de reset D3D9.** `DeviceSetFormat` (slot 13) et `DeviceWM` (22 : `WM_SIZE`,
  `WM_DISPLAYCHANGE`) deviennent un `ResizeBuffers` local (1,3 à 2,0 ms, textures intactes) et un message au
  host, qui refait ses images partagées à la nouvelle taille.
- Les extensions reçoivent toujours `OnDeviceLost` et `OnDeviceReset` (§ 3.4) pour leurs propres ressources.
- **Alt+Tab, réduction** : le x86 ne présente plus. Le host s'endort (attente « nulle », `ARCHITECTURE.md`
  § 4.5).

### 4.7 Piste écartée par l'utilisateur : le host présente lui-même
Elle a été essayée avant la consigne « notre host n'affichera rien » (`spikes/vulkan/present`,
`results/2026-11-14/present-*.txt`), et elle est gardée pour mémoire.

Ce qui marche (**SOURCÉ**) :
- une swapchain Vulkan du host x64 sur la HWND d'un processus x86 se crée et présente, sur la RTX 3060 comme sur
  le GPU intégré AMD. La RTX 3060 y arrive alors que l'écran est sur l'AMD ;
- elle tient le redimensionnement (`OUT_OF_DATE`, puis une recréation en 8 à 24 ms), la réduction (étendue
  nulle), le plein écran sans bordure, la perte du focus et la fermeture de la fenêtre ;
- elle passe au-dessus d'un D3D9 qui présente lui aussi dans la même fenêtre ;
- sur la RTX 3060, l'image est présentée 1,5 à 2,0 ms après la soumission (p50, `present_wait`).

Le doute que soulevait Chromium (`vulkan_surface_win32.cc`, un échec sur NVIDIA dans son bac à sable) ne se
présente pas hors bac à sable. La fenêtre enfant du host a été irrégulière sur le GPU intégré AMD après un
redimensionnement.

## 5. La composition avec l'interface

### 5.1 Dans D1 : un seul flux, une seule image
L'interface reste dessinée **par la logique du x86** (FrameXML, `CSimpleRender::DrawBatch`, polices), mais ses
dessins passent par le même flux GX que le monde. Le host les rejoue dans le même tampon de commandes, dans
l'ordre du flux. L'ordre et la profondeur sont donc ceux du client. L'image finale (monde et interface) est la
seule que le x86 affiche : il n'y a aucune composition entre deux API.

Quand le monde devient natif, le flux porte une **marque « monde ici »** à l'entrée et à la sortie de
`RenderWorld` 0x004FAF90. Le host rend son monde natif dans sa cible et le place à cette marque. Les dessins
d'interface du même lot venus avant la marque restent dessous (**DEVINÉ** qu'il y en ait ; à mesurer au lot 2).

### 5.2 L'ordre et la synchronisation d'une trame
1. `FrameBegin(N)` et les mandataires partent au début de la trame x86. Le host lance le monde N tout de suite,
   en parallèle du Lua et de l'interface du x86.
2. Les dessins d'interface arrivent au fil de l'eau, et le host les enregistre au fur et à mesure.
3. `ScenePresent(N)` (slot 38) ferme la trame : le host soumet le reste, et sa soumission libère la clé 1 du
   mutex de l'image N.
4. Le x86 montre une image. Deux choix (décision 8) :
   - **même trame** : le x86 attend l'image N dans `AcquireSync`. Le délai est la fin du rendu du host après le
     dernier dessin d'interface (au moins 0,26 ms mesuré ; plus pour une vraie trame) ;
   - **N−1** : le x86 montre l'image N−1, toujours prête, sans attendre. L'image a une trame de retard.
5. Le x86 n'attend jamais plus que `MaxFramesInFlight` images (**DEVINÉ** : 2), comme le pilote D3D9
   aujourd'hui.

### 5.3 Avant la bascule (lots 1 et 4)
Le D3D9 non-Ex du client dessine l'image du host, copiée dans la section, juste avant son `Present` (slot 38),
par-dessus ou à côté de sa propre image. C'est la voie « copie » du § 4.3 (1,4 ms par trame à 1080p). Elle est
allumée par un réglage éteint par défaut.

## 6. Le matériel générique

### 6.1 Plancher et variantes
**Plancher proposé : Vulkan 1.3**, celui du cœur `Render\` de Vulkan RHI core (`Rhi\Adapter.hpp:20`,
`Internal\Features.hpp:92-108`). Il exige `dynamicRendering`, `synchronization2`, `timelineSemaphore`,
`bufferDeviceAddress`, l'indexation de descripteurs (bindless), `maintenance4`, `textureCompressionBC`,
`fullDrawIndexUint32`, `shaderDemoteToHelperInvocation` et `shaderInt64`.

Le host ne présentant rien, il n'a pas besoin de `VK_KHR_swapchain`. Il exige en revanche
`VK_KHR_external_memory_win32`, pour importer l'image partagée. **Pas de Vulkan 1.4** : le pilote AMD de Vega est
en maintenance.

Variantes détectées à l'exécution (une ligne de log dit laquelle est prise, et pourquoi) :

| Fonction | Avec | Sans | Gain attendu |
|---|---|---|---|
| `VK_KHR_win32_keyed_mutex` | ordre entre GPU tenu sur le GPU (§ 4.4) | barrière de fin puis publication ; requête d'événement côté x86 | 0,2 à 0,4 ms par trame |
| `VK_EXT_external_memory_host` | le GPU lit les sommets de flux du x86 et les baux de l'arène **dans la section** | copie dans un tampon du host | une copie de moins pour chaque tampon de flux |
| `VK_EXT_graphics_pipeline_library` | pipelines liés vite (moins de saccades à la première rencontre d'un état) | pipelines complets en tâche de fond, et dessin différé d'une trame (**DEVINÉ**) | saccades |
| `VK_EXT_extended_dynamic_state3` | moins de pipelines | plus de pipelines | mémoire et saccades |
| `VK_EXT_memory_budget` | budget de VRAM suivi | budget fixe (**DEVINÉ**) | |
| `VK_KHR_push_descriptor` | | descripteurs en tampon | |

### 6.2 Les machines

| Machine | Ce qui est connu | Source |
|---|---|---|
| bureau, RTX 3060 (pilote 621.24) | Vulkan 1.4.357 ; tout le plancher ; `external_memory_win32`, `win32_keyed_mutex`, `external_memory_host`, GPL, EDS3, `maintenance5` et `6` ; import D3D11 KMT et NT vérifié | `vulkaninfo` et essais de cette carte (2026-11-14) |
| bureau, GPU intégré AMD du 9950X (il porte l'écran) | Vulkan 1.4.315 ; plancher ; `external_memory_win32`, `win32_keyed_mutex`, `external_memory_host`, GPL, EDS3, `maintenance5` et `6` ; **pas** de `present_id`, `present_wait` ni `swapchain_maintenance1` ; partage NT avec mutex à clé vérifié | idem |
| portable 5900HX, Vega 8 | **inconnu**. Une Vega 3 publiée (Adrenalin 23.12.1) a Vulkan 1.3.262, sans GPL ni `maintenance5` ; `shaderInt64` n'a jamais été vérifié | [[wxl-hostclient-rendu-inventaire]] ; relevé au premier lancement par la ligne de log du plancher (lot 0) |
| machine inconnue | rien | la ligne de log du plancher ; sous le plancher, arrêt du jeu avec un message (§ 6.4) |

### 6.3 Le choix du GPU
Le host est un autre exe que `Wow.exe`. La préférence de Windows que l'utilisateur a posée pour `Wow.exe` ne
s'applique donc pas à lui : elle est enregistrée par chemin d'exe (**SOURCÉ**, § 1.2). Et le partage exige que
le GPU du host et celui du device d'affichage du x86 soient le même (§ 4.3).

Règle proposée (décision 6, § 9). Le host choisit le GPU, puis le x86 crée son device d'affichage par le même
LUID :
1. le réglage `Render.Adapter`, s'il est posé ;
2. sinon, la préférence de Windows enregistrée pour `Wow.exe`, lue sans rien écrire dans `UserGpuPreferences`
   (`SpecificAdapter` ou `GpuPreference`). Le jeu reste ainsi sur le GPU que l'utilisateur a choisi ;
3. sinon, le GPU discret qui a le plus de VRAM ; sinon, le GPU intégré.

### 6.4 Sous le plancher
Il n'y a aucun repli. Sans GPU qui atteint le plancher, le jeu s'arrête avec un message qui nomme ce qui
manque, par le chemin d'arrêt fatal du client (`ARCHITECTURE.md` § 9.1, point 2). Après la bascule, le rendu D3D9
n'existe plus dans le x86 : c'est un vrai changement pour une machine trop ancienne (décision 7, § 9).

## 7. Les bibliothèques

Format du § 7 de l'ARCHITECTURE. Versions relevées le 2026-11-14 (API `releases` de GitHub et dépôts locaux).

| Besoin | Choix | Licence | Pourquoi | Écartée | Côté |
|---|---|---|---|---|---|
| chargeur Vulkan | **volk**, la même version que Vulkan RHI core (`vulkan-sdk-1.4.357.0`, commit 776893306) | MIT | charge directement les fonctions de device (pas de passage par le chargeur à chaque appel) ; déjà éprouvé dans `Render\`. Piège connu : un appel global à une fonction de device plante ([[wxl-hostclient-rendu-inventaire]]) | lier `vulkan-1.lib` (un saut par appel) | moteur |
| en-têtes | Vulkan-Headers 1.4.357.0 | Apache-2.0 ou MIT | même version que volk | | moteur |
| allocateur GPU | **VMA v3.4.0** (commit 3aa92122, celle de `Render\`) | MIT | sous-allocation, budget (`memory_budget`), défragmentation | v3.5.0, sortie le 2026-10-26 : trop récente (**DEVINÉ**, même règle que pour Tracy) | moteur |
| shaders du host | **DXC** du Vulkan SDK (≥ 1.8.0, vérifié par CMake ; SDK installé : 1.4.363.0) | NCSA | HLSL, comme les extensions x86 ([[modern-native-principle]]) ; SPIR-V 1.6 compilé au build | glslang et shaderc (un second langage de shaders dans le projet) ; Slang (absent de nos outils) | build |
| shaders du client | **le traducteur DX9 → SPIR-V de Vulkan RHI core** (`Render\Legacy\`, 4 578 lignes, avec un écrivain SPIR-V à nous) et le pipeline fixe `Dx9Fixed` | privé, à nous | 1 864 `vs_3_0` et 885 `ps_3_0` traduits sans refus ; 18 cas du pipeline fixe justes sur la RTX 3060 et le GPU intégré AMD ; cache : 816 ms à froid, 48 ms ensuite ([[wxl-hostclient-rendu-inventaire]]) | DXVK (§ 7.1) | moteur |
| validation | SPIRV-Tools du SDK, couche de validation 64 bits | Apache-2.0 | tests seulement | | tests |
| cœur Vulkan | **`Render\Rhi` et `Render\Core` de Vulkan RHI core** (2 873 lignes : instance, plancher, timeline, trames en vol, bindless, cache de pipelines), sans sa swapchain | privé, à nous | 0 message de validation sur la RTX 3060 et le GPU intégré AMD | réécrire | moteur |
| device d'affichage du x86 | **D3D11 et DXGI du SDK Windows** | système | § 4.4 | D3D9Ex (§ 4.4), copie (§ 4.5) | terminal |
| fenêtre | **aucune bibliothèque** : la fenêtre est celle de `Wow.exe` | | | SDL3 3.4.20 (zlib) : seulement pour un outil qui aurait sa propre fenêtre (rejeu) | outils |
| profilage GPU | Tracy v0.14.1 (déjà retenu), zones GPU Vulkan | BSD-3 | | | moteur |

Ce qui se reprend des corpus existants, et ce qui ne se reprend pas (**SOURCÉ**, inventaire de cette carte) :
- **Vulkan RHI core** (`Render\`, 11 071 lignes) : le cœur, le traducteur, le pipeline fixe et le cache. Ce
  code est de nous. Les parties tirées de wowdecomp (`Engine\Source\Gx\CGxDeviceVk`) ne sont pas reprises.
- **OpenToundra** (`Source/Render`, 14 717 lignes, de la même lignée que `Render\`), pour le monde natif
  (§ 3.3) : les passes (scène, interface, glow), les tables de textures et de maillages à libération différée, et
  le fil de rendu à boîte aux lettres. Licence MIT ; l'utilisateur en autorise l'usage.
- **Ancien backend legacy** (`client.git`, branche `task/lab-x64-runtime`, `core/src/gx/vk`, 17 698 lignes) :
  - on reprend la table des 13 formats `EGxTexFormat` → Vulkan (`draw\Formats.cpp`), la sémantique des pools
    (statique, dynamique, flux renommé au DISCARD) et `LockTexture` ;
  - on ne reprend **pas** son couplage au `CGxDevice` par `reinterpret_cast`, ses attentes de 2 s, ses dessins
    omis en silence, ni sa lecture de profondeur qui rend des zéros (`RENDU.md` § 1.6).

### 7.1 DXVK, regardé et écarté
**SOURCÉ** (dépôt `doitsujin/dxvk`) :
- licence zlib ; dernière version v3.1.1, du 2026-09-15 ;
- **Vulkan 1.4 est exigé depuis la 3.0**, et `VK_KHR_maintenance5` depuis la 2.7 (la dernière série sans est la
  2.6) ;
- `config.cpp` n'a qu'une entrée pour `Wow.exe` : `dxvk.hideIntegratedGraphics`.

Il traduit l'API D3D9, alors que nous nous plaçons au-dessus (consigne 2), et il présente lui-même (consigne 4).
En version récente, il ne tiendrait pas non plus la Vega 8. Il reste une référence (son interop
`ID3D9VkInteropDevice`, sa gestion de `MANAGED` et d'INTZ).

### 7.2 Les programmes : traduits une fois, puis natifs (carte #748)
**Construit** (`engine/systems/render/include/wxl/host/render/legacy/Dx9ShaderLibrary.hpp`, `Dx9ShaderPack.hpp`, `Dx9Bls.hpp`) :
- un seul fichier, `<jeu>\Cache\VulkanShaders\dx9-v<traducteur>.pack`, tient tous les modules SPIR-V faits depuis
  le bytecode DX9. Clé : XXH64 du bytecode, sa taille, la variante (par défaut, ou sans test alpha, #738) et la
  version du traducteur (dans le nom et l'en-tête : un nouveau traducteur repart d'un pack vide). Écrit entier dans
  un fichier temporaire, vidé sur le disque, relu et contrôlé entrée par entrée, puis renommé ; à la lecture, un
  pack coupé ou abîmé garde les entrées saines d'avant la première cassée et se réécrit à la sauvegarde suivante ;
- le moteur lit le pack à son démarrage, sur son propre fil. Quand le client a ouvert toutes ses archives
  (`FilesReport`), il lit les `.bls` comme `CGxDevice::IShaderLoad` 0x00684970 les choisit (profil de l'appareil,
  puis repli vers le profil inférieur) et traduit ce qui manque sur un fil en mode arrière-plan de Windows ;
  `wxl-host64.exe --build-shaders <jeu>` fait la même chose hors jeu ;
- un programme créé à la volée (par le client ou une extension, hors de tout `.bls`) est traduit à sa première
  vue, gardé, et écrit à la fin de la session : la suivante le trouve dans le pack ;
- le préchauffage des pipelines (#739) garde sa propre copie des programmes : il les nomme par le hachage du
  SPIR-V (la clé du pipeline), il tient aussi les programmes du pipeline fixe, et il démarre avec la session sans
  attendre la lecture du pack.

**Conçu, pas construit** : les programmes sur mesure s'écrivent en HLSL et se compilent en SPIR-V 1.6 au build par
DXC (§ 7, comme `HostBadge.hlsl` et `Dx9Fixed.hlsl` par `wxl_host_add_hlsl`). Ils sont rangés dans la DLL du moteur : ils
changent avec le code, et rien n'est compilé au lancement. Chacun se déclare dans un registre du moteur (nom, étages,
interface des données, disposition des sommets). Le client le relie à un dessin sans nouveau chemin : l'extension crée
un `CGxShader` ordinaire dont `m_code` porte un petit en-tête « natif » (une marque et le nom) au lieu du bytecode
DX9 ; le moteur reconnaît la marque dans `OnShader` et prend le module du registre. Constantes : le fichier de
registres actuel, plus un tampon de données propre au programme, envoyé par un nouveau chunk du flux. Ce qui saute par
rapport à SM3 : 224 ou 256 constantes (remplacées par des tampons de stockage), 512 instructions, 10 interpolateurs
(le pilote en donne 32 vec4), 16 échantillonneurs (l'ensemble sans liaison), l'absence d'entiers et d'opérations sur
les bits, l'absence de calcul (compute) et de tableaux de textures.

## 8. Les lots

Une carte par lot. Chaque lot qui touche le jeu se prouve avant l'installation, par capture, rejeu et diff
d'image. Une panne du host arrête le jeu avec un message : il n'y a aucun repli.

| Lot | Ce que l'utilisateur voit | Ce qui se mesure | Ce qui sort du x86 | Comment on le teste, sans repli |
|---|---|---|---|---|
| **0. Socle Vulkan du host** (`engine/systems/render` : cœur repris de `Render\`, choix du GPU, plancher, images partagées) | rien en jeu | ligne `host: render gpu … floor …` sur les trois machines (Vega 8 comprise) | rien | tests hors jeu (0 message de validation) ; lancement en jeu : la ligne de log |
| **1. Une image du host dans le jeu** (réglage `Render.HostBadge`, éteint par défaut ; **retiré le 2026-11-20**) | **un petit cadre rendu par le host, dans un coin de la fenêtre** (compteur de trames, temps du host) | CPU de l'affichage par le D3D9 du client (voie copie), âge de l'image, Reset et Alt+Tab dans le vrai jeu | rien | en jeu : redimensionner, réduire, Alt+Tab, `/reload`, changer de carte ; la ligne `host image …` |
| **2. Observation du flux GX** (`terminal/src/bridges/gx` : vtable copiée) | rien | ligne `gx stream (periodic…)` : dessins, octets par `BufLock`/`BufUnlock` selon l'usage, textures créées et envoyées, cibles, shaders, requêtes, dessins d'interface avant et après `RenderWorld` | rien | les dessins comptés = ceux du profileur (5 449 par trame à Terremine) |
| **3. Capture et rejeu hors jeu** (capture de N trames dans `Logs\…gxcap` ; outil `wxl-host-gx-replay`) | **une trame de Terremine rendue par Vulkan, à côté de la capture d'écran D3D9 de la même trame** (PNG) | part de pixels différents, temps de rejeu, couverture (formats, pipeline fixe, shaders) | rien | hors jeu, déterministe ; seuil de parité (décision 9) |
| **4. Miroir en jeu** (réglage `Render.Mirror`, éteint ; **retiré le 2026-11-20**) | dans la fenêtre du jeu, l'image du host pour la même trame, en incrustation ou en écran partagé (une touche) | coût de la capture sur le thread principal, octets par trame, temps de trame du host, retard | rien | instrument de parité, jamais un mode de jeu ; diff en direct |
| **5. Effets des extensions dans le flux** (décision 3) | le miroir montre aussi la brume, l'eau et l'étalonnage retail | diff du miroir avec D3D9, effet par effet | rien | miroir et rejeu |
| **6. Bascule** : notre vtable sur l'objet de `NewD3d` ; plus de device D3D9 ; device d'affichage D3D11 (§ 4.4) | **le même jeu** ; la fenêtre se comporte pareil | `address space` : environ +0,7 Gio libre (**DEVINÉ**) ; profileur : baisse du rendu de la scène ; âge de l'image | le pilote du rendu, le runtime D3D9, les copies MANAGED (≈ 85 Mio) | rejeu des captures de référence (Terremine, Floodgate, Azeroth, connexion, création de personnage) avec un diff sous le seuil ; arrêt du jeu si le host, le GPU ou le plancher manque |
| **7. Textures lues par le host** | rien de changé à l'œil | chargements plus rapides ; `Texture.cpp` (pic de 53,3 Mio) et `MipScratch` disparaissent du x86 | le décodage BLP et les texels | rejeu ; textures procédurales (minicarte, curseur, glyphes) toujours par texels |
| **8. Terrain natif**, avec le service de hauteur du sol | le même terrain | dessin du terrain retiré du thread principal (0,47 ms) | `MapMem` (17,7 Mio), les pools de chunks | rejeu et diff ; la hauteur du sol comparée à l'ancienne sur un parcours |
| **9. Eau, brume, ciel, météo natifs** | idem | liquides retirés du thread principal | les données de liquides | idem |
| **10. WMO natifs**, avec la collision et la ligne de vue | idem | dessin WMO retiré (2,08 ms) | **`MapObjRead` (266,4 Mio), VBBList (79 Mio)** | rejeu, diff ; collision comparée sur un parcours enregistré |
| **11. M2 de décor natifs** | idem | une part du dessin M2 retirée | une part de `M2Shared` | idem |
| **12. M2 animés, animation, particules** | idem | animation (1,63 ms) et particules (0,45 ms) retirées | le reste des M2 | attaches comparées ; rejeu |
| **13. Ombres, post-traitement, effets de sorts** | idem | ombres (≈ 1,3 ms) retirées | la scène d'ombres | rejeu |
| **14. Le flux de l'interface seul** | idem | mesure finale du thread principal et de l'espace d'adressage | tout le rendu du monde | rejeu |

### 8.1 Ce qui reste au x86 à la fin, et ce que change la cible « Wow.exe n'affiche que »
Après le lot 14, le x86 garde :
- **la fenêtre et les entrées** (`WindowProcD3d`, clavier, souris, focus) ;
- **le device d'affichage** (D3D11, environ 0,3 Gio d'espace) ;
- **l'interface** : Lua, FrameXML, la mise en page, les polices, et les dessins de l'interface qu'il écrit dans
  le flux ;
- **ce que les décisions du 2026-11-07 y laissaient « pour l'instant »** : réseau, gestionnaire d'objets,
  mouvement et sorts.

Ce que la cible change à cette liste :
- **le rendu** sort entièrement du x86 (lots 6 à 14) ;
- **le réseau, le gestionnaire d'objets, le mouvement et les sorts** ne peuvent sortir qu'ensemble, et seulement
  si le Lua n'a plus à les lire en direct. L'API Lua lit les objets par milliers d'appels par trame (`UnitHealth`,
  etc.), et un aller-retour coûte 0,1 à 7 µs. **DEVINÉ** pour le volume d'appels : le profileur ne compte que
  37 exécutions Lua par trame, pas les appels d'API.

  La voie proposée est un **état d'objets possédé par le host et reflété en lecture seule dans la section**,
  mis à jour à chaque trame : le Lua le lit sur place. C'est une étude à part, avec sa propre carte
  (décision 10) ;
- **le Lua et FrameXML eux-mêmes** pourraient un jour être exécutés par le host, avec le x86 réduit à afficher
  une image et à envoyer les entrées. Rien dans cette conception ne l'empêche (le flux d'interface en serait le
  point de départ), mais ce n'est pas chiffré ici.

### 8.2 Le lot 1 tel qu'il était construit (carte #651) — **retiré le 2026-11-20** (décision de l'utilisateur, carte #756)

*Historique : ce lot et le lot 4 ont été retirés du code ; le texte ci-dessous décrit ce qui a été construit.*

**Ce que l'utilisateur voit**, quand `Render.HostBadge` est actif (section `[Render]` de `wxl-host.ini`,
ou `/wxl set wxl-host.HostBadge true` en jeu) : un cadre de 224x80 pixels dans un coin de la fenêtre
(`Render.HostBadgeCorner` : 0 haut gauche par défaut, 1 haut droite, 2 bas gauche, 3 bas droite), bordé de rouge.
Il porte `HOST VULKAN`, `FRAME <trame du client>` et `HOST <ms> MS` (le temps du host pour le cadre précédent,
de la demande du client à l'image dans la section), avec une barre verte qui avance à chaque cadre. Il est dessiné
par-dessus tout, interface comprise ; seul le curseur reste au-dessus. Éteint (le défaut), rien n'est créé et le
moteur ne démarre pas Vulkan pour lui.

**Le chemin d'une image** (**SOURCÉ** par le code et les tests) :
1. le terminal crée sa propre petite section (448 Kio : un bloc de contrôle de 64 Kio, puis trois images de
   128 Kio) et la nomme au moteur (`HostImageStart`, protocole 0.6) ;
2. le moteur attend la fin de la sonde de démarrage (`render::Probe` relâche le chargeur Vulkan à sa fin), crée un
   contexte sur le GPU choisi comme celui de `Wow.exe` (§ 6.3), mappe la section et répond `HostImageStatus` ;
3. à chaque `OnUpdate`, le terminal envoie `HostImageFrame`. Le moteur, sur son fil `wxl-host-image`, dessine le
   cadre (un triangle, chaque pixel calculé par `HostBadge.hlsl`), le copie dans son image de la section par la voie
   copie du lot 0 (`SectionCopy`), attend son GPU, puis le publie ;
4. la publication est un triple tampon : un seul mot de 32 bits échangé atomiquement de chaque côté. Aucun côté
   n'attend l'autre, et le terminal ne lit jamais une image en cours d'écriture ;
5. au premier `OnEndScene` après chaque `Present` (un curseur logiciel en fait un second), le terminal prend
   l'image la plus récente, la charge dans une texture `D3DPOOL_DEFAULT` dynamique et la dessine dans le back buffer,
   entre `Capture` et `Apply` d'un state block `CreateStateBlock(D3DSBT_ALL)`. `BeginStateBlock` n'est jamais appelé.
   C'est la fin de la scène de `CGxDeviceD3d::ScenePresent` 0x006A3450 (`ISceneEnd`, puis `Present`).

**Perte du device et redimensionnement.** La texture et le state block sont libérés à `OnDeviceLost` (avant chaque
Reset du client), avant `CGxDeviceD3d::IReleaseD3dResources` 0x00690150 (le client l'appelle avant ses Resets et
avant de détruire son device : rien de nous ne garde le device vivant, [[crash-sortie-d3d9-decharge]]) et à l'arrêt du
cadre. Ils sont recréés au dessin suivant. Le cadre ne dépend pas de la taille de la fenêtre : seul son coin est
recalculé à chaque trame, à partir de la cible du moment. Fenêtre réduite ou device perdu : `ScenePresent` ne fait
rien (`m_context` à 0), donc rien n'est dessiné ; la ligne compte ces trames (`not presented`, `minimised`).

**Aucun repli, et pourquoi le jeu continue.** Si le réglage est actif et que le host ne peut pas rendre (aucun GPU
au plancher, la section, le device), le moteur écrit la raison dans son log et la renvoie au terminal
(`HostImageStatus` 2), qui l'écrit dans `wxl-core.log` et n'affiche rien. Le jeu continue, et ce n'est pas un repli :
- rien de ce que le jeu affiche ne passe par le host à ce lot. Le cadre est un **instrument** (décision 11), à côté
  d'un rendu D3D9 qui reste celui du client, et non une autre façon de rendre le jeu ;
- un repli serait de rendre **à la place** du host par un autre chemin. Ici, rien n'est rendu à sa place : le cadre
  manque, et la ligne de log dit pourquoi ;
- c'est la règle du lot 0 (`--render-floor log`, réglage `Render.Floor` 0). `Render.Floor` 1 arrête le jeu sous le
  plancher, ce qui deviendra la règle quand le jeu sera rendu par le host (décision 7, lot 6).

**Ce que ça coûte** (**SOURCÉ** : `wxl-host-image-x86` et `wxl-host-render-badge-tests`, bureau, 2026-11-14, jeu fermé ;
moteur sur la RTX 3060, D3D9 du test sur le GPU intégré AMD) :

| Mesure | Valeur |
|---|---|
| Éteint : ce que paie une trame du client | deux tests d'un booléen (`OnUpdate`, `OnFrame`) ; les quatre appels du terminal, même appelés à vide, coûtent 4,5 ns |
| Allumé : CPU du thread principal pour l'affichage, par trame | 70 µs p50, 260 à 420 µs au maximum, dont 33 µs de chargement de la texture par image neuve |
| Host : de la demande du client à l'image dans la section | 357 à 363 µs p50 ; 7 à 10 ms pour le tout premier cadre (pipeline et premier envoi) |
| Host : par cadre | enregistrement 85 à 240 µs, attente du GPU 100 à 170 µs, memcpy 2,7 µs (variante sans `external_memory_host`) |
| Démarrage de Vulkan pour le cadre | 58 à 120 ms, sur le fil du moteur ; le client n'attend rien |
| Mémoire du x86 | la section, 448 Kio, et une texture de 70 Kio |

L'âge de l'image (de la fin du host à son dessin) vaut environ une trame du client : 14,7 ms dans le test, qui dort
2 ms (15,6 ms de minuterie) par trame. En jeu, le cadre de la trame N est demandé à `OnUpdate` de N et dessiné à
`EndScene` de N ; la ligne `same frame` dit combien de trames montrent l'image de leur propre trame.

**DEVINÉ** : la taille et les couleurs du cadre ; le coin par défaut ; la marge de 8 pixels ; la priorité
`Last - 1` de `OnEndScene` (le cadre au-dessus des autres extensions, dans le poste « extensions » du profileur) ;
la priorité basse du fil du moteur ; le coût du chargement de la texture sur le pilote NVIDIA du jeu (mesuré sur le
pilote D3D9 d'AMD).

## 9. Les décisions à demander

| # | Décision | Recommandation |
|---|---|---|
| 1 | Le découpage : D1 (flux GX d'abord, bascule, puis monde natif), D2 ou D3 | **D1** (§ 3.1) |
| 2 | L'ordre du monde natif | **terrain → eau et ciel → WMO → M2 de décor → M2 animés → ombres et post-traitement** (§ 3.3) |
| 3 | Les extensions qui dessinent en D3D9 : (a) un enregistreur temporaire dans wxl-core, ou (b) leurs effets portés dans le host avant la bascule | **(a)**, chaque effet avec sa ligne « Disparaît quand ». (b) retarde la bascule de tous les effets retail |
| 4 | Le device d'affichage du x86 après la bascule : D3D11 avec mutex à clé, D3D9Ex, ou copie | **D3D11 avec mutex à clé** (§ 4.4) : 0,20 ms par trame, aucune attente CPU sur le GPU de l'autre |
| 5 | Le plein écran exclusif | **non** : fenêtré sans bordure seulement (§ 4.6) |
| 6 | Le GPU du host : lire (sans l'écrire) la préférence de Windows posée pour `Wow.exe` | **oui** (§ 6.3) |
| 7 | Après la bascule, une machine sous le plancher Vulkan 1.3 ne peut plus jouer (aucun repli) | **oui**, avec un message clair |
| 8 | L'image montrée : celle de la même trame (attente de la fin du host) ou N−1 (sans attente, une trame de retard) | **même trame** par défaut, avec un réglage ; mesuré au lot 4 avant de figer |
| 9 | Le seuil de parité d'une image rejouée | **≤ 0,5 % de pixels à plus de 2/255** (**DEVINÉ**), par sous-système |
| 10 | La suite de la cible « Wow.exe n'affiche que » : une carte d'étude pour l'état d'objets reflété (réseau, objets, mouvement, sorts) | **oui**, après le lot 6 |
| 11 | Les lots 1 et 4 (une image du host et le miroir dans le jeu, par la voie copie) comme instruments de parité, éteints par défaut | **oui** : ce ne sont pas des replis (lot 1 construit : § 8.2) ; **retirés le 2026-11-20** (le switch fonctionne) |
| 12 | La reprise dans ce dépôt privé du cœur `Render\` et du traducteur de Vulkan RHI core, par copie (pas par lien) | **oui** |

## 10. Ce qui reste DEVINÉ
- Que les blocs `system (no call seen)` de 32 Mio soient tous au pilote (§ 1.2).
- Le gain de la bascule pour le pilote NVIDIA (0,7 Gio) : les essais n'ont mesuré qu'un device d'affichage
  AMD (§ 4.3).
- Que le refus du partage par le D3D9 non-Ex vienne du runtime, et vaille donc aussi pour NVIDIA (§ 4.3).
- Le gain CPU de la bascule sur NVIDIA : l'essai a mesuré 6,4 ms sur le pilote D3D9 d'AMD (§ 3.2).
- Le coût de la lecture de l'état du device à chaque dessin : 1 à 3 µs (§ 3.2).
- Les 3 appels de constantes par dessin de l'essai (§ 3.2).
- La relecture de la requête d'événement à la trame suivante, en D3D9Ex (§ 4.3).
- La présentation par DXGI quand le GPU du rendu n'est pas celui de l'écran, avec le device d'affichage D3D11
  (§ 4.4).
- La taille de l'anneau d'images (2 ou 3) et `MaxFramesInFlight` à 2 (§ 4.1, § 5.2).
- Les dessins d'interface du lot du monde venus avant `RenderWorld` (§ 5.1).
- L'ordre du monde natif et l'ampleur de ses dépendances au jeu (§ 3.3).
- Le seuil de parité (décision 9).
- Les pipelines différés d'une trame sans GPL, et le budget fixe sans `memory_budget` (§ 6.1).
- `ICreateD3dIB` et les textures hors `GpuTextures` en MANAGED sous D3D9Ex (§ 4.5).
- Le volume d'appels de l'API Lua sur les objets (§ 8.1).
- VMA 3.4.0 plutôt que 3.5.0 (§ 7).
