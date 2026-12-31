#include "spin.hpp"

#include <algorithm>
#include <cmath>
#include <execution>
#include <numeric>
#include <vector>

namespace fx {
namespace {
constexpr int SOLID = 100;  // alpha above this counts as the object

// Narrows [from, to] to where `at + d * step` stays within +-limit.
void clip(double at, double step, double limit, double& from, double& to) {
  if (std::abs(step) < 1e-6) {
    if (std::abs(at) > limit) to = from - 1;
    return;
  }
  const double a = (-limit - at) / step, b = (limit - at) / step;
  from = std::max(from, std::min(a, b)), to = std::min(to, std::max(a, b));
}
}  // namespace

Picture picture(int w, int h, const std::vector<unsigned char>& rgba) {
  Picture out;
  if (w <= 0 || h <= 0 || rgba.size() < (size_t)w * h * 4) return out;
  int left = w, top = h, right = -1, bottom = -1;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x)
      if (rgba[((size_t)y * w + x) * 4 + 3] > SOLID)
        left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), bottom = std::max(bottom, y);
  if (right < 0) return out;
  out.w = right - left + 1, out.h = bottom - top + 1;
  for (int y = top; y <= bottom; ++y) {
    const auto row = rgba.begin() + ((size_t)y * w + left) * 4;
    out.rgba.insert(out.rgba.end(), row, row + (size_t)out.w * 4);
  }
  // Distance from each pixel to the nearest empty one, in two sweeps.
  std::vector<float> far((size_t)out.w * out.h);
  for (size_t n = 0; n < far.size(); ++n) far[n] = out.rgba[n * 4 + 3] > SOLID ? 1e6f : 0.0f;
  auto get = [&](int x, int y) {
    return x < 0 || y < 0 || x >= out.w || y >= out.h ? 0.0f : far[(size_t)y * out.w + x];
  };
  for (int pass = 0; pass < 2; ++pass)
    for (int j = 0; j < out.h; ++j)
      for (int i = 0; i < out.w; ++i) {
        const int x = pass ? out.w - 1 - i : i, y = pass ? out.h - 1 - j : j, back = pass ? 1 : -1;
        float& d = far[(size_t)y * out.w + x];
        d = std::min({d, get(x + back, y) + 1, get(x, y + back) + 1, get(x + back, y + back) + 1.4f,
                      get(x - back, y + back) + 1.4f});
      }
  const float most = std::max(3.0f, out.h * 0.11f);
  for (float& d : far) d = d > 0 ? std::min(most, 2.0f + 1.8f * std::sqrt(d)) : 0;
  out.depth = std::move(far);
  return out;
}

