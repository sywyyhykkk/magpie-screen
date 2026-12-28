#pragma once
#include <cstdint>

struct FrameClock {
  static constexpr uint32_t intervalUs = 16667; // 60 fps
  uint32_t lastTick = 0;

  bool ready(uint32_t now) {
    // The display can sleep longer than half the 32-bit micros() period.
    // A signed deadline comparison would then mistake overdue frames for future ones.
    const uint32_t elapsed = now - lastTick;
    if (elapsed < intervalUs)
      return false;
    // Keep the cadence for small delays, skip missed frames after a long pause.
    lastTick = elapsed > 3 * intervalUs ? now : lastTick + intervalUs;
    return true;
  }
};
