# Using Livebeat

Livebeat listens to music and turns it into a moving picture. You decide what that picture is by placing **nodes** and joining them with **cables**. No code needed.

- [Setting up a Mac](#setting-up-a-mac)
- [Setting up Linux](#setting-up-linux)
- [Your first show](#your-first-show)
- [Examples to play with](#examples-to-play-with)
- [The window](#the-window)
- [Nodes and cables](#nodes-and-cables)
- [Making things move](#making-things-move)
- [Scenes](#scenes)
- [Groups and reusable nodes](#groups-and-reusable-nodes)
- [VJ mode](#vj-mode)
- [Showing it to people](#showing-it-to-people)
- [MIDI and OSC](#midi-and-osc)
- [Projects and files](#projects-and-files)
- [Keys](#keys)
- [When something is wrong](#when-something-is-wrong)

What every node does is in the [node reference](nodes.md).

On a Mac, press Command where this guide says Ctrl.

## Setting up a Mac

On Windows and Linux you can skip this. A Mac needs three things once.

### Open it the first time

1. Open the `.dmg` and drag Livebeat into **Applications**.
2. Open Livebeat. macOS stops it, because the app is not signed. Close that message.
3. Go to **System Settings > Privacy & Security**, scroll down and click **Open Anyway**. The button is only there for about an hour after you tried to open the app.

After an update, macOS may ask all this again.

### Let it hear your music

Pick **What this Mac plays** under **Listening to**, which is there from the start. Livebeat then hears all other apps, whichever speakers or headphones you use. macOS asks whether Livebeat may record the sound of your Mac: click **Allow**.

Is the music a file on your computer? Click **Audio in**, choose **File** and pick it. See [Playing a song](nodes.md#playing-a-song).

Does the music come in through an audio interface, a mixer or a microphone? Pick that device under **Listening to**.

Virtual cables such as [BlackHole](https://existential.audio/blackhole/) are in the list too. You only need one to hear a single app, or to [play filtered music on](nodes.md#playing-it-on).

### Allow sound and the camera

macOS asks once for the sound of your Mac, once for the microphone and once for the camera, each when you first use it. It calls every sound input a microphone, audio interfaces too. Click **Allow**, or Livebeat hears or sees nothing.

If you said no, switch Livebeat on in **System Settings > Privacy & Security** and start it again. What your Mac plays is under **Screen & System Audio Recording**, the others are under **Microphone** and **Camera**.

## Setting up Linux

The AppImage is the whole app in one file. Allow it to run, then open it:

```sh
chmod +x Livebeat-*-x86_64.AppImage
./Livebeat-*-x86_64.AppImage
```

It needs:

- a system about as new as Ubuntu 24.04, Debian 13 or Fedora 40, on a processor from 2013 or later
- **PipeWire** with WirePlumber, which is where sound, cameras and other apps' pictures come from. Most desktops have it already
- a graphics driver with **Vulkan 1.3**. On Debian and Ubuntu that is `mesa-vulkan-drivers` for AMD and Intel, or NVIDIA's own driver

If it says that FUSE is missing, start it with `--appimage-extract-and-run` behind its name.

There is nothing to set up for sound: Livebeat hears what your PC plays. To listen to something else, pick it under **Listening to**. Each output is there too, marked **(what it plays)**.

Wayland shows the right icon only for apps in the menu. To put Livebeat there, use a tool such as Gear Lever or AppImageLauncher.

## Your first show

1. **Play some music.** Livebeat hears what your computer plays. What it listens to is under **Listening to**, top left. The meters on the right should move.
2. **Start fresh** with **File > New Project** and give it a name. You get two nodes: **Audio in**, which is the music, and **Output**, which is the picture.
3. **Add a shape:** scroll the list on the left to **Draw** and click **Shape**. Drag it by its name to where you want it.
4. **Connect it:** drag from the purple **Drawing** dot of the Shape to the **Drawing** dot of the Output. The shape shows up in the picture.
5. **Let the kick move it:** drag from **Kick** on Audio in to **Size** on the Shape.
6. The shape now vanishes between kicks, because its size follows the kick all the way down to 0. Click the Shape, and in the box under **Size** type `200 + x * 150`. Now it is always 200 large, and jumps on every kick.
7. **Make it pretty:** add **Trails** and **Glow** from the Effects in the list. Cable the Shape into Trails, Trails into Glow, and Glow into the Output.

![A shape that jumps on the kick, through trails and glow to the output](images/guide/first-show.png)

That is all there is to it: something that draws, effects behind each other, and music on the knobs you like.

For titles, lyrics and shapes that move, look at [Animate](nodes.md#animate) and [words that take turns](nodes.md#words-that-take-turns).

## Examples to play with

The **Examples** menu has ready-made projects. Play some music, open one and click through its scenes. Click any node to see how it is made, and change whatever you like.

| Example | What is in it |
|---|---|
| **First steps** | The shape from above, your own words, the sound as a ring, and all of it on top of each other |
| **Dancing words** | Letters that drop in, fall down, run around a heart, find their places and fly apart |
| **Shapes in motion** | Small designs, a grid with waves in it, shapes that turn into each other, strings, and a line that draws itself |
| **3D and tunnels** | A logo on a cube, a planet of gems, cards that show the sound, and two tunnels |
| **Rooms in 3D** | Words on a stage with spots and shadows, one shape in every material, flat drawings standing in a room, and an endless flight with two cameras |
| **Light and particles** | Sparks, a logo made of them, rays, two kinds of feedback, and a kaleidoscope |
| **Picture effects** | The same picture through seven looks, such as halftone, letters and an old TV, and a shader to change. The picture is a group; double-click it to look inside |
| **Moving by numbers** | The four waves of an LFO, a drum machine, a curve you draw, and random surprises |
| **A whole show** | Five scenes that change by themselves with the music, a title that flies between them, one palette, a shared value and a morph on the build-up |

An example opens as a copy among your own projects, so you cannot break it. Pick it again after you changed something, and you get a fresh one beside yours.

## The window

![The Livebeat window, with numbers on its parts](images/guide/window.png)

1. **Sound and output.** What Livebeat listens to, and how large and smooth the picture is. Below are your MIDI devices and the OSC port.
2. **The node list.** Click one to add it. **Yours** are nodes written in code, and **Reusable** are groups you saved.
3. **Scenes.** Each has its own nodes. Click one to show it.
4. **The canvas,** where you place and connect nodes.
5. **The picture,** just as the audience sees it. Click it to open it in its own window. Below it is how many frames a second you get, and how many were missed.
6. **The meters.** How loud the music is, how fast, and what is happening in it. If these do not move, Livebeat hears nothing.
7. **The settings** of what you selected. With nothing selected, they are about the scene and the project.

The pictures here are from Windows. On a Mac, the File, Edit, Scenes, View and Examples menus are in the menu bar at the top of the screen. On Linux they are at the top of the window, with the recent projects right in the File menu.

The list on the left has every node. Type in **Search nodes** to find one by its name or by what it does, such as `blur` or `letters`. A bar beside a list shows there is more; scroll, or drag it.

### Finding your way on the canvas

| To | Do this |
|---|---|
| Move around | Drag with the right mouse button, or scroll |
| Zoom | Ctrl and scroll, or the buttons at the bottom right |
| See everything | Click **Fit** |
| Select several nodes | Drag a box around them, or click with Shift |
| Hide what a node or group does not use | Click the **-** at its top right, and the **+** to see everything again |
| Do that for many | Select them, or none for all, and press Ctrl+E, or use the **View** menu |
| Put the nodes in order | Press Ctrl+L, or right-click the canvas and take **Tidy Up**. Ctrl+Shift+L only moves what is selected |

A minimized node or group still takes cables: hold one over it, and it opens to let you choose where it goes.

### Colours and frames

To find your way in a large project, give nodes a colour or put a frame with a name behind them. Neither changes the picture.

- **Colour a node:** click it and pick one of the dots in its panel, or right-click it and take **Colour**. This also works for groups, for frames and for several at once.
- **Frame some nodes:** select them and press **Ctrl+R**, then type what they do.
- **Draw a frame:** with nothing selected, press **Ctrl+R** and drag over the canvas.

| To | Do this |
|---|---|
| Move a frame with all that is in it | Drag its name |
| Make it larger or smaller | Drag its edges |
| Rename it | Double-click its name |
| Put a node in or take it out | Drag the node there. Whatever has its middle in the frame is in it |
| Copy it with all that is in it | Ctrl+C or Ctrl+D |
| Remove it and keep the nodes | Delete |

**Tidy Up** keeps nodes in their frames and fits the frames around them.

## Nodes and cables

The colour of a dot says what goes through it. Two kinds matter most:

- **Purple dots are pictures.** They go from node to node until they reach the Output.
- **Cyan dots are numbers.** They move the knobs: how large, which colour, how much.

The others are for one thing each, such as the position of a node, a whole colour, a text or a 3D object. A cable only goes where it fits: while you drag one, those dots light up.

Drawings go in on the left of a node and come out on the right. One output can feed as many nodes as you like, but an input takes one cable.

- **Take a cable off** by dragging its end away from the dot and letting go.
- **Put things on top of each other** with **Layers**: 1 is behind everything, the last is on top. **Blend** mixes them by their light instead.
- **Try without a node** by selecting it and clicking **Skip**. What comes in goes straight through.
- **Order matters.** Trails before Glow is not the same as Glow before Trails. Try both.

## Making things move

Click a node to see its knobs. Each has a slider and a box:

![The Size knob of a shape, with the kick on its cable](images/guide/knob.png)

- **Drag the slider** for a fixed value.
- **Drag the number** in the box to the left or right, which also goes for the small ones such as X, Y and Z. With Shift it goes faster, with Alt (Option on a Mac) finer. A click goes into the box to type. What there is no half of, such as **Copies**, goes in whole numbers, and **Beats** in quarters.
- **Type a formula** into the box, and the knob moves by itself.
- **Reset** brings back what it had at first.

In a formula, `x` is what comes in through the cable. You do not even need a cable, because formulas can hear the music by name:

| Formula | What it does |
|---|---|
| `200 + kick * 150` | 200, with a jump on every kick |
| `lows` | Follows the bass |
| `beat / 16` | One full turn every 16 beats, for a knob that turns |
| `smooth(volume, 0.5)` | Follows the volume, but softly. The **Smooth** button under a formula writes this for you |
| `if(drop > 0.5, 1, 0)` | On at a drop, off again after it |
| `mix(0.2, 0.9, breakdown)` | One value normally, another in a breakdown |
| `every(4)` | A flash every 4 beats |

**Right-click** a value for a menu to copy, paste or reset it. For X, Y and Z and the like, the same menu has all three at once. A right click on a node, or on its name in the panel, has more:

- **Copy Values** takes everything that is set on it, and **Paste Values** puts that into another node, or into all that are selected. It goes by the names of the knobs, so the nodes need not be of the same kind. A knob with a cable or MIDI control is left out on both sides.
- **Reset Values** puts back all defaults.
- **Open Documentation** shows what the node does, in your browser. Nodes in the list on the left have this in their menu too.

Most other things have such a menu as well: the empty canvas, dots with a cable, the tabs of the scenes, snapshots, shared values, your palettes, the live picture and whatever stands in a 3D room. With nodes selected, the one of the empty canvas is for all of them.

All the names and functions are in the [node reference](nodes.md#formulas).

> **Tip:** take movement from `beat` rather than `time`. Then it stays in step with the music, whatever its tempo.

### Shared values

Want one colour in the whole show? Click an empty spot on the canvas, then **Shared**, then **+ Add**. Give the value a name, such as `main_hue`, and type that name in any knob of any scene. Change it once, and everything follows.

For a value that changes by itself, such as on every drop, or for a text that does, there are [variables](nodes.md#variables).

### One fader for many knobs

A shared value can also move knobs without any typing. Click **Move with** on a knob, then **A new one**. The knob now goes from what it was, with the value at 0, to its far end at 1. Drag **At 0** and **At 1** to set how far, also the wrong way round. Do the same with more knobs and pick the value you made.

Then click an empty spot, **Shared**, and **Learn** on the value, and move a fader on your controller. One move can now make a whole scene brighter, faster and wilder. The value's card lists all the knobs it moves. A knob that already follows the music does so at 0 as before, and **Let go** gives it its old formula back.

## Scenes

A scene is one look, with its own nodes. Make one for every song, or for the quiet and the loud parts.

- **+** after the last tab makes a new one. **Duplicate Scene**, in the menu of a right click on a tab, makes another one like it, and **Rename...** changes its name.
- Click its tab to show it, or press Ctrl and its number, 1 to 9.
- Drag its tab to put it elsewhere in the row. Held at the end of a long row, it scrolls.
- Click its tab with the middle mouse button to delete it. If there is something in it, Livebeat asks first.

To let a logo or title fly from its place in one scene to its place in the next, put a [Hero](nodes.md#hero) behind it in both.

With nothing selected, the tabs on the right are for the scene and the whole project:

![The panels for transitions, automatic scenes and shared values](images/guide/panels.png)

- **Transition:** how one scene turns into the next, and how long that takes.
- **Auto:** changes scenes by itself. Start from **Every 32 beats**, **On a drop** or **In a breakdown**, choose which scene comes, and switch it on. The tab then says **Auto (on)**.
- **Shared:** values for all scenes, as above.
- **Snapshots** and **Palette:** see below.

### Snapshots

A snapshot keeps every knob of a scene as it is now. Set the scene up one way and click **Take one**, change some knobs, and take another. Click a name to glide there; **Glide** says how long that takes. **Learn** puts a snapshot on a pad, which works while its scene is on screen. **Update** puts the knobs as they are now in its place.

Formulas glide as well: a knob that pulses with the kick fades over into one that turns with the beat. Snapshots only keep knobs. Nodes, cables, words, files and choices such as the mode of a Blend stay as they are.

**Morph** goes through all snapshots of the scene with one fader. Click **Learn** and move it, or type a formula: `build` goes from the first to the last while the tension rises. While it is on, it leads the knobs, so switch it off to change them by hand.

### One palette for everything

Click an empty spot on the canvas, then **Palette**, and pick one of the palettes there or mix your own five colours. All nodes in all scenes take their colours from it from then on, and go over to new ones softly. Switch it off, and everything is as it was.

**Save this one** keeps your colours under **Yours**, and every project you open has them there. Click one to use it, and type to rename it. After changing its colours, **Update** puts the new ones in its place. A project has its own copy of the colours, so changing or deleting a saved palette never changes a project. They are in `palettes.json`, beside the settings; copy that file to take them to another computer.

The **Hue** of a node says which colour it takes: 0 the first, 0.2 the second, 0.4, 0.6, and 0.8 the last. **Colour** at 0.6 and **Light** at 0.7 show it just as it is. Particles, gradients, recolours and 3D run from one colour of the palette to another. Pictures, videos and shaders keep their own.

### Preparing a scene while another one plays

Turn on **Cue** under the live picture. Now a scene you click opens only for you. The audience keeps seeing the one with the green frame, which also stays in the small picture. When yours is ready, click **Go live** or press Ctrl+Enter.

![One scene is live while another is prepared in the cue](images/guide/cue.png)

## Trying things out

![The menu of a cable, with nodes to put into it](images/guide/insert.png)

**Right-click a cable** to put a node into it. The menu has what goes well there: for a kick an **Envelope**, for words **Animate** or **Draw on**, for a finished picture **Trails** or **Colour**. **Insert Something Else** has everything that fits. The nodes after it move aside. You can also **drag a node from the list** onto a cable; the cable lights up when it fits. Let go anywhere else on the canvas, and it lands right there.

**Right-click the dot of an input** for what suits it: for a number **Follow Kick** or an **LFO**, for **Position** its **3D position**, for a 3D scene shapes, lights and cameras. **Add Something Else...** lists all that fit.

**Drag a node on the canvas** onto a cable to put it in there. This only happens with nodes that are not connected to a chain yet, so arranging nodes never changes how they are connected.

**Rename a node** with F2 or **Rename...** in its right-click menu. An empty name gives it back the one of its kind.

**Nodes line up** with those around them as you drag, and with the other end of their cables. Hold Alt (Option on a Mac) to move them freely.

**Press Space or double-click empty canvas** to add a node right there: type a few letters of its name and press Enter.

**While you drag a cable,** the dots that take it light up and the others fade.

**Delete a node** in a chain, and the nodes on both sides are connected again. **Take Out of the Chain**, in its right-click menu, does the same and keeps the node.

**Drag a cable onto empty canvas** for a menu of nodes that go on from there, or into there if you drag from an input. The new node lands where you let go. A cable you pull off a dot is still just unplugged.

**Right-click a node** and take **Replace With** to see what another one does in its place. Cables, controls and all knobs both have stay as they are.

Both lists stay open while you try, so click one after the other, or type to search. Each try starts from what you had, **As it was** goes back to that, and **Done** or a click beside the list keeps what you see. Undo takes back all of it at once.

## Groups and reusable nodes

When the canvas gets full, select some nodes and press **Ctrl+G**. They become one node.

![Inside a group, and the panel of that group](images/guide/group.png)

- **Double-click** a group to look inside, and press Esc to get out.
- Under **Show on this group** in its panel, pick the knobs you want to reach from outside.
- To add an effect at its end, open the group, connect the effect, and click **Make it the group's output** in the effect's panel.

**Make reusable** puts the group in the node list of every project. All its copies stay linked: change one, click **Save for all**, and the others get the new version. Other projects get it when you open them. The knobs a group shows are not touched, so every copy keeps its own values. **Unlink** a copy that must stay as it is.

## VJ mode

The canvas is for building a show, **VJ mode** for playing it. Click **VJ Mode** at the top, or press **Ctrl+J**, and pages of large pads, switches, knobs and faders take the place of the canvas. You make them yourself, and they work by mouse, touchscreen, MIDI and OSC.

### Make your controls

1. Click a node on the left, then the parameter you want. It gets a control that fits: a fader for an amount, a switch for turning a node on and off, a pad for a trigger, buttons for a list of choices.
2. Drag the control where you want it, and its bottom right corner to make it larger.
3. Click **Play**, or press **Ctrl+E**.

**Or start with one made for this scene** does all that for you on an empty page. **Show** in the list on the left has what belongs to the whole show: scenes, snapshots and the morph between them, shared values, automatic scenes and going live. **+** beside the pages makes another page.

Nothing jumps when a control gets a parameter. A fixed value keeps its place, and the control covers the whole range. A knob that moves with the music goes on like that with the control at 0, and goes to the far end at 1.

Click a control to change it on the right:

- **Pad, Switch, Knob, Fader, XY pad:** what it is. A pad counts while you hold it, a switch until you press it again.
- **MIDI or OSC:** see below.
- **Glide:** how long it takes to get there, for slow changes with a quick move.
- **What it moves:** from where to where, for each parameter. **+ Another parameter** lets one control move several, also in other scenes. **Let go** leaves a parameter as it is now.

### Play

| | |
|---|---|
| Touch or click a fader or XY pad | It goes there |
| Drag a knob up or right, down or left | More, less |
| Shift+drag | Finely |
| Scroll over a knob or fader | A little more or less |
| Double-click | Back to where it was when you made it |

Livebeat feels one finger at a time. For several at once, use a MIDI controller beside it. **Only the Canvas** in the View menu hides the right side too, for the most room.

### Add your MIDI controller

Click **MIDI Learn**, click the first control, and move a knob, fader or pad on your controller. It goes on to the next control by itself, so you can go through your controller from left to right. Click **MIDI Learn** again when you are done. For a single one, select it and click **Learn**, or type it, such as `cc 74`, `note 36`, `midi 2 cc 74` or `/1/fader1`.

With **Wait until it passes this one**, a knob or fader on your controller does nothing until it is where the one on the screen stands. That avoids jumps after you moved that one by hand.

**Your controller shows what is on.** Pads light up for the scene on screen and for switches that are on, and motor faders and the lights around knobs follow when you move a control on the screen. There is nothing to set up: a pad gets its light once you have moved it in Livebeat. On many controllers the number a pad is sent is its colour, so with the control selected, drag **Its light while on** and **Its light while off** until you like them. Some controllers only take lights from programs in a mode of their own, often called programmer, user or external LED mode.

If a controller does odd things with this, or you learned a control from another program that sends back all it gets, switch off **Lights on your controller**. It is on the right in VJ mode while no control is selected.

On the canvas, **Add to VJ Mode** in the menu of a right click on a value makes a control for it.

## Showing it to people

**On a projector or second screen:** click the picture on the top right. It opens in its own window. Drag that to the other screen and double-click it to fill the screen. Esc makes it small again.

If your own screen goes black on a Mac when you do this, turn on **Displays have separate Spaces** in **System Settings > Desktop & Dock**, then log out and in again.

**In OBS or other visuals software:** Livebeat always sends its picture as **Visuals**, through Spout on Windows, Syphon on a Mac and PipeWire on Linux. OBS needs a plugin for Spout. On a Mac it needs none: add a **Syphon Client** source and choose **Visuals**. On Linux it needs none either: add a **Video Capture Device (PipeWire)** source, choose **Visuals** and then a **Video Format**, any of them. After another size or frame rate in Livebeat, choose the format again. Livebeat looks like a camera there, so browsers and video calls that use PipeWire for cameras can show it too. Livebeat can receive as well, with the **Spout in**, **Syphon in** or **PipeWire in** node.

**On another computer:** click **Send over NDI®** under **Output** on the left. Your picture then shows up as **Visuals** in every program on the same network that takes [NDI®](https://ndi.video), such as OBS with its NDI plugin, vMix, Resolume or NDI Studio Monitor. The other way around, the **NDI in** node shows what another computer, a phone or a network camera sends, with its transparency. Both bring [sound](#sound-over-ndi) along.

#### Sound over NDI

What Livebeat hears goes out with your picture, in stereo and in time with it. Filters that you hear are in it; **Level** is only for your own speakers, so the others get the full sound even at 0. Click **With what it hears** under **Send over NDI®** to send the picture alone. Do that if Livebeat listens to a microphone that nobody else should hear.

The sound of an **NDI in** works like [that of a video](nodes.md#the-sound-of-a-video): click **React to its sound**.

NDI needs a small free program on your computer, which does not come with Livebeat. If it is missing, **Download it** appears right there; install it, and Livebeat finds it without a restart. Use a network cable if you can: full HD takes around 130 megabits a second, and 4K around 250. macOS asks once whether Livebeat may use your local network, and Windows whether it may pass the firewall.

NDI® is a registered trademark of Vizrt NDI AB.

**Size and speed:** pick them under **Output** on the left. 1920 x 1080 at 60 FPS suits most screens. If frames are missed, choose a smaller size, or lower **Resolution** on Shader nodes.

## MIDI and OSC

**MIDI:** plug in your controller and it shows up under **Controls**. Click **Learn** on any knob, then move a knob or fader on the controller. **Learn** in the Scene panel does the same for a pad that shows that scene.

**OSC:** messages arrive on port 8000. Every knob has an address. The bottom of a node's settings shows the one of its first knob, and the others work the same way:

| Address | What it does |
|---|---|
| `/livebeat/glow/amount` | Sets that knob on all Glow nodes, 0 to 1 over its range |
| `/livebeat/glow-7/amount` | Only on the Glow with that number |
| `/livebeat/scene/crystal_tunnel` | Shows that scene |
| `/livebeat/shared/main_hue` | Sets a shared value |
| `/livebeat/auto` | Turns automatic scenes on with 1 and off with 0 |
| `/livebeat/vj/glow_amount` | Moves the control of that name in VJ mode, 0 to 1. An XY pad has a second address that ends in `/up` |

A knob that follows a cable or a MIDI control does not listen to OSC until you unplug it.

## Projects and files

Everything you change is saved right away, and Undo goes back step by step. **File > Save As** goes on in a copy, for when you want to keep how it was.

Projects only remember where your pictures, videos, shaders and models are. If you move a project to another computer, take those files along.

| | Where Livebeat keeps your projects |
|---|---|
| **Windows** | `projects`, in the folder Livebeat is in. Installed, that is `%LOCALAPPDATA%\Programs\Livebeat` |
| **Mac** | `~/Library/Application Support/Livebeat/projects` |
| **Linux** | `~/.local/share/livebeat/projects` |

Reusable nodes are in `groups`, right beside it.

The Finder hides the `Library` folder. To get there, choose **Go > Go to Folder** and paste the path. Your projects are not inside the app, so you can replace it with a new version and keep them.

## Keys

| Key | |
|---|---|
| Ctrl+1 to Ctrl+9 | Show that scene |
| Ctrl+Enter | Take the cue live |
| Ctrl+T, Ctrl+W | New scene, delete scene |
| Ctrl+Z, Ctrl+Shift+Z | Undo, redo |
| Ctrl+X, Ctrl+C, Ctrl+V | Cut, copy, paste nodes, also into another project |
| Ctrl+Shift+C, Ctrl+Shift+V | Copy the values of a node, paste them into others |
| Ctrl+D | Duplicate |
| Ctrl+A | Select everything |
| Delete | Delete what is selected |
| Ctrl+B | Skip, or take in again |
| Ctrl+E, Ctrl+Shift+E | Minimize, expand: what is selected, or everything |
| Ctrl+L, Ctrl+Shift+L | Tidy up everything, tidy up what is selected |
| Ctrl+G, Ctrl+Shift+G | Group, ungroup |
| Ctrl+R | Put a frame around what is selected, or draw one |
| Ctrl+J | Open VJ mode, close it. Ctrl+E changes between editing and playing there |
| Ctrl+=, Ctrl+-, Ctrl+0 | Zoom in, zoom out, show everything |
| Ctrl+N, Ctrl+O | New project, open a project |
| Ctrl+S, Ctrl+Shift+S | Save, save as |
| F1 | Show all of these, and what the mouse can do |
| F2 | Rename a node, group or frame |
| Space | Add a node where the mouse is |
| Ctrl+Shift+F | Hide both side bars, show them again. **View** has each on its own. Without the right one, double-click a node for its settings |
| F11 (Windows, Linux), Control+Command+F (Mac) | Full screen |
| Ctrl+Q (Linux) | Quit |
| Shift+Command+W (Mac) | Close the window, because Command+W deletes the scene |

## When something is wrong

**The meters do not move.** Livebeat hears nothing. Check **Listening to**. On a Mac, also check in **System Settings > Privacy & Security** that Livebeat is on. Start it again after you change this.

- For **What this Mac plays**, look under **Screen & System Audio Recording**.
- For anything else, look under **Microphone**.

**The camera stays black on a Mac.** Click the Camera node to see why. Livebeat has to be on in **System Settings > Privacy & Security > Camera**, and another app may be holding the camera.

**On Linux it says that PipeWire does not answer.** `systemctl --user status pipewire wireplumber` tells whether both run. If sound works in other apps without them, your system uses PulseAudio or JACK alone, which Livebeat cannot hear.

**On Linux it does not start, or says that no card has a driver for Vulkan 1.3.** Install the Vulkan driver of your graphics card. `vulkaninfo --summary` lists what there is.

**It says "No beat yet".** It needs a few seconds of music with a clear beat.

**The picture is black.** Follow the purple cables: they have to reach the Output of this scene. Also check whether a node is skipped.

**A node has a red frame.** Click it, and its panel says why. Most often a file is missing.

**Frames are missed.** The number turns yellow when it happens. Lower the size or the FPS on the left, or take out effects: each one works on the whole picture. Blurs, shaders and lots of particles cost the most.

**A formula turns red.** It has a mistake, and the text below says what. Until you fix it, the last good one keeps running.
