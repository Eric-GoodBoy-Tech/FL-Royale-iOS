#if !defined(FIRSTLIGHT_LOCAL_APP)

#include "probe_cold_clone_adapter.h"
#import "probe_runner_identity_record.h"

namespace crprobe::cold_clone {

int bind_installed_research_pins() {
  @autoreleasepool {
    NSString *bundle = [[NSBundle mainBundle] bundlePath];
    return CRProbeReadRunnerIdentityRecord(bundle.fileSystemRepresentation, crprobe_host_local_bind_pins);
  }
}

}  // namespace crprobe::cold_clone

#endif
