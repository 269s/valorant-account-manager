#include "win.hpp"
#include "brand.hpp"

#include <algorithm>
#include <cstdlib>

#include <windows.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>

#include <fstream>
#include <memory>
#include <stdexcept>

namespace win {

std::wstring wide(std::string_view text) {
  int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0);
  std::wstring out(n, 0);
  MultiByteToWideChar(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), n);
  return out;
}

std::string narrow(std::wstring_view text) {
  int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
  std::string out(n, 0);
  WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), out.data(), n, nullptr, nullptr);
  return out;
}

std::string lower(std::string_view text) {
  std::wstring w = wide(text), out(w.size(), 0);
  if (!w.empty())
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.data(), (int)w.size(), out.data(), (int)out.size(), nullptr,
                  nullptr, 0);
  return narrow(out);
}

fs::path env(const wchar_t* name) {
  wchar_t buffer[32767];
  DWORD n = GetEnvironmentVariableW(name, buffer, 32767);
  return n ? fs::path(std::wstring(buffer, n)) : fs::path();
}

std::string utf8(const fs::path& path) { return narrow(path.wstring()); }
fs::path u8(std::string_view text) { return fs::path(wide(text)); }

std::optional<std::string> tryRead(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::nullopt;
  return std::string(std::istreambuf_iterator<char>(in), {});
}

void write(const fs::path& path, std::string_view data) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), (std::streamsize)data.size());
  out.close();
  if (!out) throw std::runtime_error("Unable to write " + utf8(path.filename()));
}

void writeAtomic(const fs::path& path, std::string_view data) {
  fs::path temp = path;
  temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
  write(temp, data);
  // An antivirus scan can hold the target for a moment, so retry briefly.
  for (int delay : {50, 200, 600, 0}) {
    if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return;
    if (delay) Sleep(delay);
  }
  std::error_code ignored;
  fs::remove(temp, ignored);
  throw std::runtime_error("Unable to write " + utf8(path.filename()) + ": the file is locked.");
}

namespace {
struct CloseInternet {
  void operator()(void* h) const {
    if (h) WinHttpCloseHandle(h);
  }
};
using Internet = std::unique_ptr<void, CloseInternet>;
}  // namespace

Response http(const std::string& method, const std::string& url, const std::vector<std::string>& headers,
              const std::string& body, int timeoutMs) {
  std::wstring target = wide(url);
  URL_COMPONENTS parts{sizeof(parts)};
  parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = (DWORD)-1;
  if (!WinHttpCrackUrl(target.c_str(), 0, 0, &parts)) throw std::runtime_error("Bad address.");
  std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
  std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength + parts.dwExtraInfoLength);
  const bool local = host == L"127.0.0.1";

  auto fail = [&]() -> std::runtime_error {
    DWORD code = GetLastError();
    if (code == ERROR_WINHTTP_TIMEOUT) return std::runtime_error("The service took too long to respond.");
    return std::runtime_error("Network request to " + narrow(host) + " failed (" + std::to_string(code) + ").");
  };

  Internet session(WinHttpOpen(wide(BRAND_ID).c_str(),
                               local ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (!session) throw fail();
  WinHttpSetTimeouts(session.get(), timeoutMs, timeoutMs, timeoutMs, timeoutMs);
  DWORD decompress = WINHTTP_DECOMPRESSION_FLAG_ALL;
  WinHttpSetOption(session.get(), WINHTTP_OPTION_DECOMPRESSION, &decompress, sizeof(decompress));
  Internet connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
  if (!connection) throw fail();
  Internet request(WinHttpOpenRequest(connection.get(), wide(method).c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
  if (!request) throw fail();
  if (local) {
    DWORD flags =
        SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
    WinHttpSetOption(request.get(), WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
  }
  std::wstring all;
  for (const auto& header : headers) all += wide(header) + L"\r\n";
  if (!WinHttpSendRequest(request.get(), all.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : all.c_str(), (DWORD)-1L,
                          body.empty() ? WINHTTP_NO_REQUEST_DATA : (void*)body.data(), (DWORD)body.size(),
                          (DWORD)body.size(), 0) ||
      !WinHttpReceiveResponse(request.get(), nullptr))
    throw fail();

  Response response;
  DWORD status = 0, size = sizeof(status);
  WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size,
                      nullptr);
  response.status = (int)status;
  for (;;) {
    DWORD available = 0, read = 0;
    if (!WinHttpQueryDataAvailable(request.get(), &available)) throw fail();
    if (!available) break;
    size_t at = response.body.size();
    response.body.resize(at + available);
    if (!WinHttpReadData(request.get(), response.body.data() + at, available, &read)) throw fail();
    response.body.resize(at + read);
  }
  return response;
}

std::set<std::string> runningImages() {
  std::set<std::string> names;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return names;
  PROCESSENTRY32W entry{sizeof(entry)};
  for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry))
    if (entry.th32ProcessID != GetCurrentProcessId()) names.insert(lower(narrow(entry.szExeFile)));
  CloseHandle(snapshot);
  return names;
}

namespace {
PROCESS_INFORMATION create(std::wstring commandLine, DWORD flags) {
  STARTUPINFOW startup{sizeof(startup)};
  PROCESS_INFORMATION info{};
  if (!CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup, &info))
    throw std::runtime_error("Could not start a process (" + std::to_string(GetLastError()) + ").");
  return info;
}
}  // namespace

