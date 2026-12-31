#include "view.hpp"
#include "brand.hpp"
#include "logo.hpp"
#include "win.hpp"

#include <memory>
#include <sstream>
#include <iterator>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace view {
using actions::Account;
using fx::RGB;

std::vector<const Account*> State::visible() const {
  std::vector<const Account*> out;
  const std::string needle = win::lower(filter);
  for (const auto& a : accounts)
    if (win::lower(a.label + " " + a.accountName).find(needle) != std::string::npos) out.push_back(&a);
  auto tier = [](const Account* a) {
    for (int n = 27; n >= 3; --n)
      if (riot::rankName(n) == a->shop.rank) return n;
    return -1;
  };
  std::stable_sort(out.begin(), out.end(), [&](const Account* a, const Account* b) {
    if (a->active != b->active) return a->active;
    if (sort == 1) return win::lower(a->label) < win::lower(b->label);
    if (sort == 2) return a->shop.level > b->shop.level;
    if (sort == 3) return tier(a) > tier(b);
    return false;
  });
  return out;
}

const Account* State::current() const {
  const auto list = visible();
  for (const Account* a : list)
    if (a->label == selected) return a;
  return list.empty() ? nullptr : list.front();
}

namespace {
std::string lower(std::string text) {
  for (char& c : text) c = (char)std::tolower((unsigned char)c);
  return text;
}
}  // namespace

bool wished(const std::vector<std::string>& wishlist, const std::string& name) {
  const std::string in = lower(name);
  return std::any_of(wishlist.begin(), wishlist.end(),
                     [&](const std::string& entry) { return in.find(lower(entry)) != std::string::npos; });
}

bool toggleWish(std::vector<std::string>& wishlist, const std::string& entry) {
  if (std::erase_if(wishlist, [&](const std::string& other) { return lower(other) == lower(entry); })) return false;
  wishlist.push_back(entry);
  return true;
}

std::vector<std::string> wishHits(const actions::Account& a, const std::vector<std::string>& wishlist, long long now,
                                  std::set<std::string>& seen) {
  std::vector<std::string> out;
  if (!a.ready || a.fetchedAt) return out;
  // Keys start with the day the offer belongs to, so old ones can be dropped.
  auto add = [&](const riot::Item& item, long long ends, const std::string& who, const std::string& where) {
    if (!wished(wishlist, item.name)) return;
    if (seen.insert(std::to_string(ends / 86400000) + "|" + who + "|" + where + "|" + item.name).second)
      out.push_back((who.empty() ? "" : a.label + ": ") + item.name + " (" + where + ")");
  };
  for (const auto& item : a.shop.daily) add(item, now, a.label, "daily store");
  for (const auto& item : a.shop.night) add(item, a.shop.nightEndsAt, a.label, "Night Market");
  // Bundles are the same for everyone, so they are reported once.
  for (const auto& bundle : a.shop.bundles)
    for (const auto& item : bundle.items) add(item, bundle.endsAt, "", bundle.name + " bundle");
  return out;
}

std::vector<const riot::Showpiece*> findSkins(const State& s, const std::string& text) {
  std::vector<const riot::Showpiece*> out;
  if (!s.skins || text.empty()) return out;
  std::istringstream in(lower(text));
  const std::vector<std::string> words{std::istream_iterator<std::string>(in), {}};
  for (const auto& skin : *s.skins) {
    const std::string name = lower(skin.name);
    if (std::all_of(words.begin(), words.end(), [&](const auto& w) { return name.find(w) != std::string::npos; }))
      out.push_back(&skin);
  }
  return out;
}

std::string wishChoice(const State& s) {
  if (!s.input.empty()) {
    const auto found = findSkins(s, s.input);
    return s.cursor > 0 && s.cursor <= (int)found.size() ? found[s.cursor - 1]->name : s.input;
  }
  return s.cursor >= 0 && s.cursor < (int)s.wishlist.size() ? s.wishlist[s.cursor] : "";
}

const riot::Showpiece* wishPick(const State& s) {
  const auto found = findSkins(s, wishChoice(s));
  return found.empty() ? nullptr : found.front();
}

std::string wishRender(const State& s) {
  const auto* pick = wishPick(s);
  return pick ? pick->chromas[s.chroma % pick->chromas.size()].render : "";
}

std::string renderFor(const State& s, const std::string& name) {
  if (s.skins)
    for (const auto& skin : *s.skins)
      if (skin.name == name) return skin.chromas.front().render;
  return "";
}

std::vector<std::string> wantedArt(const State& s) {
  std::vector<std::string> out;
  auto add = [&](const std::string& url) {
    if (!url.empty()) out.push_back(url);
  };
  if (s.page == Page::Wishlist) add(wishRender(s));
  if (s.page == Page::Stores)
    for (const auto* a : s.visible())
      for (const auto& item : a->shop.daily) add(renderFor(s, item.name));
  return out;
}

bool isWebhook(const std::string& url) {
  const bool discord =
      url.starts_with("https://discord.com/api/webhooks/") || url.starts_with("https://discordapp.com/api/webhooks/");
  return discord && url.size() <= 300 &&
         std::all_of(url.begin(), url.end(), [](unsigned char c) { return c > 32 && c < 127; });
}

int railWidth(int width) { return width >= 100 ? 15 : 0; }

std::string penaltyLeft(const riot::Penalty& penalty, long long now) {
  const long long left = penalty.ends - now;
  if (penalty.ends && left <= 0 && penalty.games <= 0) return "";
  std::string out;
  if (penalty.ends && left > 0) {
    const long long minutes = (left + 59999) / 60000, days = minutes / 1440, hours = minutes / 60 % 24;
    out = (days    ? std::to_string(days) + "d " + std::to_string(hours) + "h"
           : hours ? std::to_string(hours) + "h " + std::to_string(minutes % 60) + "m"
                   : std::to_string(minutes) + "m") +
          " left";
  }
  if (penalty.games > 0) out += (out.empty() ? "" : "  ·  ") + std::to_string(penalty.games) + " game(s) to go";
  return out.empty() ? "no end time" : out;
}

std::string penaltyText(const riot::Shop& shop, long long now) {
  std::string first;
  int active = 0;
  for (const auto& penalty : shop.penalties) {
    const std::string left = penaltyLeft(penalty, now);
    if (penalty.warning || left.empty()) continue;
    if (!active++) first = penalty.kind + "  ·  " + left;
  }
  return active > 1 ? first + "  (+" + std::to_string(active - 1) + " more below)" : first;
}
std::vector<std::string> ratingChart(const std::vector<riot::RankUpdate>& games) {
  if (games.empty()) return {};
  // shortcut: Immortal and above count RR past 100, so a promotion there looks like a jump; map tiers if it matters.
  auto value = [](const riot::RankUpdate& g) { return g.tier * 100 + g.rr; };
  int low = value(games.front()), high = low;
  for (const auto& g : games) low = std::min(low, value(g)), high = std::max(high, value(g));
  std::vector<std::string> rows(5);
  for (const auto& g : games) {
    const int height = 1 + (value(g) - low) * 9 / std::max(high - low, 1);  // 1..10 half rows
    for (int r = 0; r < 5; ++r) {
      const int floor = (4 - r) * 2;
      rows[r] += height >= floor + 2 ? "██ " : height == floor + 1 ? "▄▄ " : "   ";
    }
  }
  return rows;
}

std::string nextQueue(const std::string& queue) {
  return queue == "competitive" ? "unrated"
         : queue == "unrated"   ? "swiftplay"
         : queue == "swiftplay" ? "all"
                                : "competitive";
}

std::string trackerUrl(const std::string& riotId) {
  const size_t hash = riotId.rfind('#');
  if (hash == std::string::npos || hash == 0 || hash + 1 == riotId.size()) return "";
  // The name comes from the network, so everything but letters and digits is percent-encoded.
  auto encode = [](const std::string& part) {
    std::string out;
    for (unsigned char c : part) {
      if (c < 128 && std::isalnum(c)) {
        out += (char)c;
      } else {
        char hex[4];
        snprintf(hex, sizeof(hex), "%%%02X", c);
        out += hex;
      }
    }
    return out;
  };
  return "https://tracker.gg/valorant/profile/riot/" + encode(riotId.substr(0, hash)) + "%23" +
         encode(riotId.substr(hash + 1)) + "/overview";
}

std::string ago(long long then, long long now) {
  const long long minutes = std::max(0LL, now - then) / 60000;
  if (minutes < 1) return "just now";
  if (minutes < 60) return std::to_string(minutes) + "m ago";
  if (minutes < 48 * 60) return std::to_string(minutes / 60) + "h ago";
  return std::to_string(minutes / 1440) + "d ago";
}

std::string storeCountdown(long long now) {
  const long long left = 86400 - (now / 1000) % 86400;
  char text[16];
  snprintf(text, sizeof(text), "%02lld:%02lld:%02lld", left / 3600, left / 60 % 60, left % 60);
  return text;
}

namespace {
struct Painter {
  fx::Canvas& c;
  const State& s;
  const fx::Theme& t;
  std::vector<Zone>* zones = nullptr;

  void zone(int x, int y, int w, int h, const std::string& key, const std::string& account = {}) {
    if (zones) zones->push_back({x, y, w, h, key, account});
  }

  int text(int x, int y, const std::string& value, RGB color, int width = 1000) {
    std::u32string wide = fx::widen(mask(s, value));
    if (width <= 0) return 0;
    if ((int)wide.size() > width) wide = wide.substr(0, width - 1) + U"…";
    for (size_t n = 0; n < wide.size(); ++n) c.put(x + (int)n, y, wide[n], color);
    return (int)wide.size();
  }
  void right(int end, int y, const std::string& value, RGB color) {
    text(end - (int)fx::widen(mask(s, value)).size(), y, value, color);
  }

