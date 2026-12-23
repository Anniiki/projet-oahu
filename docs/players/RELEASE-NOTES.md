# Planned controller preview for Windows

This is a guide to the planned preview. This update contains source code
and documentation only. There is no player archive attached to it.

The planned preview will include the Windows launcher and the controller mod for use with your own PC copy of Test Drive Unlimited. The reconstructed game is still in development.

### Still to be checked in game

- Controller layout, button prompts, default display settings, switching windows and pointer behavior in the planned preview.
- Physical PlayStation controllers and their button prompts.
- Switching to a second controller at the login screen.
- The full process from installing the launcher to playing and uninstalling.

### Once the launcher ZIP is published

Designed for Windows 10 (version 1703 or later) and Windows 11. Our in-game tests so far were on Windows 11 only. You need an unmodified PC copy of Test Drive Unlimited 1.66 A and 13 GB free on a local drive (the game copy itself uses about 8 GB).

1. Look for the launcher ZIP on the [Releases page](https://github.com/Anniiki/projet-oahu/releases). You do not need the source code.
2. Extract the **whole archive** into a new folder outside the game folder. Keep all the files together.
3. Double-click `ProjetOahu.exe` in the extracted folder.
4. Choose **Prepare the game**. If asked, select your original game folder. The launcher makes a separate copy. The first time, it copies any existing saves into your preview profile. If it finds none, you start with an empty profile.
5. Connect your controller and choose **Play**.

Your preview progress stays separate. To go back, close the preview and start your original game as usual. To remove the preview, close the launcher and choose **Projet Oʻahu** > **Uninstall** in Windows **Apps**. Leave progress set to **kept**. See the Player Guide for save locations.

Windows may warn you because the programs have no Windows publisher signature. Check that you downloaded the archive from the project’s release page. If Windows blocks it, stop and note the exact message. The launcher's separate check verifies updates from the project.

### Updates

By default, the launcher checks for updates when it opens. It installs them automatically while the game is closed. To approve each update first, choose **Preferences** > **Install updates** > **Ask me**. If a new launcher fails its startup check, it may restore the previous version. This can take several attempts and requires the previous version to be available.

### Known issues

- The planned preview does not support steering wheels or force feedback. There is no confirmed general fix for traffic stutter.
- In an earlier test on one PC, the game crashed when starting a new game after creating a profile. A similar crash had occurred without the mod. We could not determine the cause at the time. Tell us if you were creating a profile or loading one.

### Report a problem

If the game stops unexpectedly, diagnostic files may be available on your PC. They are not sent automatically.

Describe the problem. Include the last session message if available, your Windows version and controller model. Remove names and personal paths. Keep crash files private. They can contain personal information.

Open a [project issue](https://github.com/Anniiki/projet-oahu/issues).

### What you need to supply

The planned preview will include no game executable, original game
archives, saves or product keys.

The project drew the Xbox and PlayStation button icons. Their tables
use texture names, dimensions and hashes read from the game.
The icons contain no pixels from the game.

The controller preview requires components outside this source tree.
See the [Player Guide](PLAYER-GUIDE.md) and [FAQ](FAQ.md) before you start.
