# Projet Oʻahu | Player FAQ (0.1.2)

Use this FAQ with the [Player Guide](PLAYER-GUIDE.md) for the controller preview. We checked preparing, playing and removing separately with test tools, not yet with the launcher's own buttons in one run.

## 1. I only extracted ProjetOahu.exe. Why won’t it start?

Extract the **whole archive** into a new folder outside your game. Keep the files together and run `ProjetOahu.exe` from there. You need your own unmodified PC copy of Test Drive Unlimited 1.66 A, x64 Windows and 13 GB free on a local drive (the game copy itself uses about 8 GB).

The project drew the Xbox and PlayStation button icons. Their tables use texture names, dimensions and hashes read from the game. The icons contain no pixels from the game.

If the launcher finds several copies, choose the original game folder when you select **Prepare the game**. If it refuses the folder, note the exact reason before trying again.

## 2. Why does the launcher ask me to prepare the game again?

Leave `joueur` in place. The first time, **Prepare the game** makes a separate game copy. If the launcher later reports damage, use the same button to rebuild that copy from the original. This is designed to keep your progress.

If the same message returns, save the wording and report it. Passing the version check alone cannot tell you whether every original game file is intact.

## 3. My latest drive is missing. Which saves am I looking at?

Start the original game for your usual saves. Open **Projet Oʻahu** for your preview saves. Once you have played with the preview profile, playing the original game will not update it.

| What you want | Where to look |
| --- | --- |
| Your regular saves | Open your Windows **Documents** folder, then `Test Drive Unlimited\savegame`. |
| Your preview saves | Open `joueur\documents\Test Drive Unlimited\savegame` in the installed ProjetOahu folder. |
| Earlier copies of changed preview saves | Open a dated folder in `joueur\generations`, then `savegame`. A new copy can appear before a session if your saves have changed. |
| Saves mentioned in a warning about a different location | If a warning names a folder, follow it. Otherwise check the dated folders under `joueur\hors-documents` for `savegame`. These saves are not loaded automatically. |

Paste `%LOCALAPPDATA%\ProjetOahu` into File Explorer first. If the launcher is elsewhere, right-click its desktop shortcut and choose **Open file location**. The download folder can be different.

If your preview profile is empty, check whether you already had regular saves when you first prepared the game.

Before preparation, make sure the save files listed in Documents are available on this PC. Keep both sets of saves intact.

## 4. Can I remove the preview and keep my progress?

Close the game and launcher. Open Windows Settings, go to **Apps**, find **Projet Oʻahu** and choose **Uninstall**.

To keep progress, leave **kept** selected. If the option shows **removed**, select it once to switch back. Then choose **Uninstall Projet Oʻahu** and note the folder shown at the end. Your preview progress stays separate from your regular saves.

If removal stops, keep `joueur` intact and note the message. Avoid deleting the entire installation folder by hand.

## 5. The game froze or closed. What should I save first?

If the game freezes, wait about a minute if you can. The preview may save a report. When you reopen the launcher, copy the message below **Play**. If none appears, note the time and what happened. Find the logs under **Preferences** > **Open the logs folder**.

- If the game started, look for the matching folder in `joueur\sessions`. Check the time before choosing a folder.
- If you cannot open the launcher, look in `etat\journaux` inside the installation.

Open a project issue as described in the Player Guide. Attach the file made by **Preferences** > **Create a test report**, once you have read it.

- Windows version, release version and controller model
- Last step that worked and the first step that failed
- Expected result, actual result and exact message
- Whether it happens every time and whether you have seen it in the original game
- For a driving issue, the location, event and what you saw just before it happened

Remove names and personal paths from anything you share. A crash file can include private details from memory. Leave it out of a public report.

## 6. Which problems are still open?

- In an earlier test on one PC, the game crashed when starting a new game after creating a profile. A similar crash had occurred without the mod. We could not determine the cause at the time. It did not happen in our new game with release 0.1.0. Tell us if you were creating a profile or loading one.
- We still need to check PlayStation controllers and switching controllers in the game. Steering wheels and force feedback are new in this release, and no real wheel has been tried yet.
- If the map gets stuck loading or traffic stutters, say which one you saw and whether the rest of the picture kept moving. There is no confirmed general fix for traffic stutter in this release.
