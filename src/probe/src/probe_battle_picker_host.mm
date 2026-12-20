// probe_battle_picker_host.mm — the real iOS presentation half of the battle
// picker (Android: BattlePickerRouter.java:44-205).
//
// Chain:
//   engine_local_main_battle_click_json (probe_engine_bridge.cpp)
//     -> RequestBattlePickerFromGameThread (probe_battle_picker_bridge.cpp)
//       -> dlsym("crprobe_battle_picker_request") (this file)
//         -> firstlight/ai_catalog.json + model-artifact availability
//           -> default UIKit/AppKit picker (or an installed presenter)
//             -> FLHostLoadOrt (the live lib_flai_host ORT carrier)
//               -> crprobe_battle_picker_native_on_ready(request, id, generation)
//
// The only Android pieces without a 1:1 iOS object are:
//   * JNI FindClass/CallStaticBooleanMethod -> the C symbol above (already the
//     bridge's documented seam);
//   * GameOrtBootstrap.PolicyLease -> a host-local commit counter
//     (GameOrtBootstrap.java:108 increments `generation` on a committed model
//     switch).  There is no Objective-C PolicyLease in this port, so this is
//     NOT an ORT lease/generation check (F6, mechanism substitution recorded in


//   * SharedPreferences -> NSUserDefaults ("selected_opponent_id").
//
// No game object is touched.  No runtime __TEXT write, mprotect, RWX or JIT is
// used.  The UI is a normal UIAlertController / NSAlert.
//


// through patch_app_buildtime.py:245-275, and probe_bootstrap.cpp:218-242 calls
// configure() and publish_buildtime_carrier().  A real BattlePage click therefore
// reaches this half on a patched app; the remaining explicit triggers are the
// probe verb `local-main-battle-click` and the host harness, and no live


#include "probe_battle_picker_host.h"

#include <dlfcn.h>
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <TargetConditionals.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>
#include <mutex>
#include <string>
#include <vector>

#if TARGET_OS_OSX
#import <AppKit/AppKit.h>
#else
#import <UIKit/UIKit.h>
#endif

#include "probe_battle_picker_bridge.h"
#include "probe_log.h"

namespace {

using crprobe::battlepicker::BattlePickerPresenter;
using crprobe::battlepicker::PickerCancelledFn;
using crprobe::battlepicker::PickerChoice;
using crprobe::battlepicker::PickerSelectedFn;

constexpr const char *kCatalogFile = "ai_catalog.json";
constexpr const char *kSchemaFile = "production_tensor_schema_uint8.json";
constexpr const char *kBindingFile = "binding_fullshape_uint8.json";
constexpr const char *kCatalogSchema = "firstlight-android-ai-catalog.v1";
constexpr const char *kSelectedDefaultsKey = "selected_opponent_id";
constexpr std::size_t kMaxCatalogBytes = 16 * 1024;

// All mutable host state is process-global, exactly like the Android static
// router.  `g_mutex` protects the presenter, the one pending request and the
// committed model generation; the UI itself runs on the main thread.
std::mutex g_mutex;
BattlePickerPresenter g_presenter;
bool g_have_presenter = false;

struct PendingRequest {
  bool active = false;
  std::uint64_t request_id = 0;
  std::uint64_t token = 0;
  // Scene the request belongs to (Android: the Activity the router captured).
  // An unretained identity token; never dereferenced.
  void *scene_token = nullptr;
};
PendingRequest g_pending;
std::uint64_t g_request_token = 0;


// CurrentSceneToken() cannot return the live UIWindowScene identity that
// UISceneDidDisconnectNotification carries and the scene-token match branch
// below would stay unreachable.  The harness pins the identity recorded by
// the next requests; the product never sets it (nullptr keeps the platform
// lookup), so production identity still comes from the window/scene.
void *g_scene_token_override = nullptr;

// Android isUsable(activity) / activity == currentGameActivity() has no separate
// state here: BattlePickerSceneTeardown below matches the request's scene token
// and invalidates the token pair at the lifecycle event, which is the same
// cancel the reference's recheck produces.  PreloadAndCommit runs that recheck
// and the ready handoff in one g_mutex section, so a teardown is totally
// ordered with them exactly like the reference's UI-thread serialization


// Host-local commit counter (GameOrtBootstrap.java:108 shape).  Incremented
// once per committed local selection.  This is NOT an ORT PolicyLease or an
// ORT generation check (F6): iOS has no PolicyLease object in this port, so
// the counter only rejects a superseded host selection token.  Starts at 0 so
// the first successful preload reports 1 (> 0, the bridge ready predicate at
// battle_picker_bridge.cpp:136-157).
std::int64_t g_model_generation = 0;
std::string g_selected_id;

// A catalog choice and its installed model ABI resources.
struct CatalogChoice {
  std::string id;
  std::string label;
  std::string description;
  std::string artifact;
  std::string schema_file = kSchemaFile;
  std::string binding_file = kBindingFile;
  bool available = false;
};

// ---------------------------------------------------------------------------
// Resource + catalog
// ---------------------------------------------------------------------------

std::string ResourceRoot() {
  // flai_boot.m resolves its firstlight/ payload from the executable directory
  // (<NR.app>/firstlight); the same layout holds the catalog and ABI JSON.
  static std::string root = [] {
    char executable[4096] = {};
    std::uint32_t size = sizeof(executable);
    if (_NSGetExecutablePath(executable, &size) != 0) return std::string();
    char resolved[4096] = {};
    if (realpath(executable, resolved) == nullptr) {
      std::snprintf(resolved, sizeof(resolved), "%s", executable);
    }
    char *slash = std::strrchr(resolved, '/');
    if (slash == nullptr) return std::string();
    *slash = '\0';
    return std::string(resolved);
  }();
  return root;
}

std::string FirstlightPath(const char *name) {
  const std::string root = ResourceRoot();
  if (root.empty()) return std::string();
  return root + "/firstlight/" + name;
}

bool FileExists(const std::string &path) {
  struct stat info = {};
  return !path.empty() && stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

bool ReadFile(const std::string &path, std::string *out) {
  @autoreleasepool {
    NSData *data = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path.c_str()]];
    if (data == nil) return false;
    if (data.length == 0) {
      out->clear();
    } else {
      out->assign(static_cast<const char *>(data.bytes), data.length);
    }
    return true;
  }
}


