#include "crypto.hpp"
#include "ui.hpp"
#include "view.hpp"
#include "brand.hpp"
#include "win.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace {
using view::Modal;
using view::Page;
using Clock = std::chrono::steady_clock;

std::string utf8(char32_t code) {
  std::string out;
  if (code < 0x80)
    out += (char)code;
  else if (code < 0x800)
    out += {(char)(0xC0 | code >> 6), (char)(0x80 | (code & 63))};
  else if (code < 0x10000)
    out += {(char)(0xE0 | code >> 12), (char)(0x80 | (code >> 6 & 63)), (char)(0x80 | (code & 63))};
  else
    out += {(char)(0xF0 | code >> 18), (char)(0x80 | (code >> 12 & 63)), (char)(0x80 | (code >> 6 & 63)),
            (char)(0x80 | (code & 63))};
  return out;
}

class CanvasNode : public ftxui::Node {
 public:
  explicit CanvasNode(std::function<void(fx::Canvas&, int, int)> p) : paint(std::move(p)) {}
  void ComputeRequirement() override { requirement_.flex_grow_x = requirement_.flex_grow_y = 1; }
  void Render(ftxui::Screen& screen) override {
    fx::Canvas canvas;
    paint(canvas, box_.x_max - box_.x_min + 1, box_.y_max - box_.y_min + 1);
    for (int y = 0; y < canvas.h; ++y)
      for (int x = 0; x < canvas.w; ++x) {
        const fx::Cell& cell = canvas.at(x, y);
        auto& out = screen.CellAt(box_.x_min + x, box_.y_min + y);
        out.character = utf8(cell.glyph);
        out.foreground_color = ftxui::Color::RGB(cell.color.r, cell.color.g, cell.color.b);
        out.background_color = ftxui::Color::RGB(cell.bg.r, cell.bg.g, cell.bg.b);
      }
  }

 private:
  std::function<void(fx::Canvas&, int, int)> paint;
};

class Worker {
 public:
  Worker() : thread([this] { loop(); }) {}
  ~Worker() {
    {
      std::lock_guard lock(mutex);
      stop = true;
      jobs.clear();
    }
    wake.notify_all();
    thread.join();  // a switch in progress is finished, never cut in half
  }
  void add(std::function<void()> job) {
    {
      std::lock_guard lock(mutex);
      jobs.push_back(std::move(job));
    }
    wake.notify_all();
  }

 private:
  void loop() {
    for (;;) {
      std::function<void()> job;
      {
        std::unique_lock lock(mutex);
        wake.wait(lock, [this] { return stop || !jobs.empty(); });
        if (stop) return;
        job = std::move(jobs.front());
        jobs.pop_front();
      }
      job();
    }
  }
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<std::function<void()>> jobs;
  bool stop = false;
  std::thread thread;
};

class App {
 public:
  App(const std::filesystem::path& themeFolder, bool isDemo)
      : demo(isDemo),
        themes(fx::loadThemes(themeFolder)),
        store(win::env(L"APPDATA") / "valorant-account-manager",
              win::env(L"LOCALAPPDATA") / "Riot Games" / "Riot Client"),
        core(store) {
    if (demo) state = view::demo();
    loadSettings();
    state.themes = themes;
    state.theme = themeIndex;
    store.beforeWrite = actions::refuseBesideOriginal;
    core.progress = [this](const std::string& text) { post([this, text] { state.status = text; }); };
    core.cache = win::env(L"LOCALAPPDATA") / BRAND_ID / "stores";
    core.loaded = [this](const actions::Account& account) { post([this, account] { put(account); }); };
  }

  // The Home page shows no account list, so the keys that act on a selected account stay quiet there.
  bool homeKey(const ftxui::Event& event) {
    if (event == ftxui::Event::Return || event == ftxui::Event::Escape) return show(Page::Main), true;
    if (event == ftxui::Event::ArrowUp || event == ftxui::Event::ArrowDown) return true;
    if (!event.is_character()) return false;
    char c = event.character()[0];
    if (c >= 'A' && c <= 'Z') c += 32;
    return std::string("tvqh?inwlmb").find(c) == std::string::npos;
  }

  // A sidebar button.
  void open(const std::string& where) {
    if (where == "home")
      show(Page::Home);
    else if (where == "accounts")
      show(Page::Main);
    else if (where == "stores")
      show(Page::Stores);
    else if (where == "night")
      show(Page::Night);
    else if (where == "bundles")
      state.bundle = 0, show(Page::Bundle);
    else if (where == "wishlist")
      show(Page::Wishlist);
    else if (where == "themes")
      show(Page::Themes);
    else
      show(Page::Settings);
  }

  // The themes, settings and wishlist pages take the arrows, Enter and Esc for themselves.
  bool pageKey(const ftxui::Event& event) {
    const bool enter = event == ftxui::Event::Return, escape = event == ftxui::Event::Escape;
    const bool up = event == ftxui::Event::ArrowUp, down = event == ftxui::Event::ArrowDown;
    if (state.page == Page::Wishlist) return wishKey(event);
    if (state.page != Page::Themes && state.page != Page::Settings) return false;
    const int count = state.page == Page::Themes ? (int)themes.size() : 9;
    if (escape)
      show(Page::Main);
    else if (up || down)
      state.cursor = (state.cursor + (up ? count - 1 : 1)) % count, restartPreview();
    else if (state.page == Page::Themes && enter)
      applyTheme(state.cursor);
    else if (state.page == Page::Settings && event == ftxui::Event::ArrowLeft)
      adjust(-1);
    else if (state.page == Page::Settings && event == ftxui::Event::ArrowRight)
      adjust(1);
    else if (state.page == Page::Settings && enter)
      activate();
    else
      return homeKey(event);  // the account keys stay quiet here too
    return true;
  }

