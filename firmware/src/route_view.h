#pragma once
#include "route_assets.h"
#include "route_flights.h"
#include "route_identity.h"
#include "ui_render.h"

namespace route_view {
struct Theme {
  uint16_t bg, ink, sub, line, card, chip, accent, track, green, shade, red;
};
constexpr Theme darkTheme = {0x0021,0xf7bf,0xa537,0x3187,0x1083,0x2106,0xa53f,0x8cbd,0x6736,0x18e5,0xfbee};
constexpr Theme lightTheme = {0xffff,0x18c3,0x6b4e,0xdefc,0xffff,0xf79e,0x73ba,0x94da,0x142b,0xef5e,0xb9a7};

inline const Theme &theme(bool light) { return light ? lightTheme : darkTheme; }

inline String fit(const String &s, int width) {
  if (textWidth(s, routeFont) <= width) return s;
  const char *p = s.c_str();
  int used = textWidth("...", routeFont);
  while (*p) {
    const char *start = p;
    auto g = glyph(routeFont, nextCode(p));
    used += g ? g->advance : routeFont.size;
    if (used > width) return s.substring(0, start-s.c_str()) + "...";
  }
  return s;
}

inline void badge(Arduino_Canvas &c, int x, int y, const UiIcon &im, int size,
                  uint16_t ink, bool colored = false) {
  for (int j=0; j<size; ++j) for (int i=0; i<size; ++i) {
    int sx = (2*i+1)*im.size/(2*size), sy = (2*j+1)*im.size/(2*size);
    const uint8_t *p = im.rgba+4*(sy*im.size+sx);
    uint16_t color = colored ? ((p[0]>>3)<<11)|((p[1]>>2)<<5)|(p[2]>>3) : ink;
    uiPixel(c,x+i-size/2,y+j-size/2,color,p[3]);
  }
}

inline void brandIcon(Arduino_Canvas &c, int x, int y, const String &name, int size, uint16_t ink) {
  auto brand = appearance::brand(name.c_str());
  badge(c,x,y,providerIcon(name),size,ink,
        brand==appearance::Brand::Gemini || brand==appearance::Brand::Claude);
}

inline String brandName(const String &name, bool source) {
  switch (appearance::brand(name.c_str())) {
    case appearance::Brand::Claude: return "Claude";
    case appearance::Brand::Gemini: return "Gemini";
    case appearance::Brand::Cursor: return "Cursor";
    case appearance::Brand::Codex: return source ? "Codex" : "OpenAI";
    default: return name.length() && name!="unknown" ? name : "--";
  }
}

inline void wire(Arduino_Canvas &c, int y, uint16_t color) {
  // Sample by approximate arc length so the steeper branches stay dotted.
  float distance=0, px=250, py=211;
  for (int i=1; i<=80; ++i) {
    float t=i/80.f, u=1.f-t;
    float x=250+3*u*u*t*32+3*u*t*t*24+t*t*t*50;
    float yy=211+(y-211)*route_flights::ease(t);
    distance+=sqrtf((x-px)*(x-px)+(yy-py)*(yy-py));
    if (distance>=7) {
      c.fillCircle(lroundf(x),lroundf(yy),1,color);
      distance-=7;
    }
    px=x; py=yy;
  }
}

inline void bird(Arduino_Canvas &c, route_flights::Point p, uint32_t age,
                 bool returning, bool failed, const Theme &t) {
  const int x=lroundf(p.x), y=lroundf(p.y), sign=returning ? -1 : 1;
  const uint8_t *mask=routeWings+((age/46)%8)*36*36;
  for(int j=0;j<36;++j) for(int i=0;i<36;++i) {
    uint8_t a=*mask++;
    if(a) uiPixel(c,x+sign*(i-20),y+j-19,t.ink,a);
  }
  c.fillCircle(x+sign*18,y,4,failed?t.red:t.accent);
  if(returning) c.fillCircle(x+sign*18,y,2,t.bg);
}

inline void metric(Arduino_Canvas &c, int x, const char *label, const String &amount,
                   const char *unit, const Theme &t) {
  centered(c,x,436,label,routeFont,t.sub);
  if (amount=="--") {
    centered(c,x,406,amount,uiFont22,t.sub);
    return;
  }
  const UiFont &font = textWidth(amount,uiFont28)>110 ? uiFont18 : uiFont28;
  int width=textWidth(amount,font);
  int left=x-(width+4+textWidth(unit,routeFont))/2;
  uiText(c,left,407,amount,font,t.ink);
  uiText(c,left+width+4,407,unit,routeFont,t.ink);
}

inline String seconds(uint32_t ms) {
  if (ms && ms<100) return "<0.1";
  return String(ms/1000.f,ms<100000 ? 1 : 0);
}

inline void target(Arduino_Canvas &c, JsonObjectConst dest, int y, int count,
                   const String &account, bool sending, const Theme &t) {
  const bool compact=count>=3;
  const bool separate=account.length() && count<4;
  const int h=count==4 ? 64 : compact ? 84 : separate ? 120 : 106;
  bool done=dest["done"]|false, failed=dest["failed"]|false;
  uint16_t tone=failed?t.red:done?t.sub:dest["response"]==true?t.green:t.accent;
  c.fillRoundRect(304,y-h/2,158,h,12,t.card);
  c.drawRoundRect(304,y-h/2,158,h,12,failed?t.red:done?t.line:t.ink);
  c.fillCircle(300,y,4,done&&!failed?t.sub:tone);
  String provider=dest["provider"]|"";
  String label=brandName(provider,false);
  label=fit(label,110);
  int titleY=y-(separate ? (compact?30:42) : count==4?20:compact?26:28);
  int left=383-(textWidth(label,routeFont)+25)/2;
  brandIcon(c,left+10,titleY,provider,compact?17:21,t.ink);
  uiText(c,left+25,titleY+6,label,routeFont,t.ink);
  String model=dest["model"]|"";
  if(model.indexOf('/')>=0) model=model.substring(model.lastIndexOf('/')+1);
  if(!model.length()) model="--";
  const int cy=y+(separate ? (compact?-10:-12) : compact?0:4), chipH=count==4 || compact?19:24;
  c.fillRoundRect(312,cy-chipH/2,142,chipH,5,t.chip);
  centered(c,383,cy+6,fit(model,136),routeFont,done?t.sub:t.ink);
  const char *state=failed?"失败":done?"已结束":dest["response"]==true?"回答中":sending?"转发中":"等待响应";
  if (separate)
    centered(c,383,y+(compact?16:21),fit(account,140),routeFont,t.accent);
  const int sy=y+(separate ? (compact?30:43) : count==4?20:compact?26:34);
  if (account.length() && count==4) {
    uiText(c,312,sy+6,state,routeFont,tone);
    uiText(c,366,sy+6,fit(account,87),routeFont,t.accent);
    return;
  }
  c.fillCircle(381-textWidth(state,routeFont)/2,sy,3,tone);
  centered(c,390,sy+6,state,routeFont,tone);
}

template <typename Flights>
void draw(Arduino_Canvas &c, JsonObjectConst route, const Flights &flights,
          bool connected, bool light, bool identity, uint32_t now,
          const route_identity::History &history) {
  using namespace route_flights;
  const auto &t=theme(light);
  auto targets=route["targets"].as<JsonArrayConst>();
  int count=targets.size();
  uiText(c,24,45,"实时路由",uiFont22,t.ink);
  c.fillCircle(393,37,4,connected?t.green:t.red);
  uiText(c,406,43,connected?"已连接":"断开",routeFont,connected?t.green:t.red);
  for(int y : {68,353}) c.drawFastHLine(24,y,432,t.line);
  for(int x : {166,313}) c.drawFastVLine(x,385,55,t.line);
  for(int x=112;x<158;x+=8) c.fillCircle(x,211,1,t.track);
  for(int i=0;i<count;++i)
    wire(c,rowY(i,count),targets[i]["done"]==true?t.line:t.track);
  if(!count) {
    wire(c,211,t.line);
    centered(c,383,218,route["state"]=="pending"?"转发中":"等待请求",routeFont,t.sub);
  }
  String source=route["sources"][0]|"codex";
  c.fillRoundRect(18,165,88,92,14,t.card);
  c.drawRoundRect(18,165,88,92,14,t.line);
  if(appearance::brand(source.c_str())==appearance::Brand::Codex)
    icon(c,43,177,routeCodex);
  else brandIcon(c,62,196,source,32,t.ink);
  String agent=fit(brandName(source,true),66);
  c.fillCircle(56-textWidth(agent,routeFont)/2,231,3,t.accent);
  centered(c,68,237,agent,routeFont,t.ink);
  c.fillRoundRect(154,162,100,100,18,t.shade);
  c.fillRoundRect(158,165,92,92,14,t.card);
  c.drawRoundRect(158,165,92,92,14,t.ink);
  badge(c,204,197,icon_magpie40,36,t.ink);
  centered(c,204,237,"magpie",uiFont18,t.ink);
  // The latest confirmed completion may share a destination with an active
  // request. Keep its model and account in a distinct, explicitly labelled area.
  if (identity && count && route["sse"]==true) {
    if (history.entries.empty()) {
      uiText(c,22,316,"账号",routeFont,t.sub);
      uiText(c,64,316,route["state"]=="pending"?"等待请求结束":"--",routeFont,t.ink);
    } else {
      const auto &last=history.entries.back();
      uiText(c,22,288,"最近完成",routeFont,t.sub);
      uiText(c,97,288,fit(last.key.model,148),routeFont,t.sub);
      uiText(c,22,316,"账号",routeFont,t.sub);
      const char *p=last.account.c_str();
      int width=0;
      while (*p) {
        const char *start=p;
        auto g=glyph(routeFont,nextCode(p));
        width+=g?g->advance:routeFont.size;
        if (width>182) {p=start;break;}
      }
      uiText(c,64,316,last.account.length()?last.account.substring(0,p-last.account.c_str()):String("--"),routeFont,t.ink);
      if (*p) uiText(c,64,338,fit(p,182),routeFont,t.ink);
    }
  }
  for(int i=0;i<count;++i) {
    auto dest=targets[i].as<JsonObjectConst>();
    bool sending=false;
    for(const auto &f:flights)
      if(f.kind=="attempt" && f.target==(dest["key"]|"") && !finished(now,f.start)) {
        sending=true; break;
      }
    String account;
    if (identity) {
      account=dest["account"]|"";
      if (auto *entry=history.forTarget(dest)) account=entry->account;
    }
    target(c,dest,rowY(i,count),count,account,sending,t);
  }
  for(const auto &f:flights) {
    auto age=elapsed(now,f.start);
    if(age<0 || uint32_t(age)>=lifetime(f.kind)) continue;
    bool dest=f.kind=="attempt" || f.kind=="response";
    bool back=f.kind=="response" || f.kind=="result";
    int index=0;
    if(dest) {
      while(index<count && f.target!=(targets[index]["key"]|"")) ++index;
      if(index==count) continue;
    }
    auto point=uint32_t(age)<duration ? position(progress(now,f.start),dest,rowY(index,count),back)
                                      : hover((age-duration)/float(hubPause),back);
    bird(c,point,age,back,f.failed,t);
  }
  uint32_t ttft=route["ttft_ms"]|0u, total=route["ms"]|0u;
  String elapsedText=total ? seconds(total) : String("--");
  if(connected && route["state"]=="pending" && !route["startedAt"].isNull())
    elapsedText="~"+seconds(now-route["startedAt"].as<uint32_t>());
  metric(c,93,"首字耗时",ttft?seconds(ttft):String("--"),"秒",t);
  metric(c,240,"请求耗时",elapsedText,"秒",t);
  metric(c,387,"尝试次数",route["attempt"].isNull()?String("--"):String(route["attempt"].as<int>()),"次",t);
}
} // namespace route_view
