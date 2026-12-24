# Projet Oʻahu player preview 0.1.0

Try controller support with your own PC copy of Test Drive Unlimited. This preview includes the Windows launcher and the mod. The reconstructed game is still in development.

### What changes for you

- Graphics start at their best: 4X anti-aliasing, HDR lighting and high detail. We saw this with an existing profile and in a new game, without opening the options. In a new game, they apply once you reach the open world.
- Xbox button prompts replace the PC ones in menus, the garage, the map and events.
- The right stick moves the camera in the garage and on the map. The triggers zoom.
- On the map, one button sets a GPS destination and clears it again.
- The directional pad opens the map and the radio. Car windows and radio stations work from the controller too.
- The automatic gearbox shifts up in steady steps and shifts down when you brake. We tested this with one car, the Audi TT.
- In the pause menu, **Quit** closes the game, with or without a visit to the options.
- In the default borderless mode, OBS game capture works. The MSI Afterburner (RTSS) and Xbox Game Bar overlays appear over the game. RTSS reports Direct3D 12 with the right frame rate and frame time, also while OBS captures the game.
- In the same mode, you can switch to the desktop and come back to the game.
- The launcher prepares a separate copy of the game, so your original files and saves stay as they were.
- The launcher can update itself after checking the project's signature.

We saw the in-game points in our own tests, on screen or in screenshots, with a virtual Xbox controller. The main run used the exact mod files of this release: home, garage, driving, map, race, options, quitting and OBS capture. The new game, the overlays on screen and the switch to the desktop were checked on builds from earlier the same day. Only the display code changed since.

### Still to be checked in game

- Physical controllers with this exact build. The in-game test used a virtual Xbox controller, so vibration was not checked either.
- Physical PlayStation controllers and their button prompts.
- Switching to a second controller at the login screen.
- Pointer behavior, Discord status and the Discord, Steam and AMD overlays in this build.
- OBS capture, overlays and switching to the desktop in the windowed and exclusive full screen modes.
- Frame times. We make no smoothness claim for this release.
- Game languages other than French.
- The launcher's own Prepare, Play and Uninstall buttons, in one run. We checked preparing, playing and removing separately, with test tools.
- An update between two published versions. We tested updates with a local server.

### Install

Requires x64 Windows. Designed for Windows 10 (version 1703 or later) and Windows 11. Our in-game tests so far were on Windows 11 only. You need an unmodified PC copy of Test Drive Unlimited 1.66 A and 13 GB free on a local drive (the game copy itself uses about 8 GB).

1. Download the launcher ZIP listed below. You do not need the source code.
2. Extract the **whole archive** into a new folder outside the game folder. Keep all the files together.
3. Double-click `ProjetOahu.exe` in the extracted folder.
4. Choose **Prepare the game**. If asked, select your original game folder. The launcher makes a separate copy. The first time, it copies the game saves available locally in Windows Documents into your preview profile. If it finds none, you start with an empty profile.
5. Connect your controller and choose **Play**.

Your preview progress stays separate. To go back, close the preview and start your original game as usual. To remove the preview, close the launcher and choose **Projet Oʻahu** > **Uninstall** in Windows **Apps**. Leave progress set to **kept**. See the Player Guide for save locations.

Windows may warn you because the programs have no Windows publisher signature. Check that you downloaded the archive from the project’s release page. If Windows blocks it, stop and note the exact message. The launcher's separate check verifies updates from the project.

### Discord

If Discord is running, your friends can see what you do in the game and which car you drive. To turn this off, choose **Preferences** > **Discord status** > **Off**.

### Updates

By default, the launcher checks for updates when it opens. It installs them automatically while the game is closed. To approve each update first, choose **Preferences** > **Install updates** > **Ask me**. If a new launcher fails its startup check, it may restore the previous version. This can take several attempts and requires the previous version to be available.

### Known issues

- At the car rental desk, **Details** still shows a mouse icon.
- This release does not support steering wheels or force feedback. There is no confirmed general fix for traffic stutter.
- In an earlier test on one PC, the game crashed when starting a new game after creating a profile. A similar crash had occurred without the mod. We could not determine the cause at the time. It did not happen in our own new game on the day of this release. Tell us if you were creating a profile or loading one.

### Report a problem

If the game stops unexpectedly, diagnostic files may be available on your PC. They are not sent automatically.

Describe the problem. Include the last session message if available, your Windows version and controller model. Remove names and personal paths. Keep crash files private. They can contain personal information.

Open a [project issue](https://github.com/Anniiki/projet-oahu/issues).

### Files

- `ProjetOahu-0.1.0-windows.zip` contains the launcher and mod.
- Use `SHA256SUMS.txt` to check that your download matches the published files.
- Matching public source: tag `v0.1.0`. This build also contains parts that are not in the public repository, such as the controller layer, the fix that keeps the graphics settings, and the fixes for RTSS and OBS.

The download includes no game executable, original game archives, saves or product keys.

The project drew the Xbox and PlayStation button icons. Their tables use texture names, dimensions and hashes read from the game. The icons contain no pixels from the game.