  void bar(int x, int y, int width, double fraction, RGB color, bool moving) {
    int filled = 0;
    const std::u32string cells = fx::thinBar(fraction, width, filled);
    const int lit = moving && s.motion ? fx::glint(s.frame, filled) : -1;
    for (int n = 0; n < (int)cells.size(); ++n)
      c.put(x + n, y, cells[n], n == lit ? fx::mix(color, fx::WHITE, 0.75) : cells[n] == U'─' ? t.track : color);
  }

  double grow(double seconds = 0.6) const { return fx::ease(s.age / seconds); }  // for counting up
  int counted(int value) const { return (int)std::lround(value * grow()); }

  void box(int x, int y, int w, int h, RGB color, const std::string& title = {}, const std::string& note = {}) {
    if (w < 2 || h < 2) return;
    for (int n = 1; n < w - 1; ++n) c.put(x + n, y, U'─', color), c.put(x + n, y + h - 1, U'─', color);
    for (int n = 1; n < h - 1; ++n) c.put(x, y + n, U'│', color), c.put(x + w - 1, y + n, U'│', color);
    c.put(x, y, U'╭', color), c.put(x + w - 1, y, U'╮', color);
    c.put(x, y + h - 1, U'╰', color), c.put(x + w - 1, y + h - 1, U'╯', color);
    if (!title.empty()) text(x + 2, y, " " + title + " ", t.accent, w - 4);
    if (!note.empty() && (int)(title.size() + note.size()) + 8 < w) right(x + w - 2, y, " " + note + " ", t.dim);
  }

  // A panel frame whose top edge carries a slow run of the theme's colours.
  void panel(int x, int y, int w, int h, const std::string& title, const std::string& note = {}) {
    box(x, y, w, h, fx::mix(t.track, t.accent, 0.18), title, note);
    if (!s.motion) return;
    for (int n = 1; n < w - 1; ++n)
      if (x + n < c.w && y < c.h && c.at(x + n, y).glyph == U'─')
        c.at(x + n, y).color = fx::mix(t.track, fx::hue(t, n / 90.0 - s.clock * 0.08), 0.55);
  }

  // Faint theme weather in the empty space of a region.
  void weather(int x0, int y0, int x1, int y1) {
    const int w = x1 - x0, h = y1 - y0;
    if (s.motion < 2 || w <= 0 || h <= 0) return;
    for (int n = 0; n < w * h / 45; ++n) {
      const double speed = 0.35 + (n * 13 % 10) / 12.0;
      const double fall = std::fmod(n * 7.31 + s.clock * speed * t.fall, h);
      const int x = x0 + (int)((n * 37 + (n * n) % 11) % w), y = y0 + (int)(fall < 0 ? fall + h : fall);
      if (x < 0 || y < 0 || x >= c.w || y >= c.h || c.at(x, y).glyph != U' ') continue;
      // Not in the gap between two words.
      if (x > 0 && x + 1 < c.w && c.at(x - 1, y).glyph != U' ' && c.at(x + 1, y).glyph != U' ') continue;
      const char32_t glyph = t.weather.empty() ? U'·' : t.weather[n % t.weather.size()];
      c.put(x, y, glyph, fx::mix(t.back, fx::hue(t, n / 17.0), 0.22 + 0.12 * std::sin(s.clock + n)));
    }
  }

  RGB dot(const Account& a) const {
    if (a.active) return t.good;
    const bool trouble = a.login == "expired" || a.login == "missing";
    if (trouble && s.motion && s.frame % 4 >= 2) return fx::mix(t.bad, t.back, 0.55);
    return trouble ? t.bad : t.dim;
  }

  RGB tierColor(const std::string& color) const { return color.empty() ? t.text : fx::hex(color); }

  static std::string price(int value) { return value < 0 ? "-" : std::to_string(value) + " VP"; }

  // How long the selected account's API token has left, out of the hour Riot gives it.
  void token(int from, int to) {
    const Account* a = s.current();
    const int width = std::min(to - from - 14, 28);
    if (!a || !a->expiresAt || width < 8) return;
    const long long left = std::max(0LL, a->expiresAt - s.now) / 1000;
    const RGB color = left == 0 ? t.bad : left < 600 ? t.warn : t.good;
    text(from, 0, "token", t.dim);
    bar(from + 6, 0, width, left / 3600.0, color, true);
    char time[24] = "expired";
    if (left) snprintf(time, sizeof(time), "%02lld:%02lld", left / 60, left % 60);
    text(from + 7 + width, 0, time, color);
  }

  void header() {
    const std::u32string mark = U"▼▲ " + fx::widen(brandUpper());
    const int after = 1 + (int)mark.size();  // everything to the right moves with the name's length
    for (size_t n = 0; n < mark.size(); ++n)
      c.put(1 + (int)n, 0, mark[n], s.motion ? fx::hue(t, n / 24.0 - s.clock * 0.12) : t.accent);
    const RGB led = s.live ? fx::mix(t.good, t.back, s.motion ? 0.25 + 0.25 * std::sin(s.clock * 3) : 0) : t.dim;
    c.put(after + 3, 0, s.live ? U'●' : U'○', led);
    text(after + 5, 0, s.live ? "Riot session active" : "Riot session standby", s.live ? t.good : t.dim);
    const std::string countdown = storeCountdown(s.now);
    right(c.w - 1, 0, countdown, t.accent);
    right(c.w - 2 - (int)countdown.size(), 0, "store resets", t.dim);
    token(std::max(40, after + 29), c.w - 24 - (int)countdown.size());
    for (int x = 0; x < c.w; ++x) c.put(x, 1, U'━', t.track);
    if (!s.status.empty() && s.motion) {  // a fading pulse while work is in progress
      const int at = (int)(s.clock * 30) % (c.w + 24);
      for (int n = 0; n < 16; ++n) c.put(at - n, 1, U'━', fx::mix(fx::hue(t, s.clock * 0.3), t.track, n / 16.0));
    }
  }

  // One row of key hints: the key on a solid chip, what it does beside it.
  void hints(int y, const char* group, std::initializer_list<std::pair<const char*, const char*>> keys) {
    int x = 1 + text(1, y, group, t.dim);
    for (const auto& [key, action] : keys) {
      const std::string chip = std::string(" ") + key + " ";
      const int need = (int)(chip.size() + std::string(action).size()) + 1;
      if (x + need >= c.w) break;
      std::string press = key;
      for (char& ch : press) ch = (char)std::tolower((unsigned char)ch);
      zone(x, y, need + 1, 1, press);
      for (int n = 0; n < (int)chip.size(); ++n) c.at(x + n, y).bg = t.accent;
      x += text(x, y, chip, t.back);
      x += text(x + 1, y, action, t.text) + 4;
    }
  }

  void footer() {
    if (s.page == Page::Home) {
      hints(c.h - 1, "PAGE     ",
            {{"Enter", "accounts"}, {"T", "settings"}, {"V", "theme"}, {"?", "all keys"}, {"Q", "quit"}});
    } else if (s.page == Page::Wishlist) {
      hints(c.h - 1, "PAGE     ", {{"Enter", "add / remove"}, {"Del", "remove selected"}, {"Esc", "back"}});
      text(c.w - 44, c.h - 1, "Left/Right: colour   Tab: ASCII/pixels", t.dim);
    } else if (s.page == Page::Themes || s.page == Page::Settings) {
      hints(c.h - 1, "PAGE     ",
            {{"Enter", "select"}, {"Esc", "back"}, {"N", "home"}, {"?", "all keys"}, {"Q", "quit"}});
    } else {
      hints(c.h - 2, "ACCOUNT  ",
            {{"S", "switch"}, {"P", "play"}, {"R", "refresh"}, {"A", "add"}, {"E", "rename"}, {"X", "delete"}});
      hints(c.h - 1, "VIEW     ",
            {{"N", "home"},
             {"L", "all stores"},
             {"W", "wishlist"},
             {"V", "theme"},
             {"T", "settings"},
             {"?", "all keys"},
             {"Q", "quit"}});
    }
    const int slide = (int)std::lround(-18 * (1 - fx::ease(s.toastAge / 0.3)));
    if (!s.status.empty()) {
      c.put(1, c.h - 3, s.motion ? U"|/-\\"[(int)(s.clock * 8) % 4] : U'*', t.warn);
      text(3, c.h - 3, s.status, t.warn, c.w - 4);
    } else if (!s.toast.empty()) {
      c.put(1 + slide, c.h - 3, U'▌', s.warn ? t.warn : t.good);
      text(3 + slide, c.h - 3, s.toast, s.warn ? t.warn : t.text, c.w - 4);
    }
  }

  // The signed-in account, or failing that the first one saved.
  const Account* me() const {
    for (const auto& a : s.accounts)
      if (a.active) return &a;
    return s.accounts.empty() ? nullptr : &s.accounts.front();
  }

  std::vector<std::pair<std::string, std::string>> today(const Account& a) const {
    int wishes = 0;
    auto count = [&](const std::vector<riot::Item>& items) {
      for (const auto& item : items) wishes += wished(s.wishlist, item.name);
    };
    if (dailyCurrent(a)) count(a.shop.daily);
    count(a.shop.night);
    for (const auto& bundle : a.shop.bundles) count(bundle.items);
    const riot::Progress& p = a.shop.progress;
    const auto left = std::count_if(p.missions.begin(), p.missions.end(), [](const auto& m) { return !m.complete; });
    const auto held = std::count_if(a.shop.penalties.begin(), a.shop.penalties.end(),
                                    [&](const auto& x) { return !penaltyLeft(x, s.now).empty(); });
    return {{"Battle pass", p.level < 0 ? "-" : std::to_string(p.level) + " / " + std::to_string(p.levels)},
            {"Missions", p.known ? std::to_string(left) + " left" : "-"},
            {"Wishlist", wishes ? std::to_string(wishes) + " on offer" : "nothing today"},
            {"Penalties", std::to_string(held)},
            {"Rank",
             a.shop.rank.empty() ? "Unranked" : a.shop.rank + " " + std::to_string(std::max(a.shop.rr, 0)) + " RR"}};
  }