// The catalog uses the policy ids; the bundled artifacts use the shorter names.
bool ModelArtifact(const std::string &id, std::string *artifact) {
  static const struct {
    const char *id;
    const char *artifact;
  } kMap[] = {
      {"general", "v4_general_fullshape_uint8_embedded.onnx"},
      {"il", "v4_il_fullshape_uint8_embedded.onnx"},
      {"active_il", "v4_active_il_fullshape_uint8_embedded.onnx"},
      {"hog26_proactive", "v4_hog26_1_fullshape_uint8_embedded.onnx"},
      {"hog26_measured", "v4_hog26_2_fullshape_uint8_embedded.onnx"},
      {"everlight", "v4_everlight_fullshape_uint8_embedded.onnx"},
  };
  for (const auto &entry : kMap) {
    if (id == entry.id) {
      *artifact = entry.artifact;
      return true;
    }
  }
  return false;
}

bool ValidCatalogId(const std::string &id) {
  // AiOpponentPicker.java:95: [a-z0-9_]{1,48}.
  if (id.empty() || id.size() > 48) return false;
  for (const char character : id) {
    const bool ok = (character >= 'a' && character <= 'z') ||
                    (character >= '0' && character <= '9') || character == '_';
    if (!ok) return false;
  }
  return true;
}

bool ReadCatalogAbiBasename(NSDictionary *model, NSString *key, std::string *basename) {
  id value = model[key];
  if (value == nil) return true;
  if (![value isKindOfClass:[NSString class]]) return false;
  NSString *name = (NSString *)value;
  const char *utf8 = name.UTF8String;
  if (utf8 == nullptr || ![name hasSuffix:@".json"] || [name containsString:@"/"] ||
      std::strlen(utf8) != [name lengthOfBytesUsingEncoding:NSUTF8StringEncoding]) {
    return false;
  }
  basename->assign(utf8);
  return true;
}

