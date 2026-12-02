#pragma once

// Protocol and image identity constants shared by the bootstrap, the socket
// server, and the attestation writer. Kept in one header so the string the
// Android probe and cr_native_env.py agree on cannot drift inside this image.

namespace crprobe {

// Bundle identity this dylib reports. Overridable from build.sh via
// -DCRPROBE_IOS_PACKAGE_NAME=... ; the default names the probe, not the client.
#ifndef CRPROBE_IOS_PACKAGE_NAME
#define CRPROBE_IOS_PACKAGE_NAME "org.example.flroyale-ios"
#endif
#ifndef CRPROBE_IOS_ABI
#if defined(__APPLE__)
#include <TargetConditionals.h>
// macCatalyst is iOS-derived, so it must be tested before TARGET_OS_IPHONE.
#if TARGET_OS_MACCATALYST
#define CRPROBE_IOS_ABI "arm64-maccatalyst"
#elif TARGET_OS_SIMULATOR
#define CRPROBE_IOS_ABI "arm64-ios-sim"
#elif TARGET_OS_IPHONE
#define CRPROBE_IOS_ABI "arm64-ios"
#else
#define CRPROBE_IOS_ABI "arm64-macos"
#endif
#else
#define CRPROBE_IOS_ABI "arm64-unknown"
#endif
#endif

constexpr const char *kPackageName = CRPROBE_IOS_PACKAGE_NAME;
constexpr const char *kAbi = CRPROBE_IOS_ABI;
// Runner control protocol spoken on 127.0.0.1:26789. Must stay equal to
// contracts.py RUNNER_PROTOCOL_VERSION.
constexpr const char *kProtocolVersion = "cr-native-control.v1";
// Contract version emitted by attestation (C13 ratified option A).  The
// Python consumer still accepts v1; this probe emits v2 only.
constexpr const char *kAttestationVersionV1 = "runner-attestation.v1";
constexpr const char *kAttestationVersion = "runner-attestation.v2";

}  // namespace crprobe