  void home(int bottom) {
    panel(0, 2, c.w, bottom - 2, brandUpper(), "v" BRAND_VERSION);
    const Account* a = me();
    std::string name = a ? a->accountName.substr(0, a->accountName.rfind('#')) : "";
    if (a && name.empty()) name = a->label;

    // The big logo when there is room for it beside the greeting.
    int x = 3, y = 4;
    const auto logo = fx::bigText(brandUpper());
    const bool big = bottom >= 24 && !logo.empty() && (int)logo[0].size() + 44 < c.w;
    if (big) {
      for (size_t row = 0; row < logo.size(); ++row)
        for (size_t n = 0; n < logo[row].size(); ++n)
          if (logo[row][n] != U' ')
            c.put(x + (int)n, y + (int)row, logo[row][n], s.motion ? fx::hue(t, n / 48.0 - s.clock * 0.12) : t.accent);
      x += (int)logo[0].size() + 6;
    }
    text(x, y + 1, a ? "Welcome back, " + name : "Welcome. Press Enter, then A to add an account.", t.accent,
         c.w - x - 2);
    const std::time_t now = (std::time_t)(s.now / 1000);
    std::tm local{};
    localtime_s(&local, &now);
    char date[64];
    std::strftime(date, sizeof(date), "%A %d %B  %H:%M", &local);
    text(x, y + 3, date, t.text, c.w - x - 2);
    text(x, y + 4, "Store resets in " + storeCountdown(s.now), t.dim, c.w - x - 2);

    const int top = big ? y + 7 : y + 6, side = 34;
    for (int n = 1; n < c.w - 1; ++n) c.put(n, top, U'─', t.track);
    for (int n = top + 1; n < bottom - 1; ++n) c.put(side, n, U'│', t.track);
    text(3, top + 1, "TODAY", t.dim);
    text(side + 3, top + 1, "DAILY STORE", t.dim);
    if (!a) return;
    int row = top + 3;
    for (const auto& [label, value] : today(*a)) {
      if (row >= bottom - 1) break;
      text(3, row, label, t.text, 14);
      right(side - 2, row, value, t.accent);
      ++row;
    }
    row = top + 3;
    for (const auto& item : a->shop.daily) {
      if (row >= bottom - 1 || !dailyCurrent(*a)) break;
      const bool want = wished(s.wishlist, item.name);
      text(side + 3, row, (want ? "♥ " : "") + item.name, want ? t.special : tierColor(item.color), c.w - side - 16);
      right(c.w - 3, row, price(item.price), t.text);
      ++row;
    }
    if (row == top + 3) text(side + 3, row, "Not fetched yet today.", t.dim, c.w - side - 5);
  }

  // The sidebar: one button per page, the open one filled in.
  void rail(int width, int bottom) {
    const std::tuple<const char*, const char*, bool> buttons[] = {
        {"Home", "nav:home", s.page == Page::Home},           {"Accounts", "nav:accounts", s.page == Page::Main},
        {"All stores", "nav:stores", s.page == Page::Stores}, {"Night mkt", "nav:night", s.page == Page::Night},
        {"Bundles", "nav:bundles", s.page == Page::Bundle},   {"Wishlist", "nav:wishlist", s.page == Page::Wishlist},
        {"Themes", "nav:themes", s.page == Page::Themes},     {"Settings", "nav:settings", s.page == Page::Settings}};
    const int tall = bottom - 2 >= (int)std::size(buttons) * 3 ? 3 : 1;
    int y = 2;
    for (const auto& [label, key, open] : buttons) {
      if (y + tall > bottom) break;
      if (tall == 3) box(0, y, width - 1, 3, open ? t.accent : t.track);
      const int row = y + tall / 2;
      if (open)
        for (int n = 1; n < width - 2; ++n) c.at(n, row).bg = t.accent;
      text(2, row, label, open ? t.back : t.text, width - 4);
      zone(0, y, width - 1, tall, key);
      y += tall;
    }
  }
  // A saved copy from before the daily reset no longer says what is on sale today.
  bool dailyCurrent(const Account& a) const { return !a.fetchedAt || a.fetchedAt / 86400000 == s.now / 86400000; }

  bool hasWish(const Account& a) const {
    auto any = [&](const std::vector<riot::Item>& items) {
      return std::any_of(items.begin(), items.end(), [&](const riot::Item& i) { return wished(s.wishlist, i.name); });
    };
    if ((dailyCurrent(a) && any(a.shop.daily)) || any(a.shop.night)) return true;
    return std::any_of(a.shop.bundles.begin(), a.shop.bundles.end(), [&](const auto& b) { return any(b.items); });
  }

  // The skin's picture in a slot, once it has been fetched; `sway` rocks it gently.
  void thumb(int x, int y, int width, int height, const std::string& name, bool sway) {
    const auto drawn = s.art.find(renderFor(s, name));
    if (drawn != s.art.end() && drawn->second)
      fx::spin(c, {x, y, width, height}, *drawn->second,
               sway && s.motion ? 0.55 * std::sin(s.clock * 1.1 + (double)name.size()) : 0.0, s.artPixels);
  }

  // Bundles, Night Market wishes and how old the store is.
  std::string storeAge(const Account& a) const {
    const std::string age = a.fetchedAt ? "fetched " + ago(a.fetchedAt, s.now) : "live";
    std::string todo;
    if (a.shop.progress.known) todo = " · " + std::to_string(missionsLeft(a.shop.progress)) + " missions";
    if (a.shop.progress.level >= 0) todo += " · BP " + std::to_string(a.shop.progress.level);
    return (dailyCurrent(a) ? age : "OLD, " + age) + todo;
  }

  static int total(const std::vector<riot::Item>& items) {
    int sum = 0;
    for (const auto& item : items) sum += std::max(0, item.price);
    return sum;
  }

  // One account: its four skins large, two by two.
  void showcase(const Account& a, int bottom) {
    zone(1, 3, c.w - 2, bottom - 4, "", a.label);
    c.put(3, 3, U'●', dot(a));
    int at = 5 + text(5, 3, a.label, t.accent, 24);
    if (!a.shop.rank.empty()) at += text(at + 3, 3, a.shop.rank, t.text) + 3;
    if (a.shop.level >= 0) text(at + 3, 3, "level " + std::to_string(a.shop.level), t.dim);
    right(c.w - 3, 3, std::to_string(total(a.shop.daily)) + " VP for all four", t.dim);

    const int under = 3;  // lines kept below the tiles
    const int wide = (c.w - 4) / 2, tall = (bottom - 1 - under - 4) / 2;
    for (int n = 0; n < (int)a.shop.daily.size() && n < 4; ++n) {
      const riot::Item& item = a.shop.daily[n];
      const int x = 2 + n % 2 * wide, y = 4 + n / 2 * tall;
      const bool want = dailyCurrent(a) && wished(s.wishlist, item.name);
      const RGB color = want ? t.special : tierColor(item.color);
      box(x, y, wide, tall, fx::mix(t.track, color, want ? 1.0 : 0.6));
      thumb(x + 2, y + 1, wide - 4, tall - 3, item.name, true);
      text(x + 2, y + tall - 2, (want ? "♥ " : "") + item.name, color, wide - 16);
      right(x + wide - 2, y + tall - 2, price(item.price), t.text);
    }

    int y = 4 + 2 * tall;
    std::string extras;
    for (const auto& bundle : a.shop.bundles) extras += (extras.empty() ? "Bundle: " : ", ") + bundle.name;
    if (!a.shop.night.empty()) extras += (extras.empty() ? "" : "   ·   ") + std::string("Night Market open (M)");
    if (y < bottom - 1) text(3, y++, extras, t.info, c.w - 6);
    if (y < bottom - 1) text(3, y++, storeAge(a), dailyCurrent(a) ? t.dim : t.warn, c.w - 6);
  }

  // One account among several, in a card. Tall cards show each skin's picture.
  void card(const Account& a, int x, int y, int width, int height, bool picked) {
    zone(x, y, width, height, "", a.label);
    box(x, y, width, height, picked ? t.accent : hasWish(a) ? t.special : t.track);
    text(x + 2, y, " " + a.label + (hasWish(a) ? " ♥ " : " "), picked ? t.accent : t.text, width - 4);
    const int inner = y + height - 1;  // the bottom edge
    if (!a.ready) {
      text(x + 2, y + 1, a.error.empty() ? "Loading..." : "No saved store yet.", t.dim, width - 4);
      if (!a.error.empty() && height > 3) text(x + 2, y + 2, "Switch to it once to fetch one.", t.dim, width - 4);
      return;
    }
    const int count = (int)a.shop.daily.size();
    const int slot = count ? (height - 4) / count : 0;  // rows for each skin with its picture
    int row = y + 1;
    if (slot >= 4 && !a.shop.rank.empty())
      text(x + 2, row++, a.shop.rank + "  ·  level " + std::to_string(a.shop.level), t.dim, width - 4);
    for (const auto& item : a.shop.daily) {
      const bool want = dailyCurrent(a) && wished(s.wishlist, item.name);
      const RGB color = want ? t.special : dailyCurrent(a) ? tierColor(item.color) : t.dim;
      const std::string name = (want ? "♥ " : "") + item.name, cost = price(item.price);
      if (slot >= 4 && width >= 50) {  // picture beside the name
        const int art = width / 2 - 2;
        thumb(x + 2, row, art, slot, item.name, picked);
        text(x + art + 3, row + slot / 2 - 1, name, color, width - art - 5);
        text(x + art + 3, row + slot / 2, cost, t.text, width - art - 5);
        row += slot;
      } else if (slot >= 4) {  // picture under the name
        text(x + 2, row, name, color, width - 5 - (int)cost.size());
        right(x + width - 2, row, cost, t.text);
        thumb(x + 2, row + 1, width - 4, slot - 1, item.name, picked);
        row += slot;
      } else if (row < inner - 1) {
        text(x + 2, row, name, color, width - 5 - (int)cost.size());
        right(x + width - 2, row++, cost, t.text);
      }
    }
    for (const auto& item : a.shop.night)
      if (wished(s.wishlist, item.name) && row < inner - 1)
        text(x + 2, row++, "♥ NIGHT " + item.name, t.special, width - 4);
    if (inner - 1 > y) text(x + 2, inner - 1, storeAge(a), dailyCurrent(a) ? t.dim : t.warn, width - 4);
  }