bool ParseCatalog(std::vector<CatalogChoice> *choices, std::string *reason) {
  const std::string path = FirstlightPath(kCatalogFile);
  if (!FileExists(path)) {
    *reason = "firstlight/ai_catalog.json missing";
    return false;
  }
  @autoreleasepool {
    NSData *data = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path.c_str()]];
    if (data == nil || data.length == 0 || data.length > kMaxCatalogBytes) {
      *reason = "firstlight/ai_catalog.json unreadable or oversized";
      return false;
    }
    NSError *error = nil;
    id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:&error];
    if (![parsed isKindOfClass:[NSDictionary class]]) {
      *reason = "firstlight/ai_catalog.json is not an object";
      return false;
    }
    NSDictionary *root = (NSDictionary *)parsed;
    NSString *schema = root[@"schema"];
    if (![schema isKindOfClass:[NSString class]] || ![schema isEqualToString:[NSString stringWithUTF8String:kCatalogSchema]]) {
      *reason = "unsupported AI catalog schema";
      return false;
    }
    NSArray *models = root[@"models"];
    if (![models isKindOfClass:[NSArray class]] || models.count < 1 || models.count > 16) {
      *reason = "invalid AI catalog size";
      return false;
    }
    NSMutableSet<NSString *> *ids = [NSMutableSet set];
    for (NSUInteger index = 0; index < models.count; ++index) {
      id entry = models[index];
      if (![entry isKindOfClass:[NSDictionary class]]) {
        *reason = "invalid AI catalog entry";
        return false;
      }
      NSDictionary *model = (NSDictionary *)entry;
      NSString *identifier = model[@"id"];
      NSString *label = model[@"label"];
      id descriptionValue = model[@"description"];
      NSString *description =
          [descriptionValue isKindOfClass:[NSString class]] ? (NSString *)descriptionValue : @"";
      if (![identifier isKindOfClass:[NSString class]] ||
          ![label isKindOfClass:[NSString class]]) {
        *reason = "invalid AI catalog entry";
        return false;
      }
      const char *identifierUtf8 = identifier.UTF8String;
      if (identifierUtf8 == nullptr || !ValidCatalogId(identifierUtf8)) {
        *reason = "invalid AI catalog id";
        return false;
      }
      if (label.length == 0 || label.length > 96 || description.length > 96) {
        *reason = "invalid AI catalog label/description";
        return false;
      }
      if ([ids containsObject:identifier]) {
        *reason = "duplicate AI catalog id";
        return false;
      }
      [ids addObject:identifier];
      CatalogChoice choice;
      choice.id = identifierUtf8;
      const char *labelUtf8 = label.UTF8String;
      choice.label = labelUtf8 != nullptr ? labelUtf8 : choice.id.c_str();
      const char *descriptionUtf8 = description.UTF8String;
      choice.description = descriptionUtf8 != nullptr ? descriptionUtf8 : "";
      if (!ReadCatalogAbiBasename(model, @"tensor_schema", &choice.schema_file) ||
          !ReadCatalogAbiBasename(model, @"tensor_binding", &choice.binding_file)) {
        *reason = "invalid AI catalog ABI filename";
        return false;
      }
      choice.available = ModelArtifact(choice.id, &choice.artifact) &&
                         FileExists(FirstlightPath(choice.artifact.c_str())) &&
                         FileExists(FirstlightPath(choice.schema_file.c_str())) &&
                         FileExists(FirstlightPath(choice.binding_file.c_str()));
      choices->push_back(std::move(choice));
    }
    NSString *defaultId = root[@"default"];
    if (![defaultId isKindOfClass:[NSString class]] || ![ids containsObject:defaultId]) {
      *reason = "AI catalog default is missing";
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// ORT preload (Android: GameOrtBootstrap.setModel + PolicyLease)
//
// Android shape (BattlePickerRouter.java:121-156, GameOrtBootstrap.java:93-168):
//   * setModel() hands the load to the AI switch worker and returns a Future;
//   * the picker's single preloadWaiter thread waits ready.get(120 s);
//   * timeout/interrupt/exception reaches showFailureAndCancel -> cancel;
//   * the superseded load keeps running, but its commit is dropped because the
//     router's pending token no longer matches (GameOrtBootstrap.java:105-110).
// iOS keeps the same two-queue shape: LoadQueue() is the AI worker and
// PreloadQueue() is the bounded waiter, so a stuck load cannot pin the waiter

// ---------------------------------------------------------------------------

dispatch_queue_t LoadQueue() {
  static dispatch_queue_t queue =
      dispatch_queue_create("firstlight.battlepicker.load", DISPATCH_QUEUE_CONCURRENT);
  return queue;
}

// BattlePickerRouter.java:29 MODEL_WAIT_SECONDS = 120.  The environment knob is
// a diagnostics/test override; the product keeps 120 s.
std::uint64_t PreloadWaitMs() {
  constexpr std::uint64_t kDefaultMs = 120000;
  constexpr std::uint64_t kMaxMs = 3600000;
  const char *env = std::getenv("CRPROBE_BATTLE_PICKER_PRELOAD_WAIT_MS");
  if (env == nullptr || *env == '\0') return kDefaultMs;
  char *end = nullptr;
  const unsigned long long parsed = std::strtoull(env, &end, 10);
  if (end == env || parsed == 0) return kDefaultMs;
  return parsed > kMaxMs ? kMaxMs : static_cast<std::uint64_t>(parsed);
}

struct LoadOutcome {
  bool ok = false;
  std::string reason;
};

// Runs on LoadQueue(): the resource checks and the carrier call both belong to
// the bounded window, exactly like OnDeviceOrtPolicy.preload() inside the
// Android Future.
LoadOutcome RunLoad(const std::string &aiId) {
  LoadOutcome outcome;
  std::vector<CatalogChoice> catalog;
  if (!ParseCatalog(&catalog, &outcome.reason)) return outcome;
  const auto choice = std::find_if(catalog.begin(), catalog.end(), [&aiId](const CatalogChoice &model) {
    return model.id == aiId;
  });
  if (choice == catalog.end()) {
    outcome.reason = "unknown AI id";
    return outcome;
  }
  if (!choice->available) {
    outcome.reason = "picker model/ABI resource missing";
    return outcome;
  }
  const std::string modelPath = FirstlightPath(choice->artifact.c_str());
  std::string schema;
  std::string binding;
  if (!ReadFile(FirstlightPath(choice->schema_file.c_str()), &schema) ||
      !ReadFile(FirstlightPath(choice->binding_file.c_str()), &binding)) {
    outcome.reason = "picker ABI JSON unreadable";
    return outcome;
  }

  // The live ORT carrier is lib_flai_host.dylib (flai_host_bootstrap.m:45).
  // GameOrtBootstrap.setModel(context, aiId, spec) commits the selection under
  // (aiId, model SHA-256) and PolicyLease reports it (GameOrtBootstrap.java:
  // 100-136, 150-157).  The identity-carrying carrier entry does the same for
  // _flort.load, so the picked model's lease matches prepareMatch's ai-id check.
  // A missing carrier is fail-closed, not a fabricated ready.
  using LoadOrtFn = int (*)(const char *, const char *, const char *, const char *);
  using IsInitializedFn = int (*)(void);
  using GilEnsureFn = int (*)(void);
  using GilReleaseFn = void (*)(int);
  LoadOrtFn load =
      reinterpret_cast<LoadOrtFn>(dlsym(RTLD_DEFAULT, "FLHostLoadOrtFromFile"));
  IsInitializedFn initialized =
      reinterpret_cast<IsInitializedFn>(dlsym(RTLD_DEFAULT, "Py_IsInitialized"));
  GilEnsureFn gilEnsure =
      reinterpret_cast<GilEnsureFn>(dlsym(RTLD_DEFAULT, "PyGILState_Ensure"));
  GilReleaseFn gilRelease =
      reinterpret_cast<GilReleaseFn>(dlsym(RTLD_DEFAULT, "PyGILState_Release"));
  if (load == nullptr || initialized == nullptr || gilEnsure == nullptr || gilRelease == nullptr) {
    outcome.reason = "lib_flai_host ORT carrier unavailable";
    return outcome;
  }
  if (initialized() == 0) {
    outcome.reason = "CPython is not initialized";
    return outcome;
  }
  // FLHostLoadOrt calls into CPython; flai_boot.m releases the GIL after boot,
  // so the preload worker must own it for the duration of the load.
  const int gilState = gilEnsure();
  const int result = load(modelPath.c_str(), schema.c_str(), binding.c_str(), aiId.c_str());
  gilRelease(gilState);
  if (result != 0) {
    outcome.reason = "ORT model load failed";
    return outcome;
  }
  outcome.ok = true;
  return outcome;
}

// Android: ready.get(MODEL_WAIT_SECONDS, TimeUnit.SECONDS)
// (BattlePickerRouter.java:135).  A timeout leaves the load running; its later
// commit is rejected by the token check in PreloadAndCommit, so no ready is
// produced after the cancel.
bool PreloadModel(const std::string &aiId, std::string *reason, bool *timed_out) {
  *timed_out = false;
  auto outcome = std::make_shared<LoadOutcome>();
  dispatch_semaphore_t finished = dispatch_semaphore_create(0);
  const std::string id = aiId;
  dispatch_async(LoadQueue(), ^{
    *outcome = RunLoad(id);
    dispatch_semaphore_signal(finished);
  });
  const std::uint64_t waitMs = PreloadWaitMs();
  const long waited = dispatch_semaphore_wait(
      finished, dispatch_time(DISPATCH_TIME_NOW, static_cast<std::int64_t>(waitMs) * 1000000LL));
  if (waited != 0) {
    *timed_out = true;
    *reason = "ORT model load timed out";
    return false;
  }
  *reason = outcome->reason;
  return outcome->ok;
}

// ---------------------------------------------------------------------------
// Request state machine
// ---------------------------------------------------------------------------

void HostSelected(void *, std::uint64_t request_id, const char *ai_id);
void HostCancelled(void *, std::uint64_t request_id);

dispatch_queue_t PreloadQueue() {
  static dispatch_queue_t queue =
      dispatch_queue_create("firstlight.battlepicker.preload", DISPATCH_QUEUE_SERIAL);
  return queue;
}

void ReportCancellation(std::uint64_t request_id, const char *notice) {
  if (notice != nullptr) {
    using PostNoticeFn = void (*)(const char *);
    auto post_notice = reinterpret_cast<PostNoticeFn>(dlsym(RTLD_DEFAULT, "FLHostSessionPostNotice"));
    if (post_notice != nullptr) post_notice(notice);
  }
  crprobe_battle_picker_native_on_cancelled(request_id);
}

void DeliverCancelled(std::uint64_t request_id, const char *notice = nullptr) {
  bool deliver = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pending.active && g_pending.request_id == request_id) {
      g_pending.active = false;
      ++g_request_token;  // invalidate an in-flight preload
      deliver = true;
    }
  }
  if (deliver) ReportCancellation(request_id, notice);
}

