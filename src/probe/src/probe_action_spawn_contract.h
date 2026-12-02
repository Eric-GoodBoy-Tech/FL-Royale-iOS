#pragma once
// Adapted bookkeeping only; no engine calls, memory reads or game decisions.
// Source: FL-Royale remaining_runtime_telemetry.inc:156-179,824-925,1464-1546.
#include "remaining_runtime_layout.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
namespace crprobe::action_spawn {
struct Epoch {
  std::uint64_t generation=0,state_epoch=0;
  std::int32_t tick=-1;
  void* object_manager=nullptr;
  void* game_manager=nullptr;
};
struct ChildIdentity {
  cr_remaining_runtime::PendingSpawnChildIdentity data{};
  std::uint32_t native_object_id=0;
};
template<class Read>
ChildIdentity read_child_lifetime(const void* child, std::uintptr_t image_base,
                                 std::uintptr_t data, std::int32_t data_global_id, Read& read) {
  ChildIdentity identity{{data,0,data_global_id},0};
  if (!child) return identity;
  const auto address=reinterpret_cast<std::uintptr_t>(child);
  std::uintptr_t vtable=0;
  if (read(address,&vtable,sizeof(vtable)) && vtable>image_base) {
    identity.data.vtable_offset=vtable-image_base;
  }
  (void)read(address+cr_remaining_runtime::kObjectNativeIdOffset,
             &identity.native_object_id,sizeof(identity.native_object_id));
  return identity;
}
template<class Fact> struct Producer {
  bool active=false;
  Epoch capture{};
  const void* source_pointer=nullptr;
  std::uint32_t source_native_object_id=0;
  Fact source{};
  std::uintptr_t source_vtable_offset=0;
  std::int32_t source_data_global_id=-1,action_data_global_id=-1;
  std::int32_t action_mode=-1,expected_child_data_global_id=0;
  bool expected_child_data_read=false;
};
template<class Fact> struct Pending : Producer<Fact> {
  const void* child_pointer=nullptr;
  ChildIdentity child{};
};
enum class Choice {NoPending,Rejected,StoredEntry,LiveSource};
enum class ReusedChild {None,NativeId,Address};
// CU-000509: Android's two mode-1 rejects carry different identities.  The
// exact-gate failure rejects with the stored execute-scope capture
// (source->capture, :1426); only the pending-table-full branch rejects with
// the pending item built from the live context (:1459).  remaining_reject
// refreshes the epoch from that identity, so an old capture can roll the ring
// back, clear the pending tables and reset rejectedCount before counting.
// The identity is observable and must not be collapsed onto the live context.
struct Mode1Note {
  enum class Kind {Ignored,Stored,RejectedExact,RejectedFull} kind=Kind::Ignored;
  // Identity handed to remaining_reject (Android :1426 exact / :1459 full).
  Epoch reject{};
  bool rejected() const {return kind==Kind::RejectedExact||kind==Kind::RejectedFull;}
};
// CU-000511: only the Android pending-table-full branch is a remaining
// reject; "not inside an active execute scope" is outside the observable.
enum class PendingResult {Ignored,Stored,Rejected};
template<class Fact> struct Result {
  Choice choice=Choice::NoPending;
  Fact source{};
  std::int32_t source_data_global_id=-1,action_data_global_id=-1;
  // B05: the validated source identity the remaining consumer republishes.
  // The combat record only needs the Fact; the remaining AreaActionSpawn
  // record also carries the source pointer's measured vtable.
  const void* source_pointer=nullptr;
  std::uintptr_t source_vtable_offset=0;
  ReusedChild reused_child=ReusedChild::None;
  ChildIdentity created_child{};
  std::int32_t created_tick=-1;
  bool source_invalid=false;
  // Matched-but-rejected must not fall through to the unrelated Area scope.
  bool handled() const {return choice!=Choice::NoPending;}
  bool accepted() const {return choice==Choice::StoredEntry||choice==Choice::LiveSource;}
};
template<class Fact> class Contract {
  inline static thread_local std::array<Producer<Fact>,16> scopes_{};
  inline static thread_local std::size_t depth_=0;
  std::array<Pending<Fact>,512> pending_{};
  std::atomic_flag lock_=ATOMIC_FLAG_INIT;
  struct Guard {
    std::atomic_flag& flag;
    explicit Guard(std::atomic_flag& f):flag(f){while(flag.test_and_set(std::memory_order_acquire)) {}}
    ~Guard(){flag.clear(std::memory_order_release);}
  };
  static bool matches_owner(Epoch current, Epoch stored) {
    return current.game_manager == stored.game_manager && current.object_manager == stored.object_manager &&
           current.generation == stored.generation && current.state_epoch == stored.state_epoch;
  }
public:
  // Caller supplies facts read/validated at the original ActionSpawn entry.
  // Use one shared collector instance: native-thread scopes are thread-local,
  // while the original pending table is shared and serialized across threads.
  bool enter(const Producer<Fact>& producer) {
    if(!producer.active||depth_==scopes_.size())return false;
    scopes_[depth_++]=producer;return true;
  }
  void leave(){if(depth_)scopes_[--depth_]={};}
  bool copy_current_producer(Producer<Fact>* out) const {
    if(!out||!depth_||!scopes_[depth_-1].active)return false;
    *out=scopes_[depth_-1];return true;
  }
  template<class ReadChild>
  PendingResult note_pending(void* manager,const void* child,ReadChild read_child) {
    if(!manager||!child||!depth_||!scopes_[depth_-1].active)return PendingResult::Ignored;
    Pending<Fact> item{};
    static_cast<Producer<Fact>&>(item)=scopes_[depth_-1];item.child_pointer=child;
    item.child=read_child(child);
    Guard guard(lock_);Pending<Fact>* available=nullptr;
    for(auto& candidate:pending_) {
      if(candidate.active&&matches_owner(item.capture,candidate.capture)&&
         candidate.child_pointer==child){available=&candidate;break;}
      if(!candidate.active&&!available)available=&candidate;
    }
    if(!available)return PendingResult::Rejected;
    *available=item;return PendingResult::Stored;
  }
  // Original remaining_runtime_telemetry.inc1381-1461, no game action.
  Mode1Note note_mode1(Epoch current,void* manager,const void* child,std::uint64_t caller_rva,
                       std::int32_t option,std::int32_t commit,const void* ambient,
                       const void* request_data,const void* request_source,const void* child_data,
                       bool child_gid_read,std::int32_t child_gid,ChildIdentity identity){
    Mode1Note note{};
    if(caller_rva!=0x616544||option!=1||commit!=0||!depth_)return note;
    const auto& source=scopes_[depth_-1];
    const bool exact=source.active&&source.action_mode==1&&manager&&manager==current.object_manager&&
      source.capture.generation==current.generation&&source.capture.state_epoch==current.state_epoch&&
      child&&child!=source.source_pointer&&ambient==source.source_pointer&&request_source==source.source_pointer&&
      request_data&&child_data==request_data;
    if(!exact||!child_gid_read||child_gid!=source.expected_child_data_global_id){
      // Android :1422-1428. The scope stack is non-empty here, so the
      // Android `source != nullptr` guard admits this exact reject.
      note.kind=Mode1Note::Kind::RejectedExact;note.reject=source.capture;return note;
    }
    Pending<Fact> item{};static_cast<Producer<Fact>&>(item)=source;item.capture=current;item.child_pointer=child;
    item.child=identity;
    Guard guard(lock_);Pending<Fact>* available=nullptr;
    for(auto& candidate:pending_){
      if(candidate.active&&matches_owner(current,candidate.capture)&&candidate.child_pointer==child){available=&candidate;break;}
      if(!candidate.active&&!available)available=&candidate;
    }
    if(!available){
      // Android :1457-1461: pending.capture was assigned the live context.
      note.kind=Mode1Note::Kind::RejectedFull;note.reject=current;return note;
    }
    *available=item;note.kind=Mode1Note::Kind::Stored;return note;
  }
  template<class ReadChild>
  void bind_native_id(Epoch current,void* manager,const void* child,ReadChild read_child) {
    if (!manager || !child) return;
    if (!current.object_manager) current.object_manager=manager;
    if (current.object_manager!=manager) return;
    Guard guard(lock_);
    for (auto& pending : pending_) {
      if (!pending.active || pending.child_pointer!=child || pending.child.native_object_id ||
          !matches_owner(current,pending.capture) || pending.capture.tick!=current.tick) continue;
      const ChildIdentity assigned=read_child(child);
      const bool exact_creation=pending.child.data.data_pointer==assigned.data.data_pointer &&
          assigned.data.data_pointer!=0 &&
          pending.child.data.data_global_id==assigned.data.data_global_id && assigned.data.data_global_id!=0 &&
          pending.child.data.vtable_offset==assigned.data.vtable_offset && assigned.data.vtable_offset!=0;
      pending.child.native_object_id=cr_remaining_runtime::bind_pending_spawn_native_id(
          pending.child.native_object_id,assigned.native_object_id,exact_creation);
      return;
    }
  }
  template<class ReadChild,class ReadLive>
  Result<Fact> consume_live(Epoch current,void* manager,const void* child,ReadChild read_child,
                            bool record_present,const Fact& target,ReadLive& read_live) {
    Result<Fact> result{};
    if(!child||!manager)return result;
    if(!current.object_manager)current.object_manager=manager;
    if(current.object_manager!=manager)return result;
    Pending<Fact> item{};
    {
      Guard guard(lock_);
      for(auto& candidate:pending_) {
        if(!candidate.active||candidate.child_pointer!=child||!matches_owner(current,candidate.capture))continue;
        const ChildIdentity identity=read_child(child);
        if(cr_remaining_runtime::pending_spawn_native_id_reused(candidate.child.native_object_id,
                                                                identity.native_object_id)) {
          result.reused_child=ReusedChild::NativeId;
        } else if(cr_remaining_runtime::pending_spawn_address_reused(candidate.child.data,identity.data,
                                                                     candidate.capture.tick,current.tick)) {
          result.reused_child=ReusedChild::Address;
        }
        if(result.reused_child!=ReusedChild::None) {
          result.created_child=candidate.child;
          result.created_tick=candidate.capture.tick;
          candidate={};
          return result;
        }
        item=candidate;candidate={};break;
      }
    }
    if(!item.active)return result;
    result.choice=Choice::Rejected;
    result.created_child=item.child;
    result.created_tick=item.capture.tick;
    if(!record_present||child==item.source_pointer)return result;
    Fact live_source{};bool live_data_matches=false,child_data_readable=false;
    // Consume the matched pending item before reading its actual source pointer.
    // No unprotected peek/re-read or source guesses by card/owner/position.
    read_live(item.source_pointer,item.source_data_global_id,live_source,live_data_matches,child_data_readable);
    const bool live_exact=live_source.validated&&live_source.present&&
      live_source.native_object_id==item.source_native_object_id&&live_source.native_object_id!=target.native_object_id;
    const bool live_absent=!live_source.validated||!live_source.present;
    const bool stored_exact=current.tick==item.capture.tick&&item.source.validated&&item.source.present&&
      item.source.native_object_id==item.source_native_object_id&&item.source.native_object_id!=target.native_object_id&&
      item.source_vtable_offset!=0;
    result.source_invalid=!stored_exact||(!live_absent&&!live_exact);
    if(result.source_invalid||!child_data_readable)return result;
    const bool use_live=live_exact&&live_data_matches;
    result.source=use_live?live_source:item.source;
    result.choice=use_live?Choice::LiveSource:Choice::StoredEntry;
    result.source_data_global_id=item.source_data_global_id;
    result.action_data_global_id=item.action_data_global_id;
    result.source_pointer=item.source_pointer;
    result.source_vtable_offset=item.source_vtable_offset;
    return result;
  }
  Result<Fact> consume(Epoch current,void* manager,const void* child,bool record_present,
                       const Fact& target,const Fact& live_source,bool live_data_matches,bool child_data_readable) {
    auto read_live=[&](const void*,std::int32_t,Fact& fact,bool& matches,bool& readable){
      fact=live_source;matches=live_data_matches;readable=child_data_readable;
    };
    return consume_live(current,manager,child,[](const void*) { return ChildIdentity{}; },
                        record_present,target,read_live);
  }
  void clear_pending(){Guard guard(lock_);for(auto& p:pending_)p={};}
};
} // namespace crprobe::action_spawn