  // Every account's store. One account fills the page; several share it, and the grid scrolls to keep the
  // selected one in view.
  void stores(int bottom) {
    const auto list = s.visible();
    const int count = (int)list.size();
    panel(0, 2, c.w, bottom - 2, count == 1 ? "STORE" : "ALL STORES",
          count == 1 ? "Esc back" : "Up/Down account · click twice to open · Esc back");
    zone(0, 2, c.w, 1, "esc");
    if (!count) return text(3, 4, "No accounts yet. Press Esc, then A to add one.", t.dim), void();
    const Account* now = s.current();
    if (count == 1 && list[0]->ready && c.w >= 70 && bottom >= 20) return showcase(*list[0], bottom);

    const int columns = std::clamp((c.w - 2) / 30, 1, std::min(count, count == 4 ? 2 : 3));  // four: a square
    const int width = (c.w - 2) / columns, height = bottom - 4;
    const int rows = std::clamp((count + columns - 1) / columns, 1, std::max(1, height / 8));
    const int tall = height / rows;
    int index = 0;
    for (int n = 0; n < count; ++n)
      if (list[n] == now) index = n;
    const int first = std::max(0, index / columns - rows + 1);
    for (int n = first * columns; n < count && n / columns - first < rows; ++n)
      card(*list[n], 1 + n % columns * width, 3 + (n / columns - first) * tall, width, tall, list[n] == now);
  }

  void accounts(int width, int bottom) {
    panel(0, 2, width, bottom - 2, "ACCOUNTS", std::string("by ") + SORTS[s.sort]);
    int y = 3;
    zone(0, 2, width, bottom - 2, "list");
    zone(0, 2, width, 1, "o");
    if (!s.filter.empty()) text(2, y++, "/" + s.filter, t.accent, width - 3);
    const auto list = s.visible();
    const Account* now = s.current();
    size_t index = 0, before = 0;
    for (size_t n = 0; n < list.size(); ++n) {
      if (list[n] == now) index = n;
      if (list[n]->label == s.previous) before = n;
    }
    const size_t rows = std::max(1, (bottom - 1 - y) / 2);
    const size_t first = index >= rows ? index - rows + 1 : 0;
    // The highlight glides from the previous row to the new one.
    if (!list.empty()) {
      const double from = before >= first && before < first + rows ? (double)before : (double)index;
      const int at = y + (int)std::lround((from + (index - from) * fx::ease(s.age / 0.18) - first) * 2);
      for (int row = at; row < std::min(at + 2, bottom - 1); ++row) {
        c.fill(1, row, width - 2, t.track);
        c.put(1, row, U'▌', t.accent);
      }
    }
    for (size_t n = first; n < list.size() && y + 1 < bottom - 1; ++n, y += 2) {
      const Account& a = *list[n];
      const bool selected = list[n] == now;
      zone(1, y, width - 2, 2, "", a.label);
      text(3, y, (hasWish(a) ? "♥ " : "") + a.label, selected ? t.accent : hasWish(a) ? t.special : t.text, width - 14);
      if (a.login == "expired")
        right(width - 4, y, "EXPIRED", t.bad);
      else if (a.login == "missing")
        right(width - 4, y, "NO LOGIN", t.bad);
      else if (!penaltyText(a.shop, s.now).empty())
        right(width - 4, y, "PENALTY", t.bad);
      else if (a.login == "unknown")
        right(width - 4, y, "CHECK", t.warn);
      c.put(width - 3, y, a.active ? U'●' : U'○', dot(a));
      std::string line = a.shop.rank.empty() ? "Unranked" : a.shop.rank;
      if (a.shop.level >= 0) line += "  LV " + std::to_string(a.shop.level);
      text(3, y + 1, line, t.dim, width - 5);
    }
  }

  void overview(const Account& a, int x, int width) {
    std::string line = a.label;
    if (!a.accountName.empty()) line += "  " + a.accountName;
    text(x, 3, line, t.accent, width);
    std::string facts = a.shop.rank.empty() ? "Unranked" : a.shop.rank;
    if (a.shop.rr >= 0) facts += " " + std::to_string(counted(a.shop.rr)) + " RR";
    if (a.shop.level >= 0) facts += "  ·  Level " + std::to_string(counted(a.shop.level));
    if (auto it = s.lockers.find(a.label); it != s.lockers.end() && it->second.wallet)
      facts += "  ·  " + std::to_string(counted(it->second.vp)) + " VP  " + std::to_string(counted(it->second.rp)) +
               " RP  " + std::to_string(counted(it->second.kc)) + " KC";
    text(x, 4, facts, t.text, width);
    if (a.shop.rr >= 0) bar(x, 5, std::min(width, 40), a.shop.rr / 100.0 * grow(0.9), t.accent, true);
    if (const std::string penalty = penaltyText(a.shop, s.now); !penalty.empty())
      text(x, 6, "! " + penalty, t.bad, width);
  }

  struct Line {
    std::string left, right;
    RGB color;
    std::string key = {};
  };

  void list(const std::vector<Line>& lines, int x, int y, int width, int bottom) {
    const int rows = bottom - y;
    if (rows <= 0) return;
    const int first = std::clamp(s.scroll, 0, std::max(0, (int)lines.size() - rows));
    for (int n = first; n < (int)lines.size() && y < bottom; ++n, ++y) {
      const Line& line = lines[n];
      const int room = width - (int)fx::widen(line.right).size() - 2;
      if (!line.key.empty()) zone(x, y, width, 1, line.key);
      const int used = text(x, y, line.left, line.color, room);
      if (line.right.empty()) continue;
      for (int d = x + used + 1; d < x + room + 1; ++d) c.put(d, y, U'·', t.track);
      right(x + width, y, line.right, t.text);
    }
    if ((int)lines.size() > rows) right(x + width, bottom, "PgUp/PgDn", t.dim);
  }

  std::vector<Line> store(const Account& a) const {
    std::vector<Line> out{{"DAILY STORE", storeCountdown(s.now), t.dim}};
    if (a.fetchedAt) {  // a saved copy: say how old, and whether the daily reset has passed since
      const bool outdated = a.fetchedAt / 86400000 != s.now / 86400000;
      out[0] = {outdated ? "OLD STORE (before the daily reset)" : "SAVED STORE", "fetched " + ago(a.fetchedAt, s.now),
                outdated ? t.warn : t.dim};
    }
    for (const auto& item : a.shop.daily)
      out.push_back({(wished(s.wishlist, item.name) ? "♥ "
                      : item.tier.empty()           ? ""
                                                    : "♦ ") +
                         item.name,
                     price(item.price), wished(s.wishlist, item.name) ? t.special : tierColor(item.color)});
    if (!a.shop.night.empty())
      out.push_back({"", "", t.text}), out.push_back({"NIGHT MARKET OPEN  [M]", "", t.special, "m"});
    if (!a.shop.bundles.empty()) {
      if (a.shop.night.empty()) out.push_back({"", "", t.text});
      for (const auto& bundle : a.shop.bundles)
        out.push_back({"BUNDLE  " + bundle.name + "  [B]", price(bundle.price), t.warn, "b"});
    }
    bool heading = false;
    for (const auto& penalty : a.shop.penalties) {
      const std::string left = penaltyLeft(penalty, s.now);
      if (left.empty()) continue;
      if (!heading) out.push_back({"", "", t.text}), out.push_back({"PENALTIES", "", t.dim}), heading = true;
      out.push_back({penalty.kind, left, penalty.warning ? t.warn : t.bad});
    }
    if (a.fetchedAt)
      out.push_back({"", "", t.text}),
          out.push_back({"Press S to switch to this account and refresh it.", "", t.dim, "s"});
    return out;
  }

  std::vector<Line> missions(const Account& a) const {
    const riot::Progress& p = a.shop.progress;
    if (!p.known) return {{"No mission data yet. Press R to fetch it.", "", t.dim, "r"}};
    std::vector<Line> out;
    if (a.fetchedAt) out.push_back({"SAVED COPY", "fetched " + ago(a.fetchedAt, s.now), t.warn});
    out.push_back({"BATTLE PASS",
                   p.level < 0 ? "not found" : "level " + std::to_string(p.level) + " / " + std::to_string(p.levels),
                   t.accent});
    if (p.xpNeeded > 0)
      out.push_back({"XP to the next level", std::to_string(p.xp) + " / " + std::to_string(p.xpNeeded), t.text});
    out.push_back({"", "", t.text});
    std::string reset;
    if (p.refill > s.now) {
      const long long hours = (p.refill - s.now) / 3600000;
      reset = "new ones in " + std::to_string(hours / 24) + "d " + std::to_string(hours % 24) + "h";
    } else if (p.refill) {
      reset = "new ones are out, press R";
    }
    out.push_back({"MISSIONS  " + std::to_string(missionsLeft(p)) + " left", reset, t.dim});
    for (const auto& mission : p.missions)
      out.push_back({mission.title,
                     mission.complete ? "done"
                                      : std::to_string(mission.done) + " / " + std::to_string(mission.goal) + "   +" +
                                            std::to_string(mission.xp) + " XP",
                     mission.complete ? t.good : t.text});
    if (p.missions.empty()) out.push_back({"None handed out right now.", "", t.dim});
    return out;
  }
  static int missionsLeft(const riot::Progress& p) {
    return (int)std::count_if(p.missions.begin(), p.missions.end(), [](const auto& m) { return !m.complete; });
  }

