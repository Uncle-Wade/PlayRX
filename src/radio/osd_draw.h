// Play RX: HDZero's OSD (the flight controller's characters, from the VTX's data link: kepyur dsp/hdz/datalink.h)
// drawn into the picture. fpvDROID's OsdPainter (native/radio/osd_draw.h, github.com/Auburn/fpvDROID v1.0.1, 1b3fa9a, GPL-2.0;
// Jordan Peck), changed for Play RX on 2026-12-17: drawn into the picture's lines as they are decoded (fpvDROID's way
// before its PictureLayer), the font read from a .bmp file (load_bmp), one painter for the whole app (osd_painter).
//
// Laid out as the HDZero goggles lay it out (hdzero-goggle src/core/osd.c, MIT): the 50 x 18 grid at (20, 40) of a
// 1280 x 720 screen, in glyphs of 24 x 36 px (any other grid, 53 x 20, centred). That screen is as tall as the picture
// but wider (16:9 against the picture's 4:3), so here it is squeezed to the picture's width and its rows stay where the
// goggles have them. A picture shown at 16:9 is stretched by just as much, which gives the characters their shape back.
//
// The font is the goggles' Betaflight font (BTFL_000.bmp, from hdzero-goggle, MIT: 16 x 32 glyphs of 24 x 36, the
// second 256 the font's second page; grey 7f7f7f is transparent), in web/ beside the app. With no font nothing is drawn.
#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "datalink.h"

namespace kp {

class OsdPainter {
public:
  static constexpr int kGlyphW = 24, kGlyphH = 36, kGlyphsAcross = 16, kGlyphs = 512;
  // The font as 0xAARRGGBB pixels, w x h: at least 16 x 32 glyphs. Any thread. False: too small (nothing is drawn).
  bool set_font(const uint32_t *argb, int w, int h);
  // The font from an uncompressed 24- or 32-bit .bmp file. False: none there, or not such a file.
  bool load_bmp(const std::filesystem::path &path);
  bool has_font() const;
  // Into a w x h picture of RGBX bytes, its lines y0 <= y < y1 only (the picture's rows as they are decoded): the
  // screen in osd. Only cells that are not empty are touched, and of those only the glyph's pixels that are not
  // transparent change.
  void draw(const hdz::Osd &osd, uint8_t *rgbx, int w, int h, int y0, int y1) const;

private:
  // One glyph's pixels: 0 transparent, else 0xff000000 | B << 16 | G << 8 | R (the picture's byte order)
  struct Font {
    std::vector<uint32_t> px;  // kGlyphs x kGlyphH x kGlyphW
  };
  mutable std::mutex _m;  // _font itself (set_font against draw)
  std::shared_ptr<const Font> _font;
};

// The app's one painter: its font set once at start-up (main.cpp), read by every HDZero watch.
OsdPainter &osd_painter();

}  // namespace kp
