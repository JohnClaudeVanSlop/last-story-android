# The Last Story on Android

Play **The Last Story** (Wii, European version) on an Android handheld or phone, in 1080p or 1440p, at up to 60 FPS.

![Aiming the crossbow in the first boss fight, with the touch controls](pictures/touch-aiming.jpg)

It is not an emulator. The app takes your own copy of the disc and builds a program from it that your device runs directly.

> **You need your own disc.** The app contains none of the game's code, pictures, music or text. Please don't ask for the game here, and don't share it here.

This is a public beta. Nobody has finished the game with it yet. If something is wrong, please open an *Issue*.

## Touch controls made for this game

No controller needed. The buttons don't just say *A* or *ZL*, they show what they do:

- **Most icons are the game's own**, read from your disc copy. *A* changes with what you can do: a hand in the city, a crossbow while you aim.
- **ZL glows when the game wants you to look** at something.
- **Aim and shoot with one thumb:** hold *ZL*, then slide down to *A*.
- **The sticks appear where you put your thumbs.** The rest of the time the screen is free.
- **Move and resize every icon** as you like. The eye at the top hides them all, and they can go by themselves when you use a controller.

![Walking through the city with the touch controls](pictures/touch-city.jpg)

![The menu page for the touch controls](pictures/touch-menu.jpg)

## Will it run on my device?

| You need | |
|---|---|
| Android | 13 or newer |
| Graphics | a driver with Vulkan 1.3 |
| Free space | 7 GB, plus about 5 GB for the disc copy (you can delete the copy afterwards). 5 of the 7 GB can go on an SD card. |
| The game | a copy of your own **European** disc, `SLSP01`, as an `.rvz` file |

The US and Japanese versions don't work.

> **Only tested on the Retroid Pocket Duo (Qualcomm Q-7790, a relative of the Snapdragon 7 Gen 4) and the Retroid Pocket 6 (Snapdragon 8 Gen 2).** You can try any other device: the app turns none away, it only warns you at the start if something looks missing. It may work or not, and older chips such as the Snapdragon 865 or 870 may lack Vulkan 1.3. Please tell us how it went, good or bad.

## How to install

1. **Copy your disc.** You need a Wii that can run homebrew. The wiki of the Dolphin emulator has a [guide to copying your own discs](https://wiki.dolphin-emu.org/index.php?title=Ripping_Games). Dolphin can then turn the copy into an `.rvz` file: right-click the game in its list, then *Convert File*.
2. **Put the `.rvz` file on your device**, for example in the Downloads folder.
3. **Download the app** from the *Releases* page here, and open it to install it. Android asks whether you trust the source.
4. **Open the app** and tap *Choose the disc copy*. Pick your file.
5. **Wait.** The app takes the game out of your copy and builds its program. Building took 6 minutes on a Retroid Pocket 6 and 14 on a Retroid Pocket Duo. It happens once, and again after some updates of the app, but then without the disc copy. Keep the device on the charger and the page open. The device gets warm. If it is interrupted, it goes on where it stopped.

The game then starts by itself. All of this happens on your device, and nothing is sent anywhere.

## What it can do

- 1080p, or 1440p on fast devices
- 60 FPS in two ways, under *Graphics*, *Frame Rate*:
  - **Interpolated** (the setting at first): the game runs at its own 30, and frames are added in between.
  - **Native** (new, still being tested): the game itself runs at 60 and responds sooner. It needs a fast device; the Retroid Pocket 6 can do it. *Adaptive* goes back to interpolated where a place is too heavy. Cutscenes stay at 30.
- **widescreen** (new, *Graphics*, *Widescreen*, off at first): on a screen clearly wider than 16:9, as most phones have, you see more of the game at the sides instead of black bars. Only tested on a PC so far, never on a real phone, so please tell us how it looks.
- **Japanese voices and HD textures** (new, *Add-Ons*): see below
- aim by moving the device, together with the stick (*Gyro Aiming* in the menu)
- quick saves, next to the game's own saves
- a graphics driver of your own, on Snapdragon devices (*Graphics*, *Graphics Driver*)
- touch controls, or any controller you connect
- a menu in the game's style, opened with *Back* or the wheel at the top
- English, French, German, Spanish and Italian

### Japanese voices and HD textures

Neither comes with the app. If you have one of these, the app can put it in:

- the undub patch for this game (v1.2)
- an HD texture pack made for Dolphin, in its version with DDS files

Put the files you downloaded into a folder of their own, just as they are, and don't unpack them. Then open *Add-Ons* in the menu and choose that folder. The app finds what is in it and puts it in at the next start, once. The voices took about half a minute on a Retroid Pocket 6; the textures can take ten minutes or more. You need about 3 GB of free space for the voices and 11 GB for the textures, on the device or the SD card. Each can be turned on and off, and deleted again. Android doesn't let an app use the *Downloads* folder itself, so make a folder inside it.

The voices were added this way on a Retroid Pocket 6 and worked, but were only played for a short time. The textures were only tried on a PC so far, in ten places. How fast a device has to be for the textures is not known yet.

## What doesn't work yet

- Nobody has played this version from start to finish. The beginning is tested best; later parts were only visited in short tests.
- With *60 FPS Native* something may still move too fast, too slowly or too far. If you see that, tell us, and set *Frame Rate* to *60 FPS Interpolated*.
- Short stutters can happen when an effect appears for the first time.
- Building the game takes a while: 6 minutes on a Retroid Pocket 6, 14 on a Retroid Pocket Duo. Slower devices can take much longer, and with little memory it may fail.

Make a normal save in the game now and then, not only quick saves.

## Something is wrong?

Open an *Issue* here and tell us:

- your device and its Android version
- where in the game it happened, and what you saw
- what *Frame Rate* was set to, and whether *Widescreen*, *HD Textures* or *Japanese Voices* were on
- a screenshot, if you can

Please don't post game files.

## The source code

The code of the app is in the [`source`](source) folder, so you can check for yourself that none of the game's code, pictures, music or text is in it. There are lists we made by watching the game run, such as the names and places of its functions and the graphics settings it uses.

Help is welcome: open an *Issue* or a *Pull request*.

## Thanks

- **Samuele Voltan**, whose [wiikit](https://github.com/vs-sr-dev/wiikit) and PC port of The Last Story are what this app is built on.
- The people behind LLVM, Python, SDL, Termux and Dolphin. All licences are in the app, under *Licences*.

There is another Android port, [last_story_android_port](https://github.com/JS-linger/last_story_android_port) by JS-linger. It is for the **US** disc. Take the one that fits your disc.

Much of this port was written with the help of Claude, an AI.

## Licence

Our own work is free to use under the [MIT licence](LICENSE).

The Last Story belongs to its owners. This project is not made, supported or approved by Nintendo, Mistwalker or anyone else who made or sold the game.