// Android showFailureAndCancel (BattlePickerRouter.java:182-193): release the
// request only while it is still current, and queue its notice before cancel.
void CancelIfCurrent(std::uint64_t request_id, std::uint64_t token, const char *why,
                     const std::string &aiId, const std::string &reason) {
  bool cancel = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pending.active && g_pending.request_id == request_id &&
        g_pending.token == token && g_request_token == token) {
      g_pending.active = false;
      ++g_request_token;
      cancel = true;
    }
  }
  CRPROBE_LOGE("%s id=%s reason=%s", why, aiId.c_str(), reason.c_str());
  if (cancel) ReportCancellation(request_id, "AI 模型加载失败");
}

void PreloadAndCommit(std::uint64_t request_id, std::uint64_t token, std::string aiId) {
  std::string reason;
  bool timed_out = false;
  const bool loaded = PreloadModel(aiId, &reason, &timed_out);
  if (!loaded) {
    CancelIfCurrent(request_id, token,
                    timed_out ? "battle picker preload timed out"
                              : "battle picker preload failed",
                    aiId, reason);
    return;
  }

  std::int64_t generation = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool current = g_pending.active && g_pending.request_id == request_id &&
                         g_pending.token == token && g_request_token == token;
    // BattlePickerRouter.java:161-166: finishReady rechecks pendingRequest,
    // isUsable(activity), activity == currentGameActivity() and isCurrent(lease)
    // immediately before :174 nativeOnBattleReady.  The scene half is
    // BattlePickerSceneTeardown's match-and-cancel (it bumps g_request_token, so
    // `current` is already false when the scene went away); the token pair is
    // the isCurrent half (F6).  The recheck and the native handoff run in this
    // one critical section, so a scene teardown -- which takes the same mutex --
    // is totally ordered with them: teardown first invalidates the token and
    // this check returns without delivering, handoff first leaves nothing for
    // teardown to cancel.  crprobe_battle_picker_native_on_ready takes only the
    // bridge mutex and never calls back into the host, so host -> bridge has no
    
    if (!current) return;
    ++g_model_generation;
    g_selected_id = aiId;
    g_pending.active = false;
    generation = g_model_generation;

    // AiOpponentPicker.rememberSelectedId parity: only a verified model is
    // saved (BattlePickerRouter.java:167-170, before :174).  A command-line
    // host (the harness) has no bundle identifier, so it owns no preferences
    // domain; an app bundle does.
    @autoreleasepool {
      NSString *value = [NSString stringWithUTF8String:aiId.c_str()];
      if (value != nil && [NSBundle mainBundle].bundleIdentifier != nil) {
        [[NSUserDefaults standardUserDefaults]
            setObject:value
               forKey:[NSString stringWithUTF8String:kSelectedDefaultsKey]];
      }
    }
    crprobe_battle_picker_native_on_ready(request_id, aiId.c_str(), generation);
  }

  CRPROBE_LOGI("battle picker ready request=%llu id=%s generation=%lld",
               static_cast<unsigned long long>(request_id), aiId.c_str(),
               static_cast<long long>(generation));
}