int run(const std::wstring& commandLine) {
  PROCESS_INFORMATION info = create(commandLine, CREATE_NO_WINDOW);
  WaitForSingleObject(info.hProcess, 20000);
  DWORD code = 1;
  GetExitCodeProcess(info.hProcess, &code);
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
  return (int)code;
}

void launch(const fs::path& executable, const std::wstring& args) {
  PROCESS_INFORMATION info = create(L"\"" + executable.wstring() + L"\"" + (args.empty() ? L"" : L" " + args),
                                    DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP);
  CloseHandle(info.hThread);
  CloseHandle(info.hProcess);
}

std::optional<std::string> classesDefault(const std::wstring& subkey) {
  wchar_t buffer[2048];
  DWORD size = sizeof(buffer);
  if (RegGetValueW(HKEY_CLASSES_ROOT, subkey.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
    return std::nullopt;
  return narrow(buffer);
}

std::vector<std::pair<std::string, std::string>> resources(const wchar_t* type) {
  std::vector<std::pair<std::string, std::string>> out;
  struct Context {
    const wchar_t* type;
    std::vector<std::pair<std::string, std::string>>& out;
  } context{type, out};
  EnumResourceNamesW(
      nullptr, type,
      [](HMODULE, LPCWSTR, LPWSTR name, LONG_PTR param) -> BOOL {
        auto& found = *reinterpret_cast<Context*>(param);
        HRSRC entry = IS_INTRESOURCE(name) ? nullptr : FindResourceW(nullptr, name, found.type);
        if (entry) {
          const char* data = static_cast<const char*>(LockResource(LoadResource(nullptr, entry)));
          found.out.push_back({lower(narrow(name)), std::string(data, SizeofResource(nullptr, entry))});
        }
        return TRUE;
      },
      reinterpret_cast<LONG_PTR>(&context));
  return out;
}

unsigned long inputMode() {
  DWORD mode = 0;
  GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode);
  return mode;
}

// ENABLE_EXTENDED_FLAGS is what makes the QuickEdit bit in `mode` take effect.
void setInputMode(unsigned long mode) { SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), mode | ENABLE_EXTENDED_FLAGS); }

void disableSelection() { setInputMode((inputMode() & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_MOUSE_INPUT); }

std::string clipboard() {
  std::string out;
  if (!OpenClipboard(nullptr)) return out;
  if (HANDLE data = GetClipboardData(CF_UNICODETEXT))
    if (const auto* text = static_cast<const wchar_t*>(GlobalLock(data))) {
      std::wstring_view line(text);
      line = line.substr(0, line.find_first_of(L"\r\n"));
      while (!line.empty() && line.front() <= L' ') line.remove_prefix(1);
      while (!line.empty() && line.back() <= L' ') line.remove_suffix(1);
      out = narrow(line);
      GlobalUnlock(data);
    }
  CloseClipboard();
  return out;
}

Pixels decodeImage(const std::string& bytes) {
  Pixels out;
  const HRESULT started = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size())) &&
        SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                        WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(converter->GetSize(&w, &h)) && w && h && w <= 4096 && h <= 4096) {
      out.rgba.resize((size_t)w * h * 4);
      if (SUCCEEDED(converter->CopyPixels(nullptr, w * 4, (UINT)out.rgba.size(), out.rgba.data())))
        out.w = (int)w, out.h = (int)h;
      else
        out.rgba.clear();
    }
    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
  }
  if (SUCCEEDED(started)) CoUninitialize();
  return out;
}

