/* libflai_ios.dylib -- the in-process AI runtime carrier (G-06).
 * Links the ONNX Runtime C API. In this bundle it carries ONLY the ORT engine:
 * the observation->ABI tensorizer and ABI->ActionV1 decoder are Python and are
 * not embedded, so flai_decide fails closed instead of fabricating an action.
 */
#include "onnxruntime_c_api.h"

__attribute__((visibility("default"))) const char *flai_ort_version(void) {
  const OrtApiBase *base = OrtGetApiBase();
  if (base == 0) return "ort-api-base-null";
  return base->GetVersionString();
}

__attribute__((visibility("default"))) int flai_embed_kind(void) { return 0; } /* ORT only */

__attribute__((visibility("default"))) int flai_decide(const char *obs, char *out, int cap) {
  (void)obs;
  (void)out;
  (void)cap;
  return -1; /* tensorizer absent: no decision */
}