  // Letters go into the box, so only the sidebar and Esc leave this page.
  bool wishKey(const ftxui::Event& event) {
    const int count = (int)state.wishlist.size();
    if (event == ftxui::Event::Escape) {
      if (state.artBig)
        state.artBig = false;
      else
        show(Page::Main);
    } else if (event == ftxui::Event::Tab)
      state.artPixels = !state.artPixels;
    else if (state.artBig && event == ftxui::Event::Character(" "))
      state.artStill = !state.artStill;
    else if (event == ftxui::Event::ArrowUp || event == ftxui::Event::ArrowDown) {
      const int rows = state.input.empty() ? count : 1 + (int)view::findSkins(state, state.input).size();
      state.cursor = std::clamp(state.cursor + (event == ftxui::Event::ArrowUp ? -1 : 1), 0, std::max(0, rows - 1));
      state.chroma = 0;
    } else if (event == ftxui::Event::ArrowLeft || event == ftxui::Event::ArrowRight) {
      if (const auto* pick = view::wishPick(state)) {
        const int colours = (int)pick->chromas.size();
        state.chroma = (state.chroma + (event == ftxui::Event::ArrowLeft ? colours - 1 : 1)) % colours;
      }
    } else if (event == ftxui::Event::Delete) {
      if (state.input.empty()) removeWish(state.cursor);
    } else if (event == ftxui::Event::Return) {
      if (state.input.empty()) {
        state.artBig = !state.artBig;
        return true;
      }
      const std::string choice = view::wishChoice(state);
      toast((view::toggleWish(state.wishlist, choice) ? "Wishlisted " : "Removed ") + choice);
      state.input.clear();
      state.cursor = 0, state.chroma = 0;
      saveSettings();
      checkWishes();
    } else if (event == ftxui::Event::Backspace || event.is_character())
      type(event, 64), state.cursor = 0, state.chroma = 0, state.artBig = false;
    else
      return false;
    return true;
  }

  void removeWish(int n) {
    if (n < 0 || n >= (int)state.wishlist.size()) return;
    toast("Removed " + state.wishlist[n]);
    state.wishlist.erase(state.wishlist.begin() + n);
    state.cursor = std::max(0, std::min(n, (int)state.wishlist.size() - 1));
    saveSettings();
  }

  // altr owns the mouse, so the console's own right-click paste never happens: it reads the clipboard itself.
  void paste() {
    const bool box = state.modal == Modal::Add || state.modal == Modal::Rename || state.modal == Modal::Filter ||
                     state.modal == Modal::Webhook || (state.modal == Modal::None && state.page == Page::Wishlist);
    if (booting || !box) return;
    std::wstring text = win::wide(win::clipboard());
    std::erase_if(text, [](wchar_t c) { return c < 32; });
    if (text.empty()) return toast("There is no text on the clipboard.", true);
    const size_t most = state.modal == Modal::Webhook ? 300 : 64, used = fx::widen(state.input).size();
    text.resize(std::min(text.size(), most - std::min(most, used)));
    state.input += win::narrow(text);
    if (state.modal == Modal::Filter) state.filter = state.input;
  }

  void type(const ftxui::Event& event, size_t most) {
    if (event == ftxui::Event::Backspace) {
      while (!state.input.empty() && (state.input.back() & 0xC0) == 0x80) state.input.pop_back();
      if (!state.input.empty()) state.input.pop_back();
    } else if (event.is_character() && fx::widen(state.input).size() < most &&
               (unsigned char)event.character()[0] >= 32) {
      state.input += event.character();
    }
  }
  void run() {
    const auto previousSize = win::resizeConsole(125, 30);  // the size the layout is designed around
    startup = std::make_unique<fx::Startup>(theme());
    state.page = Page::Home;
    began = Clock::now();
    interval = 1000 / fx::FPS;
    if (!demo)
      reload();
    else
      loadedOnce = true;

    auto component = ftxui::Renderer(
        [this] { return std::make_shared<CanvasNode>([this](fx::Canvas& c, int w, int h) { paint(c, w, h); }); });
    component = ftxui::CatchEvent(component, [this](ftxui::Event event) {
      if (event == ftxui::Event::Custom) {
        ticking = false;
        tick();
        return true;
      }
      if (event.is_mouse()) {
        mouse(event.mouse());
        return true;
      }
      key(event);
      return true;
    });

    std::atomic<bool> running = true;
    std::thread clock([&] {
      while (running) {
        std::this_thread::sleep_for(std::chrono::milliseconds(interval.load()));
        if (!ticking.exchange(true)) screen.PostEvent(ftxui::Event::Custom);
      }
    });
    screen.TrackMouse(true);
    const auto mode = win::inputMode();
    const std::wstring before = win::title();  // put back on exit, so the shell is left as it was
    screen.Loop(component);
    if (previousSize.first) win::resizeConsole(previousSize.first, previousSize.second);
    win::setInputMode(mode);
    win::setTitle(win::narrow(before));
    running = false;
    clock.join();
    win::tinyView(0);
    win::clearNotification();
    saveSettings();
  }

