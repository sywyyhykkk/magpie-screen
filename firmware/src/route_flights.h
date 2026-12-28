#pragma once
#include <cstddef>
#include <cstdint>

namespace route_flights {
constexpr uint32_t duration = 850;
constexpr uint32_t hubPause = 500;
constexpr uint32_t launchGap = 240;
constexpr size_t capacity = 64;

inline int rowY(int index, int count) {
  return count <= 1 ? 211 : count == 2 ? 145 + index * 132
                          : count == 3 ? 119 + index * 92 : 106 + index * 70;
}

struct Point { float x, y; };

inline float ease(float t) { return t*t*(3.f-2.f*t); }

// Each leg meets the top edge of the hub. Delay descent to the lower
// destinations until the bird has cleared the hub's right edge.
inline Point position(float t, bool destination, int targetY, bool returning) {
  if (returning) t = 1.f - t;
  const float lift = 16.f*t*(1.f-t);
  if (!destination)
    return {104.f + 88.f*t, 211.f - 56.f*ease(t) - lift};
  float u = t < .36f ? 0 : (t-.36f)/.64f;
  return {216.f + 84.f*t, 155.f + (targetY-155)*ease(u) - lift};
}

inline Point hover(float t, bool returning) {
  return {192.f + 24.f*(returning ? 1.f-t : t), 155.f - 7.f*t*(1.f-t)};
}

template <typename Kind> uint32_t lifetime(const Kind &kind) {
  return duration + ((kind == "request" || kind == "response") ? hubPause : 0);
}

inline int32_t elapsed(uint32_t now, uint32_t start) {
  return static_cast<int32_t>(now - start);
}

// Travel and the short hover above the hub occupy separate time windows.
inline bool active(uint32_t now, uint32_t start) {
  const auto age = elapsed(now, start);
  return age >= 0 && age < static_cast<int32_t>(duration);
}

inline bool finished(uint32_t now, uint32_t start, uint32_t span = duration) {
  return elapsed(now, start) >= static_cast<int32_t>(span);
}

inline float progress(uint32_t now, uint32_t start) {
  const auto age = elapsed(now, start);
  return age <= 0 ? 0.f : age >= static_cast<int32_t>(duration)
                             ? 1.f : age / float(duration);
}

// Keep each request's legs in order, including legs queued by earlier polls.
// Other requests can fly independently. Signed deltas also handle millis wrap.
template <typename Flights, typename Request, typename Kind, typename Target>
uint32_t nextStart(const Flights &flights, const Request &request,
                   const Kind &kind, const Target &target, uint32_t now) {
  uint32_t start = now;
  for (const auto &f : flights) {
    const uint32_t end = f.start + lifetime(f.kind);
    if (f.request == request && elapsed(end, start) > 0)
      start = end;
  }
  // Polling batches often give independent birds identical starts. Space birds
  // on the same directed line so they remain visible, while allowing overlap
  // in flight time and immediate departures on different lines.
  bool collision;
  do {
    collision = false;
    for (const auto &f : flights) {
      if (f.kind != kind || f.target != target) continue;
      const auto delta = elapsed(start, f.start);
      if (delta > -static_cast<int32_t>(launchGap) &&
          delta < static_cast<int32_t>(launchGap)) {
        start = f.start + launchGap;
        collision = true;
      }
    }
  } while (collision);
  return start;
}
} // namespace route_flights
