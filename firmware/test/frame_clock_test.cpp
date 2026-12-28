#include "../src/frame_clock.h"
#include <cassert>

int main() {
  constexpr uint32_t tick = FrameClock::intervalUs;
  FrameClock clock;
  assert(!clock.ready(tick - 1));
  assert(clock.ready(tick + 500));
  assert(!clock.ready(2 * tick - 1));
  assert(clock.ready(2 * tick)); // A slightly late frame doesn't shift the cadence.

  clock.lastTick = UINT32_MAX - 100;
  assert(!clock.ready(clock.lastTick + tick - 1));
  assert(clock.ready(clock.lastTick + tick));

  // No calls while asleep. Exercise both sides of the old signed cutoff
  // and a second long sleep spanning a complete micros() rollover.
  for (unsigned minutes = 1; minutes <= 120; ++minutes) {
    clock.lastTick = 120000000u;
    const uint32_t wake = clock.lastTick + minutes * 60000000u;
    assert(clock.ready(wake));
    assert(!clock.ready(wake + tick - 1));
    assert(clock.ready(wake + tick));
  }

  // Even if a whole counter period elapses, wait at most one frame.
  const uint32_t wake = clock.lastTick;
  assert(!clock.ready(wake));
  assert(clock.ready(wake + tick));
}
