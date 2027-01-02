# Playing live

Your show is built; now play it. This page is about VJ mode, controllers, and getting the picture to people. To build a show, see [Using Livebeat](guide.md).

- [VJ mode](#vj-mode)
- [MIDI controllers](#midi-controllers)
- [OSC](#osc)
- [On a projector or second screen](#on-a-projector-or-second-screen)
- [In OBS and other apps](#in-obs-and-other-apps)
- [On another computer, over NDI](#on-another-computer-over-ndi)
- [Size and speed](#size-and-speed)

On a Mac, press Command where this page says Ctrl.

## VJ mode

The canvas is for building a show, **VJ mode** for playing it. Click **VJ Mode** at the top right, or press **Ctrl+J**, and pages of large pads, switches, knobs and faders take the place of the canvas. You make them yourself, and they work by mouse, touchscreen, MIDI and OSC.

![A page with pads for scenes and effects, faders, a colour and a switch, beside the live picture, the next scene and the snapshots](images/guide/vj-mode.png)

### Make your controls

1. Click a node on the left, then drag the parameter you want onto the page. It gets a control that fits, where the outline shows: a fader for an amount, a switch for turning a node on and off, a pad for a trigger, buttons for a list of choices, and a colour field for a **Full colour**.
2. Drag a control to move it, and its bottom right corner to make it larger.
3. Click **Play** beside **VJ Mode**, or press **Ctrl+E**.

A click on a parameter puts it in the first free place. Dropped onto a control that is already there, it is moved by that one as well.

**Or start with one made for this scene** does all that for you on an empty page. **Show** in the list on the left has what belongs to the whole show: scenes, snapshots and the morph between them, shared values, automatic scenes and going live. **+** beside the pages makes another page.

A pad for a scene has a [small picture](guide.md#scenes) of it, so you find it in the dark. Make the pad larger if there is no room for one.

Nothing jumps when a control gets a parameter. A fixed value keeps its place, and the control covers the whole range. A knob that moves with the music goes on like that with the control at 0, and goes to the far end at 1.

On the canvas, **Add to VJ Mode** in the menu of a right click on a value makes a control for it.

### Change a control

Click a control to change it on the right:

- **Pad, Switch, Knob, Fader, XY pad:** what it is. A pad counts while you hold it, a switch until you press it again.
- **MIDI or OSC:** see [MIDI controllers](#midi-controllers) and [OSC](#osc).
- **Glide:** how long it takes to get there, for slow changes with a quick move.
- **Steps:** makes a knob, fader, XY pad or colour snap, such as to every 10%, by hand as well as by MIDI and OSC. Small marks show where. With **Glide** it moves softly from one step to the next.
- **What it moves:** from where to where, for each parameter. **+ Another parameter** lets one control move several, also in other scenes. **Let go** leaves a parameter as it is now.

Right-click a control to duplicate or delete it, to learn a MIDI or OSC control for it, or for **Open Documentation**, which has this page and the nodes it moves. The nodes and parameters in the list on the left have that in their menu too. While you play, a right click does nothing.

### Play a colour

**Colour** is the [colour picker](guide.md#picking-a-colour) to play live: drag in the field for how vivid and how light it is, and in the bar for the hue. **+ Another colour** lets one lead several nodes, which then all have that colour. What of a colour moves by a formula or cable goes on doing that.

### Play

| To | Do this |
|---|---|
| Set a fader, XY pad or colour | Touch or click it where you want it |
| Turn a knob | Drag it up or right for more, down or left for less |
| Go finely | Hold Shift while you drag |
| Go a little further | Scroll over a knob or fader |
| Put it back to where it was when you made it | Double-click |

The right side changes too, to what you need while playing:

- a larger live picture, and the meters
- **Next** with **Go live**, which shows the scene after this one, with a small picture of it. With **Cue** on, it says **Prepare** and gets that scene ready first.
- the [snapshots](guide.md#snapshots) of the scene, each with a large button, and their morph while it is on

Nothing there can rename or delete a scene by accident. To change those, press **Ctrl+J** and you are back on the canvas.

Livebeat feels one finger at a time. For several at once, use a MIDI controller beside it. **Only the Canvas** in the View menu hides the right side too, for the most room.

## MIDI controllers

Plug in your controller, and it shows up in the bar at the bottom of the window.

- **For one knob of a node:** click **Learn** on it, then move a knob or fader on the controller.
- **For a scene:** click an empty spot on the canvas, then **Learn** in the **Scene** panel, and hit a pad. It then shows that scene.
- **For VJ mode:** click **MIDI Learn**, click the first control, and move a knob, fader or pad on your controller. It goes on to the next control by itself, so you can go through your controller from left to right. Click **MIDI Learn** again when you are done. For a single one, select it and click **Learn**, or type it, such as `cc 74`, `note 36`, `midi 2 cc 74` or `/1/fader1`.

An XY pad takes two knobs or faders, and a colour three: for its hue, for how vivid and for how light it is.

With **Wait until it passes this one**, a knob or fader on your controller does nothing until it is where the one on the screen stands. That avoids jumps after you moved that one by hand.

### Lights on your controller

Your controller shows what is on. Pads light up for the scene on screen and for switches that are on, and motor faders and the lights around knobs follow when you move a control on the screen. There is nothing to set up: a pad gets its light once you have moved it in Livebeat. On many controllers the number a pad is sent is its colour, so with the control selected, drag **Its light while on** and **Its light while off** until you like them. Some controllers only take lights from programs in a mode of their own, often called programmer, user or external LED mode.

If a controller does odd things with this, or you learned a control from another program that sends back all it gets, switch off **Lights on your controller**. It is in the bar at the bottom: click your controller there.

## OSC

Messages arrive on port 8000. If another program needs that one, click the port in the bar at the bottom and type another. Every knob has an address. The bottom of a node's settings shows the one of its first knob, and the others work the same way:

| Address | What it does |
|---|---|
| `/livebeat/glow/amount` | Sets that knob on all Glow nodes, 0 to 1 over its range |
| `/livebeat/glow-7/amount` | Only on the Glow with that number |
| `/livebeat/scene/crystal_tunnel` | Shows that scene |
| `/livebeat/shared/main_hue` | Sets a shared value |
| `/livebeat/auto` | Turns automatic scenes on with 1 and off with 0 |
| `/livebeat/vj/glow_amount` | Moves the control of that name in VJ mode, 0 to 1. An XY pad has a second address that ends in `/up`. A colour takes its hue there, and the rest at `/colour` and `/light` |

A knob that follows a cable or a MIDI control does not listen to OSC until you unplug it.

## On a projector or second screen

Click the picture on the top right. It opens in its own window. Drag that to the other screen and double-click it to fill the screen. Esc makes it small again.

If your own screen goes black on a Mac when you do this, turn on **Displays have separate Spaces** in **System Settings > Desktop & Dock**, then log out and in again.

## In OBS and other apps

Livebeat always sends its picture to other apps on the same computer, as **Visuals**:

| System | Sent through | In OBS |
|---|---|---|
| **Windows** | Spout | Needs a plugin for Spout |
| **Mac** | Syphon | Add a **Syphon Client** source and choose **Visuals** |
| **Linux** | PipeWire | Add a **Video Capture Device (PipeWire)** source, choose **Visuals** and then a **Video Format**, any of them |

On Linux, choose the format again after another size or frame rate in Livebeat. Livebeat looks like a camera there, so browsers and video calls that use PipeWire for cameras can show it too.

To receive the picture of another app, add the **Spout in**, **Syphon in** or **PipeWire in** node.

## On another computer, over NDI

Click **Send over NDI®** under **Output**: click the size of the picture in the bar at the bottom. Your picture then shows up as **Visuals** in every program on the same network that takes [NDI®](https://ndi.video), such as OBS with its NDI plugin, vMix, Resolume or NDI Studio Monitor.

**What you need:** a small free program from the makers of NDI, which does not come with Livebeat. If it is missing, **Download it** appears right there; install it, and Livebeat finds it without a restart. macOS asks once whether Livebeat may use your local network, and Windows whether it may pass the firewall. Use a network cable if you can: full HD takes around 130 megabits a second, and 4K around 250.

**Sound:** what Livebeat hears goes along, in stereo and in time with the picture. Filters that you hear are in it. **Level** is only for your own speakers, so the others get the full sound even at 0. To send the picture alone, click **With what it hears** under that button. Do that if Livebeat listens to a microphone that nobody else should hear.

**The other way around:** the **NDI in** node shows what another computer, a phone or a network camera sends, with its transparency. Its sound works like [that of a video](nodes.md#the-sound-of-a-video): click **React to its sound**.

NDI® is a registered trademark of Vizrt NDI AB.

## Size and speed

Click the size of the picture in the bar at the bottom to change both. 1920 x 1080 at 60 FPS suits most screens. If frames are missed, choose a smaller size, or lower **Resolution** on Shader nodes.
