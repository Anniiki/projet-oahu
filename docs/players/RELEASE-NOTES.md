# Projet Oʻahu player preview 0.1.3

## [Download Projet Oʻahu 0.1.3 for Windows](https://github.com/Anniiki/projet-oahu/releases/download/v0.1.3/ProjetOahu-0.1.3-windows.zip)

**This ZIP is the only file you need.** The other files in the list below are for the launcher's automatic updates. If you already have the launcher, it updates itself when it opens.

**Your game must be the original, unmodified 1.66 A.** Its `TestDriveUnlimited.exe` is 16,797,696 bytes. Repacks and mod packs such as Platinum use a different file, even if the menu shows 1.66 A, and the launcher refuses them.

### What changes for you

- **"Could not write license data!" should be gone.** The likely cause: our file protection refused one of the ways the game saves its own activation. It now lets the game save that file. Your original game folder and saves stay protected. We could not reproduce the message on our test PC, so please tell us if you still see it. You still activate the game with your own key.
- **The brightness slider works.** In the earlier previews, **Options** > **Video** > **Brightness** had no effect and the picture was darker than intended. The game now looks a little brighter by default. Move the slider if you prefer it darker.
- **Direct D3D12 renderer: less waiting.** Its two threads now wait for each other less often. In our back-to-back tests on one PC with an AMD card, it gave more frames per second each time, but the gain varied, so yours will differ. It is still a trial, off by default: **Graphics** > **Direct D3D12 rendering (trial)**.
- **The launcher explains a refused game.** If the game program in the folder you choose is not the original one, it says so at once, with the size it found and the size it expects. If one of the original DLL files is missing, it names it. Add it to your game folder, and the next launch copies it.
- **New option: view distance.** **Graphics** > **View distance** keeps objects and their detail visible farther away. It is off by default because it is costly: at 2 times, our test PC lost almost half its frame rate, and we saw little difference on the wooded road we tried.
- **Fuller test report.** It now covers your last three games instead of one.
- **Wheel page.** Leaving it should no longer wait for a slow wheel driver.

Thank you to the first player who tried 0.1.2 and told us what went wrong.

### Steering wheels: please read this first

**No real wheel has been tried yet**, only a simulated one.

- Keep your hands off the rim the first time the car appears on the road. If the wheel pulls hard, pause the game or unplug the wheel, then lower the strength.
- Set your wheel to **PC mode**. A wheel in Xbox mode is not found by the setup.

### How we tested it

Four sessions with the exact files of this release, on one Windows 11 PC with an AMD card, on a test profile, with captures reviewed one by one:

- **Full tour with a simulated Xbox controller, default renderer:** home, garage, car interior, road, radio, windows, map, GPS target, race start, driving, pause, options and QUIT.
- **The same tour with the direct D3D12 renderer:** no visible difference in the picture. While driving in the same race, the panel showed 74 frames per second with the default renderer and 159 with the direct one, with a cap at 160.
- **Simulated wheel with pedals and H-pattern shifter, direct renderer:** pulling away, stalling and restarting, reverse, unplugging and replugging. Second gear went in, but only with the car nearly stopped against a tree: no gear change at speed was seen with this build.
- **OBS game capture, default renderer:** right picture at home, on the road, on the map and after a race.

The game closed normally each time and the original saves were unchanged. The brightness slider was tried in both renderers with test builds of this version.

These are our own tests. No player has tried this build yet.

### Still to be checked in game

- The "Could not write license data!" fix, on a computer that showed the message.
- Every real steering wheel, pedal set, shifter and force feedback.
- The direct D3D12 renderer on NVIDIA and Intel cards, and switching windows while it runs.
- Physical controllers and vibration with this exact build, and PlayStation controllers with their button prompts.
- Variable refresh rate on real G-SYNC and FreeSync displays.
- RTSS and Xbox Game Bar overlays with this build. They were last checked with 0.1.0.
- OBS capture with the direct renderer, and in the windowed and exclusive full screen modes.

### Install

Requires 64-bit Windows. Designed for Windows 10 (version 1703 or later) and Windows 11. Our in-game tests so far were on Windows 11 only. You need an unmodified PC copy of Test Drive Unlimited 1.66 A and 13 GB free on a local drive (the game copy itself uses about 8 GB).

1. Download the launcher ZIP with the link at the top of this page. You do not need the source code.
2. Extract the **whole archive** into a new folder outside the game folder. Keep all the files together.
3. Double-click `ProjetOahu.exe` in the extracted folder.
4. Choose **Prepare the game**. If asked, select your original game folder. The launcher makes a separate copy. The first time, it copies the game saves available locally in Windows Documents into your preview profile. If it finds none, you start with an empty profile.
5. Connect your controller, or set up your wheel on the **Wheel** page, and choose **Play**.

Your preview progress stays separate. To go back, close the preview and start your original game as usual. To remove the preview, close the launcher and choose **Projet Oʻahu** > **Uninstall** in Windows **Apps**. Leave progress set to **kept**. See the [Player Guide](https://github.com/Anniiki/projet-oahu/blob/main/docs/players/PLAYER-GUIDE.md) for save locations.

Windows may warn you because the programs have no Windows publisher signature. Check that you downloaded the archive from the project's release page. If Windows blocks it, stop and note the exact message. The launcher checks the signature of its own updates before it installs them.

### Discord

If Discord is running, your friends can see what you do in the game and which car you drive. To turn this off, choose **Preferences** > **Discord status** > **Off**.

### Updates

By default, the launcher checks for updates when it opens. It installs them automatically while the game is closed. To approve each update first, choose **Preferences** > **Install updates** > **Ask me**. If a new launcher fails its startup check, it may restore the previous version. This can take several attempts and requires the previous version to be available.

### Known issues

- With the default renderer, the game itself still limits the frame rate on fast PCs. The performance panel (**F9**) says so.
- The performance panel does not appear in OBS game captures. The game itself is captured normally.
- On an existing profile, choosing another game language in the launcher may have no effect.
- With a controller, **binding a key** in the options still shows a mouse icon.
- There is no confirmed general fix for traffic stutter.

### Report a problem

Choose **Preferences** > **Create a test report** and attach the file. It holds your hardware, your options, your wheel setup, how your last games ended, the troubles of your last three games and a summary with one line per minute (frame rate, game mode, car). It leaves out names, folders and serial numbers. Read it before you post it. For stutter, press **Shift+F9** when it happens: the measure joins the report.

Keep crash files private. They can contain personal information.

Open a [project issue](https://github.com/Anniiki/projet-oahu/issues).

### Files

- `ProjetOahu-0.1.3-windows.zip` contains the launcher and mod.
- Use `SHA256SUMS.txt` to check that your download matches the published files.
- Matching public source: tag `v0.1.3`. This build also contains parts that are not in the public repository, such as the 64-bit trial, the controller and wheel layers in the game, the button icons, the code that places the performance panel in the game, the fix that keeps the graphics settings, the view distance, the program that copies the game, the brightness for the default renderer, and the fixes for RTSS and OBS.

The download includes no game executable, original game archives, saves or product keys.

The project drew the Xbox and PlayStation button icons. Their tables use texture names, dimensions and hashes read from the game. The icons contain no pixels from the game.