 private:
  bool demo;
  std::vector<fx::Theme> themes;
  int themeIndex = 0;
  view::State state;
  store::Store store;
  actions::Actions core;
  ftxui::ScreenInteractive screen = ftxui::ScreenInteractive::Fullscreen();
  std::unique_ptr<fx::Startup> startup;
  std::atomic<int> interval = 1000 / fx::FPS;
  Clock::time_point began, changed = Clock::now(), toastUntil{}, watched = Clock::now(), selectedAt = Clock::now();
  double ending = -1;
  Clock::time_point epoch = Clock::now(), modalAt{}, toastAt{};
  std::string shownKey, shownLabel;
  int shownTab = 0;
  Modal shownModal = Modal::None;
  bool booting = true, loadedOnce = false, watchQueued = false;
  int jobs = 0;
  long long lastDay = riot::nowMs() / 86400000;
  std::string pendingQuestion;
  std::function<void()> confirmed;
  Worker artist;  // skin pictures
  Worker worker;  // last member: it is joined before anything it uses is destroyed

  const fx::Theme& theme() const { return themes[themeIndex]; }
  static double seconds(Clock::time_point from) { return std::chrono::duration<double>(Clock::now() - from).count(); }

  std::filesystem::path settingsFile() const { return win::env(L"LOCALAPPDATA") / BRAND_ID / "settings.json"; }
  void loadSettings() {
    auto text = win::tryRead(settingsFile());
    auto v = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
    if (!v.is_object()) return;
    const std::string name = store::str(v, "theme");
    for (size_t n = 0; n < themes.size(); ++n)
      if (themes[n].name == name) themeIndex = (int)n;
    if (store::str(v, "game") == "lol") state.game = "lol";
    if (v.contains("motion") && v["motion"].is_number_integer())
      state.motion = std::clamp(v["motion"].get<int>(), 0, 2);
    if (v.contains("sort") && v["sort"].is_number_integer()) state.sort = std::clamp(v["sort"].get<int>(), 0, 3);
    try {
      if (const std::string saved = store::str(v, "webhook"); !saved.empty())
        webhook = crypto::forUser(crypto::b64decode(saved), false);
    } catch (const std::exception&) {
    }
    if (!view::isWebhook(webhook)) webhook.clear();
    state.webhook = !webhook.empty();
    if (v.contains("streamer") && v["streamer"].is_boolean()) state.streamer = v["streamer"].get<bool>();
    if (v.contains("wishlist") && v["wishlist"].is_array())
      for (const auto& entry : v["wishlist"])
        if (entry.is_string() && !entry.get<std::string>().empty()) state.wishlist.push_back(entry.get<std::string>());
  }
  void saveSettings() {
    if (demo) return;
    try {
      const std::string locked = webhook.empty() ? "" : crypto::b64encode(crypto::forUser(webhook, true));
      win::writeAtomic(settingsFile(), nlohmann::json{{"webhook", locked},
                                                      {"theme", theme().name},
                                                      {"game", state.game},
                                                      {"motion", state.motion},
                                                      {"sort", state.sort},
                                                      {"wishlist", state.wishlist},
                                                      {"streamer", state.streamer}}
                                           .dump());
    } catch (const std::exception&) {
    }
  }

  void post(std::function<void()> change) {
    screen.Post(change);
    screen.PostEvent(ftxui::Event::Custom);
  }
  void toast(const std::string& text, bool warn = false) {
    state.toast = text, state.warn = warn;
    toastAt = Clock::now();
    toastUntil = Clock::now() + std::chrono::seconds(warn ? 9 : 4);
  }

  // Runs `work` on the worker thread. A failure becomes a warning line.
  void job(std::function<void()> work, const std::string& status) {
    if (demo) return toast("Demo mode: nothing is changed.");
    ++jobs;
    if (!status.empty()) state.status = status;
    worker.add([this, work] {
      std::string problem;
      try {
        work();
      } catch (const std::exception& error) {
        problem = error.what();
      }
      post([this, problem] {
        if (--jobs == 0) state.status.clear();
        if (!problem.empty()) toast(problem, true);
      });
    });
  }

  void put(const actions::Account& account) {
    for (auto& existing : state.accounts)
      if (existing.label == account.label) {
        existing = account;
        return;
      }
    state.accounts.push_back(account);
  }

  void readAll() {  // worker thread
    const auto dashboard = core.dashboard();
    post([this, dashboard] {
      state.accounts = dashboard.accounts;
      state.live = dashboard.live;
      if (const auto* a = state.current()) state.selected = a->label;
      checkWishes();
    });
  }

  void reload(std::function<void()> first = {}, const std::string& done = {}) {
    job(
        [this, first, done] {
          // Whatever happens to the change, the screen is re-read to match the files.
          std::string problem;
          if (first) try {
              first();
            } catch (const std::exception& error) {
              problem = error.what();
            }
          try {
            readAll();
          } catch (const std::exception& error) {
            problem = error.what();
          }
          post([this] {
            loadedOnce = true;
            state.lockers.clear(), state.stats.clear();
          });
          if (!problem.empty()) throw std::runtime_error(problem);
          if (!done.empty()) post([this, done] { toast(done); });
        },
        "Fetching accounts");
  }

  void switchOrPlay(const std::string& label, bool play) {
    auto message = std::make_shared<std::string>();
    const std::string game = state.game;
    job(
        [this, label, play, game, message] {
          std::string problem;
          try {
            *message = play ? core.play(label, game) : core.switchTo(label);
          } catch (const std::exception& error) {
            problem = error.what();
          }
          const bool waiting = core.waiting();
          try {
            readAll();
          } catch (const std::exception&) {
          }
          post([this, message, waiting] {
            if (!message->empty()) toast(*message);
            if (waiting) state.modal = Modal::Waiting;
          });
          if (!problem.empty()) throw std::runtime_error(problem);
        },
        (play ? "Starting the game for " : "Switching to ") + label);
  }

