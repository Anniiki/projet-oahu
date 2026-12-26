# Projet Oʻahu | Guide du joueur

Jouez à la manette avec votre exemplaire PC de Test Drive Unlimited. Le lanceur prépare une copie séparée pour la préversion. Nous avons vérifié la préparation, le jeu et la désinstallation séparément, avec des outils d’essai, pas encore d’une traite depuis les boutons du lanceur.

## Ce qu’il vous faut

- Windows x64. La préversion est conçue pour Windows 10 (version 1703 ou ultérieure) et Windows 11. Jusqu’à présent, nous avons effectué nos essais en jeu uniquement sous Windows 11.
- Test Drive Unlimited sur PC en version 1.66 A, sans modification. Le lanceur peut s’installer même si la vérification du jeu échoue ensuite. Elle porte sur le programme du jeu et les fichiers de données requis.
- 13 Go libres sur un disque local (la copie du jeu en occupe environ 8).

Le téléchargement ne contient ni le programme du jeu ni ses archives d’origine. La préversion est conçue pour lire vos fichiers d’origine et modifier uniquement sa copie.

Le projet a dessiné les icônes des touches Xbox et PlayStation. Leurs tables utilisent les noms, dimensions et empreintes des textures relevés dans le jeu. Les icônes ne reprennent aucun pixel du jeu.

## 1. Installer le lanceur et préparer le jeu

