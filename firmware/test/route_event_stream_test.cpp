#include "route_event_stream.h"
#include <cassert>
#include <vector>
#include <tuple>
int main() {
  RouteEventStream parser;
  std::vector<std::tuple<std::string,std::string,std::string>> events;
  const std::string wire="id: epoch:1\r\nevent: route\r\ndata: {\"cursor\":\"epoch:1\"}\r\n\r\n: comment\nevent: heartbeat\ndata: {}\n\nevent: reset\ndata: {\"error\":\"snapshot_required\"}\n\n";
  for(char c:wire){bool ready;assert(parser.feed(c,ready));if(ready){events.emplace_back(parser.event,parser.id,parser.data);parser.clearRecord();}}
  assert(events.size()==3);
  assert(std::get<0>(events[0])=="route" && std::get<1>(events[0])=="epoch:1");
  assert(std::get<0>(events[1])=="heartbeat" && std::get<1>(events[1]).empty());
  assert(std::get<0>(events[2])=="reset");
  bool ready;for(int i=0;i<4096;i++)assert(parser.feed('a',ready));assert(!parser.feed('a',ready));
}
