#pragma once

// Darwin-only logging. The Android probe used __android_log_print/liblog;
// this translation unit deliberately uses os_log plus an optional file, and
// never pulls in jni.h or liblog.

#include <cstdarg>

namespace crprobe {

// level is "info" or "error". Every line goes to os_log and to stderr; when
// CRPROBE_IOS_LOG_FILE is set the line is also appended to that file so a
// self-hosting verification run can keep raw evidence.
void log_line(const char *level, const char *format, ...) __attribute__((format(printf, 2, 3)));

}  // namespace crprobe

#define CRPROBE_LOGI(...) ::crprobe::log_line("info", __VA_ARGS__)
#define CRPROBE_LOGE(...) ::crprobe::log_line("error", __VA_ARGS__)
