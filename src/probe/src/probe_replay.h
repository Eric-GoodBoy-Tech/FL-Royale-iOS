#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

namespace crprobe::localstate { struct LocalAction; }

namespace crprobe::replay {

struct Record {
  std::string id;
  std::int64_t finished_at = 0;
  int result = -1;
  std::string summary;
  bool playable = false;
};

struct CompletedBattle : Record {
  std::string body;
  std::string compatibility;
};

using CommandListener = void (*)(void *, void **);

void set_image(std::uintptr_t image);
// The GameState owns the native writer and its opening battle state.
void begin(void *manager, void *world, std::uint64_t generation, std::uint32_t epoch);
void end_session();
void command_succeeded(void *listener, void **command, void *queue, CommandListener forward);
std::optional<CompletedBattle> seal(void *manager, void *world, std::uint64_t generation,
                                    std::uint32_t epoch, int result, const int (&crowns)[2]);
void publish(const CompletedBattle &battle);

std::vector<Record> records();
bool prepare_local_request(void *activity, const Record &record);
bool supply_local_response(void *activity, void *owner);
void cancel_local_request(void *activity);
bool owns_native_prerun(const void *controller);
void *analysis_root(const char *);
void release_analysis_root(void *);
bool begin_observation(void *, std::uint32_t);
void request_candidates(bool);
struct ReviewMove;
void before_owner_update(void *owner);
bool can_branch();
bool holds_battle_clock(const void *controller);
bool holds_branch_presentation(const void *controller);
bool in_branch();
bool start_branch(void *hud, const ReviewMove *choice);
void exit_branch(bool restore);
void branch_advanced(void *manager);
bool branch_step(void *manager, int tick);
bool branch_recordable(void *command, void *queue, bool (*forward)(void *));
void *capture_return(void *manager);
// Returns an owned native packet, or null without changing the visible world.
void *advance_replay_packet(void *packet, int anchor, int target);
bool capture_branch(void *manager, std::uint32_t generation, int tick, std::string &output);
bool submit_action(std::uint64_t manager, int owner, const localstate::LocalAction &request,
                   int tick, int due, char (&receipt)[768], bool *stale = nullptr);
bool has_review();
struct ReviewFrame;
bool read_review_frame(void *owner, ReviewFrame &frame);
void update_review_hud(void *owner, float seconds);
bool install_battle_log(std::uintptr_t image);

}  // namespace crprobe::replay
