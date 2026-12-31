#pragma once
#include <string>

#define BRAND_NAME "altr"
#define BRAND_TAGLINE "SWITCHING MADE EASY"
#define BRAND_ID "altr"
#define BRAND_VERSION "0.1.0"  // keep in step with vcpkg.json

inline std::string brandUpper() {
  std::string out = BRAND_NAME;
  for (char& c : out)
    if (c >= 'a' && c <= 'z') c -= 32;
  return out;
}
