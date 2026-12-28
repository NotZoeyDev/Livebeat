<p align="center">
  <img src="docs/banner.jpg" alt="Livebeat: live visuals that dance to your music" width="100%">
</p>

Livebeat is an app for Mac and Windows I made to play visuals along with music. It listens to what's playing, finds the beat, and makes everything on screen move with it: kicks flash, build-ups tighten, drops explode.

<table>
  <tr>
    <td><img src="docs/logo.jpg" alt="The Zoey logo inside a glowing purple tunnel"></td>
    <td><img src="docs/spectrum.jpg" alt="A ring of coloured bars around the logo"></td>
    <td><img src="docs/particles.jpg" alt="The logo made of flying sparks"></td>
  </tr>
  <tr>
    <td><img src="docs/ball-planet.jpg" alt="A planet made of rainbow balls"></td>
    <td><img src="docs/neon-edges.jpg" alt="Floating neon rings"></td>
    <td><img src="docs/hexagon-tunnel.jpg" alt="A twisting pink tunnel"></td>
  </tr>
</table>

## What it does

- 🎧 **Hears the music:** beat, kicks, snares, hats, build-ups and drops
- 🧩 **Connects like toys:** drop blocks on a canvas and join them with cables, no code needed
- ✨ **Mixes anything:** shapes, text, photos, videos, cameras, 3D and shaders, with glow, trails, glitch and more on top
- 🎬 **Plays a whole set:** make a scene for each song and fade between them
- 🎛️ **Goes on stage:** play it from a MIDI controller, put it on a projector, or send it to other apps through Syphon (Mac) or Spout (Windows)

## Try it

**On a Mac** with Apple silicon you need CMake and the [Blood toolchain](https://github.com/anomalyco/blood).

```sh
scripts/vendor.sh   # only the first time
blood build livebeat.main -o target/Livebeat
./target/Livebeat
```

**On Windows 11** you need CMake, Git, [LLVM](https://github.com/llvm/llvm-project/releases), the Visual Studio Build Tools with C++, and the [Blood toolchain](https://github.com/anomalyco/blood/blob/dev/docs/windows-bootstrap.md).

```powershell
powershell -ExecutionPolicy Bypass -File scripts/vendor.ps1   # only the first time
blood build livebeat.main -o target/Livebeat.exe
.\target\Livebeat.exe
```

Videos play in the formats Windows knows, so no ProRes, and 3D models are OBJ, STL or PLY files.

### For other computers

`scripts/package.sh` packs Livebeat for the system you run it on, into `target/dist`.

**On a Mac** it makes a `.dmg` for Apple silicon and macOS 15 or newer. Open it and drag Livebeat into Applications. Your projects and settings are kept in `~/Library/Application Support/Livebeat` and stay when you update or delete the app. The app is not notarized by Apple, so a Mac that downloaded it refuses it the first time; allow it with Open Anyway in System Settings under Privacy & Security.

**On Windows** run it in Git Bash, or run `powershell -ExecutionPolicy Bypass -File scripts/package.ps1`. It makes an installer that needs no administrator, and a zip to unpack anywhere, such as on a USB stick. Neither PC nor stick needs anything else. Your projects and settings are kept in the same folder as the app and stay when you update or uninstall.

Put on a song, add a few blocks, and change things until it looks good.

<p align="center">
  <br>
  <img src="native/icon.png" alt="" width="72"><br>
  <sub>Made by Zoey, for fun and loud music 💜</sub>
</p>
