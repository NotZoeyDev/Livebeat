# Building Livebeat

You only need this to work on Livebeat itself. To just use it, get it from the [latest release](https://github.com/NotZoeyDev/Livebeat/releases/latest).

## On a Mac

You need Apple silicon, macOS 15 or newer, Apple's command line tools (`xcode-select --install`), CMake and the [Blood toolchain](https://github.com/anomalyco/blood).

```sh
scripts/vendor.sh   # only the first time
blood build livebeat.main -o target/Livebeat
./target/Livebeat
```

Started like this, macOS gives the permissions for sound and camera to the app you start it from, not to Livebeat. Allow your terminal under **System Settings > Privacy & Security**, in **Microphone** and **Camera**. Some terminals cannot ask for the camera. Use Apple's Terminal then.

To hear what your Mac plays, you also need [BlackHole](guide.md#let-it-hear-your-music).

## On Windows 11

You need CMake, Git, [LLVM](https://github.com/llvm/llvm-project/releases), the Visual Studio Build Tools with C++, and the [Blood toolchain](https://github.com/anomalyco/blood/blob/dev/docs/windows-bootstrap.md).

```powershell
powershell -ExecutionPolicy Bypass -File scripts/vendor.ps1   # only the first time
blood build livebeat.main -o target/Livebeat.exe
.\target\Livebeat.exe
```

## On Linux

You need an x86-64 processor and Docker or Podman. Everything else is in a container that `scripts/linux.sh` makes the first time.

```sh
scripts/linux.sh scripts/vendor.sh   # only the first time
scripts/linux.sh blood build livebeat.main -o target/Livebeat
./target/Livebeat
```

The app itself runs outside of the container. It needs what [the guide](guide.md#setting-up-linux) says, and the [Blood toolchain](https://github.com/anomalyco/blood) to build the nodes in `nodes/`.

### Without a container

You need Clang 19 or newer, LLD, CMake, Meson, Ninja, NASM, `pkg-config`, `unzip`, `curl`, the Blood toolchain, and the development packages of ALSA, D-Bus, Fontconfig, FreeType, HarfBuzz, libdecor, PipeWire, Vulkan, Wayland, X11, XCB and xkbcommon. `scripts/linux.Dockerfile` has their names on Ubuntu.

Blood's window toolkit draws with wgpu-native, and Blood only lets it read headers from the system's folders. So those have to go there once:

```sh
scripts/vendor.sh
sudo mkdir -p /usr/local/include/webgpu
sudo cp native/vendor/include/webgpu/*.h /usr/local/include/webgpu/
export BLOOD_CC="$PWD/scripts/linux-clang"
blood build livebeat.main -o target/Livebeat
```

`BLOOD_CC` has to be set for `blood test` and `blood run` as well.

## For other computers

`scripts/package.sh` packs Livebeat for the system you run it on, into `target/dist`.

- **On a Mac** it makes a `.dmg` for Apple silicon and macOS 15 or newer. The app in it is not signed with an Apple developer account, so everyone who downloads it has to [allow it once](guide.md#open-it-the-first-time).
- **On Windows** run it in Git Bash, or run `powershell -ExecutionPolicy Bypass -File scripts/package.ps1`. It makes an installer that needs no administrator, and a zip to unpack anywhere.
- **On Linux** it makes an AppImage, in the container, so that it also starts on systems older than yours. With `--here` it uses your own tools instead.
