# FL Royale iOS

[English](README.md) · 简体中文

[FL Royale] 1.8-r1 的 iOS 移植版。选一个 AI 对手离线对战。打完可以回看录像、对比 AI 的出牌建议，也可以接管对局，试试其他打法。

[引擎架构与接口（英文）](docs/engine-architecture.md)

## 下载与安装

到 [Releases] 下载最新安装套件，里面已包含运行资源。按套件内的 README 签名和安装，或把下面的提示词交给 Agent。

<details>
<summary>复制给 Agent</summary>

```text
帮我下载 FL Royale iOS，默认装成品。

装成品。到 https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases 找最新安装套件和 SHA256SUMS.txt。告诉我文件名和总大小，问我要不要下载。下好后核对 SHA-256，再看套件里的 README.md。告诉我准备装到哪台 iPhone，问我要不要装，再开始签名和安装。

拿源码。先问我，再用 git clone https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS.git 下载。依赖下载和构建命令都在 README.zh-CN.md 的「从源码构建」一节。需要补装工具时也先问我。
```

</details>

## 从源码构建

构建完整的 iPhone App，请看[产品构建指南](BUILD-PRODUCT.md)。

下面是独立组件和测试的构建步骤。需要一台装有 Xcode 和 CMake 3.22 或更新版本的 Mac。[下载 Xcode] · [下载 CMake]

```sh
git clone https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS.git
cd FL-Royale-iOS
```

下面的命令会把构建产物放到源码目录旁边。

### macOS

```sh
cmake -S . -B ../flroyale-build-macos -DCMAKE_BUILD_TYPE=Release
cmake --build ../flroyale-build-macos
ctest --test-dir ../flroyale-build-macos --output-on-failure
```

### iOS 实机（arm64）

```sh
cmake -S . -B ../flroyale-build-ios \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DBUILD_TESTING=OFF
cmake --build ../flroyale-build-ios
```

两种构建都会生成 `libflroyale_port.a` 和 `libflroyale_bionic_shim.a`。iOS 静态库的最低部署版本默认为 iOS 17.0。

### 可选的 Python 和 ONNX Runtime 桥接

配置 CMake 时加上 `-DFLROYALE_BUILD_PYTHON_BRIDGE=ON`，就能构建 `libflroyale_python_bridge.a`。在 macOS 上需要 Python 3.12 或更新版本及其开发头文件。构建 iOS 版本时，把 `FLROYALE_PYTHON_FRAMEWORK` 设为目标平台对应的 `Python.framework` 切片路径。

同一次配置中设置 `FLROYALE_ONNXRUNTIME_FRAMEWORK`，即可构建 `libflroyale_ort_bridge.a`。路径要指向适合目标平台的 `onnxruntime.framework` 切片，其中需包含 C API 头文件。模型和张量配置由链接桥接库的 App 提供。

[Python macOS 版] · [Python iOS 版] · [ONNX Runtime iOS 版]

## 许可证

移植部分的原创代码和改动采用 [MIT No Claude (MITNC-1.0)]。此前已授予的 MIT 权利不变。上游代码继续使用 [Apache-2.0]，来源和署名见 [NOTICE]。

[FL Royale]: https://github.com/Jaasssoooonnnnn/FL-Royale
[Releases]: https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases
[下载 Xcode]: https://developer.apple.com/xcode/
[下载 CMake]: https://cmake.org/download/
[Python macOS 版]: https://www.python.org/downloads/macos/
[Python iOS 版]: https://github.com/beeware/Python-Apple-support/releases/tag/3.12-b10
[ONNX Runtime iOS 版]: https://onnxruntime.ai/docs/install/#install-on-ios
[MIT No Claude (MITNC-1.0)]: LICENSE
[Apache-2.0]: LICENSE-APACHE
[NOTICE]: NOTICE
