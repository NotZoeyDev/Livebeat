# Using Livebeat

Livebeat listens to music and turns it into a moving picture. You decide what that picture is by placing **nodes** and joining them with **cables**. No code needed.

- [Your first show](#your-first-show)
- [Examples to play with](#examples-to-play-with)
- [The window](#the-window)
- [Nodes and cables](#nodes-and-cables)
- [Making things move](#making-things-move)
- [Scenes](#scenes)
- [Groups and reusable nodes](#groups-and-reusable-nodes)
- [Projects and files](#projects-and-files)
- [Keys](#keys)
- [When something is wrong](#when-something-is-wrong)

**More pages:** [Playing live](live.md) has VJ mode, MIDI, OSC, projectors, OBS and NDI. The [node reference](nodes.md) says what every node does.

On a Mac, press Command where this guide says Ctrl.

## Setting up a Mac

macOS has to let Livebeat start and hear your music. [Setting up Livebeat](setup.md#on-a-mac) shows what to answer.

## Setting up Linux

What your system needs is in [Setting up Livebeat](setup.md#on-linux).

## Your first show

1. **Play some music.** Livebeat hears what your computer plays. What it listens to is at the bottom left; click it to pick something else. The meters on the right should move.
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
| **VJ mode** | Three scenes to play by hand, with three pages of pads, faders, knobs, and one colour for everything. Click **VJ Mode** at the top right, or press Ctrl+J |
| **A whole show** | Five scenes that change by themselves with the music, a title that flies between them, one palette, a shared value and a morph on the build-up |

An example opens as a copy among your own projects, so you cannot break it. Pick it again after you changed something, and you get a fresh one beside yours.

## The window

![The Livebeat window, with numbers on its parts](images/guide/window.png)

1. **The node list.** Click one to add it. **Yours** are nodes written in code, and **Reusable** are groups you saved.
2. **Scenes.** Each has its own nodes, and a small picture of how it looks. Click one to show it.
3. **The canvas,** where you place and connect nodes.
4. **The picture,** just as the audience sees it. Click it to open it in its own window. Below it is how many frames a second you get, and how many were missed.
5. **The meters.** How loud the music is, how fast, and what is happening in it. If these do not move, Livebeat hears nothing.
6. **The settings** of what you selected. With nothing selected, they are about the scene and the project.
7. **The bar at the bottom** says what Livebeat listens to, how large and smooth the picture is, and what controls the show. Click one to change it. What is wrong turns red. A green dot means that sound comes in, that the picture runs well, and that there is a MIDI device. The one of the picture turns yellow while frames are missed. Rest the mouse on one and it says more. The bar stays in VJ mode and without the side bars.

**VJ Mode** at the top right of the window swaps the canvas for [pads, knobs and faders](live.md#vj-mode).

**Settings** at its right end, or **Ctrl+,**, has all of these in one place. They are for every project. See [Playing live](live.md).

The pictures here are from a Mac. The File, Edit, Nodes, Scenes, View and Examples menus are in the menu bar at the top of the screen on a Mac. On Windows and Linux they are at the top of the window, on Linux with the recent projects right in the File menu.

The list on the left has every node. Click a heading to fold what is under it, and right-click one for **Fold All** and **Open All**. **Recent** at the top has the last five you added, in any project. Type in **Search nodes** to find one by its name or by what it does, such as `blur` or `letters`. A bar beside a list shows there is more; scroll, or drag it.

### Finding your way on the canvas

| To | Do this |
|---|---|
| Move around | Drag with the right mouse button, or scroll |
| Zoom | Ctrl and scroll, or the buttons at the bottom right |
| See everything | Click **Fit** |
| Select several nodes | Drag a box around them, or click with Shift |
| Hide what a node or group does not use | Click the **-** at its top right, and the **+** to see everything again |
| Do that for many | Select them, or none for all, and press Ctrl+E, or use the **Nodes** menu |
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

### Adding and swapping nodes

| To | Do this |
|---|---|
| Add a node | Click it in the list, or drag it from there onto the canvas |
| Add one right where the mouse is | Press Space or double-click the empty canvas, type a few letters of its name and press Enter |
| Add what goes on from a node | Drag a cable onto the empty canvas and choose from the menu. Dragged from an input, it has what can go in there |
| Put a node into a cable | Right-click the cable, or drag a node from the list onto it. It lights up when the node fits |
| Find what suits an input | Right-click its dot: **Follow Kick** or an **LFO** for a number, shapes, lights and cameras for a 3D scene |
| See what another node does in its place | Right-click the node and take **Replace With** |
| Take a node out of a chain | Delete it, and its neighbours are connected again. **Take Out of the Chain** in its right-click menu does the same and keeps the node |
| Rename a node | Press F2. An empty name gives it back the one of its kind |
| Place a node freely | Hold Alt (Option on a Mac) while you drag. Otherwise it lines up with those around it |

![The menu of a cable, with nodes to put into it](images/guide/insert.png)

The menu of a cable has what goes well there: for a kick an **Envelope**, for words **Animate** or **Draw on**, for a finished picture **Trails** or **Colour**. **Insert Something Else** and **Add Something Else...** list all that fits.

**Trying several:** these lists stay open, so click one node after the other, or type to search. Each try starts from what you had. **As it was** goes back to that, and **Done** or a click beside the list keeps what you see. Undo takes back all of it at once. With **Replace With**, cables, controls and all knobs both nodes have stay as they are.

A node that is on the canvas already also goes into a cable you drag it onto, but only if it is not connected to a chain yet. So arranging nodes never changes how they are connected.

## Making things move

Click a node to see its knobs. Each has a slider and a box:

![The Size knob of a shape, with the kick on its cable](images/guide/knob.png)

- **Drag the slider** for a fixed value.
- **Drag the number** in the box to the left or right, which also goes for the small ones such as X, Y and Z. With Shift it goes faster, with Alt (Option on a Mac) finer. A click goes into the box to type. What there is no half of, such as **Copies**, goes in whole numbers, and **Beats** in quarters.
- **Type a formula** into the box, and the knob moves by itself.
- **Reset** brings back what it had at first.

**Steps** makes a slider snap. Choose how far apart they are, such as 10% or 25%, or type your own, such as 12.5%. 50% is the middle, whatever the knob goes from and to. Dragging snaps, and so does a MIDI or OSC control on the knob; typing still goes anywhere, and formulas and cables move as smoothly as before.

[Shared values](#shared-values) and the [morph](#snapshots) have **Steps** as well. For the morph, **One step for each snapshot** makes it stop right on them.

Lines such as **Position**, **Stretch**, **Rotation** and **Dimensions** have **Steps** for all their numbers at once. Turns go in degrees, such as 15° or 45°, and places and sizes in what they count: points of the picture in 2D, units of the room in 3D. The handles in the view of a [3D scene](nodes.md#arranging-the-room-by-hand) snap to them too.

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

All the names and functions are in the [node reference](nodes.md#formulas).

> **Tip:** take movement from `beat` rather than `time`. Then it stays in step with the music, whatever its tempo.

### Copying and resetting values

**Right-click** a value for a menu to copy, paste or reset it. For X, Y and Z and the like, the same menu has all three at once. A right click on a node, or on its name in the panel, has more:

- **Copy Values** takes everything that is set on it, and **Paste Values** puts that into another node, or into all that are selected. It goes by the names of the knobs, so the nodes need not be of the same kind. A knob with a cable or MIDI control is left out on both sides.
- **Reset Values** puts back all defaults.
- **Open Documentation** shows what the node does, in your browser. Nodes in the list on the left and controls in [VJ mode](live.md#change-a-control) have this in their menu too.

Most other things have such a menu as well: the empty canvas, dots with a cable, the tabs of the scenes, snapshots, shared values, your palettes, the live picture and whatever stands in a 3D room. With nodes selected, the one of the empty canvas is for all of them.

### Picking a colour

![The colour picker of a shape](images/guide/colour.png)

Nodes with a colour have a swatch under **Full colour**. Click it to open the colour picker, and again to close it:

- **The large field** goes from grey to vivid, and from dark to light. Drag in it.
- **The bar** below it is the hue.
- **The box** beside the swatch takes a colour as on the web, such as `#ff2d95`.

It sets the knobs **Hue**, **Colour** and **Light** of the node, which you still find further down. One that follows a formula, a cable or a control goes on doing that: the swatch shows its colour as it changes, and picking only sets the others. With a [palette](#one-palette-for-everything) on, the bar shows its five colours instead.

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
- The small picture on its tab was taken a moment ago, and a new one is taken now and then while the scene is on screen. Scenes nobody has shown yet get theirs soon after you open the project. One that is too much for your computer beside the show gets it when you show it.
- Drag its tab to put it elsewhere in the row. Held at the end of a long row, it scrolls.
- Click its tab with the middle mouse button to delete it. If there is something in it, Livebeat asks first.

To let a logo or title fly from its place in one scene to its place in the next, put a [Hero](nodes.md#hero) behind it in both.

With nothing selected, there are two groups of tabs on the right. **This scene** is only for the one on the canvas:

- **Scene:** its name, its place in the row, and the pad or button that shows it.
- **Snapshots:** how its knobs are set now, to go back to later. [See below](#snapshots).

**Project** is for all scenes:

![The panels for transitions, automatic scenes and shared values](images/guide/panels.png)

- **Transition:** how one scene turns into the next, and how long that takes.
- **Auto:** changes scenes by itself. Start from **Every 32 beats**, **On a drop** or **In a breakdown**, choose which scene comes, and switch it on. The tab then says **Auto (on)**.
- **Shared:** [values for all scenes](#shared-values), as above.
- **Palette:** [five colours](#one-palette-for-everything) that every scene uses.

### Snapshots

A snapshot keeps every knob of a scene as it is now. Set the scene up one way and click **Take one**, change some knobs, and take another. Click a name to glide there; **Glide** says how long that takes. **Learn** puts a snapshot on a pad, which works while its scene is on screen. **Update** puts the knobs as they are now in its place.

Formulas glide as well: a knob that pulses with the kick fades over into one that turns with the beat. Snapshots only keep knobs. Nodes, cables, words, files and choices such as the mode of a Blend stay as they are.

**Morph** goes through all snapshots of the scene with one fader. Click **Learn** and move it, or type a formula: `build` goes from the first to the last while the tension rises. While it is on, it leads the knobs, so switch it off to change them by hand.

### One palette for everything

Click an empty spot on the canvas, then **Palette**, and pick one of the palettes there or [pick your own](#picking-a-colour) five colours. All nodes in all scenes take their colours from it from then on, and go over to new ones softly. Switch it off, and everything is as it was.

**Save this one** keeps your colours under **Yours**, and every project you open has them there. Click one to use it, and type to rename it. After changing its colours, **Update** puts the new ones in its place. A project has its own copy of the colours, so changing or deleting a saved palette never changes a project. They are in `palettes.json`, beside the settings; copy that file to take them to another computer.

The **Hue** of a node says which colour it takes: 0 the first, 0.2 the second, 0.4, 0.6, and 0.8 the last. **Colour** at 0.6 and **Light** at 0.7 show it just as it is. Particles, gradients, recolours and 3D run from one colour of the palette to another. Pictures, videos and shaders keep their own.

### Preparing a scene while another one plays

Turn on **Cue** under the live picture. Now a scene you click opens only for you. The audience keeps seeing the one with the green frame, which also stays in the small picture. When yours is ready, click **Go live** or press Ctrl+Enter.

![One scene is live while another is prepared in the cue](images/guide/cue.png)

## Groups and reusable nodes

When the canvas gets full, select some nodes and press **Ctrl+G**. They become one node.

![Inside a group, and the panel of that group](images/guide/group.png)

- **Double-click** a group to look inside, and press Esc to get out.
- Under **Show on this group** in its panel, pick the knobs you want to reach from outside.
- To add an effect at its end, open the group, connect the effect, and click **Make it the group's output** in the effect's panel.

**Make reusable** puts the group in the node list of every project. All its copies stay linked: change one, click **Save for all**, and the others get the new version. Other projects get it when you open them. The knobs a group shows are not touched, so every copy keeps its own values. **Unlink** a copy that must stay as it is.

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

| Key | What it does |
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
| Ctrl+, | Settings: sound, output and controls |
| F2 | Rename a node, group or frame |
| Space | Add a node where the mouse is |
| Ctrl+Shift+F | Hide both side bars, show them again. **View** has each on its own. Without the right one, double-click a node for its settings |
| F11 (Windows, Linux), Control+Command+F (Mac) | Full screen |
| Ctrl+Q (Linux) | Quit |
| Shift+Command+W (Mac) | Close the window, because Command+W deletes the scene |

## When something is wrong

**The meters do not move.** Livebeat hears nothing. Click the sound at the bottom left and check **Listening to**. On a Mac, also check [what it is allowed to hear](setup.md#when-it-does-not-work).

**It says "No beat yet".** It needs a few seconds of music with a clear beat.

**The picture is black.** Follow the purple cables: they have to reach the Output of this scene. Also check whether a node is skipped.

**A node has a red frame.** Click it, and its panel says why. Most often a file is missing.

**Frames are missed.** The number turns yellow when it happens. Lower the size or the FPS under **Output** in the bar at the bottom, or take out effects: each one works on the whole picture. Blurs, shaders and lots of particles cost the most.

**A formula turns red.** It has a mistake, and the text below says what. Until you fix it, the last good one keeps running.

Livebeat does not start, or the camera stays black? See [Setting up Livebeat](setup.md#when-it-does-not-work).
