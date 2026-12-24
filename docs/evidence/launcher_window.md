# Launcher window and options

This note describes the project's `tdur_launcher.exe` window, its settings
and the signed update workflow. These are new components of the project.

Code: `include/tdur/launcher/options.hpp`, `include/tdur/launcher/ui_model.hpp`,
`src/launcher/options.cpp`, `src/launcher/ui_model.cpp`,
`src/launcher/ui_window.cpp`, `src/launcher/launcher_main.cpp`.

## Window

- Drawn by the launcher with Win32, Direct2D and DirectWrite, sharp on every
  monitor (Per-Monitor V2 in the application manifest). No web view, no
  framework, nothing to install.
- One set of inputs for the keyboard, the mouse and XInput controllers: A or
  Enter selects, B or Escape goes back, LB/RB or Tab change page, Start
  plays, the D-pad or the left stick move the focus (with repeat). These
  bindings cover the launcher pages. Windows folder dialogs use their own controls.
- Pages: Home, Graphics, Gameplay, Controls, Preferences, What's new, About.
  The option that has the focus shows its explanation in a side panel, so
  that it reads with a controller, without hovering. With the mouse, a click
  on an option selects it and shows its explanation, the arrows beside the
  value change it, and the wheel moves the selection; rows scroll so that
  the selected one stays visible.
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
