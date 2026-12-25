# Projet Oʻahu player preview 0.1.2

Steering wheels, pedals and shifters, sharper roads, and a faster direct renderer. Bring your own PC copy of Test Drive Unlimited 1.66 A. If you have 0.1.1, the launcher updates itself when it opens.

### What changes for you

- **Steering wheel, pedals and shifter.** Open the new **Wheel** page in the launcher and choose **Set up my wheel**. It asks for each control in turn: steering, throttle, brake, then what you have among clutch, handbrake, paddles, H-pattern shifter and buttons. Separate USB pedals and shifters work together. With an H-pattern shifter, you change gears yourself, with the clutch if you set one up. Your saved profile is not changed, and your controller and keyboard keep working.
- **Force feedback.** Your wheel receives the forces the game computes for the car. Choose the strength on the **Wheel** page. It starts at 30%, on purpose.
- **Sharper roads.** Texture filtering is now 16x by default. Choose 8x, 4x or the game's own in **Graphics** > **Texture filtering**.
- **My games.** A new launcher page lists your last games, how each one ended, and its log. **Preferences** > **Create a test report** writes one text file you can read, then attach to a problem report. Nothing is sent.
- **Whole button pairs.** LT+RT and LB+RB are no longer cut off in the garage and on the map.

### Trials, off by default

- **Direct D3D12 renderer: much faster.** Our own graphics code now runs on a second processor thread, while the original game makes all its graphics calls on one. On our test PC, on the same straight road without a frame cap, it went from 120 to 179 frames per second. This is one run of each, on one PC with an AMD card, so your gain will differ. Turn it on in **Graphics** > **Direct D3D12 rendering (trial)**. The first start prepares it from your own copy of the game: allow about a minute and a half and 170 MB. If anything fails, the game starts with the usual renderer.
- **64-bit version.** A first look at the game we are rebuilding: free drive on a copy of your profile. No races, no dealers, and nothing is saved.

### Steering wheels: please read this first

**No real wheel has been tried yet.** We drove in the game with a simulated wheel: steering, pedals, clutch, H-pattern shifter and paddles. Force feedback was checked with simulated devices only.

- Keep your hands off the rim the first time the car appears on the road. If the wheel pulls hard, pause the game or unplug the wheel, then lower the strength.
- Set your wheel to **PC mode**. A wheel in Xbox mode is not found by the setup.
- Stopping without the clutch stalls the engine, as in the game.

### How we tested it

Three sessions with the exact files of this release, on one Windows 11 PC with an AMD card, on a test profile, with captures reviewed one by one:

- **Full tour with a simulated Xbox controller, usual renderer:** home, garage, car interior, road, radio, windows, map, GPS target, race start, driving, pause, options and QUIT. OBS game capture showed the right picture.
- **The same tour with the direct D3D12 renderer:** no visible difference in the picture. At the same moment of the same race, the panel showed 73 frames per second with the usual renderer and 159 with the direct one, with a cap at 160.
- **Simulated wheel with pedals and H-pattern shifter, direct renderer:** pulling away, stalling and restarting, second gear, reverse, unplugging and replugging.

The game closed normally each time and the original saves were unchanged.

These are our own tests. No player has tried this build yet.

### Still to be checked in game

- Every real steering wheel, pedal set, shifter and force feedback.
- The direct D3D12 renderer on NVIDIA and Intel cards, and switching windows while it runs.
- Physical controllers and vibration with this exact build, and PlayStation controllers with their button prompts.
- Variable refresh rate on real G-SYNC and FreeSync displays.
- RTSS and Xbox Game Bar overlays with this build. They were last checked with 0.1.0.
- OBS capture and overlays in the windowed and exclusive full screen modes.

### Install

Requires x64 Windows. Designed for Windows 10 (version 1703 or later) and Windows 11. Our in-game tests so far were on Windows 11 only. You need an unmodified PC copy of Test Drive Unlimited 1.66 A and 13 GB free on a local drive (the game copy itself uses about 8 GB).

1. Download the launcher ZIP listed below. You do not need the source code.
2. Extract the **whole archive** into a new folder outside the game folder. Keep all the files together.
3. Double-click `ProjetOahu.exe` in the extracted folder.
4. Choose **Prepare the game**. If asked, select your original game folder. The launcher makes a separate copy. The first time, it copies the game saves available locally in Windows Documents into your preview profile. If it finds none, you start with an empty profile.
5. Connect your controller, or set up your wheel on the **Wheel** page, and choose **Play**.

Your preview progress stays separate. To go back, close the preview and start your original game as usual. To remove the preview, close the launcher and choose **Projet Oʻahu** > **Uninstall** in Windows **Apps**. Leave progress set to **kept**. See the Player Guide for save locations.

Windows may warn you because the programs have no Windows publisher signature. Check that you downloaded the archive from the project’s release page. If Windows blocks it, stop and note the exact message. The launcher's separate check verifies updates from the project.

### Discord

If Discord is running, your friends can see what you do in the game and which car you drive. To turn this off, choose **Preferences** > **Discord status** > **Off**.

### Updates

By default, the launcher checks for updates when it opens. It installs them automatically while the game is closed. To approve each update first, choose **Preferences** > **Install updates** > **Ask me**. If a new launcher fails its startup check, it may restore the previous version. This can take several attempts and requires the previous version to be available.

### Known issues

- With the usual renderer, the game itself still limits the frame rate on fast PCs. The performance panel (**F9**) says so.
- The performance panel does not appear in OBS game captures. The game itself is captured normally.
- On an existing profile, choosing another game language in the launcher may have no effect.
- **Binding a key** in the options still shows a mouse icon.
- There is no confirmed general fix for traffic stutter.

### Report a problem

Choose **Preferences** > **Create a test report** and attach the file. It holds your hardware, your options, your wheel setup, how your last games ended, the troubles of the last one and one line per minute of it (frame rate, game mode, car). It leaves out names, folders and serial numbers. Read it before you post it. For stutter, press **Shift+F9** when it happens: the measure joins the report.

Keep crash files private. They can contain personal information.

Open a [project issue](https://github.com/Anniiki/projet-oahu/issues).

### Files

- `ProjetOahu-0.1.2-windows.zip` contains the launcher and mod.
- Use `SHA256SUMS.txt` to check that your download matches the published files.
- Matching public source: tag `v0.1.2`. This build also contains parts that are not in the public repository, such as the 64-bit trial, the controller and wheel layers in the game, the button icons, the code that places the performance panel in the game, the fix that keeps the graphics settings, and the fixes for RTSS and OBS.

The download includes no game executable, original game archives, saves or product keys.

The project drew the Xbox and PlayStation button icons. Their tables use texture names, dimensions and hashes read from the game. The icons contain no pixels from the game.