  std::string webhook;            // Discord, optional
  std::set<std::string> alerted;  // offers already announced
  bool alertsLoaded = false;

  std::filesystem::path alertsFile() const { return win::env(L"LOCALAPPDATA") / BRAND_ID / "alerts.json"; }
  void checkWishes() {
    if (demo || state.wishlist.empty()) return;
    if (!alertsLoaded) {
      alertsLoaded = true;
      const auto text = win::tryRead(alertsFile());
      const auto saved = text ? nlohmann::json::parse(*text, nullptr, false) : nlohmann::json();
      const long long oldest = riot::nowMs() / 86400000 - 45;
      if (saved.is_array())
        for (const auto& key : saved)
          if (key.is_string() && std::atoll(key.get<std::string>().c_str()) >= oldest) alerted.insert(key);
    }
    std::vector<std::string> hits;
    for (const auto& account : state.accounts)
      for (auto& line : view::wishHits(account, state.wishlist, riot::nowMs(), alerted)) hits.push_back(line);
    if (hits.empty()) return;
    try {
      win::writeAtomic(alertsFile(), nlohmann::json(alerted).dump());
    } catch (const std::exception&) {
    }
    std::string body;
    for (const auto& line : hits) body += (body.empty() ? "" : "\n") + line;
    win::notify("Wishlist skin in store", view::mask(state, body));
    toast("Wishlist: " + hits.front() + (hits.size() > 1 ? " and " + std::to_string(hits.size() - 1) + " more" : ""));
    sendDiscord("Wishlist skin in store\n" + body);
  }
  // Riot IDs never leave the PC, whether or not streamer mode is on.
  void sendDiscord(const std::string& message) {
    if (webhook.empty() || demo) return;
    view::State hidden;
    hidden.streamer = true, hidden.accounts = state.accounts;
    const std::string body = nlohmann::json{{"content", view::mask(hidden, message).substr(0, 1900)},
                                            {"allowed_mentions", {{"parse", nlohmann::json::array()}}}}
                                 .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    worker.add([this, url = webhook, body] {
      std::string problem;
      try {
        const auto reply = win::http("POST", url, {"Content-Type: application/json"}, body);
        if (reply.status >= 300) problem = "Discord refused the alert (" + std::to_string(reply.status) + ").";
      } catch (const std::exception&) {
        problem = "Could not reach Discord.";
      }
      if (!problem.empty()) post([this, problem] { toast(problem, true); });
    });
  }

  std::string detailAsked;
  void wantDetails() {
    const auto* a = state.current();
    if ((state.tab != 1 && state.tab != 2) || demo || !a || !a->ready || jobs || seconds(selectedAt) < 0.45) return;
    const std::string label = a->label, queue = state.queue;
    const bool stats = state.tab == 2;
    const bool have = stats ? state.stats.count(label) > 0 : state.lockers.count(label) > 0;
    const std::string what = label + (stats ? "|stats|" + queue : "|locker");
    if (have || detailAsked == what) return;
    detailAsked = what;
    state.detailError.clear();
    job(
        [this, label, queue, stats] {
          try {
            const auto session = core.sessionFor(label);
            if (stats) {
              const auto result = riot::fetchStats(session, queue);
              post([this, label, result] { state.stats[label] = result; });
            } else {
              const auto result = riot::fetchLocker(session);
              post([this, label, result] { state.lockers[label] = result; });
            }
          } catch (const std::exception& error) {
            const std::string text = error.what();
            post([this, text] { state.detailError = text; });
          }
        },
        "");
  }

  // Gets the skin list when a page with pictures first opens, then the pictures one at a time.
  void fetchArt() {
    if (state.page != Page::Wishlist && state.page != Page::Stores) return;
    if (!state.skins) {
      if (skinsAsked) return;
      skinsAsked = true;  // show() asks again after a failure
      artist.add([this] {
        try {
          auto list = std::make_shared<const std::vector<riot::Showpiece>>(riot::showroom());
          post([this, list] { state.skins = list; });
        } catch (const std::exception&) {
          post([this] { toast("Could not get the skin pictures.", true); });
        }
      });
      return;
    }
    for (const auto& url : view::wantedArt(state)) {
      if (state.art.count(url)) continue;
      if (url == artAsked) return;  // still on its way
      artAsked = url;
      artist.add([this, url] {
        std::shared_ptr<const fx::Picture> drawn;
        try {
          const auto pixels = win::decodeImage(riot::pictureBytes(url));
          if (pixels.w) drawn = std::make_shared<const fx::Picture>(fx::picture(pixels.w, pixels.h, pixels.rgba));
        } catch (const std::exception&) {
        }
        post([this, url, drawn] { state.art[url] = drawn; });
      });
      return;
    }
  }
  bool skinsAsked = false;
  std::atomic<bool> ticking = false;  // one tick at a time: a slow frame must not queue them up
  std::string artAsked;

