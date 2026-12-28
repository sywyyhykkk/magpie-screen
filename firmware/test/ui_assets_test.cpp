#include "../src/route_assets.h"
#include <cassert>
#include <cstddef>

static void checkText(const UiFont &font, const char *text, size_t bytes) {
  for (; *text; ++text) {
    int i = 0;
    while (i < font.count && font.glyphs[i].code != uint32_t(*text)) ++i;
    assert(i < font.count);
    const auto &g = font.glyphs[i];
    assert(g.advance && g.w && g.h && g.offset + g.w * g.h <= bytes);
  }
}

int main() {
  checkText(uiFont88, "0123456789.5--%", sizeof uiPixels88);
  checkText(uiFont42, "0123456789.5KMB--", sizeof uiPixels42);
  const UiIcon icons[] = {icon_magpie32, icon_magpie40, icon_chatgpt32,
                          icon_claude32, icon_cursor32, icon_gemini32, routeCodex};
  for (const auto &icon : icons) {
    // A clipped SVG viewport can yield an empty or partial raster.
    int left = icon.size, right = -1, top = icon.size, bottom = -1;
    for (int y = 0; y < icon.size; ++y) {
      for (int x = 0; x < icon.size; ++x) {
        if (icon.rgba[4 * (y * icon.size + x) + 3] < 128) continue;
        if (x < left) left = x;
        if (x > right) right = x;
        if (y < top) top = y;
        if (y > bottom) bottom = y;
      }
    }
    assert(right - left >= icon.size / 2 && bottom - top >= icon.size / 2);
  }
}