void tinyView(int height) {
  static int current = 0;
  static CONSOLE_FONT_INFOEX font{};  // as it was before the first shrink
  static RECT frame{};
  static int tries = 0;
  const HWND window = GetConsoleWindow();
  // The console shrinks its window with the font, sometimes after we have answered, so the old size is given back
  // until it sticks. Keeping the size is what makes it fit more characters in.
  auto keepSize = [&] {
    RECT now{};
    if (!font.cbSize || !GetWindowRect(window, &now)) return;
    const int width = frame.right - frame.left, high = frame.bottom - frame.top;
    if (std::abs((now.right - now.left) - width) < 24 && std::abs((now.bottom - now.top) - high) < 24) return;
    SetWindowPos(window, nullptr, 0, 0, width, high, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  };
  if (height == current) {
    if (tries > 0) --tries, keepSize();
    return;
  }
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!current) {
    font = {};
    font.cbSize = sizeof(font);
    if (!window || !IsWindowVisible(window) || !GetCurrentConsoleFontEx(out, FALSE, &font) ||
        !GetWindowRect(window, &frame))
      font = {};
  }
  current = height;
  if (!font.cbSize) return;
  CONSOLE_FONT_INFOEX wanted = font;
  if (height) wanted.dwFontSize = {0, (SHORT)std::min<int>(height, font.dwFontSize.Y)};
  if (!SetCurrentConsoleFontEx(out, FALSE, &wanted)) return;
  tries = 30;
  keepSize();
}

