[English](README.md)

# Projet Oʻahu

Reconstruction indépendante de **Test Drive Unlimited PC MC 1.66 A** en
C++ récent pour Windows x64, fondée sur le comportement du binaire officiel.
OpenTDU est une référence secondaire ; son moteur n’est pas importé ni lié.

## Pour les joueurs

Nous préparons une préversion pour jouer à la manette avec votre exemplaire
PC du jeu. Cette mise à jour des sources ne fournit aucun téléchargement
pour jouer. Attendez la publication du ZIP du lanceur sur la
[page des versions](https://github.com/Anniiki/projet-oahu/releases).
Les outils de développement et les archives du code ne l’installent pas.

Consultez le [guide du joueur](docs/players/GUIDE-JOUEUR.fr.md), la
[FAQ en anglais](docs/players/FAQ.md) et les
[notes en anglais](docs/players/RELEASE-NOTES.md).
L’[exemple de décor](docs/evidence/native_sun.md) illustre la lumière et
les ombres au sol du moteur en développement. Les
[sons de la route](docs/evidence/native_road_sound.md) sont traités
dans le mélangeur. Dans l’exemple de conduite, on entend seulement le moteur.

Le jeu complet est en cours de reconstruction. La préversion ne contiendra
ni le programme du jeu, ni ses archives, ni sauvegarde, ni clé de produit.

Le projet a dessiné les icônes des touches Xbox et PlayStation.
Leurs tables utilisent les noms, dimensions et empreintes des textures
relevés dans le jeu. Les icônes ne reprennent aucun pixel du jeu.

## Objectif

- Reconstruire le jeu sur Windows x64, en commençant par la conduite hors ligne.
- Afficher le monde avec Direct3D 12 et étudier une variante Vulkan.
- Dissocier le rythme de la simulation de celui des images.
- Prendre en charge les manettes Xbox et PlayStation et leurs icônes.
- Proposer plusieurs modes d’affichage et un lanceur Windows.

La [feuille de route](docs/roadmap.fr.md) résume les objectifs et les prochaines
étapes, et l'[index de la documentation](docs/README.md) renvoie à chaque
sous-système.

## État vérifié

Les lecteurs de banques, textures, modèles, scènes et matières ouvrent les
données locales en lecture seule. Les visualiseurs D3D12 natifs affichent des
ressources officielles et des assemblages explicitement choisis, avec tests
de pixels, profondeur et redimensionnement. Le monde, les matériaux complets,
le gameplay et leurs transitions restent à raccorder.

Les modules de simulation fixe, conduite, configuration, entrées et interface
sont reconstruits et testés séparément. Ces résultats de composants ne valident
pas une partie complète et jouable.

Le pont D3D9On12 du mod d’observation sert aux essais de l’ancien exécutable.
Il est distinct du [renderer natif final](docs/native_renderer_plan.md).

## Structure

| Chemin | Contenu |
| --- | --- |
| `include/tdur/`, `src/` | Ressources, jeu, physique, entrées et interface |
| `src/render/d3d12/` | Backend D3D12 natif et visualiseurs |
| `tests/` | Scénarios C++ et fixtures synthétiques |
| `mod/` | Instrumentation Win32 et lanceur d’observation isolé |
| `docs/evidence/` | Comportements établis, provenance et limites |
| `tools/` | Outils de préparation des versions |

## Construire et tester

Utilisez CMake 3.25 ou plus récent, Visual Studio Build Tools 2022 avec
C++, le SDK Windows et Python 3. Depuis la racine du dépôt, cet exemple
utilise `build/presets/x64-offline/` sans télécharger SDL3.

```powershell
cmake --list-presets
cmake --preset x64-offline
if ($LASTEXITCODE -ne 0) { throw 'Configuration failed' }

cmake --build --preset x64-offline --target fixed_step_test
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }

ctest --preset x64-offline -R '^fixed_step_simulation_calendar$'
if ($LASTEXITCODE -ne 0) { throw 'Test failed' }
```

C++23 est le minimum ; nos cibles MSVC emploient `/std:c++latest /W4 /WX`.
`TDUR_BUILD_SDL_GAMEPADS=OFF` permet une construction sans le transport SDL.
`TDUR_BUILD_D3D12_DEVICE_TESTS=OFF` désactive les témoins graphiques autonomes.
Les [dépendances](docs/dependencies.md) décrivent les versions et licences.
Les scénarios nécessitant une copie locale doivent recevoir explicitement
leurs chemins ; ils ne font pas partie d’un simple clone du dépôt.
L’instrumentation historique exige une construction Win32 distincte.
[Construire et tester](docs/building.md) décrit les presets CMake, les
constructions ciblées et la configuration séparée du mod Win32.

## Téléchargements et feuille de route

Les outils de développement relus sont publiés avec leurs limites dans
[téléchargements](docs/downloads.fr.md). La [feuille de route](docs/roadmap.fr.md)
présente les prochaines étapes. Si le projet vous intéresse, une étoile sur
GitHub aide sa visibilité.

## Contribuer

Suivre le [guide de contribution](CONTRIBUTING.fr.md). Pour chaque
contribution, indiquez le programme source, les adresses, les bornes et
les limites. Une égalité d’octets ne prouve ni l’exécution d’une routine
ni le fonctionnement du jeu complet. Préservez les identifiants, les
adresses et les commandes de vérification lors de la traduction.

## Licence

Le code du projet est publié sous [licence MIT](LICENSE), copyright
Anniiki et les contributeurs de Projet Oʻahu. Le code tiers conserve ses
propres mentions, dont [Microsoft Detours](mod/src/vendor/detours/LICENSE.md).
Le dépôt ne contient ni le programme du jeu ni ses archives d’origine.