void HostSelected(void *, std::uint64_t request_id, const char *ai_id) {
  if (ai_id == nullptr) {
    HostCancelled(nullptr, request_id);
    return;
  }
  const std::string aiId(ai_id);
  std::uint64_t token = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_pending.active || g_pending.request_id != request_id) return;  // stale UI callback
    token = g_pending.token;
  }
  dispatch_async(PreloadQueue(), ^{
    PreloadAndCommit(request_id, token, aiId);
  });
}

void HostCancelled(void *, std::uint64_t request_id) {
  bool deliver = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pending.active && g_pending.request_id == request_id) {
      g_pending.active = false;
      ++g_request_token;
      deliver = true;
    }
  }
  if (deliver) crprobe_battle_picker_native_on_cancelled(request_id);
}

// ---------------------------------------------------------------------------
// Scene lifecycle (Android: Activity destroyed -> isUsable/currentGameActivity)
// ---------------------------------------------------------------------------

// Android currentGameActivity() (BattlePickerRouter.java:63-76).  Main thread
// only; the returned value is an unretained identity token, never dereferenced.
void *CurrentSceneToken() {
#if TARGET_OS_OSX
  NSWindow *window = NSApp.keyWindow != nil ? NSApp.keyWindow : NSApp.mainWindow;
  return window != nil ? (__bridge void *)window : nullptr;
#else
  UIApplication *application = [UIApplication sharedApplication];
  if (application == nil) return nullptr;
  for (UIScene *scene in application.connectedScenes) {
    if (![scene isKindOfClass:[UIWindowScene class]]) continue;
    for (UIWindow *window in ((UIWindowScene *)scene).windows) {
      if (window.isKeyWindow) return (__bridge void *)scene;
    }
  }
  return nullptr;
#endif
}

