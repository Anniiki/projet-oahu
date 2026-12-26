# Launcher window and options

This note describes the project's `tdur_launcher.exe` window, its settings
and the signed update workflow. These are new components of the project.

Code: `include/tdur/launcher/options.hpp`, `include/tdur/launcher/ui_model.hpp`,
`src/launcher/options.cpp`, `src/launcher/ui_model.cpp`,
`src/launcher/ui_window.cpp`, `src/launcher/ui_art.cpp`,
`src/launcher/play_history.cpp`, `src/launcher/game_log.cpp`,
`src/launcher/test_report.cpp`, `src/launcher/wheel_page.cpp`,
`src/launcher/launcher_main.cpp`.

## Window

- Drawn by the launcher with Win32, Direct2D and DirectWrite, sharp on every
  monitor (Per-Monitor V2 in the application manifest). No web view, no
  framework, nothing to install.
- One set of inputs for the keyboard, the mouse and XInput controllers: A or
  Enter selects, B or Escape goes back, LB/RB or Tab change page, Start
  plays, the D-pad or the left stick move the focus (with repeat). These
  bindings cover the launcher pages. Windows folder dialogs use their own controls.
- Pages: Home, Graphics, Gameplay, Controls, Wheel, My games, Preferences,
  What's new, About.
  The option that has the focus shows its explanation in a side panel, so
  that it reads with a controller, without hovering. With the mouse, a click
  on an option selects it and shows its explanation, the arrows beside the
  value change it, and the wheel moves the selection; rows scroll so that
  the selected one stays visible.
- Home shows a picture, Play and the last car driven, the news, the update
  row, the play time of the last seven days, the last game, and the state of
  the game copy, the controller and the Discord status. Only Play and the
  update row take the focus. The Discord line answers a click; a controller
  finds the same setting in Preferences.
- The picture and the mark are drawn by the code (`ui_art.cpp`): no image
  file, nothing from the game. The icons of the pages are those of the
  Windows font "Segoe MDL2 Assets".
- Two links, the project's Discord and its page on GitHub, open in the
  user's browser and only when asked: at the foot of the page list, and as
  rows of the About page for a controller. In a window too short for them,
  they stay on the About page only.
- The games played are kept in `etat\parties.json`, on this computer only:
  start, length and last car, the four hundred most recent, and a total. A
  game counts from the moment the player mode names it until its session
  ends, if it lasts a minute or more. The car is the last one the mod
  published while driving. A file that cannot be read again is left alone
  and nothing is recorded until it is set aside.
- My games lists the sessions kept in `joueur\sessions` (thirty), the last one
  first, with how each ended: normally, crashed, froze, did not start,
  stopped unexpectedly, or interrupted without a record. Opening one shows
  its log, time since the start first, the trouble in another colour, and
  can keep the trouble alone. Trouble is read from the event's name, by whole
  words; the refusals and steps that every normal game writes are not
  counted, and stay in the whole log.
- Two files are written only when asked, in `etat\rapports`, and never sent:
  the log of one game, and the test report (version, computer, options, last
  sessions, Shift+F9 measures, the wheel's setup, trouble, minutes and wheel
  lines of the last game, then up to 60 of each for the two games before
  it). Both leave out
  folders, file names, the user's and the computer's names: a log line is cut
  at the first word that holds a folder, and only `[file]` remains of a path.
- The title bar takes the colour of the page (Windows 11), or the dark bar
  of Windows 10; a high-contrast theme keeps its own colours.
- One window per installation; the first size never exceeds the work area
  of the screen.
- The launcher follows the first supported language in the Windows
  preference list unless the player overrides it.

## Options

- Each option has a default and a list of supported targets (including
  the PC 1.66 A game with the mod): available, available when the
  installed mod reports support, coming, impossible (HDR output, DLSS and
  FSR, ray tracing on the original Direct3D 9 renderer) or not applicable.
- An option that does not work on the target is greyed with its reason,
  never shown as active. Options that act through the player mode stay
  greyed whenever Play is unavailable ("Applies once Play is available"). While the
  game runs, the game's options are greyed ("comes back when it closes");
  the launcher's preferences stay available.
- Values are kept in `etat\options.json` (schema 1). Members this version
  does not know are kept when they hold a short string, so that a version
  restored after a rollback does not erase the settings of a newer one;
  other members are ignored. A file that cannot be read or understood is
  renamed aside (`options-illisible-<time>.json`), never written over.

## Updates in the window

- Checked when the window opens (preference) and on demand; notes of the
  verified manifest shown before installing; downloaded and applied at once
  by default (preference: ask first), with the progress on the status line.
- No update is applied while the installed version is on trial: on trial,
  the window looks for updates only after writing its health file, and
  applies one once the bootstrap has confirmed the version.
- After the switch, the launcher restarts through the bootstrap into the new
  version. When the bootstrap comes back from a version that did not start,
  the window says so ("Update X did not start: version Y restored") until a
  newer release is offered; a refused release never replaces the version
  and notes shown.
- Closing the window stops a download at its next block or during a wait
  between attempts; the installation stays as it was.

## Refused or incomplete game folder (0.1.3)

- A game program of another size than the original 1.66 A (repack or mod pack)
  is refused as soon as the folder is chosen, with the size found and the size
  expected. The player mode still checks the full digest at launch.
- An installation without `binkw32.dll`, `dbghelp.dll`, `msvcr71.dll` or
  `paul.dll` is accepted with a warning. The list comes from one official
  installation, and another edition may differ.
- In both cases, a folder chosen from the home page is shown on the Gameplay
  page before anything is prepared. This path has no automatic test.
