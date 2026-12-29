"""Exercise real session discovery and route adapter with 64-bit Magpie IDs."""
import os, subprocess, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[2]
network = (root/'firmware/src/standalone_network.h').read_text()
data = (root/'firmware/src/standalone_data.h').read_text()
code = r'''
#include <string>
#include <map>
#include <vector>
#include <algorithm>
#include <cassert>
#include <cstring>
#include <cstdint>
#include "route_flights.h"
class String: public std::string {
public: using std::string::string;
String(const std::string &s):std::string(s){}
String(unsigned int n):std::string(std::to_string(n)){}
String(int n):std::string(std::to_string(n)){}
bool isEmpty() const {return empty();}
int indexOf(char c) const {auto p=find(c);return p==npos?-1:int(p);}
String substring(int a) const {return substr(a);}
String substring(int a,int b) const {return substr(a,b-a);}
};
inline String operator+(const String&a,const String&b){return std::string(a)+std::string(b);}
inline String operator+(const String&a,const char*b){return std::string(a)+b;}
inline String operator+(const char*a,const String&b){return a+std::string(b);}
#include <ArduinoJson.h>
#include "route_identity.h"
namespace ArduinoJson {template<> struct Converter<String> {
static bool checkJson(JsonVariantConst v){return v.is<const char*>();}
static String fromJson(JsonVariantConst v){return v.as<std::string>();}
static void toJson(const String &s,JsonVariant v){v.set(std::string(s));}
};}
using NetworkDocument=DynamicJsonDocument;
struct PollJob {bool background=false,showIdentity=false;};
struct PollResult {DynamicJsonDocument body{262144};int code=0;String error,mode;};
uint32_t clockMs=100;uint32_t millis(){return clockMs;}
String urlEncode(const String &s){return s;}
String jsonText(JsonVariantConst v){std::string s;serializeJson(v,s);return s;}
int routeFetches=0;
uint64_t requestId=1792755369386ULL;
String routeModel="codex/gpt-test", usageModel="gpt-test";
bool requestDone=true, retried=false;
bool fetchMagpie(const PollJob &,const String &path,JsonDocument &body,JsonDocument &filter,int &code,String &error){
  DynamicJsonDocument fixture(4096);
  if(path.find("usage/requests")!=std::string::npos){
    auto rows=fixture.createNestedArray("rows");
    auto bg=rows.createNestedObject();bg["session"]="background";bg["route_id"]=requestId+1;bg["kind"]="title";
    auto row=rows.createNestedObject();row["session"]="normal";row["route_id"]=requestId;row["provider"]="codex";row["model"]=usageModel;row["providerAccount"]="sample@example.test";
  }else{
    routeFetches++;
    fixture["seq"]=23;
    auto r=fixture.createNestedObject("route");r["id"]=requestId;r["agent"]="codex";r["done"]=requestDone;r["status"]=200;r["ms"]=555;
    auto tries=r.createNestedArray("tries");
    if(retried){auto t=tries.createNestedObject();t["model"]="claude/earlier-model";t["done"]=true;t["status"]=503;}
    auto t=tries.createNestedObject();t["model"]=routeModel;t["done"]=requestDone;t["status"]=200;
  }
  std::string raw;serializeJson(fixture,raw);
  auto e=deserializeJson(body,raw,DeserializationOption::Filter(filter));assert(!e);
  code=200;error="";return true;
}
''' + network[network.index('struct SessionPoller {'):network.index('// The legacy data channels')] + r'''
struct DeviceConfig {bool background=false,showIdentity=false;};
struct Adapter {route_identity::History identities;DynamicJsonDocument routes{98304};bool baseline[3]={};uint32_t pid=0,seq=0,routeActivityAt=0;
''' + data[data.index('  bool trace('):data.rindex('\n};')] + r'''
};
int main(){
  SessionPoller poller;PollJob job;PollResult result;Adapter adapter;DeviceConfig cfg;DynamicJsonDocument out(24576);
  assert(poller.read(job,result));
  assert(poller.sessions.size()==1 && poller.sessions[0]=="normal");
  assert(routeFetches==1);
  assert(result.body["routes"][0]["id"].as<uint64_t>()==requestId);
  assert(!adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>()));
  assert(out["route"]["targets"].size()==1);
  assert(out["route"]["attempt"]==1 && out["route"]["ms"]==555);
  assert(out["route"]["events"].size()==0); // Initial session is a baseline.
  requestId++;clockMs+=1000;assert(poller.read(job,result));
  assert(adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>()));
  assert(out["route"]["events"].size()>0);
  assert(out["route"]["targets"][0]["model"].as<std::string>()=="gpt-test");
  assert(out["route"]["targets"][0]["account"].isNull());
  job.showIdentity=true;cfg.showIdentity=true;poller=SessionPoller();
  assert(poller.read(job,result));adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>());
  assert(out["route"]["targets"][0]["account"].as<std::string>()=="sample@example.test");
  // A newer in-flight request must never inherit the last completed account.
  requestId++;clockMs+=1000;assert(poller.read(job,result));
  adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>());
  assert(out["route"]["targets"][0]["account"].isNull());
  job.showIdentity=false;cfg.showIdentity=false;poller=SessionPoller();
  assert(poller.read(job,result));adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>());
  assert(out["route"]["targets"][0]["account"].isNull());
  // Real Magpie routes use openai/model while usage identifies the codex provider.
  routeModel="openai/gpt-test";retried=true;
  job.showIdentity=true;cfg.showIdentity=true;
  SessionPoller aliasPoller;Adapter aliasAdapter;DynamicJsonDocument aliasOut(24576);
  assert(aliasPoller.read(job,result));
  aliasAdapter.trace(result.body.as<JsonObjectConst>(),cfg,aliasOut.to<JsonObject>());
  assert(aliasOut["route"]["targets"][0]["account"].isNull());
  assert(aliasOut["route"]["targets"][1]["account"].as<std::string>()=="sample@example.test");
  // Provider aliases must not attach usage from a different final model.
  usageModel="different-model";aliasPoller=SessionPoller();
  assert(aliasPoller.read(job,result));
  aliasAdapter.trace(result.body.as<JsonObjectConst>(),cfg,aliasOut.to<JsonObject>());
  assert(aliasOut["route"]["targets"][1]["account"].isNull());
  // Even with matching identity data, unfinished requests remain anonymous.
  usageModel="gpt-test";requestDone=false;aliasPoller=SessionPoller();
  assert(aliasPoller.read(job,result));
  aliasAdapter.trace(result.body.as<JsonObjectConst>(),cfg,aliasOut.to<JsonObject>());
  assert(aliasOut["route"]["targets"][1]["account"].isNull());
  routeModel="codex/gpt-test";requestDone=true;retried=false;
  job.showIdentity=false;cfg.showIdentity=false;
  clockMs+=9999;
  assert(!adapter.clearIdleRoute(out.as<JsonObject>(),clockMs));
  clockMs++;
  assert(adapter.clearIdleRoute(out.as<JsonObject>(),clockMs));
  assert(out["route"]["targets"].size()==0);
  // Identical polling must not resurrect expired completed routes.
  assert(poller.read(job,result));adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>());
  assert(out["route"]["targets"].size()==0);
  // An unfinished request remains visible even past the idle deadline.
  result.body["routes"][0]["done"]=false;
  adapter.trace(result.body.as<JsonObjectConst>(),cfg,out.to<JsonObject>());
  clockMs+=10001;assert(!adapter.clearIdleRoute(out.as<JsonObject>(),clockMs));
  assert(out["route"]["targets"].size()==1);
  // Cache ordering and eviction must retain the newest IDs, all above UINT32_MAX.
  DynamicJsonDocument snapshot(98304);snapshot["pid"]=2;snapshot["seq"]=1;
  auto ids=snapshot.createNestedArray("ids"),routes=snapshot.createNestedArray("routes");
  for(int i=0;i<100;i++){
    uint64_t id=1792755369000ULL+i;ids.add(id);auto r=routes.createNestedObject();r["id"]=id;r["done"]=true;
    auto t=r["tries"].createNestedObject();t["id"]="seat";t["model"]=std::string("model-")+std::to_string(i);
  }
  adapter.trace(snapshot.as<JsonObjectConst>(),cfg,out.to<JsonObject>());
  assert(adapter.routes.size()==96);
  assert(adapter.routes["1792755369000"].isNull());
  assert(!adapter.routes["1792755369099"].isNull());
  assert(out["route"]["targets"][0]["model"].as<std::string>()=="model-99");
  // One poll with 16 completed requests must retain all 64 event legs, even
  // when the requests share four destinations. The old 12-event cap lost most.
  Adapter concurrent;DynamicJsonDocument concurrentOut(24576),batch(32768);
  batch["pid"]=3;batch["seq"]=1;
  batch.createNestedArray("ids");batch.createNestedArray("routes");
  concurrent.trace(batch.as<JsonObjectConst>(),cfg,concurrentOut.to<JsonObject>());
  batch["seq"]=2;
  for(int i=0;i<16;i++) {
    uint64_t id=1792755370000ULL+i;batch["ids"].add(id);
    auto r=batch["routes"].createNestedObject();r["id"]=id;r["done"]=true;r["status"]=200;
    auto t=r["tries"].createNestedObject();t["id"]=std::string("seat-")+std::to_string(i%4);
    t["model"]=std::string("model-")+std::to_string(i%4);t["done"]=true;t["status"]=200;
  }
  assert(concurrent.trace(batch.as<JsonObjectConst>(),cfg,concurrentOut.as<JsonObject>()));
  assert(!concurrentOut.overflowed());
  assert(concurrentOut["route"]["targets"].size()==4);
  assert(concurrentOut["route"]["events"].size()==64);
  for(int i=0;i<16;i++) {
    const auto prefix=std::string("3:")+std::to_string(1792755370000ULL+i)+":";
    int legs=0;
    for(JsonObject e:concurrentOut["route"]["events"].as<JsonArray>())
      if(e["key"].as<std::string>().find(prefix)==0) legs++;
    assert(legs==4);
  }
  concurrent.trace(batch.as<JsonObjectConst>(),cfg,concurrentOut.as<JsonObject>());
  assert(concurrentOut["route"]["events"].size()==0); // No replay on repeat polls.
  // The new redacted protocol is a snapshot followed by individual ordered
  // changes, including multiple transitions for a single short request.
  Adapter feed;DynamicJsonDocument feedOut(24576),p(16384);
  auto baselinePacket=[&](int generation){p.clear();p["snapshot"]=true;p["generation"]=generation;p.createNestedArray("routes");p.createNestedArray("events");};
  auto event=[&](const char *id,const char *phase,int attempt,const char *provider,const char *model,bool failed=false){
    auto e=p["events"].as<JsonArray>().createNestedObject();e["cursor"]=std::string("epoch:")+std::to_string(p["events"].size());auto r=e.createNestedObject("route");r["id"]=id;r["agent"]="codex";r["phase"]=phase;r["attempt"]=attempt;r["provider"]=provider;r["model"]=model;r["failed"]=failed;
  };
  baselinePacket(1);auto active=p["routes"].as<JsonArray>().createNestedObject();active["id"]="abc";active["phase"]="attempt";active["attempt"]=1;active["provider"]="codex";active["model"]="gpt-test";
  assert(!feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>()));assert(feedOut["route"]["events"].size()==0);assert(feedOut["route"]["state"]=="pending");
  p["snapshot"]=false;p["routes"].as<JsonArray>().clear();event("abc","dropped",1,"codex","gpt-test");
  assert(feed.routeFeed(p.as<JsonObjectConst>(),feedOut.as<JsonObject>()));assert(feedOut["route"]["state"]=="empty");
  p["events"].as<JsonArray>().clear();event("def","started",0,"","");event("def","attempt",1,"claude","m1");event("def","attempt_done",1,"claude","m1",true);event("def","attempt",2,"codex","m2");event("def","responding",2,"codex","m2");event("def","done",2,"codex","m2");
  assert(feed.routeFeed(p.as<JsonObjectConst>(),feedOut.as<JsonObject>()));assert(feedOut["route"]["events"].size()==6);assert(feedOut["route"]["targets"].size()==2);assert(feedOut["route"]["state"]=="success");
  p["events"].as<JsonArray>().clear();assert(!feed.routeFeed(p.as<JsonObjectConst>(),feedOut.as<JsonObject>()));assert(feedOut["route"]["events"].size()==0);
  // Snapshot starts are unknown. A retry must not reuse the first try's TTFT
  // or treat its duration as the duration of the entire request.
  baselinePacket(2);
  auto live=p["routes"].as<JsonArray>().createNestedObject();
  live["id"]="snap";live["phase"]="attempt";live["attempt"]=1;
  assert(!feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>()));
  assert(feedOut["route"]["ms"].isNull());
  baselinePacket(3);
  event("live","started",0,"","");
  event("live","attempt_done",1,"codex","m1",true);
  p["events"][1]["route"]["ttft_ms"]=444;p["events"][1]["route"]["ms"]=1200;
  assert(feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>()));
  assert(feedOut["route"]["ttft_ms"]==444 && feedOut["route"]["ms"].isNull());
  clockMs+=1500;
  p["snapshot"]=false;p["events"].as<JsonArray>().clear();
  event("live","attempt",2,"codex","m1");
  assert(feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>()));
  assert(feedOut["route"]["ms"].isNull());
  assert(feedOut["route"]["attempt"]==2 && feedOut["route"]["ttft_ms"].isNull());
  assert(feedOut["route"]["targets"].size()==1 && feedOut["route"]["targets"][0]["done"]==false);
  p["events"].as<JsonArray>().clear();
  event("live","responding",2,"codex","m1");p["events"][0]["route"]["ttft_ms"]=258;
  event("live","done",2,"codex","m1");p["events"][1]["route"]["ms"]=2350;
  assert(feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>()));
  assert(feedOut["route"]["ttft_ms"]==258 && feedOut["route"]["ms"]==2350);
  clockMs+=10000;assert(feed.clearIdleRoute(feedOut.as<JsonObject>(),clockMs));
  assert(feedOut["route"]["ms"].isNull() && feedOut["route"]["attempt"].isNull());
  assert(feed.routes.size()==0);
  baselinePacket(4);assert(!feed.routeFeed(p.as<JsonObjectConst>(),feedOut.as<JsonObject>()));assert(feedOut["route"]["targets"].size()==0);
  using namespace route_identity;
  assert(decode("magpie32")==1746789740750ULL);
  assert(decode("1y2p0ij32e8e7")==INT64_MAX);
  for(const char *bad:{"","0","01","abc:1","A1","1y2p0ij32e8e8","zzzzzzzzzzzzzz"})
    assert(!decode(bad));

  baselinePacket(5);
  event("magpie32","attempt_done",1,"claude","first",true);
  event("magpie32","done",2,"openai","final");
  auto fin=p["events"][1]["route"].as<JsonObject>();
  fin["time"]="2026-12-28T08:00:00Z";fin["status"]=200;
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true);
  auto pending=feed.identities.next(clockMs);
  assert(pending && pending->key.id==1746789740750ULL);
  Key key=pending->key;
  ++pending->reads;pending->checked=clockMs;
  assert(!feed.identities.next(clockMs+999) && feed.identities.next(clockMs+1000));
  assert(!feed.identities.next(clockMs+10000));
  DynamicJsonDocument page(4096);
  assert(!deserializeJson(page,R"({"total":2,"rows":[
    {"route_id":1746789740750,"handed_on":true,"providerAccount":"wrong"},
    {"route_id":1746789740750,"t":"2026-12-28T08:00:00Z","agent":"codex",
     "provider":"codex","model":"requested","served":"final","status":200,
     "tries":2,"providerAccount":"right@example.test"}]})"));
  auto matchPage=[&](){return match(key,page.as<JsonObjectConst>(),true);};
  assert(matchPage().account=="right@example.test");
  auto first=page["rows"][0].as<JsonObject>();
  first["handed_on"]=false;assert(matchPage().account.isEmpty());first["handed_on"]=true;
  page["total"]=3;assert(matchPage().account.isEmpty());page["total"]=2;
  auto last=page["rows"][1].as<JsonObject>();
  for(const char *field:{"route_id","agent","t","provider","served","status","tries","providerAccount"}) {
    DynamicJsonDocument saved(1024);saved.set(last);
    last[field]="";
    if(!strcmp(field,"route_id"))last[field]=1746789740751ULL;
    if(!strcmp(field,"served"))last[field]="other";
    if(!strcmp(field,"provider"))last[field]="claude";
    if(!strcmp(field,"tries"))last[field]=1;
    assert(matchPage().account.isEmpty());
    last.set(saved.as<JsonObjectConst>());
  }
  assert(feed.identities.resolve(key,matchPage(),false,true));
  assert(!feed.identities.next(clockMs+2000));
  auto visible=feedOut["route"]["targets"].as<JsonArrayConst>();
  assert(feed.identities.forTarget(visible[0]) && !feed.identities.forTarget(visible[1]));
  auto activityBefore=feed.routeActivityAt;
  assert(activityBefore==clockMs);
  // A second request to the same destination never inherits a prior account.
  p["snapshot"]=false;p["events"].as<JsonArray>().clear();
  event("magpie33","attempt",1,"openai","final");
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true);
  assert(!feed.identities.forTarget(feedOut["route"]["targets"][0]));
  assert(feed.identities.entries.back().account=="right@example.test");
  p["events"].as<JsonArray>().clear();
  event("magpie33","done",1,"openai","final");
  p["events"][0]["route"]["time"]="2026-12-28T08:00:01Z";
  p["events"][0]["route"]["status"]=200;
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true);
  assert(!feed.identities.resolve(key,matchPage(),false,true) && feed.identities.entries.size()==1);
  assert(feed.identities.entries.back().account.isEmpty());
  Key second=feed.identities.entries.back().key;
  assert(feed.identities.resolve(second,Match{true,false,"second"},false,true));
  clockMs+=10000;
  assert(feed.clearIdleRoute(feedOut.as<JsonObject>(),clockMs));
  assert(feed.identities.entries.empty() && !feed.identities.resolve(second,Match{true,false,"late"},false,true));
  baselinePacket(6);
  event("magpie34","done",1,"openai","final");
  p["events"][0]["route"]["time"]="2026-12-28T08:00:02Z";
  p["events"][0]["route"]["status"]=200;
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),false);
  assert(feed.identities.entries.empty());
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true);
  assert(feed.identities.entries.size()==1);
  baselinePacket(7);
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true);
  assert(feed.identities.entries.empty());
  // Exercise the worker's actual JSON filter. Even if the API sends an
  // account, opt-out keeps it out of the parsed document and match.
  auto lookup=[&](const Key &k, bool background, bool identity) {
    DynamicJsonDocument raw(4096),filtered(4096);
    auto r=raw.createNestedArray("rows").createNestedObject();
    r["route_id"]=k.id;r["t"]=k.time;r["agent"]=k.agent;r["provider"]="codex";
    r["model"]=k.model;r["status"]=k.status;r["tries"]=k.attempt;
    if(background)r["kind"]="composer_predictions";
    r["providerAccount"]="test@example.test";
    StaticJsonDocument<768> filter;
    usageFilter(filter,identity);
    assert(!filter.overflowed());
    auto json=jsonText(raw.as<JsonVariantConst>());
    assert(!deserializeJson(filtered,json.c_str(),DeserializationOption::Filter(filter)));
    assert(filtered["rows"][0].containsKey("providerAccount")==identity);
    auto m=match(k,filtered.as<JsonObjectConst>(),identity);
    assert(m.matched && m.background==background);
    if(!identity || k.status>=300) assert(m.account.isEmpty());
    return m;
  };
  struct Leg {String request;};
  auto complete=[&](const char *id,int status,unsigned ms,int attempt=1) {
    event(id,"done",attempt,"openai","same",status>=400);
    auto r=p["events"][p["events"].size()-1]["route"].as<JsonObject>();
    r["time"]="2026-12-28T09:00:00Z";r["status"]=status;r["ms"]=ms;
  };
  for (bool include:{false,true}) for(bool identity:{false,true}) {
    cfg.background=include;cfg.showIdentity=identity;
    baselinePacket(8);
    event("abc","started",0,"","");
    event("abc","attempt",1,"openai","same");
    feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),identity,include);
    assert(feedOut["route"]["events"].size()==2 && !feed.identities.next(clockMs));
    p["snapshot"]=false;p["events"].as<JsonArray>().clear();
    complete("abc",200,123);
    feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),identity,include);
    std::vector<Leg> legs={{"8:abc"},{"8:abcd"},{"7:abc"}};
    if(!identity && include) {
      assert(!feed.identities.next(clockMs));
      assert(feedOut["route"]["targets"].size()==1);
      continue;
    }
    auto k=feed.identities.next(clockMs)->key;
    auto m=lookup(k,true,identity);
    assert(!feed.applyUsage(k,Match{},cfg,feedOut.as<JsonObject>(),legs));
    assert(feedOut["route"]["ms"]==123 && legs.size()==3);
    assert(feed.applyUsage(k,m,cfg,feedOut.as<JsonObject>(),legs));
    if(include) {
      assert(feedOut["route"]["targets"].size()==1 && legs.size()==3);
      assert(feed.identities.latest()->account=="test@example.test");
    } else {
      assert(feedOut["route"]["targets"].size()==0 && feedOut["route"]["state"]=="empty");
      assert(feedOut["route"]["ms"].isNull() && !feed.identities.latest());
      assert(legs.size()==2 && legs[0].request=="8:abcd" && legs[1].request=="7:abc");
    }
    assert(!feed.applyUsage(k,m,cfg,feedOut.as<JsonObject>(),legs));
  }
  // Two concurrent completions share the same destination. Removing the
  // background retry must restore the foreground metrics and account.
  cfg.background=false;cfg.showIdentity=true;
  baselinePacket(9);
  complete("fg",200,678);event("bg","attempt_done",1,"claude","other",true);
  complete("bg",200,999,2);
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true,false);
  assert(feed.identities.entries.size()==2 && feedOut["route"]["ms"]==999);
  std::vector<Leg> legs={{"9:bg"},{"9:fg"},{"9:bg"}};
  Key fg=feed.identities.entries.front().key,bg=feed.identities.entries.back().key;
  assert(feed.applyUsage(fg,lookup(fg,false,true),cfg,feedOut.as<JsonObject>(),legs));
  assert(feed.applyUsage(bg,lookup(bg,true,true),cfg,feedOut.as<JsonObject>(),legs));
  assert(legs.size()==1 && legs.front().request=="9:fg");
  assert(feedOut["route"]["targets"].size()==1 && feedOut["route"]["ms"]==678);
  assert(feedOut["route"]["events"].size()==0 && feedOut["route"]["attempt"]==1);
  assert(feed.identities.forTarget(feedOut["route"]["targets"][0])->account=="test@example.test");
  p["snapshot"]=false;p["events"].as<JsonArray>().clear();
  complete("err",503,765);
  event("live","attempt",1,"openai","same");
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),true,false);
  Key err=feed.identities.next(clockMs)->key;
  assert(feed.applyUsage(err,lookup(err,true,true),cfg,feedOut.as<JsonObject>(),legs));
  assert(feedOut["route"]["state"]=="pending" && feedOut["route"]["targets"][0]["done"]==false);
  assert(!feed.identities.forTarget(feedOut["route"]["targets"][0]));
  assert(feed.identities.latest()->key.id==fg.id);
  // Successful classification without an account must stop identity-off retries.
  cfg.showIdentity=false;
  baselinePacket(10);complete("abc",200,55);
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),false,false);
  Key only=feed.identities.next(clockMs)->key;
  assert(feed.applyUsage(only,lookup(only,false,false),cfg,feedOut.as<JsonObject>(),legs));
  assert(!feed.identities.next(clockMs+1500) && feed.identities.latest()->account.isEmpty());
  assert(feedOut["route"]["targets"].size()==1);
  // A newer request can finish first. Keep that result visible during
  // streaming and retries, then replace it when the older request finishes.
  baselinePacket(11);
  event("slow","attempt",1,"openai","same");
  p["events"][0]["kind"]="request_started";
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>());
  assert(feedOut["route"]["ms"].isNull());
  p["snapshot"]=false;p["events"].as<JsonArray>().clear();
  complete("fast",200,776);
  p["events"][0]["route"]["ttft_ms"]=123;
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>());
  assert(feedOut["route"]["state"]=="pending" && feedOut["route"]["ms"]==776);
  assert(feedOut["route"]["targets"][0]["done"]==false);
  clockMs+=1300;
  p["events"].as<JsonArray>().clear();
  event("slow","attempt_done",1,"openai","same",true);
  p["events"][0]["route"]["ms"]=1370;
  event("slow","responding",2,"openai","same");
  p["events"][1]["route"]["ttft_ms"]=1034;
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>());
  assert(feedOut["route"]["ms"]==776 && feedOut["route"]["ttft_ms"]==123);
  assert(feedOut["route"]["attempt"]==1);
  p["events"].as<JsonArray>().clear();complete("slow",200,4356,2);
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>());
  assert(feedOut["route"]["ms"]==4356 && feedOut["route"]["ttft_ms"]==1034);
  assert(feedOut["route"]["attempt"]==2);
  // Background filtering must restore the last eligible result, even if
  // a third request is still active and uses the same destination.
  p["events"].as<JsonArray>().clear();event("live","attempt",1,"openai","same");
  complete("bg",200,112);
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>(),false,false);
  assert(feedOut["route"]["ms"]==112);
  Key helper=feed.identities.next(clockMs)->key;
  assert(feed.applyUsage(helper,lookup(helper,true,false),cfg,feedOut.as<JsonObject>(),legs));
  assert(feedOut["route"]["state"]=="pending" && feedOut["route"]["ms"]==4356);
  p["events"].as<JsonArray>().clear();event("live","done",1,"openai","same");
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>());
  assert(feedOut["route"]["ms"]==4356);
  clockMs+=10000;assert(feed.clearIdleRoute(feedOut.as<JsonObject>(),clockMs));
  assert(feedOut["route"]["ms"].isNull());
  baselinePacket(12);event("late","responding",1,"openai","same");
  feed.routeFeed(p.as<JsonObjectConst>(),feedOut.to<JsonObject>());
  assert(feedOut["route"]["ms"].isNull());
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path=Path(tmp);(path/'test.cpp').write_text(code)
    command=[os.environ.get('CXX','c++'),'-std=c++17','-fsanitize=address,undefined']
    if os.environ.get('SDKROOT'):command+=['-isysroot',os.environ['SDKROOT']]
    command += [str(path/'test.cpp'),'-I'+str(root/'firmware/src'),'-I'+str(root/'firmware/.pio/libdeps/liquid/ArduinoJson/src'),'-o',str(path/'test')]
    subprocess.run(command,check=True);subprocess.run([str(path/'test')],check=True)
print('PASS: 64-bit session discovery, route sorting and bounded eviction, SSE events, account and background filtering, completed timings, retries, stale replies, idle and reconnect')
