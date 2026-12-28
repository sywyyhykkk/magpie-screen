#pragma once
#include <string>

// The gateway emits SSE records with one JSON data line. Keep incomplete
// records across reads, never buffer an unbounded line, and fail closed on a
// malformed record so the next poll can take a clean snapshot.
struct RouteEventStream {
  std::string line, event, id, data;
  bool feed(char c, bool &ready) {
    ready = false;
    if (c != '\n') {
      if (line.size() >= 4096) return false;
      line += c;
      return true;
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) {
      ready = !event.empty() || !data.empty() || !id.empty();
      return true;
    }
    if (line[0] != ':') {
      auto colon = line.find(':');
      std::string name = line.substr(0, colon);
      std::string value = colon == std::string::npos ? "" : line.substr(colon+1);
      if (!value.empty() && value[0] == ' ') value.erase(0,1);
      if (name == "event") event = value;
      else if (name == "id") id = value;
      else if (name == "data") {
        if (data.size() + value.size() + 1 > 4096) return false;
        if (!data.empty()) data += '\n';
        data += value;
      }
    }
    line.clear();
    return true;
  }
  void clearRecord() { event.clear(); id.clear(); data.clear(); line.clear(); }
};