void spin(Canvas& canvas, Rect area, const Picture& p, double angle, bool pixels) {
  if (p.w <= 0 || area.w <= 2 || area.h <= 2) return;
  const double c = std::cos(angle), s = std::sin(angle);
  const double column = std::max((double)p.w / (area.w - 2), (double)p.h / (area.h - 1) / 2) * 1.03;  // pixels
  const double row = column * 2;                                                                      // a cell is tall
  const float thickest = *std::max_element(p.depth.begin(), p.depth.end());
  auto depth = [&](int x, int y) {
    return x < 0 || y < 0 || x >= p.w || y >= p.h ? 0.0f : p.depth[(size_t)y * p.w + x];
  };

  struct Tone {
    int hits = 0;
    double r = 0, g = 0, b = 0;
    void add(const Tone& o) { hits += o.hits, r += o.r, g += o.g, b += o.b; }
    double brightness() const { return hits ? (0.3 * r + 0.59 * g + 0.11 * b) / hits / 255 : 0; }
    // A gamma curve, so that black paint shows on a dark screen and keeps its shading.
    RGB color(double scale = 1, double gamma = 0.62) const {
      auto channel = [&](double v) {
        return (unsigned char)std::clamp(255 * std::pow(std::min(1.0, v / hits / 255), gamma) * scale, 0.0, 255.0);
      };
      return {channel(r), channel(g), channel(b)};
    }
  };
  // The ray through one point of the screen, from the viewer inwards.
  auto look = [&](double cellX, double cellY) {
    Tone tone;
    const double u = (cellX - area.w / 2.0) * column;
    const int y = (int)std::floor((cellY - area.h / 2.0) * row + p.h / 2.0);
    if (y < 0 || y >= p.h) return tone;
    double from = -p.w, to = p.w;
    clip(u * s, c, thickest, from, to);    // within the thickness
    clip(u * c, -s, p.w / 2.0, from, to);  // within the width
    for (double d = to; d >= from; d -= 1.0) {
      const double ox = u * c - d * s, oz = u * s + d * c;
      const int x = (int)std::floor(ox + p.w / 2.0);
      const float half = depth(x, y);
      if (half <= 0 || std::abs(oz) > half) continue;
      // The surface slopes with the depth map; turn that normal with the object and light it.
      double nx = -(depth(x + 3, y) - depth(x - 3, y)) / 6, ny = -(depth(x, y + 3) - depth(x, y - 3)) / 6;
      double nz = oz >= 0 ? 1 : -1;
      const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
      nx /= length, ny /= length, nz /= length;
      const double lit = -0.4 * (nx * c + nz * s) - 0.55 * ny + 0.73 * (-nx * s + nz * c);
      const double light = 0.55 + 0.65 * std::max(0.0, lit);
      const unsigned char* pixel = &p.rgba[((size_t)y * p.w + x) * 4];
      tone = {1, pixel[0] * light, pixel[1] * light, pixel[2] * light};
      break;
    }
    return tone;
  };

  static const char32_t ramp[] = U".:-~=+*ox%#&@";
  // Samples in each character: fewer when a character covers little of the picture, as in a tiny font.
  const int ACROSS = std::clamp((int)std::lround(column / 1.2), 2, 4), DOWN = 2 * ACROSS;
  // Rows are independent, so they are shared out between the processor's cores: a tiny font means many cells.
  std::vector<int> rows(area.h);
  std::iota(rows.begin(), rows.end(), 0);
  std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int cy) {
    for (int cx = 0; cx < area.w; ++cx) {
      const int x = area.x + cx, y = area.y + cy;
      if (x < 0 || y < 0 || x >= canvas.w || y >= canvas.h) continue;
      Tone left, right, top, bottom, all;
      for (int j = 0; j < DOWN; ++j)
        for (int i = 0; i < ACROSS; ++i) {
          const Tone tone = look(cx + (i + 0.5) / ACROSS, cy + (j + 0.5) / DOWN);
          (i < ACROSS / 2 ? left : right).add(tone);
          (j < DOWN / 2 ? top : bottom).add(tone);
          all.add(tone);
        }
      Cell& cell = canvas.at(x, y);
      if (pixels) {
        // A partly covered dot is blended with what is behind it: smooth edges, and thin parts stay visible.
        const RGB behind = cell.bg;
        auto dot = [&](const Tone& tone) {
          return tone.hits ? mix(behind, tone.color(1, 0.8), std::min(1.0, tone.hits * 2.4 / (ACROSS * DOWN))) : behind;
        };
        if (top.hits || bottom.hits) cell.glyph = U'▀', cell.color = dot(top), cell.bg = dot(bottom);
        continue;
      }
      if (all.hits < ACROSS * DOWN / 5) continue;
      // Where the two halves of the cell differ there is a line: an outline, or a seam in the paintwork.
      const double half = ACROSS * DOWN / 2.0;
      auto weight = [&](const Tone& t) { return t.hits / half * (0.35 + t.brightness()); };
      const double gx = weight(right) - weight(left), gy = weight(bottom) - weight(top);
      const bool line = std::hypot(gx, gy) > 0.22;
      if (line) {
        if (std::abs(gx) > 2 * std::abs(gy))
          cell.glyph = U'|';
        else if (std::abs(gy) > 2 * std::abs(gx))
          cell.glyph = gy > 0 ? U'"' : U'_';
        else
          cell.glyph = gx * gy > 0 ? U'/' : U'\\';
      } else {
        cell.glyph = ramp[std::clamp((int)(std::sqrt(all.brightness()) * 13), 0, 12)];
      }
      cell.color = all.color(line ? 1.3 : 1.1);  // no backing or whitening: either reads as a white box
    }
  });
}
}  // namespace fx