  void cards(const Account& a, int x, int y, int width, int bottom) {
    std::vector<Line> rest = store(a);
    const int count = (int)a.shop.daily.size(), card = (width - 1) / 2, tall = (count + 1) / 2 * 4;
    const int extras = (int)rest.size() - count - 1;
    if (card < 22 || y + 1 + tall + extras > bottom) return list(rest, x, y, width, bottom);
    list({rest.front()}, x, y, width, bottom);
    for (int n = 0; n < count; ++n) {
      const riot::Item& item = a.shop.daily[n];
      const int left = x + n % 2 * (card + 1), top = y + 1 + n / 2 * 4;
      const RGB color = tierColor(item.color);
      const bool want = wished(s.wishlist, item.name);
      box(left, top, card, 4, want ? t.special : fx::mix(t.back, color, 0.65));
      if (want) text(left + 2, top, " ♥ WISHLIST ", t.special, card - 4);
      text(left + 2, top + 1, item.name, color, card - 4);
      text(left + 2, top + 2, price(item.price), t.text, card - 4);
      if (!item.tier.empty()) right(left + card - 2, top + 2, "♦ " + item.tier, fx::mix(t.back, color, 0.8));
      if (s.motion == 2) {  // a glint runs along each card's top edge in turn
        const int lit = (int)(s.clock * 22 + n * card / 2) % (card * 3);
        for (int k = 0; k < 4; ++k)
          if (lit - k > 0 && lit - k < card - 1 && left + lit - k < c.w && top < c.h)
            c.at(left + lit - k, top).color = fx::mix(color, fx::WHITE, 0.6 - k * 0.15);
      }
    }
    rest.erase(rest.begin(), rest.begin() + count + 1);
    list(rest, x, y + 1 + tall, width, bottom);
  }

  std::vector<Line> locker(const riot::Locker& l) const {
    std::vector<Line> out{{l.card + (l.title.empty() ? "" : "  ·  " + l.title), "", t.text},
                          {std::to_string(l.skins.size()) + " skins  " + std::to_string(l.buddies) + " buddies  " +
                               std::to_string(l.sprays) + " sprays  " + std::to_string(l.cards) + " cards  " +
                               std::to_string(l.titles) + " titles",
                           "", t.dim},
                          {"LOADOUT", "", t.dim}};
    for (const auto& gun : l.guns) {
      const bool want = wished(s.wishlist, gun.skin);
      out.push_back({gun.weapon, (want ? "♥ " : "") + (gun.skin.empty() ? std::string("Standard") : gun.skin),
                     want ? t.special : tierColor(gun.color)});
    }
    out.push_back({"SKINS", "", t.dim});
    for (const auto& skin : l.skins) {
      const bool want = wished(s.wishlist, skin.name);
      out.push_back({(skin.equipped ? "● " : "  ") + std::string(want ? "♥ " : "") + skin.name,
                     skin.levels > 1 ? "Lv " + std::to_string(skin.level) + "/" + std::to_string(skin.levels) : "",
                     want ? t.special : tierColor(skin.color)});
    }
    out.push_back({"AGENTS", "", t.dim});
    for (const auto& agent : l.agents)
      out.push_back({agent.name, agent.owned ? agent.role : "Locked", agent.owned ? t.text : t.dim});
    return out;
  }

  std::vector<Line> stats(const riot::Stats& st) const {
    char line[160];
    std::vector<Line> out{
        {"LAST " + std::to_string(st.matches.size()) + " · " + st.queue + "  [U] queue", "", t.dim, "u"},
        {"Full profile on tracker.gg  [F]", "", t.accent, "f"}};
    snprintf(line, sizeof(line), "%d W  %d L   win %s   K/D %.2f   KDA %.2f", st.wins, st.losses,
             st.winRate < 0 ? "-" : (std::to_string(st.winRate) + "%").c_str(), st.kd, st.kda);
    out.push_back({line, "", t.text});
    snprintf(line, sizeof(line), "ACS %d   ADR %d   headshots %d%%   peak %s", st.acs, st.adr, st.hs,
             st.peak.empty() ? "-" : st.peak.c_str());
    out.push_back({line, "", t.text});
    if (!st.ratings.empty()) {
      int total = 0;
      std::string recent;
      for (const auto& g : st.ratings) total += g.earned;
      for (size_t n = 0; n < st.ratings.size() && n < 8; ++n) {
        const int earned = st.ratings[st.ratings.size() - 1 - n].earned;
        recent += (earned > 0 ? "+" : "") + std::to_string(earned) + "  ";
      }
      out.push_back({"RANK RATING · last " + std::to_string(st.ratings.size()) + " ranked",
                     (total > 0 ? "+" : "") + std::to_string(total) + " RR", t.dim});
      for (const auto& row : ratingChart(st.ratings)) out.push_back({row, "", t.accent});
      out.push_back({"newest  " + recent, "", t.text});
    }
    for (const auto* group : {&st.agents, &st.maps}) {
      out.push_back({group == &st.agents ? "AGENTS" : "MAPS", "", t.dim});
      for (const auto& row : *group) {
        snprintf(line, sizeof(line), "%2d games  %3d%%  K/D %.2f  ACS %d", row.games, row.winRate, row.kd, row.acs);
        out.push_back({row.name, line, t.text});
      }
    }
    out.push_back({"MATCHES", "", t.dim});
    for (const auto& m : st.matches) {
      snprintf(line, sizeof(line), "%d/%d/%d  ACS %d  %d-%d", m.kills, m.deaths, m.assists, m.acs, m.teamRounds,
               m.enemyRounds);
      out.push_back({std::string(m.draw  ? "="
                                 : m.won ? "W"
                                         : "L") +
                         "  " + m.map + " · " + m.agent,
                     line,
                     m.draw  ? t.dim
                     : m.won ? t.good
                             : t.bad});
    }
    return out;
  }

  void details(int x, int width, int bottom) {
    const Account* a = s.current();
    if (!a) {
      text(x, 3, s.accounts.empty() ? "No accounts saved. Press A to add one." : "No account matches the filter.",
           t.dim, width);
      return;
    }
    overview(*a, x, width);
    const char* tabs[] = {" 1 STORE ", " 2 LOCKER ", " 3 STATS ", " 4 MISSIONS "};
    int starts[4], at = x;
    for (int n = 0; n < 4; ++n) {
      starts[n] = at;
      zone(at, 7, (int)std::string(tabs[n]).size(), 2, std::to_string(n + 1));
      if (n == s.tab)
        for (int k = 0; k < (int)std::string(tabs[n]).size() && at + k < c.w && 7 < bottom - 1; ++k)
          c.at(at + k, 7).bg = t.accent;
      at += text(at, 7, tabs[n], n == s.tab ? t.back : t.dim) + 1;
    }
    for (int k = 0; k < width; ++k) c.put(x + k, 8, U'─', t.track);
    const double slid = fx::ease(s.age / 0.2);
    const int under = (int)std::lround(starts[s.previousTab] + (starts[s.tab] - starts[s.previousTab]) * slid);
    for (int k = 0; k < (int)std::string(tabs[s.tab]).size(); ++k) c.put(under + k, 8, U'━', t.accent);

    const auto l = s.lockers.find(a->label);
    const auto st = s.stats.find(a->label);
    std::string note;
    bool waiting = false;
    if (!a->ready)
      note = a->error, waiting = a->error.empty();
    else if (s.tab == 0)
      cards(*a, x, 9, width, bottom - 1);
    else if (s.tab == 1 && l != s.lockers.end())
      list(locker(l->second), x, 9, width, bottom - 2);
    else if (s.tab == 2 && st != s.stats.end())
      list(stats(st->second), x, 9, width, bottom - 2);
    else if (s.tab == 3)
      list(missions(*a), x, 9, width, bottom - 2);
    else if (!s.detailError.empty())
      note = s.detailError + "  (R to retry)";
    else
      waiting = true;
    for (int y = 9; !note.empty() && y < bottom - 1; ++y) {  // wrap long messages
      text(x, y, note.substr(0, std::max(width, 1)), t.warn, width);
      note.erase(0, std::max(width, 1));
    }
    // Placeholder rows shimmer until the data arrives.
    for (int row = 0; waiting && row < 4 && 9 + row * 2 < bottom - 1; ++row) {
      const int length = width * (8 - row) / 9;
      for (int k = 0; k < length; ++k) {
        const double wave = s.motion ? 0.5 + 0.5 * std::sin(k / 5.0 - s.clock * 7 + row) : 0;
        c.put(x + k, 9 + row * 2, U'▬', fx::mix(t.track, t.accent, wave * 0.35));
      }
    }
    weather(x, 9, x + width, bottom - 1);
  }