// Android currentGameActivity() identity used by request acceptance.
void *CapturedSceneToken() {
  return g_scene_token_override != nullptr ? g_scene_token_override
                                           : CurrentSceneToken();
}

// Android has no teardown hook: the JVM router class outlives every Activity and
// an in-flight request dies in the isUsable/currentGameActivity recheck.  iOS
// scenes do go away, so this TU observes the platform notifications and drives
// BattlePickerSceneTeardown (F5).  Registration happens once, from the first
// accepted request.
void EnsureLifecycleObservers() {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
#if TARGET_OS_OSX
    [center addObserverForName:NSApplicationWillTerminateNotification
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                     usingBlock:^(__unused NSNotification *note) {
      crprobe::battlepicker::BattlePickerSceneTeardown(nullptr, true);
    }];
#else
    // String names avoid a UIKit symbol dependency for the observer table.
    [center addObserverForName:@"UISceneDidDisconnectNotification"
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                     usingBlock:^(__unused NSNotification *note) {
      crprobe::battlepicker::BattlePickerSceneTeardown((__bridge void *)note.object, false);
    }];
    [center addObserverForName:@"UIApplicationWillTerminateNotification"
                        object:nil
                         queue:[NSOperationQueue mainQueue]
                     usingBlock:^(__unused NSNotification *note) {
      crprobe::battlepicker::BattlePickerSceneTeardown(nullptr, true);
    }];
#endif
  });
}

// ---------------------------------------------------------------------------
// Default presenter
// ---------------------------------------------------------------------------

#if TARGET_OS_OSX

bool DefaultAvailable(void *) {
  return NSApp != nil && (NSApp.keyWindow != nil || NSApp.mainWindow != nil);
}

bool DefaultPresent(void *, const PickerChoice *choices, std::size_t count,
                    std::uint64_t request_id, PickerSelectedFn selected,
                    PickerCancelledFn cancelled) {
  if (count == 0) return false;
  @autoreleasepool {
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = @"选择对战 AI";
    NSPopUpButton *popup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 320, 26)
                                                      pullsDown:NO];
    NSInteger firstAvailable = -1;
    for (std::size_t index = 0; index < count; ++index) {
      const char *label = choices[index].label != nullptr ? choices[index].label : "";
      NSString *title = [NSString stringWithFormat:@"%s%s", label,
                                                   choices[index].available ? "" : " (未安装)"];
      [popup addItemWithTitle:title != nil ? title : @""];
      NSMenuItem *item = [popup lastItem];
      if (!choices[index].available) {
        item.enabled = NO;
      } else if (firstAvailable < 0) {
        firstAvailable = static_cast<NSInteger>(index);
      }
    }
    if (firstAvailable < 0) {
      [popup release];
      [alert release];
      return false;
    }
    [popup selectItemAtIndex:firstAvailable];
    alert.accessoryView = popup;
    [alert addButtonWithTitle:@"确定"];
    [alert addButtonWithTitle:@"取消"];
    const NSModalResponse response = [alert runModal];
    if (response == NSAlertFirstButtonReturn) {
      const NSInteger selectedIndex = [popup indexOfSelectedItem];
      if (selectedIndex >= 0 && static_cast<std::size_t>(selectedIndex) < count &&
          choices[selectedIndex].available) {
        selected(nullptr, request_id, choices[selectedIndex].id);
      } else {
        cancelled(nullptr, request_id);
      }
    } else {
      cancelled(nullptr, request_id);
    }
    [popup release];
    [alert release];
    return true;
  }
}

#else  // iOS / macCatalyst

bool DefaultAvailable(void *) {
  UIApplication *application = [UIApplication sharedApplication];
  if (application == nil) return false;
  for (UIScene *scene in application.connectedScenes) {
    if (![scene isKindOfClass:[UIWindowScene class]]) continue;
    for (UIWindow *window in ((UIWindowScene *)scene).windows) {
      if (window.isKeyWindow && window.rootViewController != nil) return true;
    }
  }
  return false;
}

