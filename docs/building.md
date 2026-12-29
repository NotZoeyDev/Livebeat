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

## For other computers

`scripts/package.sh` packs Livebeat for the system you run it on, into `target/dist`.

- **On a Mac** it makes a `.dmg` for Apple silicon and macOS 15 or newer. The app in it is not signed with an Apple developer account, so everyone who downloads it has to [allow it once](guide.md#open-it-the-first-time).
- **On Windows** run it in Git Bash, or run `powershell -ExecutionPolicy Bypass -File scripts/package.ps1`. It makes an installer that needs no administrator, and a zip to unpack anywhere.