  // Notices what changed since the last frame and restarts the matching animation.
  void animate() {
    const auto* a = state.current();
    const std::string label = a ? a->label : "";
    const std::string key = label + "|" + std::to_string(state.tab) + std::to_string((int)state.page) +
                            std::to_string(state.bundle) + std::to_string(themeIndex) + std::to_string(a && a->ready) +
                            std::to_string(state.lockers.count(label)) + std::to_string(state.stats.count(label));
    if (key != shownKey) {
      state.previous = shownLabel, state.previousTab = shownTab;
      shownKey = key, shownLabel = label, shownTab = state.tab, changed = Clock::now();
    }
    if (state.modal != shownModal) shownModal = state.modal, modalAt = Clock::now();
    const bool still = state.motion == 0;
    state.age = still ? 10 : seconds(changed);
    state.modalAge = still ? 10 : seconds(modalAt);
    state.toastAge = still ? 10 : seconds(toastAt);
    state.clock = still ? 0 : seconds(epoch);
    fetchArt();
    const bool playing = (state.page == Page::Themes || state.page == Page::Wishlist || state.page == Page::Stores) &&
                         !still;  // the intro preview runs at full rate
    const bool moving = std::min({state.age, state.modalAge, state.toastAge}) < 1.2 || sweeping() || playing;
    interval = moving ? 1000 / 30 : state.motion == 2 ? 1000 / 12 : state.motion == 1 ? 500 : 1000;
  }

  std::vector<view::Zone> zones;  // what the last frame drew that can be clicked

  // What the last frame showed; a difference starts a sweep over the part of the screen it affects.
  fx::Canvas shown, from;
  std::string shownWho;
  int shownTheme = 0;
  Page shownPage = Page::Main;
  bool shownPopUp = false;
  fx::Rect area, popUp;
  Clock::time_point sweptAt{};
  double sweepTime = 0;

  bool sweeping() const { return seconds(sweptAt) < sweepTime; }

  void sweep(fx::Canvas& canvas) {
    for (const auto& z : zones)
      if (z.key == "box") popUp = {z.x, z.y, z.w, z.h};
    const auto* a = state.current();
    const std::string label = a ? a->label : "";
    const std::string who = label + "|" + std::to_string(state.tab) + std::to_string(state.bundle) +
                            std::to_string(a && a->ready) + std::to_string(state.lockers.count(label)) +
                            std::to_string(state.stats.count(label));
    const bool isPopUp = state.modal != Modal::None;
    const int bottom = canvas.h - 4, rail = view::railWidth(canvas.w), side = view::sideWidth(canvas.w - rail);
    fx::Rect part;
    double time = 0;
    if (themeIndex != shownTheme)
      part = {}, time = 0.7;
    else if (state.page != shownPage)
      part = {rail, 2, canvas.w - rail, bottom - 2}, time = 0.5;
    else if (who != shownWho)
      part = {rail + (state.page == Page::Main ? side : 0), 2, canvas.w - rail, bottom - 2}, time = 0.4;
    else if (shownPopUp && !isPopUp)
      part = popUp, time = 0.3;
    shownTheme = themeIndex, shownPage = state.page, shownWho = who, shownPopUp = isPopUp;
    if (time > 0 && state.motion && shown.w == canvas.w && shown.h == canvas.h)
      from = shown, area = part, sweptAt = Clock::now(), sweepTime = time, interval = 1000 / 30;
    if (sweeping()) {
      fx::Canvas mixed = from;
      fx::transition(mixed, canvas, seconds(sweptAt) / sweepTime, theme(), area);
      canvas = mixed;
    }
    shown = canvas;
  }
  bool selectionOff = false;
  std::string shownTitle;
  void title(double t, bool intro) {
    std::string next = win::centredTitle(view::windowTitle(state, t, intro));
    if (next != shownTitle) win::setTitle(shownTitle = std::move(next));
  }

  void paint(fx::Canvas& canvas, int width, int height) {
    state.now = riot::nowMs();
    if (!booting) {
      animate();
      title(seconds(epoch), false);
      view::draw(canvas, width, height, state, theme(), &zones);
      sweep(canvas);
      return;
    }
    const double t = seconds(began);
    title(t, true);
    std::vector<fx::Step> steps = {{U"√ ", U"Settings and themes loaded", theme().good}};
    if (demo)
      steps.push_back({U"√ ", U"Demo data ready", theme().good});
    else if (loadedOnce)
      steps.push_back(
          {U"√ ", fx::widen(std::to_string(state.accounts.size()) + " saved account(s) read"), theme().good});
    else
      steps.push_back({fx::widen(std::string(1, "|/-\\"[(int)(t * 12) % 4]) + " "),
                       fx::widen(state.status.empty() ? "Contacting Riot" : state.status), theme().warn});
    startup->draw(canvas, width, height, t, steps);
    if (ending >= 0) {
      state.age = state.modalAge = state.toastAge = 10;  // the main screen arrives settled
      state.clock = state.motion ? seconds(epoch) : 0;
      fx::Canvas next;
      view::draw(next, width, height, state, theme());
      fx::transition(canvas, next, (t - ending) / fx::TRANSITION, theme());
    }
  }

  void finishBoot() {
    booting = false;
    shown = {}, sweepTime = 0;  // the intro has its own way out
    animate();                  // notes what is on screen, so that it is not animated in a second time
    changed = Clock::now() - std::chrono::seconds(10);
  }
  // A key or click starts the transition early; a second one cuts straight to the main screen.
  void skipIntro() {
    if (state.motion == 0 || ending >= 0) return finishBoot();
    ending = seconds(began);
  }

