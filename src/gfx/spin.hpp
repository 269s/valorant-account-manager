#pragma once
#include "fx.hpp"

#include <vector>

// A flat picture with transparency, given depth and turned in space, drawn in characters.
namespace fx {
struct Picture {
  int w = 0, h = 0;
  std::vector<unsigned char> rgba;
  std::vector<float> depth;  // half the thickness at each pixel, in pixels: thin at the edges, round inside
};
// Crops to what is visible and works out the depth. `rgba` is w * h * 4 bytes.
Picture picture(int w, int h, const std::vector<unsigned char>& rgba);
// Draws the picture inside `area`, turned `angle` radians about its upright axis: in ASCII in its own
// colours, or, with `pixels`, as two square-ish dots of colour to each character.
void spin(Canvas& canvas, Rect area, const Picture& picture, double angle, bool pixels = false);
}  // namespace fx
