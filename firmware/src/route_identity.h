#pragma once
#include <ArduinoJson.h>
#include <cstdint>
#include <cstring>
#include <vector>
#include "provider_appearance.h"

// The event feed encodes a positive, signed 64-bit Route.ID in base 36.
// Usage returns the same integer as a JSON number, not an SSE cursor.
namespace route_identity {
inline uint64_t decode(const char *id) {
  if (!id || !*id || *id=='0') return 0;
  uint64_t n=0;
  for (const char *p=id; *p; ++p) {
    unsigned digit;
    if (*p>='0' && *p<='9') digit=*p-'0';
    else if (*p>='a' && *p<='z') digit=*p-'a'+10;
    else return 0;
    if (n>(uint64_t(INT64_MAX)-digit)/36) return 0;
    n=n*36+digit;
  }
  return n;
}

struct Key {
  uint64_t id=0;
  String routeId, time, agent, provider, model;
  int status=0, attempt=0;
};

inline bool sameProvider(const char *a, const char *b) {
  if (!*a || !*b || !strcmp(a,"unknown") || !strcmp(b,"unknown")) return false;
  if (appearance::equalsIgnoreCase(a,b)) return true;
  // In particular, Magpie reports openai on the feed and codex in usage.
  auto brand=appearance::brand(a);
  return brand!=appearance::Brand::Unknown && brand==appearance::brand(b);
}

inline void usageFilter(JsonDocument &filter, bool showIdentity) {
  filter["total"]=true;
  auto fields=filter["rows"].createNestedObject();
  for (const char *field:{"route_id","t","agent","provider","model","served",
                          "status","tries","handed_on","kind"})
    fields[field]=true;
  if (showIdentity) fields["providerAccount"]=true;
}

struct Match {
  bool matched=false, background=false;
  String account;
};

inline Match match(const Key &key, JsonObjectConst page, bool showIdentity) {
  JsonObjectConst finalRow;
  auto rows=page["rows"].as<JsonArrayConst>();
  if (!key.id || rows.isNull() || (page["total"] | rows.size())>rows.size()) return {};
  for (JsonObjectConst row:rows) {
    if (!row["route_id"].is<uint64_t>() || row["route_id"].as<uint64_t>()!=key.id ||
        row["handed_on"]==true) continue;
    // Multiple candidate outcomes, even with the same model, are ambiguous.
    if (!finalRow.isNull()) return {};
    finalRow=row;
  }
  if (finalRow.isNull() || key.time!=(finalRow["t"]|"") ||
      key.agent!=(finalRow["agent"]|"") || key.status!=(finalRow["status"]|0) ||
      key.attempt!=(finalRow["tries"]|1) ||
      !sameProvider(key.provider.c_str(),finalRow["provider"]|"")) return {};
  const char *model=finalRow["served"]|"";
  if (!*model) model=finalRow["model"]|"";
  if (!*model || key.model!=model) return {};
  Match result;
  result.matched=true;
  // Only the usage row's kind describes a helper call. SSE kind is an event.
  result.background=strlen(finalRow["kind"]|"")>0;
  if (!showIdentity || key.status<200 || key.status>=300) return result;
  const char *account=finalRow["providerAccount"]|"";
  if (!*account || strlen(account)>160) return result;
  for (const char *p=account; *p; ++p)
    if ((unsigned char)*p<32 || *p==127) return result;
  result.account=account;
  return result;
}

struct Entry {
  Key key;
  String account;
  uint32_t recorded=0, checked=0;
  unsigned reads=0;
  bool resolved=false, success=false;
};

// Filtering needs independent lookups even for two calls to the same model.
// Limit pending work to a burst of 16 requests (64 animation legs).
struct History {
  std::vector<Entry> entries;
  void clear() { entries.clear(); }
  void completed(JsonObjectConst r, uint32_t now, bool filterBackground=false) {
    if (r["phase"]!="done" || (r["attempt"]|0)<1) return;
    Key k;
    k.routeId=r["id"]|""; k.id=decode(k.routeId.c_str());
    k.time=r["time"]|""; k.agent=r["agent"]|"";
    k.provider=r["provider"]|""; k.model=r["model"]|"";
    k.status=r["status"]|0; k.attempt=r["attempt"]|0;
    if (!k.id || !k.time.length() || k.time.length()>48 || !k.agent.length() ||
        !k.provider.length() || !k.model.length() || k.status<=0) return;
    const bool success=r["failed"]!=true && k.status>=200 && k.status<300;
    if (!success && !filterBackground) return;
    for (auto it=entries.begin(); it!=entries.end(); ++it) {
      if (it->key.id==k.id && it->key.time==k.time) return;
      if (!filterBackground && it->key.provider==k.provider && it->key.model==k.model) {
        entries.erase(it);
        break;
      }
    }
    if (entries.size()>=(filterBackground ? 16u : 4u)) entries.erase(entries.begin());
    entries.emplace_back();
    entries.back().key=k;
    entries.back().recorded=now;
    entries.back().success=success;
  }
  const Entry *latest() const {
    for (auto i=entries.rbegin(); i!=entries.rend(); ++i)
      if (i->success) return &*i;
    return nullptr;
  }
  Entry *next(uint32_t now) {
    Entry *retry=nullptr;
    for (auto i=entries.rbegin(); i!=entries.rend(); ++i) {
      if (i->resolved || i->reads>=3 || now-i->recorded>=10000) continue;
      if (!i->reads) return &*i;
      if (!retry && now-i->checked>=i->reads*1000u) retry=&*i;
    }
    return retry;
  }
  bool resolve(const Key &key, const Match &result, bool hide, bool showIdentity) {
    if (!result.matched) return false;
    for (auto it=entries.begin(); it!=entries.end(); ++it) {
      if (it->key.id!=key.id || it->key.time!=key.time || it->resolved ||
          it->key.attempt!=key.attempt || it->key.model!=key.model ||
          it->key.provider!=key.provider) continue;
      if (hide && result.background) {
        entries.erase(it);
      } else {
        if (showIdentity && it->success) it->account=result.account;
        it->resolved=!showIdentity || !it->success || it->account.length();
      }
      return true;
    }
    return false;
  }
  const Entry *forTarget(JsonObjectConst dest) const {
    const uint64_t id=decode(dest["completedId"]|"");
    if (id) for (const auto &e:entries)
      if (e.key.id==id && e.key.attempt==(dest["attempt"]|0)) return &e;
    return nullptr;
  }
};
} // namespace route_identity
