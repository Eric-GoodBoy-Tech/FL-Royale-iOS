#pragma once
#include <cstdint>
#include <mutex>

namespace crprobe { namespace dagger_post_action {
// Identity is supplied by the existing pre-load/promote lifecycle, not collect.
struct Owner {
  std::uint64_t manager=0, world=0, generation=0, epoch=0;
  bool valid() const { return manager && world && generation && epoch; }
  bool operator==(const Owner& o) const {
    return manager==o.manager && world==o.world && generation==o.generation && epoch==o.epoch;
  }
};
struct Token { Owner owner; std::uint64_t revision=0; };
// One lock also serializes tower ring publish/reset/snapshot, whose plain record
// payload must not race a reader merely because its sequence is atomic.
class State {
 public:
  std::recursive_mutex mutex;
  void begin(Owner owner) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    owner_=owner.valid()?owner:Owner{}; ++revision_;
  }
  void reset() { begin({}); }
  Token token() {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    return {owner_,revision_};
  }
  bool current(const Token& t) {
    std::lock_guard<std::recursive_mutex> lock(mutex);
    return owner_.valid() && t.revision==revision_ && t.owner==owner_;
  }
  template<class Original,class Capture>
  std::uint64_t run(Original original,Capture capture,std::uint64_t a0,
                    std::uint64_t a1,std::uint64_t a2,std::uint64_t a3) {
    const auto before=token();
    struct Depth { unsigned& n; explicit Depth(unsigned& v):n(v){++n;} ~Depth(){--n;} } depth(depth_);
    
    // the iOS ABI. No stack/FP arguments are consumed in the pinned bodies.
    const std::uint64_t result=original(a0,a1,a2,a3);
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(depth_==1 && current(before)) capture(before,a0);
    return result;
  }
 private:
  Owner owner_{};
  std::uint64_t revision_=0;
  inline static thread_local unsigned depth_=0;
};
}} // namespace crprobe::dagger_post_action
