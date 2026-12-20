#include "../src/probe/src/probe_replay_navigation.h"
#include <cassert>

using namespace crprobe::replay;

int main() {
  ReviewFrame f;
  f.end_tick = 3600;
  for (int t = 0; t <= f.end_tick; t += 5) f.points.push_back({t, 50});
  ReviewNavigation n;
  f.points[20].prior_delta = -.1f;
  n.project(f, 0);
  assert(n.entries.empty());
  // The receipt at 1210 describes the decision at 1205. Neither the
  // strongest sample nor the receipt itself is the navigation target.
  f.points[242].prior_delta = .01f;
  f.points[243].prior_delta = .08f;
  f.points[244].prior_delta = .12f;
  f.points[245].prior_delta = .04f;
  f.points[601].prior_delta = .1f;
  for (int t : {5, 1205, 3000}) {
    n.project(f, t);
    assert((n.entries == std::vector<int>{241, 600}));
    assert(f.points[n.entries.front()].tick/20*20 == 1200);
  }
  assert(n.position(f, 0) == 0);
  assert(n.position(f, 1205) == 0);
  assert(n.position(f, 3000) == 1);
  assert(n.position(f, 3600) == 1);
  for (int t=1206; t<=3000; ++t) {
    const float dx = n.position(f, t)-n.position(f, t-1);
    assert(dx >= 0 && dx < .001f);
  }
  ReviewFrame partial;
  partial.end_tick = f.end_tick;
  partial.points.assign(f.points.begin(), f.points.begin()+242);
  n.project(partial, 1205);
  assert(n.entries.empty());
  partial.points.push_back(f.points[242]);
  n.project(partial, 1205);
  assert((n.entries == std::vector<int>{241}));
}