bool DefaultPresent(void *, const PickerChoice *choices, std::size_t count,
                    std::uint64_t request_id, PickerSelectedFn selected,
                    PickerCancelledFn cancelled) {
  if (count == 0) return false;
  @autoreleasepool {
    UIApplication *application = [UIApplication sharedApplication];
    UIWindow *keyWindow = nil;
    for (UIScene *scene in application.connectedScenes) {
      if (![scene isKindOfClass:[UIWindowScene class]]) continue;
      for (UIWindow *window in ((UIWindowScene *)scene).windows) {
        if (window.isKeyWindow) {
          keyWindow = window;
          break;
        }
      }
      if (keyWindow != nil) break;
    }
    UIViewController *host = keyWindow.rootViewController;
    if (host == nil) return false;
    while (host.presentedViewController != nil) host = host.presentedViewController;
    if (host.view.window == nil) return false;

    UIAlertController *alert =
        [UIAlertController alertControllerWithTitle:@"选择对战 AI"
                                            message:nil
                                     preferredStyle:UIAlertControllerStyleAlert];
    bool anyAvailable = false;
    for (std::size_t index = 0; index < count; ++index) {
      const bool available = choices[index].available;
      anyAvailable = anyAvailable || available;
      const char *label = choices[index].label != nullptr ? choices[index].label : "";
      NSString *title = [NSString stringWithUTF8String:label];
      std::string aiId = choices[index].id;  // copied into the block; pointers are call-scoped
      UIAlertAction *action =
          [UIAlertAction actionWithTitle:title != nil ? title : @""
                                   style:UIAlertActionStyleDefault
                                 handler:^(UIAlertAction *ignored) {
                                   (void)ignored;
                                   selected(nullptr, request_id, aiId.c_str());
                                 }];
      action.enabled = available;
      [alert addAction:action];
    }
    if (!anyAvailable) return false;
    [alert addAction:[UIAlertAction actionWithTitle:@"取消"
                                              style:UIAlertActionStyleCancel
                                            handler:^(UIAlertAction *ignored) {
                                              (void)ignored;
                                              cancelled(nullptr, request_id);
                                            }]];
    [host presentViewController:alert animated:YES completion:nil];
    return true;
  }
}

#endif

const BattlePickerPresenter &DefaultPresenter() {
  static const BattlePickerPresenter kDefault{nullptr, &DefaultAvailable, &DefaultPresent};
  return kDefault;
}

// ---------------------------------------------------------------------------
// Request entry
// ---------------------------------------------------------------------------

void HandleRequest(BattlePickerPresenter presenter, std::uint64_t request_id) {
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_pending.active || g_pending.request_id != request_id) return;
  }

  std::vector<CatalogChoice> catalog;
  std::string reason;
  if (!ParseCatalog(&catalog, &reason)) {
    CRPROBE_LOGE("battle picker catalog rejected: %s", reason.c_str());
    DeliverCancelled(request_id, "无法打开 AI 选择");
    return;
  }
  bool anyAvailable = false;
  for (const CatalogChoice &choice : catalog) anyAvailable = anyAvailable || choice.available;
  if (!anyAvailable) {
    CRPROBE_LOGE("battle picker has no installed AI model");
    DeliverCancelled(request_id, "未找到可用的本地 AI 模型");
    return;
  }

  std::vector<PickerChoice> view;
  view.reserve(catalog.size());
  for (const CatalogChoice &choice : catalog) {
    view.push_back(
        PickerChoice{choice.id.c_str(), choice.label.c_str(), choice.description.c_str(), choice.available});
  }
  // AiOpponentPicker/BattlePickerRouter re-check pendingRequest before showing:
  // a cancel/forget during catalog parsing must not open a stale dialog.
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_pending.active || g_pending.request_id != request_id) return;
  }
  const bool presented =
      presenter.present(presenter.context, view.data(), view.size(), request_id, &HostSelected,
                        &HostCancelled);
  if (!presented) {
    CRPROBE_LOGE("battle picker presentation unavailable");
    DeliverCancelled(request_id, "无法打开 AI 选择");
  }
}

