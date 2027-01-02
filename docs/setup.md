# Setting up Livebeat

Get Livebeat from the [latest release](https://github.com/NotZoeyDev/Livebeat/releases/latest). On Windows, run the installer, or unpack the portable zip anywhere, and start it. There is nothing else to set up: Livebeat hears what your PC plays.

- [On a Mac](#on-a-mac)
- [On Linux](#on-linux)
- [When it does not work](#when-it-does-not-work)

Once it runs, go on with [your first show](guide.md#your-first-show).

## On a Mac

A Mac needs three things once.

### Open it the first time

1. Open the `.dmg` and drag Livebeat into **Applications**.
2. Open Livebeat. macOS stops it, because the app is not signed. Close that message.
3. Go to **System Settings > Privacy & Security**, scroll down and click **Open Anyway**. The button is only there for about an hour after you tried to open the app.

After an update, macOS may ask all this again.

### Let it hear your music

Pick **What this Mac plays** under **Listening to**, which is there from the start: click the sound at the bottom left of the window. Livebeat then hears all other apps, whichever speakers or headphones you use. macOS asks whether Livebeat may record the sound of your Mac: click **Allow**.

Is the music a file on your computer? Click **Audio in**, choose **File** and pick it. See [Playing a song](nodes.md#playing-a-song).

Does the music come in through an audio interface, a mixer or a microphone? Pick that device under **Listening to**.

Virtual cables such as [BlackHole](https://existential.audio/blackhole/) are in the list too. You only need one to hear a single app, or to [play filtered music on](nodes.md#playing-it-on).

### Allow sound and the camera

macOS asks once for the sound of your Mac, once for the microphone and once for the camera, each when you first use it. It calls every sound input a microphone, audio interfaces too. Click **Allow**, or Livebeat hears or sees nothing.

If you said no, switch Livebeat on in **System Settings > Privacy & Security** and start it again. What your Mac plays is under **Screen & System Audio Recording**, the others are under **Microphone** and **Camera**.

### The coloured dot at the top right

While an app listens or looks, macOS shows a dot beside Control Centre: purple for the sound of your Mac, orange for a microphone or audio interface, and green for a camera. With Livebeat open, the purple one is normal, because that is how it hears your music. It goes away when you quit Livebeat or listen to something else.

No app can hide these dots. They may show on a projector too, so look before the show starts. Apple explains [how to hide them on a second screen](https://support.apple.com/en-us/118449), but only names the orange and the green one.

## On Linux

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

There is nothing to set up for sound: Livebeat hears what your PC plays. To listen to something else, click the sound at the bottom left of the window and pick it under **Listening to**. Each output is there too, marked **(what it plays)**.

Wayland shows the right icon only for apps in the menu. To put Livebeat there, use a tool such as Gear Lever or AppImageLauncher.

## When it does not work

**The meters do not move on a Mac.** Livebeat has to be on in **System Settings > Privacy & Security**. For **What this Mac plays**, look under **Screen & System Audio Recording**, and for anything else under **Microphone**. Start Livebeat again after you change this.

**The camera stays black on a Mac.** Click the Camera node to see why. Livebeat has to be on in **System Settings > Privacy & Security > Camera**, and another app may be holding the camera.

**On Linux it says that PipeWire does not answer.** `systemctl --user status pipewire wireplumber` tells whether both run. If sound works in other apps without them, your system uses PulseAudio or JACK alone, which Livebeat cannot hear.

**On Linux it does not start, or says that no card has a driver for Vulkan 1.3.** Install the Vulkan driver of your graphics card. `vulkaninfo --summary` lists what there is.

Anything else is in [the guide](guide.md#when-something-is-wrong).
