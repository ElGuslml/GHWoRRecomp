# A game folder whose name is not plain ASCII

**Status: fixed on branch `fix/config-unicode-paths` (2026-12-04), not released.** Checked from three folders on this
PC: plain letters, `José Muñoz` and `新しいフォルダー`.

## Symptom

Two reports from players of 1.2.0:

- Nothing chosen in the launcher reached the game. The game ran on the Xenos path at 60 FPS in English, whatever the
  settings said. The game's log says:

  ```
  [error] Failed to parse config ...\ghwor_options.toml: File could not be opened for reading
  ```

  This happens when the game's folder has an accent or an ñ in its name, or Japanese on a Japanese Windows. One
  common case is a Windows user name with such a letter: the setup installs into `%LOCALAPPDATA%\Programs`, which
  contains that name.
- The game closed at its start (exit code `0xC0000409`) without writing a log. This happens when the folder's name has
  a character that Windows' "language for non-Unicode programs" lacks, for example a Japanese folder on a Spanish or
  English Windows.

## Cause

On Windows, `std::filesystem::path::string()` converts a path to the system's ANSI code page (1252 on a Western
Windows). The SDK gave that string to its TOML reader, which takes a narrow path as UTF-8. A path with an accent was
therefore not found, and the settings in `ghwor.toml` and `ghwor_options.toml` were ignored. A character the code page
lacks cannot be converted at all, so the conversion threw an exception and the game ended.

## Fix

- **The game:** `res/game.manifest`, merged by the linker into `GHWoRRecomp.exe`'s manifest, sets the process's code
  page to UTF-8 (`activeCodePage`, Windows 10 1903 and later). Every narrow path in the process (the SDK,
  NativeXRenderer, the game's code, the log file) then holds any folder name.
- **The SDK** (its change `next` on the branch): the config files are read through a UTF-8 path, and a file that cannot
  be read is logged and skipped. A log file that cannot be opened is also skipped, with an error on the other log
  outputs. The paths in the log lines are UTF-8. This alone fixes accents for the other games, which have no manifest
  yet.

It cannot be turned off.

## Before the fix

Move the whole `GHWoRRecomp` folder to a path with plain letters only (for example `C:\Games\GHWoRRecomp`) and start
the launcher from there.
