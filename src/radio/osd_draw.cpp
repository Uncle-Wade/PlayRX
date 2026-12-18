#include "osd_draw.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace kp {

OsdPainter &osd_painter() {
  static OsdPainter p;
  return p;
}

bool OsdPainter::set_font(const uint32_t *argb, int w, int h) {
  if (!argb || w < kGlyphsAcross * kGlyphW || h < (kGlyphs / kGlyphsAcross) * kGlyphH) return false;
  auto f = std::make_shared<Font>();
  f->px.resize(size_t(kGlyphs) * kGlyphH * kGlyphW);
  for (int g = 0; g < kGlyphs; g++)
    for (int y = 0; y < kGlyphH; y++)
      for (int x = 0; x < kGlyphW; x++) {
        const uint32_t p = argb[size_t(g / kGlyphsAcross * kGlyphH + y) * w + g % kGlyphsAcross * kGlyphW + x];
        const uint32_t rgb = p & 0xffffff;
        f->px[(size_t(g) * kGlyphH + y) * kGlyphW + x] =
            rgb == 0x7f7f7f || (p >> 24) == 0 ? 0 : 0xff000000u | (rgb & 0xff) << 16 | (rgb & 0xff00) | rgb >> 16;
      }
  std::lock_guard<std::mutex> l(_m);
  _font = std::move(f);
  return true;
}

// Play RX: a .bmp of BITMAPINFOHEADER kind or later, uncompressed (BI_RGB) or BI_BITFIELDS at 32 bits, 24 or 32 bits a
// pixel, bottom-up or top-down. What the goggles' fonts are (24 bits, bottom-up).
bool OsdPainter::load_bmp(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const auto u16 = [&](size_t o) { return o + 2 <= b.size() ? uint32_t(b[o] | b[o + 1] << 8) : 0u; };
  const auto u32 = [&](size_t o) { return o + 4 <= b.size() ? uint32_t(b[o] | b[o + 1] << 8 | b[o + 2] << 16 | uint32_t(b[o + 3]) << 24) : 0u; };
  if (b.size() < 54 || b[0] != 'B' || b[1] != 'M') return false;
  const uint32_t off = u32(10), hdr = u32(14);
  const int32_t w = int32_t(u32(18)), h_raw = int32_t(u32(22));
  const uint32_t bpp = u16(28), comp = u32(30);
  if (hdr < 40 || w <= 0 || h_raw == 0 || (bpp != 24 && bpp != 32) || !(comp == 0 || (comp == 3 && bpp == 32)))
    return false;
  const int h = h_raw < 0 ? -h_raw : h_raw;
  if (w > 8192 || h > 8192) return false;
  const size_t stride = (size_t(w) * bpp / 8 + 3) & ~size_t(3);
  if (off + stride * size_t(h) > b.size()) return false;
  std::vector<uint32_t> argb(size_t(w) * h);
  for (int y = 0; y < h; y++) {
    const uint8_t *row = b.data() + off + stride * size_t(h_raw < 0 ? y : h - 1 - y);
    for (int x = 0; x < w; x++) {
      const uint8_t *p = row + size_t(x) * (bpp / 8);
      argb[size_t(y) * w + x] = 0xff000000u | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
    }
  }
  return set_font(argb.data(), w, h);
}

bool OsdPainter::has_font() const {
  std::lock_guard<std::mutex> l(_m);
  return _font != nullptr;
}

// Where row r's top is on a picture h lines high: the goggles' screen is as tall as the picture.
static int row_top(const hdz::Osd &osd, int h, int r) {
  const int oy = osd.rows == 18 ? 40 : 360 - osd.rows * OsdPainter::kGlyphH / 2;
  return int((oy + r * OsdPainter::kGlyphH) * (h / 720.f));
}

void OsdPainter::draw(const hdz::Osd &osd, uint8_t *rgbx, int w, int h, int y0, int y1) const {
  std::shared_ptr<const Font> font;
  {
    std::lock_guard<std::mutex> l(_m);
    font = _font;
  }
  if (!font || osd.cols <= 0 || osd.rows <= 0 || w <= 0 || h <= 0) return;
  // the goggles' 1280 x 720 screen on this picture: as tall, squeezed to its width
  const float sx = w / 1280.f, sy = h / 720.f;
  const int ox = osd.cols == 50 ? 20 : 640 - osd.cols * kGlyphW / 2;
  const int from = std::max(y0, 0), to = std::min(y1, h);
  const int rows = std::min(osd.rows, int(hdz::Osd::ROWS)), cols = std::min(osd.cols, int(hdz::Osd::COLS));
  // the cells' edges in the picture: column c is pixels px[c] to px[c + 1], row r lines py[r] to py[r + 1]
  int px[hdz::Osd::COLS + 1], py[hdz::Osd::ROWS + 1], wide = 0, tall = 0;
  for (int c = 0; c <= cols; c++) px[c] = int((ox + c * kGlyphW) * sx);
  for (int r = 0; r <= rows; r++) py[r] = row_top(osd, h, r);
  for (int c = 0; c < cols; c++) wide = std::max(wide, px[c + 1] - px[c]);
  for (int r = 0; r < rows; r++) tall = std::max(tall, py[r + 1] - py[r]);
  // A cell's pixel shows the glyph's pixel under its middle: which glyph column for the cell's d-th column (gx[d]),
  // which glyph line for its d-th line (gy[d]). The same for every cell, so worked out once a call.
  uint8_t small[256];
  std::vector<uint8_t> large;  // (for a picture several times the goggles' screen: none of HDZero's)
  uint8_t *gx = small;
  if (wide + tall > int(sizeof small)) large.resize(size_t(wide) + tall), gx = large.data();
  uint8_t *gy = gx + wide;
  for (int d = 0; d < wide; d++) gx[d] = uint8_t(std::min(kGlyphW - 1, int((d + 0.5f) / sx)));
  for (int d = 0; d < tall; d++) gy[d] = uint8_t(std::min(kGlyphH - 1, int((d + 0.5f) / sy)));
  for (int r = 0; r < rows; r++) {
    const int ya = std::max(py[r], from), yb = std::min(py[r + 1], to);
    if (ya >= yb) continue;  // a row outside these lines
    for (int c = 0; c < cols; c++) {
      const int v = osd.cell[r][c] & (kGlyphs - 1);
      if (v == 0) continue;
      const uint32_t *g = &font->px[size_t(v) * kGlyphH * kGlyphW];
      const int xa = std::max(px[c], 0), xb = std::min(px[c + 1], w);
      if (xa >= xb) continue;
      for (int y = ya; y < yb; y++) {
        const uint32_t *line = g + gy[y - py[r]] * kGlyphW;
        const uint8_t *col = gx + (xa - px[c]);
        uint8_t *at = rgbx + (size_t(y) * w + xa) * 4, *const end = at + size_t(xb - xa) * 4;
        // no branch on a pixel being transparent (as good as random along a glyph's line): the picture's own pixel
        // is written back
        for (; at != end; at += 4, col++) {
          uint32_t p;
          std::memcpy(&p, at, 4);
          if (const uint32_t q = line[*col]) p = q;
          std::memcpy(at, &p, 4);
        }
      }
    }
  }
}

}  // namespace kp