  void market(int bottom) {
    const Account* a = s.current();
    if (!a) return;
    std::vector<Line> lines;
    if (s.page == Page::Night) {
      panel(0, 2, c.w, bottom - 2, "NIGHT MARKET  " + a->label, "Esc back");
      for (const auto& item : a->shop.night)
        lines.push_back({item.name + (item.discount >= 0 ? "  -" + std::to_string(item.discount) + "%" : ""),
                         std::to_string(item.original) + " → " + price(item.price), tierColor(item.color)});
    } else if (!a->shop.bundles.empty()) {
      const int count = (int)a->shop.bundles.size();
      const auto& b = a->shop.bundles[((s.bundle % count) + count) % count];
      panel(0, 2, c.w, bottom - 2, "BUNDLE  " + b.name,
            count > 1 ? "[ ] next of " + std::to_string(count) : "Esc back");
      for (const auto& item : b.items)
        lines.push_back(
            {(wished(s.wishlist, item.name) ? "♥ " : "") + item.name + (item.included ? "  (included)" : ""),
             price(item.price), wished(s.wishlist, item.name) ? t.special : tierColor(item.color)});
      lines.push_back({"", "", t.text});
      lines.push_back({"Total" + (b.discount >= 0 ? "  -" + std::to_string(b.discount) + "%" : std::string()),
                       price(b.price), t.accent});
    }
    zone(0, 2, c.w, 1, s.page == Page::Bundle && a->shop.bundles.size() > 1 ? "]" : "esc");
    if (lines.empty()) lines.push_back({"Nothing on sale here.", "", t.dim});
    list(lines, 2, 4, c.w - 4, bottom - 2);
    weather(2, 4, c.w - 2, bottom - 1);
  }

  // A small "›" list; the row under the cursor is filled and every row can be clicked.
  void menu(int x, int y, int width, int rows, const std::vector<std::pair<std::string, std::string>>& entries) {
    const int count = (int)entries.size();
    const int first = std::clamp(s.cursor - rows / 2, 0, std::max(0, count - rows));
    for (int n = first; n < std::min(count, first + rows); ++n, ++y) {
      const bool picked = n == s.cursor;
      if (picked) c.fill(x, y, width, t.track);
      zone(x, y, width, 1, "#" + std::to_string(n));
      const int used = (int)fx::widen(mask(s, entries[n].second)).size();
      text(x + 1, y, (picked ? "› " : "  ") + entries[n].first, picked ? t.accent : t.text, width - used - 3);
      if (used) right(x + width - 1, y, entries[n].second, picked ? t.text : t.dim);
    }
  }

  void button(int x, int y, const std::string& label, const std::string& key) {
    const int width = (int)fx::widen(label).size() + 4;
    box(x, y, width, 3, t.accent);
    c.fill(x + 1, y + 1, width - 2, t.accent);
    text(x + 2, y + 1, label, t.back);
    zone(x, y, width, 3, key);
  }

  // The theme's own intro, playing on a loop in a window.
  void intro(int x, int y, int width, int height, const fx::Theme& look) {
    if (width < 20 || height < 8) return;
    static std::unique_ptr<fx::Startup> playing;  // kept between frames: its pieces are placed at random
    static std::string of;
    static double since = 0;
    if (!playing || of != look.name || since != s.picked)
      playing = std::make_unique<fx::Startup>(look), playing->preview = true, of = look.name, since = s.picked;
    fx::Canvas screen;
    playing->draw(screen, width, height, s.motion ? std::fmod(fx::FLY + s.clock - s.picked, fx::SHORTEST) : 5.0, {});
    for (int row = 0; row < height; ++row)
      for (int n = 0; n < width; ++n) c.at(x + n, y + row) = screen.at(n, row);
  }

  void swatches(int x, int y, const fx::Theme& look) {
    for (const RGB color :
         {look.accent, look.text, look.dim, look.good, look.info, look.special, look.warn, look.bad}) {
      for (int n = 0; n < 4 && x < c.w; ++n, ++x) c.put(x, y, U'█', color);
      ++x;
    }
  }

  void themesPage(int bottom) {
    const int side = 34, width = c.w - side, count = (int)s.themes.size();
    panel(0, 2, side, bottom - 2, "THEMES", std::to_string(count));
    if (!count) return;
    std::vector<std::pair<std::string, std::string>> names;
    for (int n = 0; n < count; ++n) names.push_back({s.themes[n].label, n == s.theme ? "●" : ""});
    menu(1, 3, side - 2, bottom - 4, names);

    // The right half is drawn in the highlighted theme, whatever the rest of the program uses.
    const fx::Theme& look = s.themes[std::clamp(s.cursor, 0, count - 1)];
    fx::Canvas preview;
    preview.reset(width, c.h, look.back);
    std::vector<Zone> found;
    Painter p{preview, s, look, &found};
    p.panel(0, 2, width, bottom - 2, "PREVIEW", look.label);
    const int below = bottom - 7;
    p.intro(2, 3, width - 4, below - 3, look);
    p.swatches(3, below, look);
    p.text(3, below + 2, "Prime Vandal", look.special, width - 30);
    p.text(18, below + 2, "1775 VP", look.text, width - 30);
    p.bar(3, below + 4, std::min(24, width - 30), 0.68, look.accent, true);
    p.button(width - 24, below + 2, s.cursor == s.theme ? "IN USE" : "USE THIS THEME", "enter");
    for (int y = 2; y < bottom; ++y)
      for (int x = 0; x < width; ++x) c.at(side + x, y) = preview.at(x, y);
    for (Zone z : found)
      if (zones) z.x += side, zones->push_back(z);
  }

  std::string motionName() const { return s.motion == 2 ? "full" : s.motion == 1 ? "subtle" : "off"; }
  std::string themeName() const { return s.themes.empty() ? "" : s.themes[s.theme].label; }

  // The settings in their groups; the picked value can be stepped with the arrows beside it.
  void settingsList(int width, int bottom) {
    const std::pair<const char*, std::string> rows[] = {
        {"Theme", themeName()},
        {"Animation", motionName()},
        {"Replay intro", ""},
        {"PLAY starts", s.game == "lol" ? "League of Legends" : "Valorant"},
        {"Sort accounts by", SORTS[s.sort]},
        {"Stats queue", s.queue},
        {"Streamer mode", s.streamer ? "on" : "off"},
        {"Wishlist", std::to_string(s.wishlist.size()) + " entries"},
        {"Discord alerts", s.webhook ? "on" : "off"}};
    const char* groups[] = {"LOOK", "ACCOUNTS", "PRIVACY AND ALERTS"};
    const bool roomy = bottom >= 20;  // a blank line between groups
    int y = 3;
    for (int n = 0; n < (int)std::size(rows) && y < bottom - 1; ++n) {
      if (n % 3 == 0) {
        if (n && roomy) ++y;
        text(3, y++, groups[n / 3], t.dim);
      }
      if (y >= bottom - 1) break;
      const bool picked = n == s.cursor, steps = n != 2 && n != 7 && n != 8;
      if (picked) c.fill(1, y, width - 2, t.track);
      zone(1, y, width - 2, 1, "#" + std::to_string(n));
      text(2, y, (picked ? "› " : "  ") + std::string(rows[n].first), picked ? t.accent : t.text, 20);
      const int end = width - 4, used = (int)fx::widen(rows[n].second).size();
      right(end, y, rows[n].second, picked ? t.text : t.dim);
      if (picked && steps) {
        text(end - used - 2, y, "‹", t.accent);
        text(end + 1, y, "›", t.accent);
        zone(end - used - 3, y, 3, 1, "<");
        zone(end, y, 3, 1, ">");
      }
      ++y;
    }
  }

  void settingsPage(int bottom) {
    const int side = 46, x = side + 3, width = c.w - side - 6;
    panel(0, 2, side, bottom - 2, "SETTINGS", "saved as you go");
    settingsList(side, bottom);
    static const std::pair<const char*, const char*> about[] = {
        {"THEME", "Colours, weather and the intro."},
        {"ANIMATION", "How much the screen moves."},
        {"REPLAY INTRO", "Enter plays it on the full screen."},
        {"PLAY STARTS", "The game P and desktop shortcuts open."},
        {"SORT ACCOUNTS", "The order of your account list."},
        {"STATS QUEUE", "Which matches the Stats tab counts."},
        {"STREAMER MODE", "Covers Riot IDs on screen and in the title."},
        {"WISHLIST", "Skins to mark and be told about."},
        {"DISCORD ALERTS", "Posts wishlist hits to a channel of yours."}};
    const int row = std::clamp(s.cursor, 0, (int)std::size(about) - 1);
    panel(side, 2, c.w - side, bottom - 2, about[row].first);
    text(x, 4, about[row].second, t.text, width);
    int y = 6;
    // Clicking a choice picks it outright.
    auto choices = [&](std::initializer_list<const char*> all, const std::string& current) {
      int n = 0;
      for (const char* one : all) {
        zone(x, y, std::min(width, 28), 1, "=" + std::to_string(n++));
        text(x, y++, (one == current ? "● " : "○ ") + std::string(one), one == current ? t.accent : t.dim, width);
      }
    };
    switch (row) {
      case 0:
        if (!s.themes.empty()) intro(x, y, width, bottom - y - 7, s.themes[s.theme]);
        swatches(x, bottom - 6, t);
        button(x, bottom - 4, "BROWSE THEMES", "enter");
        break;
      case 1:
        choices({"off", "subtle", "full"}, s.motion == 2 ? "full" : s.motion == 1 ? "subtle" : "off");
        bar(x, y + 1, std::min(width, 36), s.motion ? std::fmod(s.clock / 4, 1.0) : 0.6, t.accent, true);
        weather(x, y + 3, x + width, bottom - 1);
        break;
      case 2:
        if (!s.themes.empty()) intro(x, y, width, bottom - y - 5, s.themes[s.theme]);
        button(x, bottom - 4, "PLAY IT FULL SCREEN", "enter");
        break;
      case 3: {
        choices({"Valorant", "League of Legends"}, s.game == "lol" ? "League of Legends" : "Valorant");
        const std::string name = s.game == "lol" ? "LEAGUE" : "VALORANT";
        const auto art = fx::bigText(name);
        if (!art.empty() && (int)art[0].size() <= width && y + (int)art.size() + 4 < bottom) {
          for (size_t r = 0; r < art.size(); ++r)
            for (size_t n = 0; n < art[r].size(); ++n)
              c.put(x + (int)n, y + 2 + (int)r, art[r][n], fx::hue(t, n / 60.0 - s.clock * 0.12));
          y += (int)art.size() + 2;
        }
        text(x, y + 1, "Press P on an account to switch and play.", t.dim, width);
        text(x, y + 2, "Press D to put a shortcut on the desktop.", t.dim, width);
        break;
      }
      case 4:
        choices({SORTS[0], SORTS[1], SORTS[2], SORTS[3]}, SORTS[s.sort]);
        text(x, ++y, "Your list, in this order", t.dim, width);
        ++y;
        for (const Account* a : s.visible()) {
          if (y >= bottom - 1) break;
          c.put(x, y, U'●', dot(*a));
          text(x + 2, y, a->label, t.text, 18);
          text(x + 22, y++, a->shop.rank + (a->shop.level >= 0 ? "  level " + std::to_string(a->shop.level) : ""),
               t.dim, width - 22);
        }
        break;
      case 5:
        choices({"competitive", "unrated", "swiftplay", "all"}, s.queue);
        text(x, ++y, "Shown on the Stats tab (3) and by tracker.gg (F).", t.dim, width);
        break;
      case 6:
        text(x, y, "Your Riot ID shows as", t.dim, width);
        box(x, y + 1, 26, 3, s.streamer ? t.accent : t.track);
        text(x + 2, y + 2, s.streamer ? "STREAMER MODE" : "Player#EUW", t.accent);
        text(x, y + 5, "Labels you typed yourself stay visible.", t.dim, width);
        button(x, y + 7, s.streamer ? "TURN OFF" : "TURN ON", "enter");
        break;
      case 7:
        for (const auto& entry : s.wishlist) {
          if (y >= bottom - 5) break;
          text(x, y++, "♥ " + entry, t.special, width);
        }
        if (s.wishlist.empty()) text(x, y++, "Nothing wishlisted yet.", t.dim, width);
        button(x, bottom - 4, "EDIT WISHLIST", "enter");
        break;
      case 8:
        text(x, y, s.webhook ? "● Connected" : "○ Not set up", s.webhook ? t.good : t.dim, width);
        box(x, y + 2, std::min(width, 46), 5, t.track, "#alerts");
        text(x + 2, y + 3, "altr", t.info);
        text(x + 2, y + 4, "Wishlist skin in store", t.text, width - 4);
        text(x + 2, y + 5, "Reaver Vandal (daily store)", t.special, width - 4);
        button(x, y + 8, s.webhook ? "CHANGE" : "SET UP", "enter");
        if (s.webhook) button(x + 12, y + 8, "SEND TEST", "test"), button(x + 27, y + 8, "TURN OFF", "off");
        break;
    }
  }

