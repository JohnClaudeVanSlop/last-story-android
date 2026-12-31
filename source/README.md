# The source

What the app is built from. The game itself is not here: it is translated from your own disc copy.

| Folder | |
|---|---|
| `wiikit` | the toolkit by Samuele Voltan, with our changes: `recomp` turns the game's program into C++, `runtime` stands in for the Wii (graphics, sound, files, controllers) |
| `tools` | what is special to this game: its hooks (`tls.cpp`), names, lists of the graphics settings it was seen to use |
| `tools/true60` | True 60: the list of the game's instructions that count time by steps, and `patch60.py`, which corrects them in the C++ files |
| `tools/android/app` | the Android app: menus, touch controls, and the maker that builds the game on the device (`Maker.java`) |
| `tools/android/phone` | the disc reader and the translator, as they run on the device |

## How it works on the device

1. `phone.py` checks your `.rvz`, takes the files out and translates the game's program into 232 C++ files. `patch60.py` then changes 1,680 instructions in them, so that the game can also run 60 steps a second. At 30 they give the same numbers as before.
2. `Maker.java` compiles them with the clang that is in the app and links `libgame.so`.
3. `libmain.so`, the part that holds nothing of the game, loads it.

## Building it yourself

We build on Windows with PowerShell. These scripts are the ones we use, not a finished kit for others, and nobody has tried them on another computer yet. You need:

- Android SDK 35 and NDK 28.2, JDK 21, CMake, Ninja, Python 3
- [SDL 3](https://github.com/libsdl-org/SDL) for Android, the Khronos GL headers, [shaderc](https://github.com/google/shaderc) for the shader pack
- Termux packages for arm64: clang, lld, llvm, python and the libraries they need; `tools/android/kit.py` packs them
- the two system fonts of the Dolphin emulator (`font_western.bin`, `font_japanese.bin`)
- a speed profile recorded from the running game (`-Record`); without one leave `-fprofile-instr-use` out in `kit.py`

The order: `kit.py` makes `kit.zip`, CMake with `-DSPLIT=ON` and `tools/true60/t60android.cmake` makes `libmain.so`, `apk.ps1 -Kit` packs the app.

If something is missing, open an *Issue*.

The tables of the Wii's disc keys are left out. An `.rvz` made by Dolphin holds its data decrypted, so they are not needed.