bool RequestFromClient(std::uint64_t request_id) {
  // BattlePickerRouter.java:45.
  if (request_id == 0) return false;

  BattlePickerPresenter presenter;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    presenter = g_have_presenter ? g_presenter : DefaultPresenter();
  }
  if (presenter.available == nullptr || presenter.present == nullptr) return false;

  // Capture the current scene (Android currentGameActivity) before the request
  // becomes visible, so a disconnect that races the acceptance is matched.
  bool available = false;
  void *scene_token = nullptr;
  if (pthread_main_np() != 0) {
    available = presenter.available(presenter.context);
    if (available) scene_token = CapturedSceneToken();
  } else {
    // The game thread is not the main thread: check usability synchronously
    // (the Android router checks the Activity before returning) and then
    // present on the main queue without blocking the game thread on the dialog.
    __block bool scene_available = false;
    __block void *scene = nullptr;
    dispatch_sync(dispatch_get_main_queue(), ^{
      scene_available = presenter.available(presenter.context);
      if (scene_available) scene = CapturedSceneToken();
    });
    available = scene_available;
    scene_token = scene;
  }

  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_request_token;
    g_pending.active = true;
    g_pending.request_id = request_id;
    g_pending.token = g_request_token;
    g_pending.scene_token = scene_token;
    g_pending.scene_token = scene_token;
  }
  EnsureLifecycleObservers();

  if (!available) {
    DeliverCancelled(request_id);
    return false;
  }

  if (pthread_main_np() != 0) {
    HandleRequest(presenter, request_id);
    return true;
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    HandleRequest(presenter, request_id);
  });
  return true;
}

// The product face already owns the AI selection (the shell's AI page), so
// the modal presenter half is replaced by that page.  This is the same
// BattlePickerRouter.finishReady hand-off as the selected callback:
// revalidate the one pending request token, preload the chosen model on the
// bounded PreloadQueue, then report nativeOnBattleReady or
// nativeOnBattleCancelled exactly once.  The bridge allocated the request id
// and owns the ready mailbox; nothing here fabricates either.
bool SelectFromClient(std::uint64_t request_id, const std::string &ai_id) {
  if (request_id == 0 || ai_id.empty()) return false;
  // Android currentGameActivity() identity (BattlePickerRouter.java:63-76):
  // capture it before the request becomes visible so a scene disconnect that
  // races the preload cancels the same request.
  __block void *scene_token = nullptr;
  if (pthread_main_np() != 0) {
    scene_token = CapturedSceneToken();
  } else {
    dispatch_sync(dispatch_get_main_queue(), ^{
      scene_token = CapturedSceneToken();
    });
  }
  std::uint64_t token = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pending.active) return false;
    ++g_request_token;
    token = g_request_token;
    g_pending.active = true;
    g_pending.request_id = request_id;
    g_pending.token = token;
    g_pending.scene_token = scene_token;
  }
  EnsureLifecycleObservers();
  const std::string id = ai_id;
  dispatch_async(PreloadQueue(), ^{
    PreloadAndCommit(request_id, token, id);
  });
  return true;
}

}  // namespace

namespace crprobe {
namespace battlepicker {

bool InstallBattlePickerPresenter(const BattlePickerPresenter *presenter) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (presenter == nullptr) {
    g_presenter = BattlePickerPresenter{};
    g_have_presenter = false;
    return true;
  }
  if (presenter->available == nullptr || presenter->present == nullptr) return false;
  g_presenter = *presenter;
  g_have_presenter = true;
  return true;
}

void BattlePickerSetSceneTokenOverrideForTest(void *scene_token) {
  g_scene_token_override = scene_token;
}

bool BattlePickerPresenterAvailable() {
  BattlePickerPresenter presenter;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    presenter = g_have_presenter ? g_presenter : DefaultPresenter();
  }
  return presenter.available != nullptr && presenter.available(presenter.context);
}

void BattlePickerSceneTeardown(void *scene_token, bool terminate) {
  std::uint64_t cancel_id = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool owns_request =
        g_pending.active && (g_pending.scene_token == nullptr || scene_token == nullptr ||
                             g_pending.scene_token == scene_token);
    if (terminate || owns_request) {
      if (g_pending.active) {
        cancel_id = g_pending.request_id;
        g_pending.active = false;
        ++g_request_token;
      }
    }
  }
  if (cancel_id != 0) {
    CRPROBE_LOGE("battle picker scene teardown cancels request=%llu terminate=%d",
                 static_cast<unsigned long long>(cancel_id), terminate ? 1 : 0);
    crprobe_battle_picker_native_on_cancelled(cancel_id);
  }
  if (terminate) ShutdownBattlePickerBridge();
}

}  // namespace battlepicker
}  // namespace crprobe

__attribute__((visibility("default")))
extern "C" bool crprobe_battle_picker_request(std::uint64_t request_id) {
  return RequestFromClient(request_id);
}

// Product-face selection half (see SelectFromClient).  The bridge resolves
// this symbol when the request id it allocated must be handed to a caller
// that already owns the AI UI.
__attribute__((visibility("default")))
extern "C" bool crprobe_battle_picker_select(std::uint64_t request_id, const char *ai_id) {
  if (ai_id == nullptr) return false;
  return SelectFromClient(request_id, std::string(ai_id));
}