1. Sur la [page des versions](https://github.com/Anniiki/projet-oahu/releases), téléchargez le fichier ZIP du lanceur de la préversion. Vous n’avez pas besoin des fichiers de code source.
2. Dans l’Explorateur de fichiers, faites un clic droit sur le ZIP et choisissez **Extraire tout**. Choisissez un nouveau dossier en dehors du dossier du jeu. Gardez tous les fichiers ensemble.
3. Dans le nouveau dossier, double-cliquez sur `ProjetOahu.exe`. Le programme installe et ouvre le lanceur. Cherchez **Projet Oʻahu** sur le bureau ou dans le menu Démarrer. Si aucun des deux raccourcis ne peut être créé, un message indique où le programme est installé.
4. Choisissez **Préparer le jeu**. Si le lanceur le demande, sélectionnez le dossier du jeu d’origine. Le lanceur crée une copie séparée. La première fois, il copie dans le profil de la préversion les sauvegardes du jeu disponibles sur ce PC dans Documents. S’il n’en trouve aucune, vous commencez avec un profil vide.

Windows peut afficher un avertissement car les programmes ne portent pas de signature d’éditeur Windows. Vérifiez que l’archive provient de la page des versions du projet. Si Windows la bloque, arrêtez-vous et notez le message exact. Le lanceur vérifie séparément la signature des mises à jour du projet.

## 2. Jouer et retrouver vos sauvegardes

Ouvrez le raccourci **Projet Oʻahu** du bureau ou du menu Démarrer. Quand le jeu est prêt, choisissez **Jouer** dans le lanceur.

Avant de jouer, vous pouvez vérifier les réglages graphiques, les options de jeu et les commandes. Si vous utilisez une manette, branchez-la avant de lancer le jeu. Quittez la partie par le menu du jeu.

Si Discord est ouvert, vos amis peuvent voir ce que vous faites en jeu et la voiture que vous conduisez. Pour l’éviter, choisissez **Préférences** > **Statut Discord** > **Non**.

Pour retrouver le dossier installé, collez `%LOCALAPPDATA%\ProjetOahu` dans la barre d’adresse de l’Explorateur de fichiers et appuyez sur Entrée. Si le lanceur est installé ailleurs, faites un clic droit sur son raccourci du bureau et choisissez **Ouvrir l’emplacement du fichier**.

Dans le dossier installé, ouvrez `joueur\documents\Test Drive Unlimited\savegame` pour retrouver vos sauvegardes de la préversion. Vos sauvegardes habituelles restent dans Documents, sous `Test Drive Unlimited\savegame`. Si une partie semble manquer, consultez la [FAQ en anglais](FAQ.md).

### Plafond d’images et panneau de performances

Dans **Graphismes** > **Plafond d’images**, choisissez la fréquence de votre écran, **Écran VRR : juste sous sa fréquence** pour un écran G-SYNC, FreeSync ou Adaptive-Sync, une valeur de 60 à 240, ou aucun plafond.

En jeu, appuyez sur **F9** pour afficher, changer ou cacher le panneau de performances. Il montre les images par seconde, le temps de chaque image, la mémoire vidéo par usage et ce qui limite la vitesse. **Maj+F9** enregistre un rapport sur votre PC. Rien n’est envoyé.

**Graphismes** > **Filtrage des textures** garde les routes nettes au loin : 16x au départ, 8x, 4x ou celui du jeu.

### Essais

Les deux sont éteints au départ, et vous pouvez les éteindre de nouveau à tout moment.

- **Graphismes** > **Rendu D3D12 direct (essai)** affiche le jeu avec notre propre code, sur un second fil du processeur. Le premier lancement le prépare à partir de votre copie du jeu, pendant environ une minute et demie. En cas d’échec, le jeu démarre avec le rendu habituel.
- **Jouabilité** > **Version 64 bits (essai)** ouvre le jeu que nous reconstruisons : conduite libre sur une copie de votre profil, sans rien enregistrer.

## 3. Utiliser une manette

Les boutons suivent par défaut la disposition de la manette Xbox 360. Choisissez les icônes **Modernes** ou **Xbox 360 (HD)** dans **Commandes** > **Icônes des boutons**. Il reste à vérifier les manettes PlayStation et leurs icônes dans le jeu.

Dans le lanceur, essayez ces boutons sur une manette Xbox. Appuyez sur **A** pour sélectionner, **B** pour revenir, **LB** ou **RB** pour changer de page et **Start** pour jouer. Vous pouvez aussi utiliser le clavier ou la souris.

La préversion tente de masquer le pointeur quand vous jouez à la manette. Pour le retrouver, déplacez la souris de quelques pixels.

À la connexion, essayez **Start** ou **A** pour passer à une seconde manette. Ce changement reste à vérifier dans le jeu.

### Utiliser un volant

Aucun volant réel n’a encore été essayé : dites-nous ce que donne le vôtre.

1. Installez le pilote de votre volant. Branchez-le au PC et au secteur, et mettez-le en **mode PC** s’il a un sélecteur.
2. Gardez le volant droit et les pieds hors des pédales. Dans le lanceur, ouvrez **Volant** et choisissez **Régler mon volant**.
3. Suivez chaque étape. **Passer** saute une commande que vous n’avez pas. Passer la première vitesse saute tout le levier en H.
4. Bougez chaque commande et regardez les barres de la page.
5. Laissez le retour de force à 30 % pour votre première conduite, et lâchez le volant quand la voiture apparaît sur la route.

Avec un levier en H, vous passez les vitesses vous-même, avec l’embrayage si vous l’avez réglé. Les palettes sont alors éteintes. S’arrêter sans débrayer cale le moteur. Votre profil n’est pas modifié et la manette marche toujours. **Commandes** > **Volant** éteint le volant.

## 4. Mettre à jour ou refaire la copie

Par défaut, le lanceur recherche les mises à jour à l’ouverture. Il les installe automatiquement quand le jeu est fermé. Pour approuver chaque mise à jour, choisissez **Préférences** > **Installer les mises à jour** > **Me demander**. Si une nouvelle version échoue au contrôle de démarrage, le lanceur peut rétablir la précédente. Elle doit encore être disponible. Plusieurs tentatives peuvent être nécessaires.

Si le lanceur vous demande de refaire la copie du jeu, choisissez **Préparer le jeu**. Cette opération est conçue pour conserver votre progression. Laissez le dossier `joueur` en place.

## 5. Revenir au jeu d’origine ou désinstaller la préversion

1. Fermez le jeu et le lanceur. Pour retrouver vos sauvegardes habituelles, lancez le jeu d’origine comme avant. Pour retirer la préversion, laissez les deux fermés et continuez ci-dessous.
2. Ouvrez les paramètres de Windows, choisissez **Applications**, trouvez **Projet Oʻahu** et sélectionnez **Désinstaller**.
3. Laissez la progression sur **gardée**. Si vous voyez **supprimée**, sélectionnez cette option une fois pour revenir à **gardée**. Vérifiez ce choix avant de sélectionner **Désinstaller Projet Oʻahu**. Notez le dossier indiqué à la fin.

Garder votre progression ne la transfère pas vers le jeu d’origine. Une petite copie du désinstallateur peut rester dans le dossier temporaire de Windows jusqu’à la désinstallation suivante.

## 6. Si le jeu ne démarre pas

- Vérifiez que vous avez choisi le dossier du jeu PC d’origine, avec son programme 1.66 A intact. Son fichier `TestDriveUnlimited.exe` fait 16 797 696 octets. Les repacks et les packs de mods comme Platinum utilisent un autre fichier, et le lanceur les refuse.
- Si le lanceur nomme des fichiers DLL manquants, ajoutez-les à votre dossier du jeu depuis votre installation d’origine. Le lancement suivant les copie.
- Si le jeu affiche « Could not write license data! », vérifiez que vous avez la version 0.1.3 ou une plus récente. Si le message revient, signalez-le avec un rapport de test (section 7).
- Si une partie est déjà en cours, fermez le jeu avant de choisir de nouveau **Jouer**.
- Si le lanceur ne trouve aucun emplacement, vérifiez que vous avez 13 Go libres sur un disque local (la copie du jeu en occupe environ 8). La préversion demande un chemin court sur un disque fixe, sans espace ni accent. Laissez votre dossier de jeu d’origine en place.
- Si Windows bloque le lanceur, consultez la section 1. Si Direct2D est indisponible, vérifiez les pilotes d’affichage de Windows.
- Si la copie est abîmée, suivez la section 4. Notez le message éventuel sous **Jouer** avant de réessayer.

## 7. Signaler un problème

Si le jeu s’arrête brusquement, des fichiers de diagnostic peuvent se trouver sur votre PC. Ils ne sont pas envoyés automatiquement.

Dans **Préférences**, choisissez **Ouvrir le dossier des journaux** pour consulter les journaux du lanceur. Pour une partie, ouvrez `joueur\sessions` dans le dossier installé. Repérez l’heure de la partie ou suivez le chemin indiqué dans le message de dernière session, s’il apparaît.

Dans le lanceur, choisissez **Préférences** > **Créer un rapport de test**. Lisez le fichier, puis joignez-le à votre signalement.

Décrivez le problème. Ajoutez le message de dernière session si vous l’avez, votre version de Windows et votre modèle de manette. Retirez les noms et chemins personnels. Gardez les fichiers de plantage pour vous. Ils peuvent contenir des informations privées.

Ouvrez un [signalement sur le projet](https://github.com/Anniiki/projet-oahu/issues).
