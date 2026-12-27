BioShock Remastered VR
VR mod for BioShock Remastered (Steam, now called BioShock: Legacy Edition).
Real stereo 3D in first person, seated, with a gamepad.
This mod is free. If you enjoy it, you can buy me a coffee: https://buymeacoffee.com/scubasteve2365

You need
- The game on Steam (app 409710), with the update of December 2026. Other stores are not tested.
- A PC VR headset with a 32-bit OpenXR runtime. Tested with SteamVR (Pimax) and Virtual Desktop (Meta Quest 3).
- A gamepad. There are no motion controls. Xbox pads work as they are.
- PS5 DualSense: support added, but not tested with a real controller. If the mod menu doesn't open, press Insert on the keyboard, and please open an issue with your mod log (BioShockVR.log, next to BioshockHD.exe) and whether you use USB or Bluetooth. Over Bluetooth the pad may not vibrate.

Install
1. Unzip this folder anywhere. Keep the bat file and the "files" folder together.
2. Double click "Install BioShock Remastered VR.bat" and type 1.
If another mod already uses xinput1_3.dll in the game folder, the installer renames it to xinput1_3_chain.dll and both keep working.

Play
1. Start SteamVR or connect Virtual Desktop.
2. Start the game from Steam. VR starts by itself.

Settings
Hold both sticks in for half a second to open the VR settings menu, or press Insert on the keyboard. The game gets no input while it is open. LB and RB (Page Up and Page Down) switch tabs. Up and down choose a setting, left and right change it, A (Enter) selects, B (Esc) closes. On a DualSense: L1 and R1, Cross, Circle. Every row explains itself at the bottom of the menu, and every change is saved at once.
- General: Recenter, HUD mode, Aim mode (traditional controls or Head Aim), Decoupled pitch, World scale, Take snapshot.
- Graphics: Resolution (next start of the game), Smooth edges, Load VR baseline settings, Load best VR performance.
- Comfort: View forward, View height, Snap turn, Turn speed, Head bob, Diving helmet.
- HUD: size and place of the whole HUD or of each part.
- Mod Menu: size and place of the menu, Picture, Controller (button names), Menu sounds.

Optional: HD textures
The mod works with the game's own textures and with the HD Texture Pack for BioShock Remastered (not included). The steps are in the README on the mod's GitHub page. Use the pack's Light file, then its Expanded Buffer file. No extra plugin is needed.

Uninstall
Double click "Install BioShock Remastered VR.bat" and type 2. No game files are changed by this mod.

Performance tips
- SteamVR: in Settings, Video, Per-application video settings, set the game's Throttling Behavior to Fixed at your refresh rate, and Motion Smoothing off.
- In the mod menu, Graphics tab: Load best VR performance, then a lower Resolution if you need more.

Good to know
- With any gamepad, the game's own map page leaves its button pictures blank. It does the same without the mod.
- The mod switches off a few of the game's effects that don't suit VR, such as reflections and distortion. You can turn those on again in the game's own graphics options.

If something goes wrong
- The game stays flat: a message on the monitor says why. Check that SteamVR or Virtual Desktop is running and set as your OpenXR runtime.
- Windows warns about the bat file: the mod is not signed, so Windows may ask you to confirm. The bat is plain text; read it first if you like.
- Smart App Control: if it is on, Windows can block unsigned mod files and the game runs flat. There is no workaround in the mod.
- After a game update the mod checks itself. If something no longer fits it switches that part off and says so in the log and the menu.
- Please attach BioShockVR.log (in Build\Final in the game folder) when you report a problem.

Version @VERSION@. Credits and licences are in THIRD-PARTY-NOTICES.txt. MIT licensed, by scubasteve2365.
This is a fan mod, not made or approved by 2K or Irrational Games.
