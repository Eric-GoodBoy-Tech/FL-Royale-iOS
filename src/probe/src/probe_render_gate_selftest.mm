// probe_render_gate_selftest.mm -- standalone runtime proof for the G6 render gate.
//
// Runs entirely on this Mac (real Metal stack, the same frameworks the
// macCatalyst client uses). It:
//   1. lets the probe_render_gate.mm constructor install the swizzle on
//      -[CAMetalLayer nextDrawable];
//   2. drives a real CAMetalLayer present loop (nextDrawable -> command buffer
//      -> presentDrawable:) and shows the gate PASSES frames through when open;
//   3. arms the gate (crprobe_render_gate_set(1)) and shows the frame thread
//      PARKS inside nextDrawable, exactly like the Android eglSwapBuffers gate;
//   4. releases it and shows the parked frame RESUMES (frames still run).
//
// Build (system clang++):
//   clang++ -std=c++17 -O2 -Wall -Wextra -Werror -arch arm64 -mmacosx-version-min=12.0 \
//     -o /tmp/render_gate_selftest probe_render_gate_selftest.mm probe_render_gate.mm \
//     -framework Foundation -framework QuartzCore -framework Metal -lobjc
//
// Exit code 0 == gate proven.

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include "probe_render_gate.h"

#include <cstdio>
#include <atomic>
#include <pthread.h>
#include <unistd.h>

namespace {

struct BlockProbe {
  CAMetalLayer *layer;
  std::atomic<bool> started{false};
  std::atomic<bool> finished{false};
  id drawable = nil;
};

void *block_probe_thread(void *raw) {
  BlockProbe *probe = static_cast<BlockProbe *>(raw);
  probe->started.store(true);
  probe->drawable = [probe->layer nextDrawable];
  probe->finished.store(true);
  return nullptr;
}

}  // namespace

int main() {
  @autoreleasepool {
    std::printf("[selftest] gate available=%d installed=%d\n", crprobe_render_gate_available(),
                crprobe_render_gate_install());

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (device == nil) {
      std::printf("[selftest] FAIL: no Metal device on this machine\n");
      return 2;
    }
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.drawableSize = CGSizeMake(64, 64);
    layer.framebufferOnly = NO;

    id<MTLCommandQueue> queue = [device newCommandQueue];
    if (queue == nil) {
      std::printf("[selftest] FAIL: no command queue\n");
      return 2;
    }

    // ---- phase A: gate open -> the present loop runs, frames pass through ----
    int presented = 0;
    for (int i = 0; i < 20; ++i) {
      id<CAMetalDrawable> drawable = [layer nextDrawable];
      if (drawable == nil) continue;
      id<MTLCommandBuffer> command_buffer = [queue commandBuffer];
      MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = drawable.texture;
      pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
      id<MTLRenderCommandEncoder> encoder = [command_buffer renderCommandEncoderWithDescriptor:pass];
      [encoder endEncoding];
      [command_buffer presentDrawable:drawable];
      [command_buffer commit];
      [command_buffer waitUntilCompleted];
      ++presented;
    }
    std::uint64_t calls = 0, blocks = 0, presents = 0;
    crprobe_render_gate_stats(&calls, &blocks, &presents);
    std::printf("[selftest] phase A (gate open): presented=%d nextDrawable=%llu presents=%llu blocks=%llu\n", presented,
                static_cast<unsigned long long>(calls), static_cast<unsigned long long>(presents),
                static_cast<unsigned long long>(blocks));
    if (presented <= 0 || calls < 20 || presents < static_cast<std::uint64_t>(presented)) {
      std::printf("[selftest] FAIL: present loop did not run through the gate\n");
      return 3;
    }

    // ---- phase B: gate armed -> the frame thread PARKS inside nextDrawable ----
    BlockProbe probe;
    probe.layer = layer;
    crprobe_render_gate_set(1);
    pthread_t thread = 0;
    if (pthread_create(&thread, nullptr, &block_probe_thread, &probe) != 0) {
      std::printf("[selftest] FAIL: could not start frame thread\n");
      return 4;
    }
    for (int i = 0; i < 300 && !probe.started.load(); ++i) usleep(1000);
    usleep(300 * 1000);  // 300ms with the gate armed
    const bool parked = probe.started.load() && !probe.finished.load();
    std::printf("[selftest] phase B (gate armed): thread_started=%d finished_within_300ms=%d parked=%d\n",
                probe.started.load() ? 1 : 0, probe.finished.load() ? 1 : 0, parked ? 1 : 0);

    // ---- phase C: gate released -> the parked frame RESUMES ----
    crprobe_render_gate_set(0);
    pthread_join(thread, nullptr);
    const bool resumed = probe.finished.load();
    crprobe_render_gate_stats(&calls, &blocks, &presents);
    std::printf("[selftest] phase C (gate released): resumed=%d drawable=%s nextDrawable=%llu blocks=%llu\n",
                resumed ? 1 : 0, probe.drawable != nil ? "nonnil" : "nil",
                static_cast<unsigned long long>(calls), static_cast<unsigned long long>(blocks));

    if (!parked || !resumed || blocks < 1) {
      std::printf("[selftest] FAIL: gate did not park+resume the frame thread\n");
      return 5;
    }
    std::printf("[selftest] PASS: G6 gate intercepts -[CAMetalLayer nextDrawable]; frames park while suppressed and "
                "resume when released\n");
    return 0;
  }
}
