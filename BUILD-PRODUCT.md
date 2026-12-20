# Build the iOS device product

Run the following Bash commands from the root of this Git checkout on a Mac with Xcode, Python 3.12 or newer, Git, and Make. Select the desired Xcode with `xcode-select` or set `DEVELOPER_DIR`. Allow about 10 GiB for inputs, scratch data, and output.

## Prepare the inputs

Clone the repository with Git and use a new data directory outside the checkout. The build records its revision and checks the source files. The original client comes from v1.8-r1. The models and catalog are in the iOS revision 3 models ZIP. The build uses CPython 3.12.14 from BeeWare and the iOS device ONNX Runtime 1.30.0 and NumPy 2.5.3 assets attached to [v1.8-r1-ios.2](https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases/tag/v1.8-r1-ios.2). The two iOS assets include their license notices.

```bash
set -euo pipefail
repo="$PWD"
export CR_DATA_ROOT="$HOME/fl-royale-ios-data"
mkdir "$CR_DATA_ROOT"
scratch="$(mktemp -d)"
releases=https://github.com/Eric-GoodBoy-Tech/FL-Royale-iOS/releases/download

check_sha() {
  printf '%s  %s\n' "$1" "$2" | shasum -a 256 -c -
}

fetch() {
  curl -fL --retry 2 "$1" -o "$2"
  check_sha "$3" "$2"
}

stock="$CR_DATA_ROOT/artifacts/pristine-device"
models="$CR_DATA_ROOT/evidence/onnx-regen/models"
competitive="$CR_DATA_ROOT/product-data/native_runner/competitive"
pyroot="$CR_DATA_ROOT/ai-ios/runtime"
ortroot="$CR_DATA_ROOT/ai-ios/ort"
nproot="$CR_DATA_ROOT/ai-ios/app_packages"
mkdir -p "$stock" "$models" "$competitive" "$pyroot" "$ortroot" \
  "$nproot/ios-arm64-iphoneos"

fetch "$releases/v1.8-r1/NR-original-15.535.13.ipa" "$scratch/original.ipa" \
  24f02f71c6c31cf09161c0036152b42f95200c34c4a220c014cd1a322b4a28e6
ditto -x -k "$scratch/original.ipa" "$scratch/original"
mv "$scratch/original/Payload/NR.app" "$stock/NR.app"
check_sha efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9 \
  "$stock/NR.app/Nulls Royale"

fetch "$releases/v1.8-r1-ios.3/FL-Royale-iOS-models-ios.3.zip" \
  "$scratch/models.zip" 21c366fc508c53b357c1ee247d803e806aaf9bcaa5c8662592135fb0ae0345ca
unzip -q "$scratch/models.zip" -d "$CR_DATA_ROOT"
(cd "$models" && shasum -a 256 -c "$repo/src/runtime/models/MANIFEST.sha256")
(cd "$competitive" && shasum -a 256 -c "$repo/config/product-competitive-data.sha256")

fetch https://github.com/beeware/Python-Apple-support/releases/download/3.12-b10/Python-3.12-iOS-support.b10.tar.gz \
  "$scratch/python.tar.gz" 18fb042d47b7ec441282eb96da0193e3093de7f02add35f5745d73491c6c0843
tar -xzf "$scratch/python.tar.gz" -C "$pyroot"
pybin=Python.xcframework/ios-arm64/Python.framework/Python
printf '%s  %s\n' 26e193ee90dc756ea4aec412e329f68355af34958a0509500b1d593fe550710a \
  "$pybin" >"$pyroot/MANIFEST.sha256"
(cd "$pyroot" && shasum -a 256 -c MANIFEST.sha256)

fetch "$releases/v1.8-r1-ios.2/onnxruntime-1.30.0-ios-arm64.zip" \
  "$scratch/ort.zip" 104a71d45cba68a09643134a619d90a3dc38be366c261981d87f6a9fa758c81d
unzip -q "$scratch/ort.zip" -d "$ortroot"
ortbin=onnxruntime.xcframework/ios-arm64/onnxruntime.framework/onnxruntime
printf '%s  %s\n' 1a68904a1513ed02f4e3a7ea1162b1d341178b6df7a511a007062922765c88ec \
  "$ortbin" >"$ortroot/MANIFEST.sha256"
(cd "$ortroot" && shasum -a 256 -c MANIFEST.sha256)

wheel=numpy-2.5.3-cp312-cp312-ios_15_1_arm64_iphoneos.whl
fetch "$releases/v1.8-r1-ios.2/$wheel" "$scratch/$wheel" \
  7f1a21dbe7db76c953a5cd7459c0a84ae605c436f0b890a8e85a3c96f903da21
unzip -q "$scratch/$wheel" -d "$nproot/ios-arm64-iphoneos"
npbin=ios-arm64-iphoneos/numpy/_core/_multiarray_umath.cpython-312-iphoneos.so
printf '%s  %s\n' 0eb4a1e6dd825d5f0bdb6ee5788b0598f5e78b2d9b8058cf430aadec72d26e7f \
  "$npbin" >"$nproot/MANIFEST.sha256"
(cd "$nproot" && shasum -a 256 -c MANIFEST.sha256)
```

The Python archive supplies the device framework and headers in `Python.xcframework/ios-arm64/Python.framework`, the pure standard library in `Python.xcframework/lib/python3.12`, and 66 device extensions under `Python.xcframework/ios-arm64/lib-arm64/python3.12/lib-dynload`. The device NumPy wheel supplies 19 native modules. The product builder checks their device architectures and records the selected inputs and hashes in its manifest.

## Build

Use a new absolute output path outside the checkout. The preflight checks that the input layout, checksums, and device slices match the build.

```bash
export CR_DATA_ROOT="$HOME/fl-royale-ios-data"
out="$CR_DATA_ROOT/artifacts/my-device-product"
python3 scripts/build-app-product-device.py --preflight-only --data-root "$CR_DATA_ROOT" --out "$out"
make app-product-device CR_DATA_ROOT="$CR_DATA_ROOT" OUT="$out"
```

A successful build prints `PRODUCT_STATIC_READY` and writes `NR.app` and `product-manifest.json` to the output directory. The application bundle is ad-hoc signed. To install it, sign it with your own development identity and provisioning profile using the release's installation kit. The matching runtime is included in the install kit. See [installation instructions](docs/ios-install-kit.md).

## Host tests

After preparing the inputs, use a Python environment with NumPy installed and run
`bash tests/run-host.sh` from the checkout. The tests exercise replay navigation,
independent simulation worlds, review scoring and Everlight observations with synthetic matches.