  // Where a wishlist entry, or the text being typed, can be found right now, with the gun turning above it.
  void wishPage(int bottom) {
    const int side = s.artBig ? 0 : 34, count = (int)s.wishlist.size();
    if (!s.artBig) wishList(side, bottom, count);
    wishPreview(side, bottom);
  }

  void wishList(int side, int bottom, int count) {
    panel(0, 2, side, bottom - 2, "WISHLIST", std::to_string(count));
    box(2, 3, side - 4, 3, t.accent, "skin or weapon");
    text(4, 4, s.input + "_", t.text, side - 8);
    std::vector<std::pair<std::string, std::string>> entries;
    if (s.input.empty()) {
      for (const auto& entry : s.wishlist) entries.push_back({"♥ " + entry, "×"});
    } else {  // the typed text itself first, then each skin it matches
      entries.push_back({"+ any \"" + s.input + "\"", ""});
      for (const auto* skin : findSkins(s, s.input))
        entries.push_back({(wished(s.wishlist, skin->name) ? "♥ " : "") + skin->name, ""});
    }
    menu(1, 7, side - 2, bottom - 8, entries);
    if (s.input.empty()) {
      const int rows = bottom - 8, first = std::clamp(s.cursor - rows / 2, 0, std::max(0, count - rows));
      for (int n = first; n < std::min(count, first + rows); ++n)
        zone(side - 4, 7 + n - first, 3, 1, "-" + std::to_string(n));
      if (!count) text(3, 7, "Nothing yet. Try \"Reaver\".", t.dim, side - 5);
    }
  }

  void wishPreview(int side, int bottom) {
    const std::string wanted = wishChoice(s);
    const auto* pick = wishPick(s);
    const int x = side + 2, width = c.w - side - 4;
    panel(side, 2, c.w - side, bottom - 2, "PREVIEW", pick ? pick->name : wanted);
    if (wanted.empty()) return text(x, 4, "Type a name to see the skin and where it is.", t.dim, width), void();

    const int tall = std::max(6, bottom - 3 - 8);
    const auto drawn = s.art.find(wishRender(s));
    if (drawn != s.art.end() && drawn->second) {
      const double angle = s.artStill || !s.motion ? 0.0 : s.clock * (s.motion == 2 ? 0.9 : 0.4);
      fx::spin(c, {x, 3, width, tall}, *drawn->second, angle, s.artPixels);
      zone(x, 3, width, tall, "big");
    } else
      text(x + 2, 3 + tall / 2,
           !s.skins               ? "Loading the skin list..."
           : !pick                ? "No skin has that name."
           : drawn != s.art.end() ? "No picture for this one."
                                  : "Loading the picture...",
           t.dim, width);

    int y = 3 + tall;
    if (pick) y = gunControls(x, y, bottom - 1, *pick);
    y += 1;

    const std::vector<std::string> one{wanted};
    std::vector<std::pair<std::string, RGB>> lines;
    std::string sale, owned;
    auto add = [&](std::string& to, const std::string& where) {
      if (to.find(where) == std::string::npos) to += (to.empty() ? "" : ", ") + where;
    };
    auto has = [&](const std::vector<riot::Item>& items) {
      return std::any_of(items.begin(), items.end(), [&](const riot::Item& i) { return wished(one, i.name); });
    };
    for (const auto& a : s.accounts) {
      if (dailyCurrent(a) && has(a.shop.daily)) add(sale, a.label + " daily");
      if (has(a.shop.night)) add(sale, a.label + " night market");
    }
    if (!s.accounts.empty())  // bundles are the same for everyone
      for (const auto& bundle : s.accounts.front().shop.bundles)
        if (has(bundle.items)) add(sale, bundle.name + " bundle");
    for (const auto& [label, locker] : s.lockers)
      for (const auto& skin : locker.skins)
        if (wished(one, skin.name)) add(owned, label);
    lines.push_back(
        {"ON SALE  " + (sale.empty() ? "not in any store fetched" : sale), sale.empty() ? t.dim : t.special});
    lines.push_back(
        {"OWNED    " + (owned.empty() ? "not seen in a locker this session" : owned), owned.empty() ? t.dim : t.good});
    for (const auto& [line, color] : lines) {
      if (y >= bottom - 1) break;
      text(x, y++, line, color, width);
    }
  }

  // The colour variants and the view's switches, as chips. Returns the row of the switches.
  int gunControls(int x, int y, int end, const riot::Showpiece& pick) {
    int at = x;
    auto chip = [&](const std::string& label, const std::string& key, bool on) {
      const int need = (int)fx::widen(label).size();
      if (at + need >= c.w - 2) at = x, ++y;
      if (y >= end) return;
      c.fill(at, y, need, on ? t.accent : t.track);
      text(at, y, label, on ? t.back : t.text);
      zone(at, y, need, 1, key);
      at += need + 1;
    };
    for (int n = 0; n < (int)pick.chromas.size(); ++n)
      chip(" " + pick.chromas[n].name + " ", "c" + std::to_string(n), n == s.chroma % (int)pick.chromas.size());
    at = x, ++y;
    chip(" ASCII ", "ascii", !s.artPixels);
    chip(" PIXELS ", "pixels", s.artPixels);
    at += 2;
    chip(s.artStill ? " SPIN " : " PAUSE ", "spin", false);
    chip(s.artBig ? " BACK " : " BIG VIEW ", "big", false);
    return y;
  }

  // Nothing but the gun, filling the window.
  void gunView() {
    const auto* pick = wishPick(s);
    const auto drawn = s.art.find(wishRender(s));
    if (pick && drawn != s.art.end() && drawn->second) {
      const double angle = s.artStill || !s.motion ? 0.0 : s.clock * (s.motion == 2 ? 0.9 : 0.4);
      const fx::Rect area{0, 1, c.w, c.h - 5};
      fx::spin(c, area, *drawn->second, angle, s.artPixels);
      zone(area.x, area.y, area.w, area.h, "big");
      text(2, 0, pick->name, t.accent, c.w - 4);
      gunControls(2, c.h - 3, c.h, *pick);
    } else {
      text(2, 1, "No picture to show yet. Press Esc.", t.dim, c.w - 4);
      zone(0, 0, c.w, c.h, "big");
    }
  }