  void tick() {
    // Here because the terminal library sets its own input mode as its loop starts.
    if (!selectionOff) win::disableSelection(), selectionOff = true;
    // The gun's big view wants far more characters; every way out of it puts the font back.
    const bool big = !booting && state.modal == Modal::None && state.page == Page::Wishlist && state.artBig;
    win::tinyView(!big ? 0 : state.artPixels ? 5 : 7);
    win::hideScrollbars();
    if (booting) {
      const double t = seconds(began);
      if (state.motion == 0) return finishBoot();
      if (ending < 0 && (t >= fx::LONGEST || (loadedOnce && t >= fx::SHORTEST))) ending = t;
      if (ending >= 0 && t - ending >= fx::TRANSITION) finishBoot();
      return;
    }
    state.frame = (int)(seconds(epoch) * 6);  // blink and glint keep their pace at any frame rate
    if (!state.toast.empty() && Clock::now() > toastUntil && !demo) state.toast.clear();

    const long long day = riot::nowMs() / 86400000;
    if (day != lastDay && !jobs && !demo) {
      lastDay = day;
      reload({}, "Daily store reset: synced");
    }

    const bool waiting = state.modal == Modal::Waiting;
    if (!demo && !watchQueued && !jobs && seconds(watched) >= (waiting ? 2 : 8)) {
      watchQueued = true;
      worker.add([this] {
        actions::Actions::Tick result;
        try {
          result = core.tick();
        } catch (const std::exception& error) {
          result.notice = error.what();
        }
        const bool still = core.waiting();
        if (result.changed) try {
            readAll();
          } catch (const std::exception&) {
          }
        post([this, result, still] {
          watchQueued = false, watched = Clock::now();
          if (!result.notice.empty()) toast(result.notice, true);
          if (!still && state.modal == Modal::Waiting) state.modal = Modal::None;
        });
      });
    }
    wantDetails();
  }

  void ask(const std::string& question, std::function<void()> yes) {
    state.question = question, state.modal = Modal::Confirm, confirmed = std::move(yes);
  }

  void move(int step) {
    const auto list = state.visible();
    if (list.empty()) return;
    int at = 0;
    const auto* now = state.current();
    for (size_t n = 0; n < list.size(); ++n)
      if (list[n] == now) at = (int)n;
    state.selected = list[(at + step + (int)list.size()) % list.size()]->label;
    state.scroll = 0, state.detailError.clear(), detailAsked.clear();
    selectedAt = Clock::now();
  }

  void show(Page page) {
    state.page = page, state.scroll = 0, state.input.clear(), state.chroma = 0;
    if (!state.skins) skinsAsked = false;
    state.artBig = false;
    state.cursor = page == Page::Themes ? themeIndex : 0;
    restartPreview();
  }

  // Clicks and the wheel go through the same paths as the keys.
  void mouse(const ftxui::Mouse& m) {
    const bool click = m.button == ftxui::Mouse::Left && m.motion == ftxui::Mouse::Pressed;
    if (booting) {
      if (click) skipIntro();
      return;
    }
    if (m.button == ftxui::Mouse::Right && m.motion == ftxui::Mouse::Pressed) return paste();
    const view::Zone* found = view::hit(zones, m.x, m.y);
    if (found && found->key == "box") found = nullptr;
    if (m.button == ftxui::Mouse::WheelUp || m.button == ftxui::Mouse::WheelDown) {
      const int step = m.button == ftxui::Mouse::WheelUp ? -1 : 1;
      if (state.modal != Modal::None) return;
      if (state.page == Page::Themes || state.page == Page::Settings || state.page == Page::Wishlist)
        return key(step < 0 ? ftxui::Event::ArrowUp : ftxui::Event::ArrowDown);
      if (state.page == Page::Stores || (found && (found->key == "list" || !found->account.empty())))
        move(step);
      else
        state.scroll = std::max(0, state.scroll + 3 * step);
      return;
    }
    if (!click || !found || found->key == "list") return;
    if (!found->account.empty()) {
      // On the all-stores page a second click opens the account.
      if (state.page == Page::Stores && state.current() && state.current()->label == found->account)
        return show(Page::Main);
      state.selected = found->account;
      return move(0);
    }
    const std::string name = found->key;  // the zones are redrawn while the key is handled
    if (name.starts_with("nav:")) {
      if (state.modal == Modal::None) open(name.substr(4));
      return;
    }
    if (name.starts_with("#")) return choose(std::stoi(name.substr(1)));
    if (name.size() > 1 && name[0] == '-') return removeWish(std::stoi(name.substr(1)));
    if (name == "paste") return paste();
    if (name == "ascii" || name == "pixels") {
      state.artPixels = name == "pixels";
      return;
    }
    if (name == "spin" || name == "big") {
      (name == "spin" ? state.artStill : state.artBig) ^= true;
      return;
    }
    if (state.page == Page::Wishlist && name.size() > 1 && name[0] == 'c') {
      state.chroma = std::stoi(name.substr(1));
      return;
    }
    if (state.page == Page::Settings &&
        (name == "<" || name == ">" || name == "test" || name == "off" || name[0] == '='))
      return settingsButton(name);
    key(name == "enter" ? ftxui::Event::Return
        : name == "del" ? ftxui::Event::Delete
        : name == "esc" ? ftxui::Event::Escape
        : name == "tab" ? ftxui::Event::Tab
                        : ftxui::Event::Character(name));
  }

  void useTheme(int index) { themeIndex = state.theme = (index + (int)themes.size()) % (int)themes.size(); }
  void applyTheme(int index) {
    useTheme(index);
    state.cursor = themeIndex;
    startup = std::make_unique<fx::Startup>(theme());
    saveSettings();
    toast("Theme: " + theme().label);
  }
  void replayIntro() {
    booting = true, ending = -1, began = Clock::now(), interval = 1000 / fx::FPS;
    loadedOnce = true, state.modal = Modal::None;
  }
  // Changes the highlighted settings row by one step.
  // Left, Right and the arrows beside a value step through its choices.
  void adjust(int step) {
    switch (state.cursor) {
      case 0:
        useTheme(themeIndex + step);
        startup = std::make_unique<fx::Startup>(theme());
        restartPreview();
        saveSettings();
        return;
      case 1:
        return setChoice((state.motion + 3 + step) % 3);
      case 3:
        return setChoice(state.game == "lol" ? 0 : 1);
      case 4:
        return setChoice((state.sort + 4 + step) % 4);
      case 5: {
        std::string next = state.queue;
        for (int n = step < 0 ? 3 : 1; n > 0; --n) next = view::nextQueue(next);
        return setQueue(next);
      }
      case 6:
        return toggleStreamer();
    }
  }

