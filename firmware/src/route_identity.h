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
  String time, agent, provider, model;
  int status=0, attempt=0;
};

inline bool sameProvider(const char *a, const char *b) {
  if (!*a || !*b || !strcmp(a,"unknown") || !strcmp(b,"unknown")) return false;
  if (appearance::equalsIgnoreCase(a,b)) return true;
  // In particular, Magpie reports openai on the feed and codex in usage.
  auto brand=appearance::brand(a);
  return brand!=appearance::Brand::Unknown && brand==appearance::brand(b);
}

inline String match(const Key &key, JsonObjectConst page) {
  JsonObjectConst finalRow;
  auto rows=page["rows"].as<JsonArrayConst>();
  if (!key.id || rows.isNull() || (page["total"] | rows.size())>rows.size()) return "";
  for (JsonObjectConst row:rows) {
    if (!row["route_id"].is<uint64_t>() || row["route_id"].as<uint64_t>()!=key.id ||
        row["handed_on"]==true) continue;
    // Multiple candidate outcomes, even with the same model, are ambiguous.
    if (!finalRow.isNull()) return "";
    finalRow=row;
  }
  if (finalRow.isNull() || key.time!=(finalRow["t"]|"") ||
      key.agent!=(finalRow["agent"]|"") || key.status!=(finalRow["status"]|0) ||
      key.attempt!=(finalRow["tries"]|1) ||
      !sameProvider(key.provider.c_str(),finalRow["provider"]|"")) return "";
  const char *model=finalRow["served"]|"";
  if (!*model) model=finalRow["model"]|"";
  if (!*model || key.model!=model) return "";
  const char *account=finalRow["providerAccount"]|"";
  if (!*account || strlen(account)>160) return "";
  for (const char *p=account; *p; ++p)
    if ((unsigned char)*p<32 || *p==127) return "";
  return String(account);
}

struct Entry {
  Key key;
  String account;
  uint32_t recorded=0, checked=0;
  unsigned reads=0;
};

// One recent completion per visible destination, independent of the active
// row. A new request for the same model must never inherit an old identity.
struct History {
  std::vector<Entry> entries;
  void clear() { entries.clear(); }
  void completed(JsonObjectConst r, uint32_t now) {
    if (r["phase"]!="done" || r["failed"]==true || (r["attempt"]|0)<1) return;
    Key k;
    k.id=decode(r["id"]|"");
    k.time=r["time"]|""; k.agent=r["agent"]|"";
    k.provider=r["provider"]|""; k.model=r["model"]|"";
    k.status=r["status"]|0; k.attempt=r["attempt"]|0;
    if (!k.id || !k.time.length() || k.time.length()>48 || !k.agent.length() ||
        !k.provider.length() || !k.model.length() || k.status<200 || k.status>=300) return;
    for (auto it=entries.begin(); it!=entries.end(); ++it) {
      if (it->key.id==k.id && it->key.time==k.time) return;
      if (it->key.provider==k.provider && it->key.model==k.model) {
        entries.erase(it);
        break;
      }
    }
    if (entries.size()==4) entries.erase(entries.begin());
    entries.emplace_back();
    entries.back().key=k;
    entries.back().recorded=now;
  }
  Entry *next(uint32_t now) {
    for (auto i=entries.rbegin(); i!=entries.rend(); ++i)
      if (!i->account.length() && i->reads<3 && now-i->recorded<10000 &&
          (!i->reads || now-i->checked>=i->reads*1000u)) return &*i;
    return nullptr;
  }
  bool resolve(const Key &key,const String &account) {
    for (auto &entry:entries) {
      if (entry.key.id==key.id && entry.key.time==key.time &&
          entry.key.attempt==key.attempt && entry.key.model==key.model &&
          entry.key.provider==key.provider) {
        entry.account=account;
        return true;
      }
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