void openInBrowser(const std::string& url) {
  if (url.starts_with("https://")) ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

fs::path exePath() {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  return path;
}

std::wstring quoteArg(const std::wstring& value) {
  std::wstring out = L"\"";
  size_t slashes = 0;
  for (wchar_t c : value) {
    if (c == L'\\') {
      ++slashes;
      continue;
    }
    out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');  // only slashes before a quote are special
    slashes = 0;
    out += c;
  }
  out.append(slashes * 2, L'\\');
  return out + L"\"";
}

fs::path desktopShortcut(const std::wstring& name, const fs::path& target, const std::wstring& args) {
  std::wstring clean = name;
  for (auto& c : clean)
    if (c < 32 || std::wstring_view(L"<>:\"/\\|?*").find(c) != std::wstring_view::npos) c = L'_';
  PWSTR desktop = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
    throw std::runtime_error("Could not find the desktop folder.");
  const fs::path file = fs::path(desktop) / (clean + L".lnk");
  CoTaskMemFree(desktop);

  const HRESULT started = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  IShellLinkW* link = nullptr;
  HRESULT result = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
  if (SUCCEEDED(result)) {
    link->SetPath(target.c_str());
    link->SetArguments(args.c_str());
    link->SetWorkingDirectory(target.parent_path().c_str());
    IPersistFile* saved = nullptr;
    result = link->QueryInterface(IID_PPV_ARGS(&saved));
    if (SUCCEEDED(result)) {
      result = saved->Save(file.c_str(), TRUE);
      saved->Release();
    }
    link->Release();
  }
  if (SUCCEEDED(started)) CoUninitialize();
  if (FAILED(result)) throw std::runtime_error("Could not create the desktop shortcut.");
  return file;
}

std::wstring title() {
  wchar_t buffer[1024];
  const DWORD length = GetConsoleTitleW(buffer, 1024);
  return std::wstring(buffer, length);
}
void setTitle(std::string_view text) { SetConsoleTitleW(wide(text).c_str()); }

int titlePadding(int window, int text, int hundredSpaces, int before, int buttons) {
  if (hundredSpaces <= 0) return 0;
  const int gap = std::max(0, window - before - buttons - text) / 2;
  // A space is not a whole number of pixels, so measure many: rounding one adds up to a visible shift.
  return (gap * 100 + hundredSpaces / 2) / hundredSpaces;
}

void hideScrollbars() {
  const HWND window = GetConsoleWindow();
  // The console puts them back after a resize, and keeps the shell's ones over our screen, so this runs every frame.
  if (window && (GetWindowLongW(window, GWL_STYLE) & (WS_HSCROLL | WS_VSCROLL))) ShowScrollBar(window, SB_BOTH, FALSE);
}
std::pair<int, int> resizeConsole(int columns, int rows) {
  const HWND window = GetConsoleWindow();
  const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
  CONSOLE_SCREEN_BUFFER_INFO info{};
  if (!window || !IsWindowVisible(window) || IsZoomed(window) || !GetConsoleScreenBufferInfo(out, &info)) return {0, 0};
  const std::pair<int, int> before{info.srWindow.Right - info.srWindow.Left + 1,
                                   info.srWindow.Bottom - info.srWindow.Top + 1};
  const COORD largest = GetLargestConsoleWindowSize(out);
  columns = std::min<int>(columns, largest.X), rows = std::min<int>(rows, largest.Y);
  if (columns <= 0 || rows <= 0) return {0, 0};
  // The buffer may never be smaller than the window, so shrink the window out of the way first.
  const SMALL_RECT tiny{0, 0, 1, 1}, wanted{0, 0, (SHORT)(columns - 1), (SHORT)(rows - 1)};
  SetConsoleWindowInfo(out, TRUE, &tiny);
  SetConsoleScreenBufferSize(out, {(SHORT)columns, (SHORT)std::max<int>(rows, info.dwSize.Y)});
  SetConsoleWindowInfo(out, TRUE, &wanted);
  return before;
}

std::string centredTitle(const std::string& text) {
  const HWND window = GetConsoleWindow();
  RECT rect{};
  if (!window || !IsWindowVisible(window) || !GetWindowRect(window, &rect)) return text;
  const UINT dpi = GetDpiForWindow(window);
  NONCLIENTMETRICSW metrics{};
  metrics.cbSize = sizeof(metrics);
  if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return text;
  // Windows drops spaces at the start of a title, so a small mark stays by the icon and the rest is centred.
  const size_t split = text.find("  ");
  const std::string mark = split == std::string::npos ? "\xC2\xB7" : text.substr(0, split);
  const std::string rest = split == std::string::npos ? text : text.substr(split + 2);

  // Measured 100 times too big: at its real size GDI rounds each space down to whole pixels, the title bar does not.
  metrics.lfCaptionFont.lfHeight *= 100, metrics.lfCaptionFont.lfWidth = 0;
  const HFONT font = CreateFontIndirectW(&metrics.lfCaptionFont);
  const HDC dc = GetDC(nullptr);
  const HGDIOBJ previous = SelectObject(dc, font);
  auto measure = [dc](const std::string& part) {
    const std::wstring wideText = wide(part);
    SIZE size{};
    GetTextExtentPoint32W(dc, wideText.c_str(), (int)wideText.size(), &size);
    return (int)size.cx;
  };
  const int markWidth = measure(mark) / 100, restWidth = measure(rest) / 100, spaces = measure(" ");  // one, x100
  SelectObject(dc, previous);
  DeleteObject(font);
  ReleaseDC(nullptr, dc);
  // At 100% scaling: an 8px unseen border each side, 31px of icon, and 138px of window buttons.
  const int pad = titlePadding(rect.right - rect.left, restWidth, spaces, MulDiv(8 + 31, dpi, 96) + markWidth,
                               MulDiv(8 + 138, dpi, 96));
  return mark + std::string(pad, ' ') + rest;
}
namespace {
HWND noticeWindow = nullptr;

NOTIFYICONDATAW noticeIcon() {
  NOTIFYICONDATAW data{};
  data.cbSize = sizeof(data);
  data.hWnd = noticeWindow;
  data.uID = 1;
  return data;
}
}  // namespace

void notify(const std::string& title, const std::string& text) {
  // The console window belongs to another process, so the icon needs a window of our own.
  if (!noticeWindow)
    noticeWindow = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
  NOTIFYICONDATAW data = noticeIcon();
  data.uFlags = NIF_ICON | NIF_TIP | NIF_INFO;
  data.hIcon = LoadIconW(nullptr, IDI_INFORMATION);
  data.dwInfoFlags = NIIF_INFO;
  wcsncpy_s(data.szTip, wide(BRAND_NAME).c_str(), _TRUNCATE);
  wcsncpy_s(data.szInfoTitle, wide(title).c_str(), _TRUNCATE);
  wcsncpy_s(data.szInfo, wide(text).c_str(), _TRUNCATE);
  if (!Shell_NotifyIconW(NIM_MODIFY, &data)) Shell_NotifyIconW(NIM_ADD, &data);
}

void clearNotification() {
  if (!noticeWindow) return;
  NOTIFYICONDATAW data = noticeIcon();
  Shell_NotifyIconW(NIM_DELETE, &data);
  DestroyWindow(noticeWindow);
  noticeWindow = nullptr;
}
}  // namespace win
