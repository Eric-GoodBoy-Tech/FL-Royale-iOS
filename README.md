# FL Royale iOS

English · [简体中文](README.zh-CN.md)

An iOS port of [FL Royale] 1.8-r1. Pick an AI opponent in the lobby and play a match offline.

This repository contains the port's source code and builds its standalone components. The installable app is built separately.

## Install

Get the install kit and its matching runtime from [Releases]. The `README.md` inside the kit walks you through signing, installing the app, and copying the runtime. To have an agent help with that, copy this prompt.

<details>
<summary>Copy a prompt for your agent</summary>

```text
Help me get FL Royale iOS. Start with the install kit.

App. Go to https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases for the install kit and its matching runtime. Show me the files and total size, then ask whether to download them. Check the SHA-256 hashes after downloading. Follow the README.md inside the kit. Tell me which iPhone you’ll use, then ask before signing or installing anything.

Source. Ask before cloning https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS.git or downloading any build tools. Follow “Build from source” in README.md for the dependency links and build commands.
```

</details>

## Build from source

You’ll need a Mac with Xcode and CMake 3.22 or later. [Download Xcode] · [Download CMake]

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

The client-specific code in `src/probe/` and the Python modules in `src/runtime/python/` are available as source for reference. The build commands above cover the standalone libraries and optional bridges.

## License

Original code and changes for this port are licensed under the [MIT License]. Upstream code retains its [Apache 2.0 license]. See [NOTICE] for attribution.

[FL Royale]: https://github.com/Jaasssoooonnnnn/FL-Royale
[Releases]: https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases
[Download Xcode]: https://developer.apple.com/xcode/
[Download CMake]: https://cmake.org/download/
[Python for macOS]: https://www.python.org/downloads/macos/
[Python for iOS]: https://github.com/beeware/Python-Apple-support/releases/tag/3.12-b10
[ONNX Runtime for iOS]: https://onnxruntime.ai/docs/install/#install-on-ios
[MIT License]: LICENSE
[Apache 2.0 license]: LICENSE-APACHE
[NOTICE]: NOTICE
