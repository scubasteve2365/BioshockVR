# BioShock Remastered VR

<p align="center"><img src="docs/cover.png" alt="BioShock Remastered VR" width="480"></p>

Play BioShock Remastered (Steam, now called BioShock: Legacy Edition) in VR: real stereo 3D in first person, seated, with a gamepad. Both eyes are drawn from the same moment of the game, so there is no alternate-eye shimmer and no warping. The game keeps its normal speed at any headset rate.

**Download:** see [Releases](../../releases).

**Support:** this mod is free. If you enjoy it, you can [buy me a coffee](https://buymeacoffee.com/scubasteve2365).

## What you need

- BioShock Remastered on Steam (app 409710), with the update of December 2026. Other stores are not tested.
- A PC VR headset with a 32-bit OpenXR runtime, because the game is a 32-bit program. Two have been tested:
  - SteamVR, on a Pimax
  - Virtual Desktop (VDXR), on a Meta Quest 3
- A gamepad. There are no motion controls. Xbox pads work as they are.
- **PS5 DualSense: support added, but not tested with a real controller.** If the mod menu doesn't open, press **Insert** on the keyboard, and please open an issue with your mod log (`BioShockVR.log`, next to `BioshockHD.exe`) and whether you use USB or Bluetooth. Over Bluetooth the pad may not vibrate.

## Install

1. Unzip the release anywhere. Keep the bat file and the `files` folder together.
2. Double click `Install BioShock Remastered VR.bat` and type 1. It finds the game through Steam and checks every file it copies.
3. Start SteamVR or connect Virtual Desktop, then start the game from Steam. VR starts by itself.

To update, run the bat file of the new version and type 1. Your settings stay.

To uninstall, run the same bat file and type 2. No game files are changed.

If another mod already uses `xinput1_3.dll` in the game folder, the installer renames it to `xinput1_3_chain.dll` and both keep working. Uninstall puts it back.

The mod is not signed, so Windows may warn you about the bat file. It is plain text, so you can read it first. Windows Smart App Control can block unsigned mod files; if it is on and the game stays flat, that is the likely cause.

## Settings

Hold both stick clicks (L3 and R3) for half a second, or press **Insert** on the keyboard. The same opens and closes the menu. The game gets no input while it is open.

| | Xbox | PlayStation | Keyboard |
|---|---|---|---|
| Open or close | hold both stick clicks | hold L3 and R3 | Insert |
| Choose and change | D-pad or left stick | D-pad or left stick | arrow keys |
| Select | A | Cross | Enter |
| Back | B | Circle | Esc |
| Other tab | LB, RB | L1, R1 | Page Up, Page Down |

Every row explains itself at the bottom of the menu, and every change is saved at once in `BioShockVR.ini`, next to `BioshockHD.exe`.

### General

![General tab](docs/menu-general.png)

| Setting | What it does |
|---|---|
| Recenter | Puts the view, the HUD and the menu in front of you again. Your headset's own recenter does the same. |
| HUD mode | Fixed (default): the HUD stands still in the room. Follows Head: it moves with your head. |
| Aim mode | Traditional controls (default): the right stick aims and turns, your head only looks around. Head Aim: the weapon points where you look. |
| Decoupled pitch | Off (default): aiming up and down also tilts the view, as in the normal game. On: it moves only the weapon and the crosshair, and the world stays level. |
| World scale | How big the world feels. 60% is the default. Lower is smaller, higher is bigger. |
| Take snapshot | Saves both eyes and the HUD as pictures in `Build\Final\vrlab_snaps`, three seconds after you press it. Handy for bug reports. |

### Graphics

![Graphics tab](docs/menu-graphics.png)

| Setting | What it does |
|---|---|
| Resolution | Sharpness of each eye. 100% (default) is the size your headset asks for. Takes effect at the next start of the game. |
| Smooth edges | On, sharper (default): smooths jagged edges, then sharpens the picture a little. On: only smooths. Off: the game's own Antialiasing setting counts. |
| Load VR baseline settings | Puts the game's graphics back to what the mod starts with. |
| Load best VR performance | The same, with moving shadows, the glow around lights and Smooth edges off, for the highest frame rate. |

### Comfort

![Comfort tab](docs/menu-comfort.png)

| Setting | What it does |
|---|---|
| View forward, View height | Move your eyes from the recentered place. 0 is the normal place. |
| Snap turn | Off by default. Turns you in steps. Only works with Aim mode on Head Aim. |
| Turn speed | How fast the right stick turns you. 80% is the default, 100% is the game's own speed. |
| Head bob | Off (default) keeps the view steady while you walk. On is the normal game. |
| Diving helmet | How the helmet you wear late in the game looks: wide enough for both eyes (default), as the game made it, or hidden. |

### HUD

![HUD tab](docs/menu-hud.png)

Size and place of the whole HUD, or of one part at a time. Choose the part in the first row. A part can also be hidden.

### Mod Menu

![Mod Menu tab](docs/menu-modmenu.png)

| Setting | What it does |
|---|---|
| Size and position rows | Where this menu stands and how big it is. |
| Picture | How the HUD and menus are shown. Auto (default) picks Steady with Virtual Desktop and Panel with everything else. If they smear or lean when you turn your head, choose Steady. |
| Controller | Which button names the menu shows. Auto (default) follows the controller you use. |
| Menu sounds | How loud the menu's own clicks are, or Off. |

## Optional: HD textures

The VR mod works with the game's own textures and with the HD Texture Pack for BioShock Remastered. The pack is not part of this mod: get it from its own page. It makes walls, floors and props sharper when you stand close to them.

The game normally skips very large textures. This mod lifts that limit, so the pack's largest textures load without any extra plugin.

You need about 35 GB of free space while installing, and the [.NET 10 Desktop Runtime (x64)](https://dotnet.microsoft.com/download/dotnet/10.0).

1. From the [HD Texture Pack page](https://www.nexusmods.com/bioshock/mods/54?tab=files) download **V1.1 Light** and **V1.1 Expanded Buffer**. Not the main file.
2. Download the [TFC Installer](https://www.nexusmods.com/site/mods/588), 2.6.1.0 or newer. Unzip all three.
3. Close the game and start `TFCInstaller.exe`. Click **Game folder** and choose the `BioShock Remastered` folder.
4. Click **Mod folder**, choose the unzipped **Light** folder, then click **Update Bioshock Remastered**. Wait for "Updated ... file(s)".
5. Do the same with the **Expanded buffer** folder, always after Light.

To go back, click **Uninstall all** in the TFC Installer. Do that too if you remove the VR mod but keep playing: without the higher limit the pack's largest textures look blurry. (Or install [BioshockStreamLimit](https://www.nexusmods.com/bioshock/mods/228), which lifts the limit on its own.) Steam's "Verify integrity of game files" also removes the pack.

## Performance tips

- SteamVR: in Settings, Video, Per-application video settings, set the game's Throttling Behavior to Fixed at your refresh rate, and Motion Smoothing off.
- In the mod menu, Graphics tab: Load best VR performance, then a lower Resolution if you need more.

## Good to know

- The mod switches off a few of the game's effects that don't suit VR: distortion, reflections, water ripple and bloom. All but bloom can be turned on again in the game's own graphics options.
- With any gamepad, the game's own map page leaves its button pictures blank. It does the same without the mod.
- If VR does not start, the game runs flat and a message on the monitor says why.
- After a game update the mod checks itself. A part that no longer fits is switched off, and the log and the menu say so.
- Found a problem? Open an issue and attach `BioShockVR.log` from `Build\Final` in the game folder, right after it happened.

## Building from source

Visual Studio 2022 build tools and CMake, always as a 32-bit build. Unpack the [OpenXR loader 1.1.65](https://github.com/KhronosGroup/OpenXR-SDK-Source/releases) for Windows and give its folder as `OPENXR_DIR`:

```
cmake -S mod -B build/cmake -A Win32 -DOPENXR_DIR=C:/path/to/openxr_loader
cmake --build build/cmake --config Release
```

The source is in `mod`.

## Credits

Made by scubasteve2365. MIT licence.

- Dear ImGui (MIT), MinHook (BSD 2-clause), Jost font (SIL OFL), Khronos OpenXR loader (Apache 2.0).
- BioshockStreamLimit by Ivan Motiienko (MIT): where the game keeps its texture size limit.
- Notes by VR-Stereo-Hub (bioshock-trilogy-vr, MIT) were read as leads. No code was used.
- The mild sharpening follows the idea of AMD's Contrast Adaptive Sharpening.
- PlayStation controller report layouts: facts from SDL and the Linux hid-playstation driver. No code was used.

A fan mod, not made or approved by 2K or Irrational Games.
