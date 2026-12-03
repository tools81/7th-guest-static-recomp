The 7th Guest (CD-i) - static recompilation for Windows
=======================================================

This program runs the Philips CD-i release of The 7th Guest (USA, disc 1)
natively on Windows 10 or later. The game itself is not included: you need
your own disc image (.cue and .bin, raw 2352-byte sectors).

Getting started
---------------
Installer:  setup asks for the folder that holds your disc image.

Portable zip:  unzip anywhere you can write to and run t7g.exe. The first
time, it asks for the folder that holds your disc image. You can also put
the .cue/.bin in a "rom" folder next to t7g.exe.

Everything the program writes stays in its own folder:
  saves\         game saves (NVRAM), quicksaves, settings, log
  t7g.ini        where your disc image is, and update_check=0 to turn off
                 the update check
Nothing is written to AppData or the registry (the installer only adds its
uninstall entry and shortcuts). To move the game, move the whole folder.

Controls
--------
  Arrow keys / left stick / d-pad   move the hand (Shift: faster)
  Z, Space, A / pad A               button 1 (select)
  X, Ctrl, S / pad B or Y           button 2
  C, Enter / pad X or Start         both buttons
  F2                                quicksave to the current slot
  F3                                next quicksave slot (1-10)
  F4                                load the current slot
  F7                                run-ahead on/off (less input lag)
  F8                                motion smoothing on/off (movies at 60 fps)
  F9                                aspect ratio
  F10                               filter: sharp, smooth, CRT, nearest,
                                    Cartoon HD, Cartoon HD+
  F11 or Alt+Enter                  fullscreen
  Tab (hold)                        fast forward
  Esc                               quit

Quicksaves are files in saves\ (quicksave_01.sav ... quicksave_10.sav).
They capture the whole machine, but not the game's own save slots, which
loading a quicksave leaves as they are. Quicksaves only load in the version
that made them.

Updates
-------
When the game starts it checks for a newer version online and offers to
install it. Your saves, quicksaves and settings are kept (quicksaves from an
older version will not load in the new one). Set update_check=0 in t7g.ini
to turn this off.
