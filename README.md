# source-dsp

A VST® 3 and CLAP plugin that runs your audio through the real sound effects from Half-Life, Team Fortress 2, Counter-Strike 2, Deadlock and other games on Valve's engines (GoldSrc, Source and Source 2). It loads the engines from your own copies of the games, and the games don't need to be running.

This is a fan project. It isn't made by, affiliated with or endorsed by Valve or the makers of any of these games, and it doesn't come with any of their files.

<p align="center"><img src="https://raw.githubusercontent.com/angelfor3v3r/source-dsp/main/docs/editor.png" alt="The plugin's editor, with the Steam theme on the left and the Source theme on the right"></p>

<p align="center"><a href="https://ko-fi.com/angelfor3v3r"><img src="https://ko-fi.com/img/githubbutton_sm.svg" alt="Support me on Ko-fi"></a></p>

<p align="center">Everything I make is free, and it'll stay that way. Tips are for me and all of my projects, and they don't unlock anything. They're really appreciated, but no pressure at all!</p>

## Features

- Presets read straight from the games you have installed, like Half-Life's rooms, Counter-Strike 2's reverbs and Deadlock's radio voice. If a game update adds new ones, they often show up on their own.
- Quality, which makes your audio sound like an 11.025 or 22.05 kHz sound file from a Source game, with as few as 2 bits, and in mono if you want. The Source engine's own code brings it back up to 44.1 kHz.
- Voice, which makes your audio sound like voice chat in Source games, using their own codecs. CELT comes with the Source engine. Speex is the older one and comes from Garry's Mod. You can lower the bitrate and lose packets on purpose.
- Gate, distortion, pitch, filter, chorus, tremolo, diffuse and reverb, which use the Source engine and have their own controls.
- Standard and ping-pong delay, in milliseconds or synced to the tempo, with its own mix and pan. The echoes have their own filter, sample rate and bit depth. Diffuse, chorus and drive change each echo a little more than the last.
- Position, which places the sound around you like a Source game would, by angle, distance in game units and how loud it is in the game. It has a mode for speakers and one for headphones. Like in the game, sounds further away get more of the preset's reverb.
- A seed for anything random, like the modulation in some presets and which packets Voice loses. Each new copy of the plugin starts with a random one. It saves with your project, so the project sounds the same every time you open or export it.
- Input, mix, output and bypass.
- A list that you can drag the effects, the preset and the delay around in, so they run in any order.
- A Preset tab where you can change the values of the chosen preset, like the decay of its reverb, and turn each of its effects on or off. You can also add more effects from the same engine until the preset is full, and drag the effects into another order. Half-Life's rooms and a few other presets have a fixed order. Check Original to hear the preset without your changes. The changes save with your project. Changed presets have a `*` after their name, and so do the values and effects you changed in them.
- Undo and redo for the last 100 changes you made in the editor, with the buttons at the top or Ctrl+Z and Ctrl+Y.
- A display of the output, as a spectrogram, spectrum, oscilloscope or vectorscope. Turning it off makes the editor smaller.
- A Games page that shows which of the supported games you have, and opens Steam's install or store page for the others. Uncheck a game there to hide its presets.
- An editor you can make up to twice as big, with two themes. One is inspired by the green Steam from 2003, and the other by the gray menus in Half-Life 2.

## Requirements