  void setChoice(int n) {
    if (state.cursor == 1)
      state.motion = std::clamp(n, 0, 2);
    else if (state.cursor == 3)
      state.game = n == 1 ? "lol" : "valorant";
    else if (state.cursor == 4)
      state.sort = std::clamp(n, 0, 3);
    else if (state.cursor == 5) {
      static const char* queues[] = {"competitive", "unrated", "swiftplay", "all"};
      return setQueue(queues[std::clamp(n, 0, 3)]);
    }
    saveSettings();
  }

  // Enter, or a second click on a row.
  void activate() {
    switch (state.cursor) {
      case 0:
        return show(Page::Themes);
      case 2:
        return replayIntro();
      case 7:
        return show(Page::Wishlist);
      case 8:
        state.input.clear(), state.modal = Modal::Webhook;
        return;
      default:
        adjust(1);
    }
  }

  void settingsButton(const std::string& name) {
    if (name == "<") return adjust(-1);
    if (name == ">") return adjust(1);
    if (name[0] == '=') return setChoice(std::stoi(name.substr(1)));
    if (name == "test") {
      toast(demo ? "Demo mode: nothing is sent." : "Test message sent to Discord");
      return sendDiscord("altr alerts are on.");
    }
    webhook.clear(), state.webhook = false;
    saveSettings();
    toast("Discord alerts off");
  }
  void toggleStreamer() {
    state.streamer = !state.streamer;
    saveSettings();
    toast(state.streamer ? "Streamer mode on: Riot IDs are hidden" : "Streamer mode off");
  }
  void cycleQueue() { setQueue(view::nextQueue(state.queue)); }
  void setQueue(const std::string& queue) {
    state.queue = queue;
    state.stats.clear(), detailAsked.clear();
    saveSettings();
  }
  void restartPreview() { state.picked = seconds(epoch); }

  // A click on a list row.
  void choose(int row) {
    const bool again = row == state.cursor;
    state.cursor = row, state.chroma = 0;
    restartPreview();
    if (state.page == Page::Themes && again)
      applyTheme(row);  // a second click keeps it
    else if (state.page == Page::Settings && again)
      activate();
  }

  void modalKey(const ftxui::Event& event) {
    const bool enter = event == ftxui::Event::Return, escape = event == ftxui::Event::Escape;
    const bool typing = state.modal == Modal::Add || state.modal == Modal::Rename || state.modal == Modal::Filter ||
                        state.modal == Modal::Webhook;
    if (typing) {
      type(event, state.modal == Modal::Webhook ? 300u : 64u);
      if (state.modal == Modal::Filter) state.filter = escape ? "" : state.input;
    }
    const std::string label = state.input;
    switch (state.modal) {
      case Modal::Add:
        if (enter && !label.empty()) {
          state.modal = Modal::None;
          auto started = [this, label] {
            core.beginManualAdd(label);
            post([this] { state.modal = Modal::Waiting; });
          };
          job(started, "Restarting Riot Client");
        } else if (event == ftxui::Event::Tab && !label.empty()) {
          state.modal = Modal::None;
          reload([this, label] { core.capture(label); }, "Saved " + label);
        } else if (escape)
          state.modal = Modal::None;
        break;
      case Modal::Rename:
        if (enter && !label.empty()) {
          const std::string old = state.selected;
          state.modal = Modal::None, state.selected = label;
          reload([this, old, label] { store.rename(old, label); }, "Renamed to " + label);
        } else if (escape)
          state.modal = Modal::None;
        break;
      case Modal::Filter:
        if (enter || escape) state.modal = Modal::None;
        break;
      case Modal::Confirm:
        if (enter) {
          state.modal = Modal::None;
          confirmed();
        } else if (escape)
          state.modal = Modal::None;
        break;
      case Modal::Waiting:
        if (escape) {
          state.modal = Modal::None;
          worker.add([this] { core.cancelWait(); });
        }
        break;
      case Modal::Webhook:
        if (enter && !label.empty() && !view::isWebhook(label)) {
          toast("That is not a Discord webhook address.", true);
          state.input.clear();
        } else if (enter) {
          webhook = label, state.webhook = !webhook.empty(), state.input.clear(), state.modal = Modal::None;
          saveSettings();
          toast(webhook.empty() ? "Discord alerts off" : "Discord alerts on: a test message was sent");
          sendDiscord("altr alerts are on.");
        } else if (escape) {
          state.input.clear(), state.modal = Modal::None;
        }
        break;
      case Modal::Quit:
        if (enter)
          screen.Exit();
        else if (escape)
          state.modal = Modal::None;
        break;
      default:
        if (escape || enter) state.modal = Modal::None;
    }
  }

