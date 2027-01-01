# Node reference

What every built-in node does, and what formulas can use. New to Livebeat? Start with [the guide](guide.md). In the app, right-click a node and take **Open Documentation** to get to its part of this page.

| Part | In more detail |
|---|---|
| **[Sound](#sound)** | [Playing a song](#playing-a-song), [Several at once](#several-at-once), [Filtering the sound](#filtering-the-sound), [Playing it on](#playing-it-on) |
| **[Numbers](#numbers)** | [Variables](#variables), [Sequencer](#sequencer), [Curve](#curve), [Taking texts apart](#taking-texts-apart), [Script](#script) |
| **[Media](#media)** | [Files that change](#files-that-change), [Folders](#folders), [Playing videos](#playing-videos) |
| **[Draw](#draw)** | [Words that take turns](#words-that-take-turns), [Fonts](#fonts), [Strings](#strings), [Drawn line](#drawn-line) |
| **[3D](#3d)** | [3D scenes](#3d-scenes), [Lights and materials](#lights-and-materials), [Models that move](#models-that-move), [Pictures in a room](#pictures-in-a-room), [Movements from other files](#movements-from-other-files), [Several materials on one model](#several-materials-on-one-model), [Changing shapes](#changing-shapes), [3D text](#3d-text), [A landscape without end](#a-landscape-without-end), [Your own surfaces](#your-own-surfaces) |
| **[Arrange](#arrange)** | [Where things are](#where-things-are), [Animate](#animate), [Colour, layout and echo](#colour-layout-and-echo), [Shatter](#shatter), [Draw on](#draw-on), [Push](#push), [Follow path](#follow-path), [Morph shapes](#morph-shapes), [Physics](#physics), [Hero](#hero) |
| **[Effects](#effects)** | [Feedback](#feedback) |
| **[Output](#output)** |  |
| **[Formulas](#formulas)** |  |

Click a node in the app to see all its knobs, each with a line on what it does. Many react to the music from the start: Glow, for example, shines brighter on the kick.

Every node except Audio in and Output also has **Skip**, the dot on its header. Over half, it leaves the node out, so music can switch a node on and off.

![What the nodes that draw make](images/guide/sources.jpg)

## Sound

| Node | What it does |
|---|---|
| **Audio in** | What Livebeat hears, as numbers to cable to knobs. See the list below |
| **Audio source** | An input or an audio file for an Audio in to hear. See [Playing a song](#playing-a-song) |
| **Audio output** | Plays the sound through your speakers or another output. See [Playing it on](#playing-it-on) |
| **Audio filter** | Takes a part out of the sound before an Audio in, a Spectrum or another node hears it. See [Filtering the sound](#filtering-the-sound) |
| **Spectrum** | Bars from low to high notes, as a line or a ring |
| **Waveform** | The sound itself as a line, straight or as a ring |

**Audio in** gives these:

| Name | What it is |
|---|---|
| `volume`, `lows`, `mids`, `highs` | How loud everything, the bass, the middle and the treble are, 0 to 1 |
| `kick`, `snare`, `hat` | 1 on the hit, then a quick fade. They are guesses from the sound, so other hard hits can set them off too |
| `build` | Climbs to 1 as the tension rises before a drop |
| `breakdown` | 1 while the bass is away |
| `drop` | 1 when the bass comes back, then fades over about 8 beats |
| `energy` | How loud the last few seconds were: low in quiet parts, high in loud ones |
| `beat` | Counts the beats, and also runs in between them |
| `bpm`, `time` | The tempo, and the seconds since the start |

### Playing a song

An Audio in can hear something else than what is picked under **Listening to**. Click it and choose under **From**:

- **App input** is what is picked under **Listening to**, in the bar at the bottom.
- **Device** is another input, only for this scene.
- **File** is an audio file. Livebeat plays it through your speakers and moves the visuals with it, so you need no other player. MP3, M4A, WAV and FLAC work everywhere, AIFF on macOS and Linux, and OGG and Opus on Linux.

With a file you can pause it, go to any place in it and start over. **Repeat** plays it over and over or once. **Level** is how loud you hear it; the visuals see all of it, also at 0. **Play** can be a formula, and stands still under half.

What is heard belongs to the scene on screen. **Hear it in every scene** gives all scenes the same song, which then goes on through every change of scene. It starts from the beginning when a scene brings it back after another sound. New scenes hear what the one before does, and a scene without an Audio in goes on with what plays already. With several in a scene, the first one that picks something says what plays. See [Several at once](#several-at-once) for the others.

**Give the sound its own node** moves these settings into an **Audio source**, connected to the **Sound** of the Audio in. **Merge it back** undoes that.

### Several at once

A scene can have more than one Audio in, each with its own cable into **Sound** and its own numbers. Put a low pass before one and a high pass before another, and `lows` and `kick` of the first and `highs` of the second each go by what is left there.

- **Names in formulas**, such as `kick`, and nodes that count beats go by the first Audio in. The numbers of the others come through their cables.
- The beat and tempo of the same song are the same on all of them, however much a filter takes out.
- Up to 4 different sounds can be heard at once besides that of the first. That counts these and [nodes with their own sound](#for-one-node-only) together.
- Only one Audio source is heard at a time. A [video](#the-sound-of-a-video) can be heard beside it.

### Filtering the sound

Click **Filter what it hears** on an Audio in to put an **Audio filter** between its sound and it. Up to 8 can stand in a row; drop more of them on the yellow cable.

| Filter | What is left |
|---|---|
| **Low pass** | What is below the cutoff, such as the bass |
| **High pass** | What is above it |
| **Band pass** | Only what is around it, such as a voice |
| **Notch** | All but what is around it, such as a hum |
| **Gain only** | Everything, louder or softer |

**Cutoff** goes from 0 to 1, so a MIDI knob or an LFO fits as it is: 0 is 20 Hz, a third 200 Hz, two thirds 2000 Hz and 1 is 20000 Hz. The node shows the Hz. **Resonance** brings out what is right at the cutoff, and makes a band pass or a notch narrower. **Gain** is in decibels. Livebeat evens out how loud music is, so the visuals mostly see it while it changes; with a formula such as `if(drop > 0.5, 0, -40)` it opens and closes.

**Changes** says for whom it is. With **Visuals only** you hear the music as it is. With **Speakers too** a [file](#playing-a-song) also sounds like that, for a sweep before a drop. Once there is an [Audio output](#playing-it-on), the cables say this instead.

Everything that goes by this Audio in hears what is left. Kicks and the tempo are found by the whole sound, so a filter that takes much away can lose them.

#### For one node only

**Spectrum**, **Waveform**, **Strings** and **Shader** have a **Sound** of their own. With nothing connected they hear what the scene hears. Click **Filter what it hears** on one of them, or connect an Audio source, an Audio filter or a [video](#the-sound-of-a-video) to its Sound, and only that node hears what is left. So a Waveform can follow the bass while a Spectrum beside it shows the whole song, and the kicks are still found by all of it.

- Strings use it with **Pluck** at **By their notes**. A **Trigger** such as `kick` still comes from what the scene hears.
- Nodes can share a filter. Up to 4 different sounds can be heard at once besides the one the scene hears.
- Only one Audio source is heard at a time, so this is always the song of the scene, filtered in another way. The node says so when its cable comes from another source.

### Playing it on

Click **Play it through an output** on an Audio in to add an **Audio output**, and pick where it plays: the output your computer uses, or any other one, such as headphones or an audio interface. **Level** is how loud.

It plays whatever the scene hears, also what comes in from outside. On a Mac, set the sound output of the whole Mac or of your player to BlackHole, let Livebeat listen to that, and pick your speakers in the Audio output. Then the filters work on any music, and the visuals wait for speakers that lag behind, such as AirPlay ones.

The cables say who gets what:

- A filter whose cable leads to the Audio output can be heard.
- A filter whose cable leads to the Audio in changes what the visuals react to.
- One that leads to both does both.

Its sound has to come from the same **Audio source** or **Video** as that of the first Audio in. One Audio output counts for all scenes that have none of their own, so the music never stops with a change of scene. With several in a scene, the first one plays. What comes in from outside takes some hundredths of a second longer to reach your ears.

**It says that Livebeat would hear itself:** what plays on that output comes back in through the input, round and round and louder each time, so it stays silent. Pick another output. That is also so when the output is several in one, made in Audio MIDI Setup, and the input is among them. On Windows and Linux, listen to a device of its own rather than to what the PC plays. A microphone near speakers howls too, which Livebeat can only tell for those built into a Mac. Use headphones there.

## Numbers

These make or change numbers between Audio in and a knob.

| Node | What it does |
|---|---|
| **Maths** | Works out one number from two, `x` and `y`, with a formula |
| **Smooth** | Makes a jumpy number soft, with its own speed up and down |
| **LFO** | Swings back and forth in time with the beat: sine, ramp, triangle or square |
| **Envelope** | A trigger sends it up, it stays a moment, then falls. Good for making a short hit last longer |
| **Counter** | Counts kicks, beats, drops and more, and starts over at the wrap |
| **Random** | A new random number every so often |
| **Sequencer** | A drum machine for visuals. See [Sequencer](#sequencer) |
| **Curve** | Follows a line you draw. See [Curve](#curve) |
| **MIDI in** | One control of your MIDI controller, for as many cables as you like |
| **OSC in** | The same for an OSC message |
| **Script** | Runs a script that reaches other apps and your system. See [Script](#script) |

### Variables

A variable is a value or a text with a name, which changes on conditions you set. **Number variable** holds a number, **Text variable** a text, **Colour variable** a colour and **Image variable** a picture.

Click it and give it a name, such as "Mood". Any formula in the same scene can now read it as `mood`, without a cable: `mood * 2`. Of course you can also connect it, to as many nodes as you like. Every scene has its own variables; for one value in all scenes there are [shared values](guide.md#shared-values).

![A colour variable that turns a shape and a text pink on the snare](images/guide/variable.png)

#### Conditions

Without a condition it has its **normal value**. Add as many as 15 conditions, with **On a drop**, **In a breakdown** or **On a kick** to start from:

- **When** compares something with a number: a sound, the time in the scene, another variable, a shared value, or **X** and **Y**, which are its cables. **Every** is true at every so many beats. Click the first button to choose, and the second for **is over**, **is under** or **is**.
- **+ And** and **+ Or** add another comparison. Then choose whether **All of them** have to be true or **Any of them** is enough.
- **Formula** shows the condition as one, for anything more: `(kick > 0.5 or snare > 0.5) and not mood == 2`.
- **While it is** counts as long as the condition is true. **For some beats** counts from the moment it comes true, such as 8 beats from the drop. **From then on** replaces the normal value until another one of these comes true or the scene starts over.

If several count at once, the first one from the top wins, before those with **From then on**. The value of a number variable is a formula too, and **Glide** says how many seconds it takes to get to a new one. The second output, **Condition**, is the number of the condition that counts now, or 0. For all but number variables, that is also what its name says in formulas.

#### Texts, colours and pictures

A **text** can also be the path of a [file](#files-that-change). To let a text change, click a **Text** or **3D text** and then **Change them on conditions**, or drag a cable from its **Words** onto the empty canvas. The effect of the Text plays with every change. All the texts are made ready before the show needs them. In 3D every different text counts as one model.

For a **colour**, type one as on the web, such as `#ff2d95`, or click the swatch for the [colour picker](guide.md#picking-a-colour). Click any node with a colour and then **Change its colour on conditions**, or connect the variable to the **Full colour** of as many nodes as you like. It takes the place of their own **Hue**, **Colour** and **Light**, which come back when you unplug it. **Glide** is how many seconds it takes from one colour to the next, and **Shift** turns it around the colour wheel, such as `beat / 32`. With a [palette](guide.md#one-palette-for-everything) on, its hue picks one of those five colours, as for every other node.

For a **picture**, click an **Image** and then **Change it on conditions**, or connect the variable to its **Picture**. A condition without a picture shows nothing. **Fade** is how many seconds it takes to go over to the next one. A project can have 32 different pictures loaded.

### Sequencer

Click the steps you want in its four rows, **A** to **D**. Each row is a trigger that jumps to 1 on its steps and falls until the next, so cable it to a **Trigger**, a **Size** or anything else. The 16 steps take 4 beats at first, which makes each a sixteenth note. **Swing** makes every second one late.

It keeps going in quiet parts, when there is no kick to react to.

### Curve

Draw a line, and its number follows it. Click to add a point and drag points around; they snap to sixteenths across and quarters up. Click a point to choose how the line goes on from there: **Smooth**, **Straight**, **Speeds up**, **Slows down** or **Hold**. The light line shows where it is now.

**Play** says what moves it along: **Loop** goes on with the beat, **Once** plays when the scene comes and on every trigger, and **By position** follows the **Position** knob. Cable a Counter, a MIDI fader or `build` into that to bend it to your taste.

**Low** and **High** are what the bottom and the top stand for. **Duck** with **Once** and `kick` as the trigger pumps like a sidechain.

### Taking texts apart

A **Text edit** makes something useful out of a text: a list of files, one column of a table, the lines of a song. Choose a text **File**, or connect the text of a Text variable, a [Script](#script) or another Text edit. It then goes through these steps, and you can leave any of them out:

1. **Split at** each line, commas, semicolons or tabs, or keep the **whole text**.
2. **Only lines with** takes the same filter as a [Folder](#folders). `!#*` leaves out lines that start with a #, as in playlists.
3. **Columns between** cuts every line at commas, semicolons, tabs or spaces, and **Column number** says which part you want. Signs between quotation marks do not count.
4. **Find** and **Replace with** change something in it. Between slashes it is a regular expression, and `$1` stands for what its first brackets found: `/(\w+)\.wav/` with `$1.mp3`.
5. **Put before it** and **Put behind it** add something, such as the folder the files are in: `videos/`.

It gives the pieces one after another, with the same **Order**, **Goes on by** and **At the end** as a Folder. The panel shows what comes out. Connect its **Text** to the **Path** of a File, or to the **Words** of a Text or 3D text.

**Example:** a text file has a line for each part of the show, such as `Intro; intro.mp4; 8`. Split at **Each line**, **Columns between** semicolons, **Column number** 2, and `videos/` before it. Connect it to a File, and that to a Video.

When another program writes into the text file, Livebeat notices within a few seconds. So a file with only the path of the present song is enough to show its cover: choose it, set **Split at** to **Whole text**, and connect the rest.

### Script

Runs a small script and gives you what it returns: the song that is playing, a sensor, the weather, anything a script can find out. It also works the other way: a kick or a drop can run one that switches your lights.

| Language | Runs on |
|---|---|
| **AppleScript**, **JavaScript** | macOS |
| **PowerShell** | Windows |
| **Shell** | macOS and Linux |

Type it in line by line, or write it anywhere, copy it and click **Paste**. The last value of the script is its result, in Shell whatever it prints. This one shows the song in Spotify. Connect **Text** to the **Words** of a Text or 3D text to see it:

```applescript
if application "Spotify" is running then
    tell application "Spotify" to return name of current track & " by " & artist of current track
end if
```

**Allowing it:** a script can do anything you can on your computer, so none runs before you allowed it, also not in a project someone sent you or when an agent wrote it. Livebeat shows you all of it first; **Allow and run** is for exactly that text on this computer, and any change asks again. Only allow what you understand. The ones you allowed are in `scripts.json`, beside the settings; delete that file to be asked about all of them again. When a script controls another app for the first time, macOS asks as well.

**When it runs:** **Count** and **Every** say when, such as every 5 seconds or every 4 beats. With **Triggers** it runs when **Trigger** passes half, as with a kick. It only runs while its scene is on screen, and one that goes by beats or seconds also runs as the scene comes. **Run now** tries it out.

**Start:** **Each time** starts the script from scratch, which takes some hundredths of a second, in PowerShell longer. **Keep running** leaves it open, so it answers a kick at once and remembers its variables. In JavaScript, keep them in `globalThis`.

**Limit** is how many seconds it may take before it is stopped. The visuals never wait for it: until it is done, the node gives what it gave before.

| Output | What it is |
|---|---|
| **Text** | What the script returned |
| **Number** | The same as a number, 1 for true, and 0 if it is none |
| **Changed** | 1 when the text changes, then fades. Good as the trigger of a Switch |
| **Runs** | How often it ran |
| **Failed** | 1 if the last run went wrong. The node says why |

**X** and **Y** are numbers for the script, from a formula or cable. JavaScript, PowerShell and Shell have them as variables; in AppleScript write `on run {x, y}` before the script and `end run` after it.

JavaScript can also call macOS directly, both Objective-C and C. This one returns the app in front:

```javascript
ObjC.import('AppKit')
return $.NSWorkspace.sharedWorkspace.frontmostApplication.localizedName
```

PowerShell reaches all of .NET, and C functions with `Add-Type`.

## Media

| Node | What it does |
|---|---|
| **File**, **File switch** | A file or folder in a node of its own, and a way to go from one to the next. See [Files that change](#files-that-change) |
| **Folder** | Gives the files of a folder one after another. See [Folders](#folders) |
| **Image** | A picture from a file. See-through PNGs stay see-through |
| **Image folder** | The pictures of a folder one after another, by beats, seconds or hits |
| **Video** | A video to play, pause, seek and repeat, and its sound for the visuals. See [Playing videos](#playing-videos) |
| **Camera** | What a camera sees. It stays on as long as the project has this node. A Mac needs [your permission](setup.md#allow-sound-and-the-camera) |
| **Spout in** (Windows), **Syphon in** (Mac), **PipeWire in** (Linux) | The live picture of another app |
| **NDI in** | A live picture from the network, such as from another computer or a camera, sent over [NDI®](https://ndi.video), and [its sound](#the-sound-of-a-video). See [NDI](live.md#on-another-computer-over-ndi) |
| **Shader** | A GLSL picture from Shadertoy or GLSL Sandbox, from a file. Lower **Resolution** when it is too heavy |

Shaders can hear the music: `iChannel0` holds the spectrum and the waveform, as on Shadertoy. Cable a drawing in, and it holds that instead. With a drawing and a [Sound](#for-one-node-only) connected, the sound is in `iChannel1`.

Videos play in the formats your system knows. On a Mac that includes ProRes, on Windows it does not. On Linux, Livebeat brings its own decoders: H.264, HEVC, VP9, AV1, ProRes, DNxHD, HAP and most others. They run on the processor, so prefer 1080p over 4K there.

Pictures can be PNG, JPEG, WebP, GIF, BMP or TIFF. HEIC photos from iPhones open on a Mac and on Windows, but not on Linux.

### Files that change

Everything that takes a file has a **File** input: **Image**, **Image folder**, **Video**, **Shader**, **3D model**, **3D material** for its shader, and **Audio in** and **Audio source** when they play a file. Click **Give the file its own node** to get a **File** with the same path. One File can go to as many nodes as you like, and **Merge it back** undoes it.

There are four ways to change it while the show runs:

- **On conditions:** click **Change it on conditions** on the File. That adds a [Text variable](#variables) to its **Path**, where every condition has a path of its own, with a **Choose...** button.
- **One after another:** connect several Files to a **File switch**. It goes on by beats, seconds or hits, in order or shuffled, just as a Switch does with drawings. File switches can go into each other. A Switch nothing is connected to yet becomes one when you connect a File.
- **A whole folder:** connect a [Folder](#folders) instead of a File.
- **From a script:** connect the **Text** of a [Script](#script) to the **Path**. Then the script says which file it is, such as the cover of the song that plays.

What happens on a change:

- All files of variables and File switches are loaded before they are needed, so an image, shader, model or video changes at once, also on a kick. The file of a script is loaded when the script names it, which takes a moment. Until then the one before stays.
- A video starts from its beginning, or from its **Start**. So does an audio file, after a very short gap.
- **Fade** on the File switch blends pictures, image folders and videos over. Shaders, models and sound change at once.
- A file that is not there leaves the one before, and the node says what is wrong. An empty path shows nothing.

Every file that could come counts as loaded: a project can have 32 pictures, 32 shaders, and 16 videos, folders and live pictures together. The panel of the File shows which one it is now.

A path can be a whole one, or start with `~` for your own folder. Any other one starts from the folder Livebeat works in.

### Folders

A **Folder** gives the files of a folder one after another. Choose the folder, and connect its **File** to an Image, Video, Shader, 3D model, Audio in or anything else that takes a file.

| Setting | What it does |
|---|---|
| **Which files** | **What fits** takes the kind of file that suits what it is connected to: videos for a Video, pictures for an Image. Or say it yourself |
| **Only names with** | Your own filter, see below. Empty takes all |
| **Order** | **In order** goes by name, with 2 before 10. **Shuffled** plays every file once before any comes again. **By number** gives the one the **Number** knob says, from 1 |
| **Goes on by** | Beats, seconds, kicks, snares, drops or triggers, and how many. **When it ends** waits until a video or audio file has played |
| **At the end** | **Start over** loops. **Stay there** stops at the last file, and begins again when its scene comes |
| **Fade** | Seconds to blend over, for pictures, image folders and videos |

**Next** goes on by hand. **Number** can take a cable, a MIDI knob or a formula, such as `1 + scene_beats / 8`. Past the last one it starts over from the first, or stays there. The outputs **Number** and **Files** say which one it is now and how many there are.

**Your own filter** goes by the name of the file, and capitals do not matter:

| Filter | What it takes |
|---|---|
| `night` | Every name with "night" in it |
| `loop*` | Names that start with "loop". `*` stands for anything and `?` for one letter |
| `*.mp4, *.mov` | One or the other |
| `*.mp4, !*old*` | MP4 files without "old" in the name |
| `/^clip_\d+/` | A regular expression, between slashes |

- Up to 8 files are all loaded ahead, so any of them is there at once. From a larger folder only the present and the next one are, which leaves room for folders of any size up to 1000 files. A jump to another one takes a moment, and the one before stays until then.
- New files in the folder show up within a few seconds. Folders inside the folder are left out.
- The folder can change too: click **Give the file its own node** and let a [Text variable](#variables) say which one it is.

### Playing videos

Click the node for **Pause** and a bar to drag the video along. All of it can move with the music too:

| Setting | What it does |
|---|---|
| **Timing** | **Own speed**, **Locked to beats**, so it lasts exactly that many, or **By position**, where the **Position** knob leads it: put an LFO or a MIDI fader on that to scratch |
| **Repeat** | **Loop**, **Back and forth**, or **Once**, which holds the last picture and starts over with its scene |
| **Play** | Over half it plays. `1 - breakdown` holds it while the bass is away |
| **Jump** | Goes to **Position** on a hit. Type `kick` here, and `random(beat)` in Position, for cuts on the kick |
| **Start**, **End** | The part that plays, from 0 to 1. Good for a short loop out of a long video |
| **Speed** | Under 0 it plays backwards |

Most videos are made to run forwards. Backwards, and in many jumps, they show fewer pictures a second. Short videos, or ones saved with every frame as a keyframe, do it best.

#### The sound of a video

Click **React to its sound** on a Video, or drag from its yellow **Sound** to an Audio in, an Audio filter, a Spectrum, a Waveform, Strings or a Shader. The sound follows the picture: it pauses with it, jumps with it, and gets higher when it plays faster. Backwards it is silent.

- An Audio in with a video gives the numbers of that video. Another Audio in of the scene goes on hearing the music. Without another one, the whole scene goes by the video.
- You do not hear the video at first. For that, let the whole scene go by it and click **Play it through an output** on the Audio in.
- A **Camera** has no sound of its own. Pick its microphone as the **Device** of an Audio in. **Syphon**, **Spout** and **PipeWire** pictures come without sound as well.
- An **NDI in** has a **Sound** as well, which works the same. It comes live, so it cannot pause or jump.
- Up to 8 videos and NDI sources can be heard. A video without sound says so.

## Draw

| Node | What it does |
|---|---|
| **Text** | Words, or a list of them that takes turns. See [Words that take turns](#words-that-take-turns) |
| **Shape** | A circle, polygon or star, filled or as an outline. Under 3 sides it is a circle |
| **Motion shapes** | Small designs that move by themselves: bursts, rings, bars, ripples, a line that draws itself, confetti, arcs and squares. In a loop, or once on every trigger |
| **Strings** | Strings that the kick plucks, or the notes they hear. See [Strings](#strings) |
| **Drawn line** | What you draw with the mouse. See [Drawn line](#drawn-line) |
| **Background** | One colour over everything |
| **Gradient** | Colours that run into each other, as a line or a ring |
| **Particles** | Thousands of sparks that fly with the music. Cable a drawing in, and they fly from its bright parts in its colours |

### Words that take turns

Click **+ Add a line** on a Text, and its lines come one after another: every few beats, seconds, kicks, snares, drops or triggers. The list starts at the top when its scene comes on screen. A line with only a space is a pause.

To change them with a pad, set **Count** to **Triggers** and **Every** to 1, then press **Learn** on **Trigger** and hit the pad. **Show the next one now** does the same from the window.

**Effect** is how a line comes. It also plays again when there is only one line.

| Effect | What it does |
|---|---|
| **Typewriter** | Letter by letter |
| **Scramble** | Random letters that fall into place from the left |
| **Wave** | The letters bob up and down all the time |
| **Fly apart** | The old line bursts, and the new one appears behind it. Try it with **Count** on **Drops** and **Every** at 1 |

**Length** is how many beats the effect takes.

### Fonts

Type the name of any font on your computer under **Font**, or part of it and pick from the list. **Choose a file...** takes a `.ttf`, `.otf` or `.ttc` file. **Spacing** puts more room between the letters.

The built-in font only has plain English letters, so pick another for accents and other alphabets. Letters a font lacks come from one of your system's. Right-to-left and joined scripts such as Arabic do not come out right yet, and neither do coloured emoji.

A project remembers a font by its name or file, so take it along to other computers.

### Strings

A hit plucks them, and they swing until they are quiet again. **Form** makes them lines, rings inside each other or rays.

**Pluck** says which ones: all, one by one, a random one, or **By their notes**. Then every string listens to its own part of the sound, the first to the bass and the last to the highest notes, and swings when that gets louder.

**Place** is where along them they are plucked: 0.5 gives a calm, round swing and 0.1 a sharp one that runs back and forth. Lower **Speed** and raise **Fade** for slow waves. [Push](#push) and [Morph shapes](#morph-shapes) work behind it too.

### Drawn line

Hold the mouse down on the pad and draw; the pad is the whole picture. **Draw large**, or a double click on the node, puts it in place of the canvas, for finer lines. **Done** or Escape brings the canvas back. Each time you hold down makes another stroke. End one where it began, and it closes.

**Smooth** rounds the line, **Straight** makes corners. **Spread** runs the colours along it.

It is a path for other nodes too:

- Cable it into **Path** of a [Follow path](#follow-path), and text or dots go along your line.
- Put [Draw on](#draw-on) behind it, and it draws itself, stroke after stroke.

## 3D

| Node | What it does |
|---|---|
| **3D shape** | Cubes, balls, rings, pyramids, gems, cards, a floor, cylinders, cones, capsules, soft cubes, knots, stars, hearts or a landscape, one or up to 300, in a ring, ball, grid, spiral or cloud |
| **3D model** | A model from a file: FBX, glTF, GLB, OBJ, STL or PLY, on a Mac also USDZ and Alembic. See [Models that move](#models-that-move) |
| **3D scene** | One room for many shapes and models, which hide each other. See [3D scenes](#3d-scenes) |
| **3D animation** | Picks the movement of a 3D model, or brings some from other files. See [Models that move](#models-that-move) |
| **3D transform** | Says where a 3D thing is, how large and how it is turned. See [3D scenes](#3d-scenes) |
| **3D position**, **3D stretch**, **3D rotation** | Three values on their own, to move each with cables and controls: X, Y and Z, or Width, Height and Depth, or Spin, Tumble and Lean |
| **3D camera** | A camera for a 3D scene, with a movement of its own |
| **3D light** | A sun, lamp or spot for a 3D scene. See [Lights and materials](#lights-and-materials) |
| **3D picture** | Any drawing, video or effect in 2D, standing in a 3D scene. See [Pictures in a room](#pictures-in-a-room) |
| **3D text** | Words with a depth, in any font. See [3D text](#3d-text) |
| **3D deform** | Bends, melts and shatters 3D things, or turns one into another. See [Changing shapes](#changing-shapes) |
| **3D material** | What 3D shapes, models and text are made of: metal, glass, a hologram and more, or your own shader |
| **Tunnel** | A flight without end |

Cable a drawing into a 3D shape, 3D model or Tunnel and it goes on the faces, the model or the walls. Try a video on a ring of cubes.

### 3D scenes

A 3D shape or 3D model has two outputs. **Drawing** is a picture of just that one. **Object** is the thing itself, for a **3D scene**, which puts up to 64 of them into one room and takes one picture of all.

#### Place and size

**X**, **Y** and **Z** say where it is, and **Size** how large. **Width**, **Height** and **Depth** stretch it on top of that, so a cube can be a wall or a pillar. The **Depth** of a 3D text is how thick its letters are.

The panel has these as three lines with a field for each value, which takes numbers and formulas: **Position** (X, Y, Z), **Stretch** (Width, Height, Depth) and **Rotation** (Spin, Tumble, Lean). To move them with cables, sliders, MIDI or OSC, click **Its own node**: a **3D position**, **3D stretch** or **3D rotation** then has them, one by one. A 3D transform has the same three. Cameras and lights have a position, and a light also a **Target**, where it shines to. Connect one 3D position to a thing and to the target of a light, and the light follows it.

**Merge it back** undoes that: the values, cables and controls go back into the thing, and the extra node is gone, unless something else is connected to it.

To keep all that apart from the thing itself, click **Place it with a 3D transform**, or connect a **3D transform** to its **Transform**. Those knobs then move over and nothing looks different. Whatever you move or turn [by hand](#arranging-the-room-by-hand) works on the transform. One transform on several things puts them all in the same place.

#### Arranging the room by hand

Double-click the 3D scene, or click **Arrange in 3D**, to see the room from the outside:

- Click a thing to get its handles. **Move** has an arrow for each direction, **Turn** a ring for **Tumble**, **Spin** and **Lean**, and **Size** one for **Width**, **Height** and **Depth** each and a white one for all of it. W, E and R switch between them. With Shift they go in steps, and without it as well once a thing has **Steps** of its own in the panel.
- Drag the thing itself to move it along the floor. Hold Shift to move it up and down.
- A sun or spot has a second dot where it shines to, which moves the same way.
- Drag anywhere else to look around, use the wheel to go closer, and the right button to push the view aside.
- Two things in one place? Click again to take the other one.
- **Through the camera** shows the room as the picture has it.

What you drag are the knobs of that node. Type a formula into one, such as `sin(beat / 4) * 3`, and it moves by itself. If you then drag it, it goes on moving from there: the formula becomes `sin(beat / 4) * 3 + 1.5`. Only a knob with a cable or control stays as it is. Cameras and lights only move; what a camera looks at are its own knobs.

#### Cameras

Without a camera, the scene uses its own **Orbit**, **Tilt**, **Distance** and **Lens**. **Give the camera its own node** in its panel moves these into a **3D camera**, connected to the input **Main camera**, and **Merge it back** there brings them back. The camera can then have a **3D position** of its own as well. It also has more:

| Setting | What it does |
|---|---|
| **Moves** | **Around a point** circles X, Y and Z. **Free** is a camera at X, Y and Z itself |
| **Follow** | The number of the object it looks at, as listed in the scene |
| **Shake** | Trembles. Try `kick * 2` |
| **Roll**, **Lens** | Leans the camera, and zooms in |

With several cameras, **Camera** in the scene picks one by its place among them: 1 is the first and 2 the second. The one at **Main camera** always is the first. In between it is on its way from one to the other, so `1 + smooth(floor(fract(beat / 16) * 2), 0.4)` glides between two every 8 beats. For a cut, leave out the `smooth`.

### Lights and materials

Without any, 3D things have a simple light of their own. Connect a **3D light** to the 3D scene, and only what it shines at is bright. A scene takes up to 8.

| Kind | How it shines |
|---|---|
| **Sun** | From far away, everywhere in the same direction |
| **Lamp** | All around from where it is, as far as **Reach** |
| **Spot** | A cone, as open as **Width** and with an edge as soft as **Softness** |

The first sun or spot throws shadows, unless you switch its **Shadow** off. To see them, add a 3D shape and make it a **Floor**. **Ambient** in the scene is how bright the rest is. Let **Strength** follow the music, such as `1 + kick * 3`. In the view of the scene, drag a light like anything else; the line shows where it points.

#### Materials

A **3D material** goes into the **Material** of a 3D shape or 3D model, and many can share one:

| Made of | How it looks |
|---|---|
| **Real** | Plastic to metal with **Metal**, and a mirror to chalk with **Rough** |
| **Glass** | Clear in the middle, bright at the edges |
| **Toon** | Even shades and a dark outline |
| **Hologram** | Light with lines running through it |

**Glow** makes a thing shine by itself. With a drawing or video on it, that is a screen in the room. **Clear** makes any of them see-through. The colours still come from the shape, so one material can have many.

### Models that move

FBX, glTF and GLB files bring their own colours, pictures and movements. Choose one in a **3D model**, and it looks the way it was made. Set **Colours** to **The knobs** to paint it yourself, or connect a 3D material to make it glass or a hologram.

A model makes the first movement of its file by itself. For anything else connect a **3D animation** to its **Animation**, or click **Choose its movement with a 3D animation**. Its panel lists the movements of the model. Click one, or use the knobs:

| Knob | What it does |
|---|---|
| **Movement** | The number of the movement. In between two it blends them, so `1 + smooth(floor(fract(beat / 16) * 2), 0.5)` goes from a walk into a run and back. 0 stands still |
| **Beats** | How long a movement takes. A dance of 4 bars is 16. With 0 it goes as fast as it was made |
| **Position** | Moves it on. With **Plays** on **By position** nothing else does, so a fader or `kick` can lead it |

For one that dances in time, find out how many beats its loop has and put that into **Beats**.

- If a picture is missing, the panel says which. Put it beside the model, or in a folder called `textures`.
- PNG and JPG pictures work. Files packed with Draco, and faces that move by shape keys, do not.
- A model may have 600,000 triangles and 256 moving parts.
- The project remembers where the file is, so take the models along when you move it.

### Pictures in a room

Connect a drawing to a **3D picture**, and its **Object** to a **3D scene**. It stands there as a flat picture, see-through where the drawing is empty.

- **Colours** is **Its own**, or **Lit by the scene** if lights and shadows should fall on it. Either way it throws a shadow where it is more than half there.
- **Faces** set to **The camera** turns it towards whoever looks, wherever the camera goes. **Spin** and the others then turn it from there.
- **Opacity**, **Brightness** and **Tint** change how it looks. With several copies and **Rainbow**, each gets another tint.
- Solid parts hide each other wherever they cross. Glows and soft edges are sorted as a whole picture, the farthest first.

### Movements from other files

**Add from a file** in the panel of a [3D animation](#models-that-move) takes movements from another file and puts them on the model:

- **FBX, glTF and GLB**, also those without a body in them, such as a dance from Mixamo.
- **.anim** from Unity: humanoid clips, as VRChat uses them, and clips that move bones by name.

The two need not be the same character. Livebeat matches bones by their names, or by what they are in a body: hips, arms, legs and fingers as Mixamo, VRoid, Blender, Unreal and Unity call them. Other models need the same names in both.

- An .anim has to be saved as text. That is usual in Unity; if not, set **Asset Serialization** to **Force Text** in the project settings.
- A humanoid clip comes out very close but not exact, as Unity also knows how far the joints of each avatar may bend. Hands and feet can be a few centimetres off, and foot IK is left out.
- Blend shapes, toggles and compressed clips do not work. If a file has nothing for this model, the panel says why.

### Several materials on one model

A 3D model takes up to four materials: **Material** to **Material 4**. As soon as one is connected, the panel lists the materials of the file, such as body, hair and eyes. Choose for each whether it keeps its **Own** or takes one of those connected. Without a choice, all take the first.

Each further material in use costs one more pass over the picture.

### Changing shapes

Connect a **3D deform** to the **Deform** of a 3D shape, model, text or picture. Several can share one.

| Knob | What it does |
|---|---|
| **Twist**, **Bend**, **Taper** | Winds it up, bends it, or makes one end wide. **Along** says in which direction |
| **Wave**, **Lumps**, **Inflate** | Waves run over it, it bulges here and there, or grows fat. **Move** carries waves and lumps along |
| **Explode**, **Shrink**, **Tumble** | Its triangles fly apart, get smaller, or turn. Try `kick * 0.5` for **Explode** |
| **Blocky**, **Jitter**, **Melt** | Pulls it onto a coarse grid, tears slices out, or lets it run into a puddle |
| **Morph** | Turns it into the 3D object connected to **Into**, triangle by triangle |

- **Into** takes any 3D shape, model or text, also a dancing one. It need not be in the scene itself. The colours stay those of the first.
- Take [snapshots](guide.md#snapshots) of the scene with different knobs, and its **Morph** goes from one form to the next.
- **Lines** set to **Every triangle** shows the whole mesh, if the **Look** of the object is **Lines** or **Both**.
- A model bends only as finely as it was made. Shapes and texts are cut into small triangles for it.

### 3D text

Type the words, one line below the other, and choose a font and style as for a **Text**. Then the letters can move:

| Knob | What it does |
|---|---|
| **Depth** | How thick the letters are. `0.3 + kick` lets them jump out |
| **Wave** | How high the letters go up and down. **Move** is how far that has gone |
| **Letters turn** | Full turns of each letter, such as `beat / 8` |
| **Delay** | How much later each letter does all that than the one before |
| **Apart** | Moves the letters away from each other |

A 3D text can have 200 letters.

### A landscape without end

The **Landscape** of a 3D shape goes far back and is the same again every 10. With **Z** at `fract(beat / 16) * 10` it comes towards you forever; with another **Size**, multiply the 10 by it.

### Your own surfaces

A **3D material** can have a **Shader**, a small file in GLSL that paints whatever is made of it. Lights, shadows and the rest of the material still work. There are some to begin with in the folder `surfaces`: lava, pulse rings, swiss cheese, oil and grid. The knobs **A**, **B** and **C** are for the shader; the first lines of each file say what they do.

A surface looks like this:

```glsl
void surface(inout Surface s) {
    float ring = pow(fract(s.place.y * 2.0 - beat * 0.5), 8.0);
    s.color = mix(s.color, vec3(1.0, 0.2, 0.6), ring);
    s.glow += ring * (1.0 + 3.0 * kick);
}
```

- It may change `s.color`, `s.metal`, `s.rough`, `s.glow` and `s.alpha`. An alpha under a half leaves a hole, or with **Clear** makes it thinner.
- It can read `s.place` (on the body itself, about -1 to 1), `s.room` (where that is in the scene), `s.normal` and `s.eye` (both as the camera sees them), `s.uv` and `s.copy`, the number of the copy.
- It can use `time`, `beat`, `kick`, `snare`, `hat`, `volume`, `lows`, `mids`, `highs`, `energy`, `drop`, `build`, `breakdown`, `a`, `b` and `c`.
- `iChannel0` is the drawing cabled into the body.
- A shader from Shadertoy works too, as long as it is a single picture. It then goes on the body like a drawing.

If something is wrong with it, the panel says in which line. After a change to the file, choose **Reload**. Holes do not show in shadows, and each body with a shader costs one more pass over the picture.

## Arrange

| Node | What it does |
|---|---|
| **Layers** | Puts as many drawings as you like on top of each other |
| **Blend** | Mixes as many drawings as you like by their light: add, screen, multiply, difference and more |
| **Mask** | Shows a drawing only where another one is bright |
| **Switch** | Shows one of as many drawings as you like, and moves on by beats, seconds or hits |
| **Move** | Shifts, grows and turns a drawing |
| **Animate** | Moves the letters, copies or shapes of a drawing one after another. See [Animate](#animate) |
| **Colour pieces** | Gives every piece its own colour, and sends a flash through them. See [Colour, layout and echo](#colour-layout-and-echo) |
| **Arrange** | Lays out copies or pieces as a line, grid, ring, spiral or wave, and glides between two layouts |
| **Echo** | Leaves copies behind that fade away, in time with the beat |
| **Shatter** | Cuts a picture, a video or any drawing into pieces and blows them apart. See [Shatter](#shatter) |
| **Draw on** | Lines and outlines draw themselves, and draw away again. See [Draw on](#draw-on) |
| **Push** | Shoves the pieces of a drawing aside, as a wave on every kick or around a point. See [Push](#push) |
| **Follow path** | Moves letters, copies or shapes along a path. See [Follow path](#follow-path) |
| **Physics** | Letters, shapes and copies fall, bounce and bump into each other. See [Physics](#physics) |
| **Hero** | Flies from its place in one scene to its place in the next. See [Hero](#hero) |
| **Morph shapes** | One drawing turns into the next: a shape into a word, a word into what you drew. See [Morph shapes](#morph-shapes) |
| **Repeat** | Copies a drawing around a ring, each turned outwards |
| **Transform**, **Position**, **Dimensions** | Say where things are, how they are turned and how large. See [Where things are](#where-things-are) |
| **Opacity** | Fades a whole drawing |

**Layers**, **Blend**, **Switch** and **Morph shapes** grow as you connect: there is always a free input below the last one, up to 64. You can also drop a cable on the node's name. Click the node to move its drawings **Up** and **Down** or remove one.

**Blend** mixes each drawing with all that is below it. **Mode** counts for all of them. To give one its own, click the mode under its name; it stays with the drawing when you move it. For less of only one drawing, put an **Opacity** before it.

### Where things are

Every flat thing with a place has its **X** and **Y** on one line, as **Position**. Those with a width and a height have both as **Dimensions**. They work as in 3D: type a number or a formula, drag it, or click **Its own node** to move each value with cables, sliders, MIDI or OSC. **Merge it back** undoes that.

- **Position** has X and Y. Connect one to several things, and they move together.
- **Transform** has X, Y and Turn, and takes a Position itself. **Place it with a transform** in the panel hands them over.
- **Dimensions** has Width and Height.

These count in points of the picture, which is 1920 by 1080, while a 3D scene has units of its own. So a **Position** does not go into a 3D node, and a **3D position** only goes into those.

### Animate

Put it behind a Text, a Shape or a Repeat. Every letter, copy or shape is a piece that moves by itself. A picture, or anything that comes out of an effect, is one piece, so put effects behind Animate.

| Setting | What it does |
|---|---|
| **Motion** | **Slide**, **Pop**, **Spin**, **Drop** and **Fade** bring the pieces in and out. **Turn**, **Orbit**, **Float** and **Swing** move them around their place |
| **When** | **Loop** goes on by itself and ends where it began. **Once** plays when the scene comes, and again on every trigger. **In and out** stays hidden until a trigger brings it in, and the next one sends it away |
| **Feel** | **Smooth**, **Snappy**, **Overshoot**, **Bounce**, **Elastic**, or **Even** for a steady speed |
| **Pieces** | Which ones go first |
| **Beats** | How long the whole movement takes, with all pieces |
| **Stagger** | How far the pieces are apart. At 0 they move together |

**A title on a pad:** cable a Text into Animate, set **When** to **In and out**, press **Learn** on **Trigger** and hit a pad. One press brings the title in, the next throws it out.

### Colour, layout and echo

These three work on pieces too, so they go well before or behind Animate.

**Colour pieces** has three looks. **Blend** runs from one colour to another and back, **By turns** alternates two, and **Random** gives each piece its own. On every kick, a white flash runs through the pieces. Put another formula in **Trigger** to change that, or set **Flash** to 0.

**Arrange** has two layouts, **Layout** and **Then**. Each trigger glides to the other one. With **Place** on **Copies** it lays out the whole drawing many times. On **Pieces** it moves the letters or shapes that are there already, and **As it was** is where they came from. So **Scattered** and then **As it was** puts a word together out of loose letters.

**Echo** keeps a copy of the drawing every **Gap** beats. It repeats up to 256 pieces.

### Shatter

**Columns** and **Rows** say how many pieces there are, up to 32 of each. **Burst** blows them outwards, and at 0 the picture is whole again. It reacts to the kick and the drop at first.

The pieces are pieces for the other nodes too. Set **Burst** to 0 and put **Animate** behind it, and a logo or video builds itself up tile by tile. With **Arrange** on **Pieces**, the tiles fly to another layout and back.

### Draw on

Put it right behind a Shape, a Drawn line, a Waveform, Motion shapes, a Repeat or a node of your own. Outlines and lines are followed from start to end, clockwise from the top. Filled shapes get an outline first, **Thickness** wide, and then fill up. So do the letters of a Text, unless you set **Letters** to **Wiped in**.

The letters of the built-in font, pictures and videos have no outline to follow, so they are wiped in from left to right. Pick a **Font** in the Text to have its letters traced.

**When**, **Pieces** and **Stagger** work as in [Animate](#animate). **By position** draws as much as the **Position** knob says: with `build` in it, the picture finishes right on the drop.

A trail, glow or other effect makes one picture out of everything, so put those behind Draw on.

### Push

Put it behind a Text, an Arrange, a Repeat or a Shatter with **Burst** at 0. As a **Wave** it runs outwards from **X** and **Y** on every **Trigger** and shoves the pieces on its way, which then go back. As a **Point** it always pushes what is within its **Reach**, so move it through the drawing with an LFO, a Curve or a fader.

**Strength** under 0 pulls the pieces in instead. **Grow** and **Spin** change them where they are pushed. **Smooth** lets the pieces glide there and back instead of jumping: try 0.1 for a soft hit and 0.5 for something that floats.

### Follow path

**Path** is a shape such as a circle, a heart or a wave. Or cable any drawing into the **Path** input: its outline is the path then, and it does not show itself. With a Text that has a **Font** of its own, that is the outline of its letters.

**Pieces** says how they go along it:

- **Keep spacing** puts a text on the path, letter by letter.
- **Spread evenly** shares the path out among all pieces. **Spread** says how much of it they fill.
- **As one** carries the whole drawing along.

**Move** counts the rounds: `beat / 16` takes 16 beats for one, and `-beat / 16` goes the other way. A wave and a spiral have two ends, so pieces jump from one to the other there. Make the wave wider than the screen and it does not show.

### Morph shapes

Cable two or more drawings into it: shapes, a Text, a Drawn line, a Repeat. Their outlines flow from one into the next, and after the last comes the first again. Filled shapes and letters thin out into their outline on the way and fill up again when they arrive.

**Position** says where it is: 0 is the first drawing, 1 the second. `beat / 4` goes on every four beats. With `kick` in it and **Hold** at 0, the first jumps towards the second on every kick, and with `build` it arrives right on the drop.

**Stagger** lets the lines leave one after another instead of all at once. **Feel** is how they move: try **Overshoot** or **Elastic**.

A Text needs a **Font** of its own to flow letter by letter. Without one, and for pictures and videos, it is the edge that flows. A drawing with another number of lines works too: one circle splits up into eight.

### Physics

Put it behind a Text, an Arrange, a Repeat or a Shape. Every letter, copy or shape falls by itself, bounces off the edges of the screen and off the others, and every kick throws them up again.

- **Gather** pulls them back to their places. With `breakdown` in it, a word comes together in the breakdown and falls apart when the bass is back. With `1 - drop` it stays together and only jolts on the kick, falls apart on the drop and slowly comes back.
- **Gravity** under 0 lets them rise like balloons, and at 0 they float. **Wind** blows them sideways.
- **Walls** can be the whole screen, only a floor, or none, so they fall out of the picture.
- **Bump into** says whether they push each other away or pass through.

Pieces bump into each other as if they were round, so letters in a pile overlap a little. The first 512 pieces do that, and 2048 can fall. When the scene comes on screen, all are in their places again.

### Hero

Something that two scenes share, such as a logo or a title, can fly from its place in one to its place in the other while they change:

1. Put a **Hero** behind the logo, before any effects.
2. Right-click the scene's tab and choose **Duplicate Scene**, and move, turn, resize or recolour the logo in the new scene.
3. Show one scene, then the other.

What counts is the **Name**: heroes with the same one belong together, so a scene can have several. They need not show the same thing: a circle can become a word. **If different** says how. **By outlines** lets the lines of one flow into the other, as [Morph shapes](#morph-shapes) does, and **Fade** blends them while they move. Pictures, videos and texts without a **Font** of their own have no outlines, so those always fade.

**Feel** is how it flies: **Overshoot** shoots past its place and comes back, **Elastic** wobbles into it, and **Bounce** drops into it. The hero in the scene it flies to decides.

**Curve** bows its way: over 0 upwards, under 0 downwards, and 0 is straight. 0.2 is a gentle arc, and 0.5 goes as far out as half a circle. **Lean** turns it along that curve on the way, like a plane: 1 follows it, and less only tips it a little. It starts and lands just as its scenes have it.

**Trail** leaves faint copies on the way it came: 0.2 is a short tail, and 1 the whole way. They are gone when it lands. For light that lingers all the time, put [Trails](#effects) behind the Hero instead.

**Pulse** makes it larger on the way only: with `kick * 0.4` it beats with the music while it flies, and stands still in its scenes. The others follow the music just as well, such as `0.2 + kick * 0.3` in **Trail**. The hero it flies to decides all of these.

The flight takes as long as the transition, so set that to a second or more. **Slide**, **Zoom** and **Black** move or hide the whole picture, so they are a **Fade** while a hero flies, and with **Cut** there is no time to fly. A hero of over 2048 shapes stays where it is.

## Effects

Effects take a drawing in and give a changed one out. Put several behind each other.

![The same picture with each effect](images/guide/effects.jpg)

**Light**

| Node | What it does |
|---|---|
| **Glow** | Bright parts shine |
| **Trails** | Moving light lingers, and can fly outwards or swirl. A full background covers it, so put Trails before the background joins |
| **Feedback** | The picture inside itself, larger and turned each time. See [Feedback](#feedback) |
| **Rays** | Beams of light out of the bright parts |
| **Vignette** | Darker edges |

**Colour**

| Node | What it does |
|---|---|
| **Colour** | Hue, saturation, brightness and contrast, or the negative |
| **Recolour** | New colours by how bright each part is |
| **Posterize** | Only a few flat colours |

**Shape and space**

| Node | What it does |
|---|---|
| **Kaleidoscope** | Mirrored slices around the centre |
| **Mirror** | One side twice, or a quarter four times |
| **Tiles** | The picture many times, side by side |
| **Warp** | Bends the picture: waves, ripples, swirl, bulge or melt |
| **Displace** | A second drawing bends the first, like glass lying on it |
| **Blur** | Softens, zooms or spins |

**Style**

| Node | What it does |
|---|---|
| **Edges** | Turns outlines into neon lines |
| **Glitch** | Tears the picture into shifted slices, on the snare at first |
| **RGB split** | Pulls red and blue apart |
| **Pixelate** | Large squares or hexagons |
| **Halftone** | Printed dots, lines or squares |
| **ASCII** | Made of letters |
| **Old TV** | A round screen with lines, bleeding colours and snow |
| **Cut out** | Takes away the dark, the bright or one colour, such as a green screen |

### Feedback

Like a camera that films its own screen. **How** has two ways:

- **Flow** feeds the last picture back, a little larger, turned and in another colour, so everything that moves draws swirls.
- **Copies** puts the picture into itself, again and again, and they fly towards you without end. **Move** carries them along: `beat / 2` takes two beats from one copy to the next, and `-beat / 2` flies away from you.

**Zoom**, **Turn**, **X**, **Y** and **Hue** say what changes in a beat, or from one copy to the next. A **Zoom** under 1 goes inwards. The closer **Amount** is to 1, the more stays. Try `1.2 + kick * 0.8` in **Zoom**, or `0.5 + build * 0.45` in **Amount**.

A full background covers what is fed back, so put it behind with a Layers after this.

## Output

**Output** sends the picture to the preview, its own window, and Spout, Syphon or PipeWire, and over NDI if you switch that on. See [Playing live](live.md). Every scene has one. Its **Brightness** is handy for fading to black by hand.

## Formulas

Every knob takes a formula instead of a number.

**What it can read**

- Everything [Audio in](#sound) gives, by name: `kick`, `lows`, `beat` and so on.
- `x`, which is what comes in through the cable, or from a MIDI or OSC control.
- `scene_beats` and `scene_time`: the beats and seconds since the scene came.
- The time of day on your computer: `hour` from 0 to 24, `minute` and `second` from 0 to 60, and `weekday` from 1 for Monday to 7 for Sunday. All but `weekday` have decimals, so `hour` is 18.5 at half past six; `floor(minute)` gives the whole minute. In a preview it is always 12 o'clock on a Wednesday. If your project already has a shared value or variable with one of these names, that one counts.
- The names of your shared values, and of the [variables](#variables) in the scene.

**Maths:** `+ - * /` and brackets. To compare: `<`, `>`, `<=`, `>=`, `==` and `!=`, joined by `and`, `or` and `not`. A comparison gives 1 or 0.

| Function | What it gives |
|---|---|
| `if(a > 0.5, b, c)` | `b` when it is true, or else `c` |
| `smooth(a, 0.3)` | `a`, softened over about 0.3 seconds |
| `mix(a, b, t)` | `a` when `t` is 0, `b` when it is 1, and in between |
| `clamp(a, 0, 1)` | `a`, but never under 0 or over 1 |
| `min(a, b)`, `max(a, b)` | The smaller, the larger |
| `every(4)` | A hit every 4 beats that fades like a kick |
| `toggle(a)` | Switches on and off each time `a` goes over half |
| `random(a)` | A number from 0 to 1 that stays the same for the same whole `a` |
| `floor(a)`, `round(a)`, `fract(a)`, `abs(a)` | Rounded down, rounded, only what is behind the point, without its minus |
| `sin(a)`, `cos(a)`, `sqrt(a)`, `pow(a, 2)` | As on a calculator, with angles in radians |

Long formulas can have steps with names, each ending with `;`:

```
hit = max(kick, snare); 0.2 + hit * 0.8
```

**Some to try**

| Formula | For |
|---|---|
| `random(beat)` | Hue: a new colour on every beat |
| `beat / 32` | Turn or Orbit: slow and in time |
| `if(breakdown > 0.5, 0, 1)` | Skip: an effect that only runs in breakdowns |
| `smooth(lows, 0.2) * 0.6 + 0.4` | Light or Opacity: breathes with the bass |
| `scene_beats / 16` | Opacity: fades in over the scene's first 16 beats |
| `if(hour >= 20 or hour < 6, 0.4, 1)` | Brightness: darker at night |
| `hour / 24` | Hue: goes around the colours once a day |
| `clamp((hour - 18) / 3, 0, 1)` | Opacity: fades in between 18:00 and 21:00 |
| `hour >= 22` | An Auto rule: changes the scene at ten in the evening |
