<p align="center">
  <img src="docs/banner.jpg" alt="Livebeat: live visuals that dance to your music" width="100%">
</p>

Livebeat is a Mac app I made to play visuals along with music. It listens to what's playing, finds the beat, and makes everything on screen move with it: kicks flash, build-ups tighten, drops explode.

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
- 🎛️ **Goes on stage:** play it from a MIDI controller, put it on a projector, or send it to other apps through Syphon

## Try it

You need a Mac with Apple silicon, CMake and the Blood toolchain.

```sh
scripts/vendor.sh   # only the first time
blood build livebeat.main -o target/Livebeat
./target/Livebeat
```

Put on a song, add a few blocks, and change things until it looks good.

<p align="center">
  <br>
  <img src="native/icon.png" alt="" width="72"><br>
  <sub>Made by Zoey, for fun and loud music 💜</sub>
</p>
