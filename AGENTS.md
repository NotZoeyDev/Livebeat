This is a Blood package (`package.blood` + `.blood` files).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test` after edits (both auto-sync disk).
Run `scripts/vendor.sh` (on Windows `scripts/vendor.ps1`) once after cloning: it builds the pinned GLSL translator the package links, and Spout on Windows.
On Linux put `scripts/linux.sh` in front of these and of every `blood` command that compiles, such as `scripts/linux.sh blood test`: it runs them in a container, as Blood's `ui` needs headers that no Linux has. `blood check` works without. Programs run outside of it, where the graphics card and PipeWire are: build the probe with `scripts/linux.sh blood build livebeat.probe.main -o target/probe` and run `target/probe Visuals 10 out.png`.
Build with `blood build livebeat.main -o target/Livebeat`; `blood run livebeat.probe.main -- Visuals 10 out.png` measures what a Syphon receiver gets. `./target/Livebeat` opens the window on the last project (`graph.json` at first); `--graph FILE` picks one and `--headless` runs it without the window. Start it with the capital L: macOS shows the name as typed.
`./target/Livebeat mcp` is the MCP server through which agents work on the open show (`claude mcp add livebeat -- "$PWD/target/Livebeat" mcp`): `mcp_server.blood` holds its tools, `agents.blood` what the app does with them.

The app runs on macOS, on Windows, where the program is `target/Livebeat.exe` and Spout stands in for Syphon, and on Linux, where PipeWire does. `native/viz.h` is what all systems give the Blood code: `native/mac/` does it with Metal, `native/win/` with Direct3D 11, Media Foundation and WASAPI, `native/linux/` with Vulkan, FFmpeg, PipeWire and SDL; `node.c` and `translate.c` are shared. `platform.blood` holds the few differences Blood code sees.
- Change something in a `.metal.inc` file and its twin in `native/win/scene.hlsl` must change too, and the other way round. Linux draws with `scene.hlsl` as well, so that has to stay something both D3DCompile and glslang take; a new binding also needs its place in `linux/engine.c`. The same goes for OSC and MIDI in `mac/control.m`, `win/control.c` and `linux/control.c`, and for obj, stl and ply models in `win/mesh.c` and `linux/mesh.c`. `model.c` reads fbx, gltf and glb for all systems. `preview` pictures of all systems should look the same.
- The output's size and frame rate are the user's choice (`HEIGHTS` and `RATES` in `settings.blood`) and change while the show runs. The canvas is 1920 by 1080 points in all of them, so shaders and effects count points and seconds, never pixels or frames.
- Projects are the same on all: the node for other apps' pictures is `syphon in` in every file and only its label says Spout or PipeWire.
- On Windows and Linux the picture reaches the window through memory (`viz_preview_pixels`), because `ui` can only bind outside textures on macOS.
- On Windows the menu bar needs `CreateWindowExW` to go through `win/app.c`, because `ui` asks for a window that Windows cannot paint one on.
- On Linux the output is a PipeWire node of the class `Video/Source`, which others take for a camera (`linux/share.c`). All of PipeWire goes through `linux/pipe.c`; its callbacks come with its lock held, and the render thread only takes that for moments. SDL lives on a thread of its own in `linux/window.c`.
- No system draws menus on Linux, so `menus.blood` does. A new item needs its place there, in `mac/menu.m` and in `win/app.c`.
- `examples/*.json` are the projects of the Examples menu, by their file names and in the order of `LESSONS` in `examples.blood`, where a new one needs its place. They come with every packed app, and open as copies in `projects/` (`examples.blood`). Files they use have to be in Git under `examples/` or `images/`, and they need no camera, font or node of one computer. `./target/Livebeat preview "examples/NAME.json" /tmp/pictures scene=NAME` shows a scene.
- `scripts/package.sh` packs for the system it runs on, into `target/dist`: `Livebeat.app` in a `.dmg` on macOS, on Windows what `scripts/package.ps1` makes, an installer (`scripts/installer.nsi`) and a portable zip, and on Linux the AppImage of `scripts/package-linux.sh`. `scripts/dmg.py` lays out the window of the `.dmg` and `scripts/dmg_picture.m` draws its background; both hold the places of the icons.
- A packed app works in its own folder (`packed_folder`): the one it is in, with `stage/` beside it, or for `Livebeat.app` `~/Library/Application Support/Livebeat`, where it unpacks `Contents/Resources/folder` once for every build. An AppImage does the same in `~/.local/share/livebeat`. Its nodes come with a `ready-*.dll`, `ready-*.dylib` or `ready-*.so` for exactly the sources in Git, so only a changed or new node needs the compiler. The version is the one in `package.blood`, and `VERSION` in `main.blood` must say the same.
- `blood pkg fetch` fails with Git 2.56.0 for Windows (`unable to access 'NUL'`); an older Git works.

To keep projects and saved groups in folders elsewhere, link them as `.projects` and `.groups` (`kept_in`), which the app then uses instead of `projects/` and `groups/`. Links without the dot make every `blood` command refuse the package.

A project is one graph whose nodes each belong to a scene. All scenes stay loaded; the player shows one and fades between two, so a pad can change scenes without the window. With the cue on, the canvas holds another scene than the show (`Desk.live`), and the player draws that one too, after the show and only for the window.

A group (`groups.blood`) folds nodes into one on the canvas and nothing more: `Node.group` says which one, the cables stay between the real nodes, and the player never hears of it.

A reusable node (`library.blood`) is a group kept in `groups/` for every project. Copies stay linked: opening a project, Reload and saving a new version bring them up to the file, by `Node.twin`. What a group shows on its face is each copy's own and never overwritten, and a copy changed inside is passed by until it is saved or put back.

## Writing a node

A node is a folder in `nodes/` with a `package.blood` and one `.blood` file; copy `nodes/neon_rings`. Read `stage/*.blood` for everything it can use: shapes, colours, easing, `Music`, `Knob`, `About`.

- Every node exports `node_describe`, which writes its `About` and knobs with `stage.describe`.
- A node that draws exports `node_draw(m, knobs, source, mut shapes) -> u64`: it writes shapes and returns how many. With `takes: "drawing"` in its `About`, `source` holds the shapes coming in through its cable; an effect's result or an image arrives as one `Picture` shape.
- A node that gives numbers sets `gives: "sine, ramp"` and exports `node_numbers(m, knobs, mut out) -> u64` instead.
- Both are pure functions. Never keep state; use `m.beat`, `stage.loop_phase` and `stage.random(seed, lane)`.
- Do one thing. `kinds.blood` lists the built-in nodes: images, videos, cameras, other apps through Syphon, shaders, text, blending, colour, trails, glow, blur, mirrors, warps, tiles, neon edges, halftone, pixels, LFOs, envelopes and more; Switch changes between drawings by beats, seconds or hits.
- For thousands of moving dots, do not draw them: give your drawing to the built-in `particles` node, which lets them fly from its bright parts in its colours.
- For 3D there are the built-in `3d shape`, `3d model` and `tunnel`; a drawing cabled into one goes on its faces or walls. The `object` output of the first two goes into a `3d scene`, one room for up to 64 of them with `3d light` and `3d camera`; `3d material` says what they are made of.
- Every node has a `skip` knob already.
- Take motion from beats, not seconds, so loops stay on tempo. `kick`, `snare`, `hat` are 1 on the hit and fade; `volume`, `lows`, `mids`, `highs` run 0 to 1. `build` climbs to 1 before a drop and is 0 on it, `breakdown` is 1 while the bass is away, and `drop` is 1 when it returns, then fades: let things tighten with `build` and open up with `drop`.
- Give the few things worth changing live a knob. Its `start` is a formula, so make it react: `"lows * 0.7 + 0.3"`. In formulas `x` is what a cable, MIDI knob or OSC fader brings; `formula.blood` lists the functions, such as `smooth(x, 0.3)`, `every(4)` and `if(kick > 0.5, 1, 0)`. `scene_beats` counts the beats since the scene came.
- Cost is the area covered, not the shape count. Prefer outlines to big fills, keep glows under about 60 points, and stay under about 6 screens.
- Look before showing it: `./target/Livebeat preview NAME /tmp/pictures glow='x + 0.1'` renders a quiet, groove, kick, build and drop moment through Trails and Glow and prints the cost of each. It also takes a graph file, with `scene=NAME` for one of its scenes, or a shader file. Large white areas mean too much overlapping added light.
- In the running app, Reload builds and swaps in changed nodes; a node that does not build or crashes leaves the show running.
