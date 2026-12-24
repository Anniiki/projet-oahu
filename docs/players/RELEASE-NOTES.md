# Projet Oʻahu player preview 0.1.1

A new launcher, a performance panel inside the game, and the Xbox 360 buttons redrawn in HD. Bring your own PC copy of Test Drive Unlimited 1.66 A. If you have 0.1.0, the launcher updates itself when it opens.

### What changes for you

- **New launcher home page.** Your last car, your playing time over seven days, your latest session and your controller, at a glance. It works with the mouse, the keyboard and the controller.
- **Performance panel.** Press **F9** in game. It shows the frame rate, the time of each frame, the video memory Windows grants the game, split by use, and in plain words what limits the speed: the graphics card, the processor, your frame cap, or the game itself. **Shift+F9** saves a report on your PC. Nothing is sent.
- **Xbox 360 (HD) buttons.** The button style of the console version, redrawn from scratch in high definition. Choose it in **Controls** > **Button icons**. The modern style stays the default.
- **Your choice of frame cap.** Your screen's rate, just below it for variable refresh rate displays, fixed steps from 60 to 240, or no cap at all.
- **Discord status in six languages.** It follows the launcher's language, or Windows if you never chose one.
- **Car rental desk.** **Details** now shows the right controller button.

### Trials, off by default

- **Direct D3D12 renderer.** The game drawn by our own Direct3D 12 code instead of the Windows translation layer. The first time, the launcher prepares the graphics programs from your own copy of the game: allow about a minute and a half and 170 MB. If anything fails, the game starts with the usual renderer. The pictures looked the same in our test, and OBS captured it.
- **64-bit version.** A first look at the game we are rebuilding: free drive on a copy of your profile. No races, no dealers, and nothing is saved. Its menu follows the language of Windows when your copy of the game has it. Turn it off to return to the usual game.

### How we tested it

Two complete runs of this exact mod build in the game on 24 December 2026, on one Windows 11 PC, with a virtual Xbox controller and a test profile. One run used the default settings, the other the Xbox 360 (HD) buttons and the full performance panel. Each run went from the title screen to the house, the garage, the road, the map, the start of a race, every options page and **Quit**. We reviewed the captures. The game closed by itself and the original saves were unchanged.

The launcher was checked separately: install, uninstall with progress kept, reinstall, the 64-bit version opened and closed from the installed copy, then complete removal. The Direct D3D12 renderer had its own in-game run on an earlier build of this version.

These are our own tests. No player has tried this build yet.

### Still to be checked in game

- Physical controllers with this exact build. The in-game test used a virtual Xbox controller, so vibration was not checked either.
- Physical PlayStation controllers and their button prompts.
- Variable refresh rate on real G-SYNC and FreeSync displays. The panel only says when it is possible.
- Game languages other than French. In our test, an existing profile stayed in French when the launcher asked for English.
- RTSS and Xbox Game Bar overlays with this build. They were last checked with 0.1.0.
- OBS capture and overlays in the windowed and exclusive full screen modes.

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

- On the road, the game itself still limits the frame rate on fast PCs. The panel says so. This is what we are working on next.
- The performance panel does not appear in OBS game captures. The game itself is captured normally.
- **Binding a key** in the options still shows a mouse icon.
- This release does not support steering wheels or force feedback. There is no confirmed general fix for traffic stutter.

### Report a problem

If the game stops unexpectedly, diagnostic files may be available on your PC. They are not sent automatically.

For stutter, press **Shift+F9** when it happens and attach the report. Describe the problem. Include the last session message if available, your Windows version and controller model. Remove names and personal paths. Keep crash files private. They can contain personal information.

Open a [project issue](https://github.com/Anniiki/projet-oahu/issues).

### Files

- `ProjetOahu-0.1.1-windows.zip` contains the launcher and mod.
- Use `SHA256SUMS.txt` to check that your download matches the published files.
- Matching public source: tag `v0.1.1`. This build also contains parts that are not in the public repository, such as the 64-bit trial, the controller layer and its button icons, the code that places the performance panel in the game, the fix that keeps the graphics settings, and the fixes for RTSS and OBS.

The download includes no game executable, original game archives, saves or product keys.

The project drew the Xbox and PlayStation button icons. Their tables use texture names, dimensions and hashes read from the game. The icons contain no pixels from the game.