  void modal() {
    if (s.modal == Modal::None) return;
    if (zones) zones->clear();
    std::vector<std::string> lines;
    std::string title;
    switch (s.modal) {
      case Modal::Add:
        title = "ADD ACCOUNT";
        lines = {"Label: " + s.input + "_",
                 "",
                 "Enter  sign in a new account (restarts Riot Client)",
                 "Tab    save the account signed in now",
                 "Esc    cancel",
                 "",
                 "Never press Sign out in the Riot Client: that",
                 "deletes the saved login on Riot's side."};
        break;
      case Modal::Webhook:  // the address is a secret, so only its length is shown
        title = "DISCORD ALERTS";
        lines = {"Paste a channel webhook address:", std::to_string(s.input.size()) + " characters_", "",
                 "Paste (Ctrl+V or right-click) · Enter save · Esc cancel", "Saving it empty turns alerts off."};
        break;
      case Modal::Rename:
        title = "RENAME", lines = {"Label: " + s.input + "_", "", "Enter save · Esc cancel"};
        break;
      case Modal::Filter:
        title = "FILTER", lines = {s.input + "_", "", "Enter keep · Esc clear"};
        break;
      case Modal::Confirm:
        title = "CONFIRM", lines = {s.question, "", "Enter yes · Esc no"};
        break;
      case Modal::Waiting:
        title = "WAITING FOR SIGN-IN";
        lines = {"Sign in to the Riot Client with", "\"Stay signed in\" ticked.", "It is saved automatically.", "",
                 "Esc stop waiting"};
        break;
      case Modal::Help:
        title = "KEYS";
        lines = {"Up/Down  account        1-4  store locker stats missions",
                 "PgUp/Dn  scroll         O      sort",
                 "S switch    P play      G      game for PLAY",
                 "R refresh   Ctrl+R all  U      stats queue",
                 "F tracker.gg page",
                 "D desktop shortcut that plays this account",
                 "H streamer mode (hide Riot IDs)",
                 "A add  E rename  X del  /      filter",
                 "M night market          B [ ]  bundles",
                 "L all stores            W      wishlist",
                 "V theme     Z motion    I      replay intro",
                 "T settings   N home",
                 "",
                 "Esc close"};
        break;
      case Modal::Quit:
        title = "QUIT " + brandUpper(), lines = {"Enter quit · Esc stay"};
        break;
      default:
        break;
    }
    int width = (int)title.size() + 4;
    for (const auto& line : lines) width = std::max(width, (int)fx::widen(line).size() + 4);
    width = std::min(width, c.w);
    const int full = (int)lines.size() + 4;
    const double open = fx::ease(s.modalAge / 0.18);
    const int height = full, x = (c.w - width) / 2, top = std::max(0, (c.h - height) / 2);
    for (auto& cell : c.cells) cell.color = fx::mix(cell.color, t.back, 0.6 * open);
    const fx::Canvas behind = c;
    zone(x, top, width, full, "box");
    for (int y = 0; y < height; ++y) {
      for (int n = 0; n < width; ++n) {
        const bool edgeX = n == 0 || n == width - 1, edgeY = y == 0 || y == height - 1;
        const char32_t glyph = edgeX && edgeY ? (y == 0 ? (n == 0 ? U'╭' : U'╮') : (n == 0 ? U'╰' : U'╯'))
                               : edgeY        ? U'─'
                               : edgeX        ? U'│'
                                              : U' ';
        c.put(x + n, top + y, glyph, t.accent);
      }
      c.fill(x, top + y, width, t.back);
    }
    text(x + 2, top + 1, title, t.accent, width - 4);
    for (size_t n = 0; n < lines.size(); ++n) {
      text(x + 2, top + 3 + (int)n, lines[n], t.text, width - 4);
      const std::u32string wide = fx::widen(lines[n]);
      for (size_t from = 0; from < wide.size();) {
        size_t to = wide.find(U" · ", from);
        if (to == std::u32string::npos) to = wide.size();
        const std::u32string part = wide.substr(from, to - from);
        for (const auto& [word, key] :
             {std::pair{U"Enter", "enter"}, {U"Tab", "tab"}, {U"Esc", "esc"}, {U"Paste (", "paste"}})
          if (part.starts_with(word)) zone(x + 2 + (int)from, top + 3 + (int)n, (int)part.size(), 1, key);
        from = to + 3;
      }
    }
    if (s.modalAge < 0.35) {
      fx::Canvas mixed = behind;
      fx::transition(mixed, c, s.modalAge / 0.35, t, {x, top, width, full});
      c = mixed;
    }
  }
};
}  // namespace

void draw(fx::Canvas& canvas, int width, int height, const State& state, const fx::Theme& theme,
          std::vector<Zone>* zones) {
  if (zones) zones->clear();
  canvas.reset(width, height, theme.back);
  if (width < 40 || height < 12) {
    canvas.write(0, 0, U"Make the window larger", theme.warn);
    return;
  }
  Painter p{canvas, state, theme, zones};
  if (state.page == Page::Wishlist && state.artBig && state.modal == Modal::None) return p.gunView();
  const int bottom = height - 4, rail = railWidth(width), inner = width - rail;
  p.header();

  fx::Canvas page;
  page.reset(inner, height, theme.back);
  std::vector<Zone> pageZones;
  Painter q{page, state, theme, &pageZones};
  if (state.page == Page::Main) {
    const int side = sideWidth(inner);
    q.accounts(side, bottom);
    q.panel(side, 2, inner - side, bottom - 2, "PROFILE");
    q.details(side + 2, inner - side - 4, bottom);
  } else if (state.page == Page::Home) {
    q.home(bottom);
  } else if (state.page == Page::Stores) {
    q.stores(bottom);
  } else if (state.page == Page::Themes) {
    q.themesPage(bottom);
  } else if (state.page == Page::Settings) {
    q.settingsPage(bottom);
  } else if (state.page == Page::Wishlist) {
    q.wishPage(bottom);
  } else {
    q.market(bottom);
  }
  for (int y = 2; y < bottom; ++y)
    for (int x = 0; x < inner; ++x) canvas.at(rail + x, y) = page.at(x, y);
  if (zones)
    for (Zone z : pageZones) z.x += rail, zones->push_back(z);
  if (rail) p.rail(rail, bottom);
  p.footer();
  p.modal();
}

const Zone* hit(const std::vector<Zone>& zones, int x, int y) {
  for (auto it = zones.rbegin(); it != zones.rend(); ++it)
    if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) return &*it;
  return nullptr;
}

bool isKeypress(const std::string& input) {
  // A key is one byte, one UTF-8 character or a short arrow sequence; terminal reports are longer escapes.
  return !input.empty() && (input[0] != '\x1b' || input.size() == 1 || (input.size() == 3 && input[1] == '['));
}

std::string mask(const State& s, std::string text) {
  if (!s.streamer) return text;
  static const std::string cover = "STREAMER MODE";
  auto wordChar = [](unsigned char c) { return c < 128 && std::isalnum(c); };
  auto hide = [&](const std::string& secret, bool wholeWord) {
    if (secret.empty()) return;
    const std::string needle = win::lower(secret);
    for (size_t at = win::lower(text).find(needle); at != std::string::npos;) {
      const size_t end = at + needle.size();
      const bool inside =
          wholeWord && ((at > 0 && wordChar(text[at - 1])) || (end < text.size() && wordChar(text[end])));
      if (!inside) text.replace(at, needle.size(), cover);
      at = win::lower(text).find(needle, at + (inside ? 1 : cover.size()));
    }
  };
  for (const auto& account : s.accounts) hide(account.accountName, false);
  // The name without its tag too, since a label is often just that.
  for (const auto& account : s.accounts) hide(account.accountName.substr(0, account.accountName.rfind('#')), true);
  return text;
}

std::string windowTitle(const State& s, double t, bool booting) {
  if (booting && s.motion) {
    static const std::string word = brandUpper(), noise = "0123456789ABCDEF<>[]{}/\\=+*#%$";
    const int locked = static_cast<int>(t * 3.5);  // one letter settles at a time
    std::string out;
    for (int n = 0; n < static_cast<int>(word.size()); ++n)
      out += n < locked ? word[n] : noise[(n * 7 + static_cast<int>(t * 14)) % noise.size()];
    return out;
  }
  static const char* pulse[] = {"●∙∙", "∙●∙", "∙∙●", "∙●∙"};
  std::string out = std::string(s.motion == 2 ? pulse[static_cast<int>(t * 3) % 4] : "●") + "  " + brandUpper();
  if (!s.status.empty()) return mask(s, out + "  |  " + s.status);
  if (const auto* account = s.current()) out += "  |  " + account->label;
  return mask(s, out + "  |  store " + storeCountdown(s.now));
}

State demo() {
  State s;
  auto account = [](const char* label, const char* login, const char* rank, int level, bool active) {
    Account a;
    a.label = label, a.accountName = std::string(label) + "#DEMO", a.login = login, a.active = active, a.ready = true;
    a.shop.rank = rank, a.shop.level = level, a.shop.rr = 62;
    if (std::string(label) == "SMURF") a.shop.penalties = {{"Queue delay", 0, 2}, {"Warning", 0, 0, true}};
    auto item = [](const char* name, int price, const char* color) {
      riot::Item i;
      i.name = name, i.price = price, i.original = price * 2, i.discount = 50, i.color = color, i.tier = "Premium";
      return i;
    };
    a.shop.progress = {true,
                       34,
                       50,
                       1200,
                       10000,
                       {{"Deal Damage", 9200, 18000, 10080, false}, {"Play Matches", 10, 10, 10080, true}},
                       riot::nowMs() + 3 * 86400000LL};
    a.shop.daily = {item("Prime Vandal", 1775, "#d1548d"), item("Reaver Sheriff", 1775, "#d1548d"),
                    item("Araxys Operator", 2175, "#fad663"), item("Smite Phantom", 875, "#5a9fe2")};
    a.shop.night = {item("Ion Phantom", 888, "#d1548d")};
    a.shop.bundles = {{"demo", "Champions Demo", a.shop.daily, 5350, 6600, 19, 0}};
    return a;
  };
  s.accounts = {account("TenZ", "active", "Radiant", 512, true), account("SMURF", "ok", "Gold 1", 58, false),
                account("ALT", "expired", "Silver 3", 31, false)};
  s.accounts[0].expiresAt = riot::nowMs() + 42 * 60000, s.accounts[1].expiresAt = riot::nowMs() + 8 * 60000,
  s.accounts[2].expiresAt = 1;
  s.accounts[2].fetchedAt = riot::nowMs() - 3 * 3600000, s.selected = "TenZ", s.live = true, s.now = riot::nowMs(),
  s.wishlist = {"Reaver"};
  s.themes = {fx::Theme{}, fx::Theme{}};
  s.themes[1].name = "second", s.themes[1].label = "Second";
  s.toast = "Demo data. Nothing is read or changed.";
  return s;
}
}  // namespace view