  void key(const ftxui::Event& event) {
    if (booting) {
      if (view::isKeypress(event.input())) skipIntro();
      return;
    }
    if (event.input() == "\x16") return paste();  // Ctrl+V, where the console passes it on
    if (state.modal != Modal::None) return modalKey(event);
    if (state.page == Page::Home && homeKey(event)) return;
    if (pageKey(event)) return;
    const auto* account = state.current();
    const std::string label = account ? account->label : "";
    if (account) state.selected = label;

    if (event == ftxui::Event::ArrowUp) return move(-1);
    if (event == ftxui::Event::ArrowDown) return move(1);
    if (event == ftxui::Event::PageDown) {
      state.scroll += 10;
      return;
    }
    if (event == ftxui::Event::PageUp) {
      state.scroll = std::max(0, state.scroll - 10);
      return;
    }
    if (event == ftxui::Event::Escape) {
      if (state.page != Page::Main)
        show(Page::Main);
      else
        state.filter.clear();
      return;
    }
    if (event == ftxui::Event::Special("\x12")) {  // Ctrl+R
      std::string active;
      for (const auto& a : state.accounts)
        if (a.active) active = a.label;
      return reload([this, active] {
        if (!active.empty()) core.wakeClient(active);
      });
    }
    if (!event.is_character()) return;
    char c = event.character()[0];
    if (c >= 'A' && c <= 'Z') c += 32;
    const bool busy = jobs > 0;
    auto idle = [&] {
      if (busy) toast("Still working, one moment.", true);
      return !busy;
    };
    switch (c) {
      case '1':
      case '2':
      case '3':
      case '4':
        state.tab = c - '1', state.scroll = 0;
        detailAsked.clear();
        break;
      case 'j':
        ++state.scroll;
        break;
      case 'k':
        state.scroll = std::max(0, state.scroll - 1);
        break;
      case 'm':
        if (account && !account->shop.night.empty())
          show(state.page == Page::Night ? Page::Main : Page::Night);
        else
          toast("No Night Market on this account.");
        break;
      case 'b':
        if (account && !account->shop.bundles.empty())
          state.bundle = 0, show(state.page == Page::Bundle ? Page::Main : Page::Bundle);
        else
          toast("No bundle on sale for this account.");
        break;
      case '[':
        --state.bundle, state.scroll = 0;
        break;
      case ']':
        ++state.bundle, state.scroll = 0;
        break;
      case 's':
        if (account && idle())
          ask("Restart Riot Client as " + label + "?", [this, label] { switchOrPlay(label, false); });
        break;
      case 'p':
        if (account && idle()) switchOrPlay(label, true);
        break;
      case 'g':
        state.game = state.game == "lol" ? "valorant" : "lol";
        toast(state.game == "lol" ? "PLAY starts League of Legends" : "PLAY starts Valorant");
        break;
      case 'r':
        if (account && idle()) {
          detailAsked.clear(), state.lockers.erase(label), state.stats.erase(label);
          job(
              [this, label] {
                const bool woke = core.wakeClient(label);
                const auto fresh = core.refresh(label);
                post([this, fresh, woke] {
                  put(fresh);
                  checkWishes();
                  if (woke) state.live = true;
                  if (fresh.fetchedAt && !fresh.active)
                    toast("Only the signed-in account renews on refresh. Press S to switch to this one.", true);
                });
              },
              "Refreshing " + label);
        }
        break;
      case 'a':
        state.input.clear(), state.modal = Modal::Add;
        break;
      case 'e':
        if (account && idle()) state.input = label, state.modal = Modal::Rename;
        break;
      case 'x':
        if (account && idle())
          ask("Delete " + label + "? This cannot be undone.",
              [this, label] { reload([this, label] { core.remove(label); }, "Deleted " + label); });
        break;
      case 'l':
        show(state.page == Page::Stores ? Page::Main : Page::Stores);
        break;
      case 'w':
        show(Page::Wishlist);
        break;
      case '/':
        state.input = state.filter, state.modal = Modal::Filter;
        break;
      case 'o':
        state.sort = (state.sort + 1) % 4;
        break;
      case 'f': {
        const std::string url = account ? view::trackerUrl(account->accountName) : "";
        if (demo)
          toast("Demo mode: there is no real profile to open.");
        else if (url.empty())
          toast("No Riot ID known for this account yet.");
        else if (state.streamer)
          toast("Streamer mode: the page would show the Riot ID. Press H first.");
        else
          win::openInBrowser(url), toast("Opening tracker.gg in your browser");
        break;
      }
      case 'd':
        if (demo)
          toast("Demo mode: nothing is changed.");
        else if (account) {
          try {
            const bool lol = state.game == "lol";
            win::desktopShortcut(win::wide(std::string(lol ? "League" : "Valorant") + " - " + account->label),
                                 win::exePath(),
                                 L"--play " + win::quoteArg(win::wide(account->label)) + (lol ? L" --game lol" : L""));
            toast("Desktop shortcut made for " + account->label);
          } catch (const std::exception& error) {
            toast(error.what(), true);
          }
        }
        break;
      case 'u':
        cycleQueue();
        break;
      case 'v':
        show(Page::Themes);
        break;
      case 't':
        show(Page::Settings);
        break;
      case 'n':
        show(Page::Home);
        break;
      case 'h':
        toggleStreamer();
        break;
      case 'z':
        state.motion = (state.motion + 2) % 3;
        toast(std::string("Motion: ") + (state.motion == 2 ? "full" : state.motion == 1 ? "subtle" : "off"));
        break;
      case 'i':
        replayIntro();
        break;
      case '?':
        state.modal = Modal::Help;
        break;
      case 'q':
        if (idle()) state.modal = Modal::Quit;
        break;
    }
    if (std::string("zog").find(c) != std::string::npos) saveSettings();
  }
};
}  // namespace

void runUi(const std::filesystem::path& themes, bool demo) { App(themes, demo).run(); }