- Windows x64 and a 64-bit DAW that supports VST3 or CLAP.
- One of these, for the Source engine and most of its presets. Both are free and sound the same:
  - Source SDK Base 2013 Multiplayer, a download of about 2 GB. It's in your Steam library under Tools, or you can install it from the plugin's Games page.
  - [Team Fortress 2](https://store.steampowered.com/app/440), if you already have it. It adds two presets of its own, and the plugin uses it instead of the SDK when both are installed.

These games are optional, and each one adds its own presets:

- Counter-Strike: Source
- Counter-Strike 2
- Momentum Mod (playtest)
- Half-Life 2 (includes Episode One)
- Portal 2
- Insurgency
- Day of Infamy
- Half-Life
- Deadlock
- Half-Life: Alyx (only if you have Counter-Strike 2 or Deadlock too)

[Garry's Mod](https://store.steampowered.com/app/4000) is optional too. Only the Speex voice codec needs it.

<img src="https://raw.githubusercontent.com/angelfor3v3r/source-dsp/main/docs/vst_compatible.png" alt="VST Compatible" width="120">

VST is a registered trademark of Steinberg Media Technologies GmbH. Valve, Steam, Source, Half-Life, Team Fortress, Counter-Strike and Portal are trademarks and/or registered trademarks of Valve Corporation. All other trademarks belong to their owners.

## Install

1. Download the VST3 or CLAP zip from the [latest release](https://github.com/angelfor3v3r/source-dsp/releases/latest) and extract it.
2. Close your DAW and copy the plugin. Windows asks for admin rights.
   - VST3: the whole `source-dsp.vst3` folder to `C:\Program Files\Common Files\VST3`.
   - CLAP: the `source-dsp.clap` file to `C:\Program Files\Common Files\CLAP`. Make the folder if it isn't there.
3. Open your DAW and scan for new plugins.

Both are the same plugin and sound the same, so you only need one. If you're not sure, use the VST3. Most DAWs treat them as two different plugins, so stick with the one your projects already use.

To update, replace the old folder or file with the new one.

## Good to know

- Ctrl+click a slider, number box, dropdown or checkbox to reset it to its default, or to the game's own value in the Preset tab. Ctrl+click the handle you drag an effect by to put that effect back in its original place.
- With the VST3 in FL Studio, you can right-click a slider to make an automation clip or link it to a controller. Other DAWs may have their own menu there. This doesn't work in the Preset tab, since its sliders are different for every preset.
- Your games are scanned when the plugin loads. Close your DAW before you update one, since the plugin keeps some of the game's files open. If you install one while your DAW is open, restart the DAW.
- The plugin only reads your games' files and never changes them. It doesn't go online either. The links and the buttons on the Games page open in your browser or Steam.
- To keep a preset you changed, click Save in the Preset tab. It shows up under User at the end of the preset menu, and it's a small file in `Documents\Source DSP\Presets`, so you can rename, delete or share it. A folder in there becomes a submenu, which is handy for packs. The file only has your changes, so whoever you share it with needs the game that the preset is from.
- Projects find their preset again even if a game update moves or renames it. If the update changed how it sounds or its game isn't installed, the plugin tells you.
- Your project can use any common sample rate, like 48 or 96 kHz. Half-Life's engine runs at 22.05 kHz and the others at 44.1 kHz, so the plugin converts the sound to that and back.
- Latency is about 12 ms in a 44.1 kHz project and 29 ms in a 48 kHz one. Voice adds 17 ms with CELT and 34 ms with Speex. Your DAW makes up for all of it, except for the 2 ms that Quality adds at its two lower rates and Half-Life's rooms always add. Deadlock's recorded rooms start 46 ms late, like they do in the game.
- Position turns the sound into mono first, like the game's own positioned sounds. It runs before everything else, so the reverb and echoes follow it.
- A few presets, like Shock Muffle and the ear ringing ones, make their own sound even when nothing is playing.
- An update to Team Fortress 2 or the Source SDK could break the plugin until I release a new version. It shows an error instead of loading an engine it doesn't know. An update to Counter-Strike 2, Deadlock or Half-Life could break that game's presets too.

## What runs in the engines

These parts are Valve's code, running in the engine from your copy of Team Fortress 2 or the Source SDK:

- The presets from the Source games, including any delay that's part of one.
- Gate, distortion, pitch, filter, chorus, diffuse and reverb.
- The wave that tremolo follows.
- The filter, diffuse, chorus and drive that change the delay's echoes.
- Bringing the lower rates in Quality and Voice back up to 44.1 kHz.
- How loud Position makes the sound on each side, by angle and distance.

The voice codecs, CELT and Speex, are open source. The plugin runs the games' own versions of them, from the DLLs next to the Source engine and in Garry's Mod. The reverbs and other effects from Counter-Strike 2 and Deadlock, and Half-Life's rooms, run in the engines from those games. Half-Life's is 32-bit, so the plugin runs it in a small helper program, which closes together with your DAW. Deadlock's recorded rooms are MP3s, and the decoder next to the Source engine reads them.

These parts are the plugin's own code:

- When the delay's echoes play, how loud they are and which side they're on. The engine's own delay stops at 1 second, and one synced to the tempo can be longer than that.
- Lowering the sample rate and bits in Quality and the delay, and the sample rate in Voice.
- How much reverb you get by distance. It follows the game's formula and uses each preset's own numbers.
- Mixing, fades and resampling.

## Build

You need Git, CMake 3.30 or newer, Ninja, LLVM Clang 23, and the Visual Studio C++ Build Tools with a Windows SDK.

```powershell
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
```

The VST3 ends up in `build/windows-x64-release/VST3/Release`, and the CLAP in `build/windows-x64-release/CLAP`. If you only want the VST3, add `-DSOURCE_DSP_BUILD_CLAP=OFF` to the first command.

This also builds the tests. The ones that need a game you don't have are skipped.

```powershell
ctest --test-dir build/windows-x64-release --output-on-failure
```

To build the plugins and copy both to the system folders (this asks for admin rights):

```powershell
powershell -ExecutionPolicy Bypass -File scripts/install.ps1
```

Add `-Format VST3` or `-Format CLAP` to only build and copy that one.

## Requests, bugs and pull requests

Feature requests are very welcome! If there's something you want the plugin to do, [open an issue](https://github.com/angelfor3v3r/source-dsp/issues/new/choose) and tell me about it, even if it's small.

Bug reports are a huge help too. Tell me your DAW, the preset and effects you had on, and what happened. The plugin's version is at the top of its window.

Pull requests are welcome as well. For anything big, please open an issue first so we can talk about it.

## License

source-dsp is under the [MIT license](LICENSE). That only covers this project's own code, not the games or anything in them. The libraries it uses are listed in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).

## AI usage

AI was used heavily during development, for researching the engines and writing the code and tests. I directed the project, made the architectural decisions, reviewed the code and tested the plugin in FL Studio.
