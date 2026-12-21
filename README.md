# FL Royale iOS

English · [简体中文](README.zh-CN.md)

An iOS port of [FL Royale] 1.8-r1. Play offline against an AI opponent, review the replay alongside AI recommendations, or take over the match and try another play.

## Reusable native engine

Replay tools and policy adapters can use the same native battle simulation as the iOS app. The in-process `World` interface opens an independent match from a replay or a snapshot. Callers can advance it one tick at a time, submit actions, and read battle state. This supports replay analysis and testing alternative plays from the same position. The interface uses the native CR runtime and matching game content. [Engine architecture and interfaces](docs/engine-architecture.md)

On an Apple M5 running the Mac Catalyst build, one simulation replayed a 6,111-tick match at a **median 83,448 ticks/s** across six runs after warm-up. The timer covered the native step loop.

| Ticks advanced from a checkpoint | Median | P95 |
| ---: | ---: | ---: |
| 5 | 0.257 ms | 0.341 ms |
| 10 | 0.309 ms | 0.434 ms |
| 15 | 0.370 ms | 0.502 ms |
| 19 | 0.413 ms | 0.621 ms |
| 20 | 0.420 ms | 0.621 ms |

Checkpoint timing covers restoring a checkpoint, advancing the native simulation, and capturing a new checkpoint. All 735 generated snapshots matched the corresponding snapshots from uninterrupted playback byte for byte. The median snapshot size was 10.6 KiB.

## Install

Download the latest install kit from [Releases]. It includes the runtime. Follow the README inside the kit to sign and install the app, or copy the prompt below.

<details>
<summary>Copy a prompt for your agent</summary>

```text
Help me get FL Royale iOS. Start with the install kit.

App. Go to https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases for the latest install kit and SHA256SUMS.txt. Show me the files and total size, then ask whether to download them. Check the SHA-256 hashes after downloading. Follow the README.md inside the kit. Tell me which iPhone you’ll use, then ask before signing or installing anything.

Source. Ask before cloning https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS.git or downloading any build tools. Follow “Build from source” in README.md for the dependency links and build commands.
```

</details>

## Build from source

For the full iPhone app, follow [Build the iOS product](BUILD-PRODUCT.md).

For standalone libraries and tests, use a Mac with Xcode and CMake 3.22 or later. [Download Xcode] · [Download CMake]

```sh
git clone https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS.git
cd FL-Royale-iOS
```

The build commands put the output next to the source directory.

### macOS

```sh
cmake -S . -B ../flroyale-build-macos -DCMAKE_BUILD_TYPE=Release
cmake --build ../flroyale-build-macos
ctest --test-dir ../flroyale-build-macos --output-on-failure
```

### iOS device (arm64)

```sh
cmake -S . -B ../flroyale-build-ios \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DBUILD_TESTING=OFF
cmake --build ../flroyale-build-ios
```

Both builds produce `libflroyale_port.a` and `libflroyale_bionic_shim.a`. The default deployment target for the iOS libraries is iOS 17.0.

### Optional Python and ONNX Runtime bridges

Configure with `-DFLROYALE_BUILD_PYTHON_BRIDGE=ON` to build `libflroyale_python_bridge.a`. On macOS, install Python 3.12 or later with its development headers. For iOS, set `FLROYALE_PYTHON_FRAMEWORK` to the `Python.framework` slice for your target.

Set `FLROYALE_ONNXRUNTIME_FRAMEWORK` in the same CMake configuration to build `libflroyale_ort_bridge.a`. Use the `onnxruntime.framework` slice for your target, including its C API headers. The app that links the bridge supplies the models and tensor configuration.

[Python for macOS] · [Python for iOS] · [ONNX Runtime for iOS]

## License

Original code and changes for this port are licensed under the [MIT No Claude (MITNC-1.0)]. Previously granted MIT permissions remain unchanged. Upstream code retains its [Apache 2.0 license]. See [NOTICE] for attribution.

[FL Royale]: https://github.com/Jaasssoooonnnnn/FL-Royale
[Releases]: https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases
[Download Xcode]: https://developer.apple.com/xcode/
[Download CMake]: https://cmake.org/download/
[Python for macOS]: https://www.python.org/downloads/macos/
[Python for iOS]: https://github.com/beeware/Python-Apple-support/releases/tag/3.12-b10
[ONNX Runtime for iOS]: https://onnxruntime.ai/docs/install/#install-on-ios
[MIT No Claude (MITNC-1.0)]: LICENSE
[Apache 2.0 license]: LICENSE-APACHE
[NOTICE]: NOTICE
