// tiramisu/src/host/update_check.cpp
// In-app "new version available" check (see update_check.h).
//
// The fetch mirrors telemetry.cpp's upload: a detached std::thread that
// inits a WinRT multi-threaded apartment and drives the Windows.Web.Http
// client synchronously, swallowing every failure. The version parsing,
// feed extraction and show decision above it are platform-free.
#include "update_check.h"

#include <atomic>
#include <cstdint>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include "../trt/needs_live.h"
#include "bounded_https.h"
#include "host_log.h"
#include "settings.h"
#include "telemetry.h"

#include <unknwn.h>
#include <windows.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.h>
#include <winrt/windows.web.http.headers.h>
#endif

namespace longan {
namespace {

std::string strip_v_prefix(const std::string& tag) {
  if (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) return tag.substr(1);
  return tag;
}

// Minimal JSON string-field extractor: finds "key", then the string value
// after its colon, decoding the standard escapes (including \uXXXX, with
// non-BMP / surrogate code points degrading to '?'). Good enough for the
// GitHub release payload, whose field order puts the release's own
// tag_name / name / html_url / body ahead of any nested duplicates.
// Returns false when the key or a well-formed string is absent.
bool json_extract_string(const std::string& json, const char* key,
                         std::string& out) {
  const std::string pat = std::string("\"") + key + "\"";
  size_t p = json.find(pat);
  if (p == std::string::npos) return false;
  p = json.find(':', p + pat.size());
  if (p == std::string::npos) return false;
  ++p;
  while (p < json.size() &&
         (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n'))
    ++p;
  if (p >= json.size() || json[p] != '"') return false;
  ++p;
  std::string val;
  while (p < json.size()) {
    const char c = json[p++];
    if (c == '"') {
      out = val;
      return true;
    }
    if (c == '\\') {
      if (p >= json.size()) return false;
      const char e = json[p++];
      switch (e) {
        case 'n': val += '\n'; break;
        case 'r': val += '\r'; break;
        case 't': val += '\t'; break;
        case 'b': val += '\b'; break;
        case 'f': val += '\f'; break;
        case '/': val += '/'; break;
        case '\\': val += '\\'; break;
        case '"': val += '"'; break;
        case 'u': {
          if (p + 4 > json.size()) return false;
          unsigned cp = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = json[p++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp += (unsigned)(h - '0');
            else if (h >= 'a' && h <= 'f') cp += (unsigned)(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp += (unsigned)(h - 'A' + 10);
            else return false;
          }
          if (cp < 0x80) {
            val += (char)cp;
          } else if (cp < 0x800) {
            val += (char)(0xC0 | (cp >> 6));
            val += (char)(0x80 | (cp & 0x3F));
          } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            val += '?';
          } else {
            val += (char)(0xE0 | (cp >> 12));
            val += (char)(0x80 | ((cp >> 6) & 0x3F));
            val += (char)(0x80 | (cp & 0x3F));
          }
          break;
        }
        default: return false;
      }
    } else {
      val += c;
    }
  }
  return false;  // unterminated string
}

// Numeric counterpart of json_extract_string for integer fields (asset
// sizes). Skips whitespace after the colon, then reads a run of digits.
bool json_extract_u64(const std::string& json, const char* key,
                      uint64_t& out) {
  const std::string pat = std::string("\"") + key + "\"";
  size_t p = json.find(pat);
  if (p == std::string::npos) return false;
  p = json.find(':', p + pat.size());
  if (p == std::string::npos) return false;
  ++p;
  while (p < json.size() &&
         (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n'))
    ++p;
  if (p >= json.size() || json[p] < '0' || json[p] > '9') return false;
  uint64_t v = 0;
  bool overflow = false;
  while (p < json.size() && json[p] >= '0' && json[p] <= '9') {
    const uint64_t digit = (uint64_t)(json[p] - '0');
    if (v > (UINT64_MAX - digit) / 10) overflow = true;
    if (!overflow) v = v * 10 + digit;
    ++p;
  }
  // A wrapped size would defeat the downloaded-size check; saturate instead.
  if (overflow) v = UINT64_MAX;
  out = v;
  return true;
}

std::string lower_ascii(const std::string& s) {
  std::string r = s;
  for (char& c : r)
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  return r;
}

// Asset names become file names under <local state>\update\<version>.
// The release feed is remote input, so reject anything that is not a single
// plain path component (separators, drive colons, "." / ".." , control bytes).
bool safe_asset_filename(const std::string& name) {
  if (name.empty() || name == "." || name == ".." || name.size() > 200)
    return false;
  if (name.back() == '.' || name.back() == ' ') return false;
  for (unsigned char c : name) {
    if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '<' ||
        c == '>' || c == '"' || c == '|' || c == '?' || c == '*')
      return false;
  }
  return true;
}

bool ends_with_str(const std::string& s, const char* suffix) {
  const size_t n = std::string(suffix).size();
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Index of the bracket matching the '[' or '{' at open_pos, tracking
// string literals and escapes; npos when the text is unbalanced.
size_t json_match_close(const std::string& json, size_t open_pos) {
  int depth = 0;
  bool in_str = false, esc = false;
  for (size_t i = open_pos; i < json.size(); ++i) {
    const char c = json[i];
    if (in_str) {
      if (esc) {
        esc = false;
      } else if (c == '\\') {
        esc = true;
      } else if (c == '"') {
        in_str = false;
      }
      continue;
    }
    if (c == '"') {
      in_str = true;
    } else if (c == '[' || c == '{') {
      ++depth;
    } else if (c == ']' || c == '}') {
      if (--depth == 0) return i;
    }
  }
  return std::string::npos;
}

std::atomic<bool> g_update_started{false};
std::mutex g_update_mu;
release_info g_update_pending;
bool g_update_pending_valid = false;
release_info g_update_latest_rel;
bool g_update_latest_valid = false;

#if defined(_WIN32)
bool http_get(const std::string& url, std::string& out) {
  try {
    using namespace winrt::Windows::Web::Http;
    HttpClient http;
    HttpRequestMessage req(
        HttpMethod::Get(),
        winrt::Windows::Foundation::Uri(winrt::to_hstring(url)));
    // The GitHub API rejects requests without a User-Agent.
    req.Headers().Append(L"User-Agent", L"Tiramisu-Updater");
    req.Headers().Append(L"Accept", L"application/vnd.github+json");
    auto resp = http.SendRequestAsync(req).get();
    if (!resp.IsSuccessStatusCode()) return false;
    out = winrt::to_string(resp.Content().ReadAsStringAsync().get());
    return !out.empty();
  } catch (...) {
    return false;
  }
}

void refresh_needs_feed(const std::string& url) {
  if (url.empty()) return;
  const std::string dir = settings_local_state();
  if (dir.empty()) return;
  const std::string path = dir + "\\needs-feed.json";
  try {
    const auto bytes = fetch_bounded_https(url, trt_needs_live_max_bytes,
                                          https_clock::now() + std::chrono::seconds(7));
    if (bytes.empty()) {
      log_line("needs-db: live feed unavailable; keeping cached or baked records");
      return;
    }
    const std::string feed(bytes.begin(), bytes.end());
    if (!trt_needs_live_validate(feed)) {
      log_line("needs-db: rejected invalid live feed; keeping cached or baked records");
      return;
    }
    const std::string temporary = path + ".tmp";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(feed.data(), static_cast<std::streamsize>(feed.size()));
    out.close();
    if (out && MoveFileExA(temporary.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      log_line("needs-db: refreshed live feed");
    } else {
      std::error_code error;
      std::filesystem::remove(temporary, error);
      log_line("needs-db: could not replace the live feed cache");
    }
  } catch (const winrt::hresult_error&) {
    log_line("needs-db: live feed unavailable; keeping cached or baked records");
  }
}

void log_update_line(const std::string& current, const std::string& latest,
                     update_decision d) {
  char msg[320];
  snprintf(msg, sizeof(msg), "update: current=%s latest=%s decision=%s",
           current.c_str(), latest.c_str(), update_decision_name(d));
  log_line(msg);
}
#endif  // _WIN32

}  // namespace

bool parse_version(const std::string& text, version_parts& out) {
  const size_t b = text.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return false;
  const size_t e = text.find_last_not_of(" \t\r\n");
  std::string s = strip_v_prefix(text.substr(b, e - b + 1));
  if (s.empty()) return false;
  version_parts v;
  int idx = 0;
  size_t pos = 0;
  while (true) {
    if (idx >= 4) return false;  // too many components
    const size_t dot = s.find('.', pos);
    const std::string comp =
        (dot == std::string::npos) ? s.substr(pos) : s.substr(pos, dot - pos);
    if (comp.empty() || comp.size() > 6) return false;
    int val = 0;
    for (const char c : comp) {
      if (c < '0' || c > '9') return false;
      val = val * 10 + (c - '0');
    }
    v.n[idx++] = val;
    if (dot == std::string::npos) break;
    pos = dot + 1;
  }
  out = v;
  return true;
}

int compare_versions(const version_parts& a, const version_parts& b) {
  for (int i = 0; i < 4; ++i) {
    if (a.n[i] != b.n[i]) return a.n[i] < b.n[i] ? -1 : 1;
  }
  return 0;
}

bool parse_release_feed(const std::string& json, release_info& out) {
  const size_t b = json.find_first_not_of(" \t\r\n");
  if (b == std::string::npos || json[b] != '{') return false;
  release_info r;
  if (!json_extract_string(json, "tag_name", r.tag)) return false;
  version_parts vp;
  if (!parse_version(r.tag, vp)) return false;
  r.version = strip_v_prefix(r.tag);
  if (!json_extract_string(json, "html_url", r.html_url)) return false;
  json_extract_string(json, "name", r.name);  // optional
  json_extract_string(json, "body", r.body);  // optional
  parse_release_assets(json, r.assets);  // optional
  out = r;
  return true;
}

bool parse_release_assets(const std::string& json,
                          std::vector<release_asset>& out) {
  const size_t kp = json.find("\"assets\"");
  if (kp == std::string::npos) return false;
  const size_t lb = json.find('[', kp);
  if (lb == std::string::npos) return false;
  const size_t rb = json_match_close(json, lb);
  if (rb == std::string::npos) return false;
  std::vector<release_asset> assets;
  size_t p = lb + 1;
  while (p < rb) {
    const size_t ob = json.find('{', p);
    if (ob == std::string::npos || ob >= rb) break;
    const size_t oe = json_match_close(json, ob);
    if (oe == std::string::npos || oe > rb) break;
    const std::string obj = json.substr(ob, oe - ob + 1);
    release_asset a;
    if (json_extract_string(obj, "name", a.name) &&
        json_extract_string(obj, "browser_download_url", a.url) &&
        safe_asset_filename(a.name)) {
      uint64_t sz = 0;
      if (json_extract_u64(obj, "size", sz)) a.size = sz;
      assets.push_back(a);
    }
    p = oe + 1;
  }
  out = assets;
  return true;
}

bool select_update_assets(const release_info& rel, bool edge_edition,
                          release_asset& package_out,
                          release_asset& cert_out) {
  const char* want_pkg =
      edge_edition ? "tiramisu-edgespoof.msix" : "tiramisu.msix";
  const char* want_cer = edge_edition ? "edge-dev.cer" : "dev.cer";
  bool have_pkg = false, have_cer = false;
  const release_asset* fb_pkg = nullptr;
  const release_asset* fb_cer = nullptr;
  for (const release_asset& a : rel.assets) {
    const std::string n = lower_ascii(a.name);
    if (n == want_pkg) {
      package_out = a;
      have_pkg = true;
    } else if (n == want_cer) {
      cert_out = a;
      have_cer = true;
    }
    const bool edge_named = n.find("edge") != std::string::npos;
    if (!fb_pkg && ends_with_str(n, ".msix") && edge_named == edge_edition)
      fb_pkg = &a;
    if (!fb_cer && ends_with_str(n, ".cer") && edge_named == edge_edition)
      fb_cer = &a;
  }
  if (!have_pkg && fb_pkg) {
    package_out = *fb_pkg;
    have_pkg = true;
  }
  if (!have_cer && fb_cer) {
    cert_out = *fb_cer;
    have_cer = true;
  }
  return have_pkg;
}

const char* update_decision_name(update_decision d) {
  switch (d) {
    case update_decision::show: return "show";
    case update_decision::current: return "current";
    case update_decision::disabled: return "disabled";
    case update_decision::error: return "error";
  }
  return "error";
}

update_decision decide_update(bool enabled, bool feed_ok,
                              const std::string& current_version,
                              const release_info& rel,
                              const std::string& seen_version,
                              std::string* latest_out) {
  if (latest_out) *latest_out = rel.version;
  if (!enabled) return update_decision::disabled;
  if (!feed_ok) return update_decision::error;
  version_parts cur, lat;
  if (!parse_version(current_version, cur) || !parse_version(rel.version, lat))
    return update_decision::error;
  if (compare_versions(lat, cur) <= 0) return update_decision::current;
  version_parts seen;
  if (parse_version(seen_version, seen) && compare_versions(lat, seen) == 0)
    return update_decision::current;  // already shown for this version
  return update_decision::show;
}

std::string update_notes_plain(const std::string& markdown, size_t max_chars) {
  std::string out;
  size_t pos = 0;
  const size_t n = markdown.size();
  bool first_line = true;
  while (pos <= n) {
    const size_t nl = markdown.find('\n', pos);
    std::string line = (nl == std::string::npos)
                           ? markdown.substr(pos)
                           : markdown.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    // Trim leading whitespace, then one heading / quote marker run.
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i < line.size() && line[i] == '#') {
      while (i < line.size() && line[i] == '#') ++i;
      while (i < line.size() && line[i] == ' ') ++i;
    } else if (i < line.size() && line[i] == '>') {
      ++i;
      if (i < line.size() && line[i] == ' ') ++i;
    }
    line = line.substr(i);
    // Drop ** emphasis markers.
    std::string clean;
    clean.reserve(line.size());
    for (size_t k = 0; k < line.size(); ++k) {
      if (line[k] == '*' && k + 1 < line.size() && line[k + 1] == '*') {
        ++k;
        continue;
      }
      clean += line[k];
    }
    if (!first_line) out += '\n';
    first_line = false;
    out += clean;
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ' ||
                          out.back() == '\t'))
    out.pop_back();
  if (out.size() > max_chars) {
    size_t cut = max_chars;
    const size_t nlpos = out.rfind('\n', cut);
    if (nlpos != std::string::npos && nlpos > max_chars / 2) cut = nlpos;
    out.resize(cut);
    while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
      out.pop_back();
  }
  return out;
}

void update_check_start_async() {
  if (g_update_started.exchange(true)) return;
#if defined(_WIN32)
  std::thread([]() {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    // Let the launcher finish booting before the check settles.
    std::this_thread::sleep_for(std::chrono::seconds(10));
    const host_settings s = settings_get_global();
    refresh_needs_feed(s.needs_feed_url);
    const std::string current = telemetry_app_version();
    if (!s.check_for_updates) {
      log_update_line(current, "", update_decision::disabled);
      return;
    }
    std::string feed;
    release_info rel;
    const bool fetched = http_get(s.update_feed_url, feed);
    const bool parsed = fetched && parse_release_feed(feed, rel);
    std::string latest;
    if (parsed) {
      std::lock_guard<std::mutex> lk(g_update_mu);
      g_update_latest_rel = rel;
      g_update_latest_valid = true;
    }
    const update_decision d = decide_update(true, parsed, current, rel,
                                            s.update_seen_version, &latest);
    if (d == update_decision::show) {
      std::lock_guard<std::mutex> lk(g_update_mu);
      g_update_pending = rel;
      g_update_pending_valid = true;
    }
    log_update_line(current, latest, d);

  }).detach();
#endif
}

bool update_check_take_available(release_info& out) {
  std::lock_guard<std::mutex> lk(g_update_mu);
  if (!g_update_pending_valid) return false;
  out = g_update_pending;
  g_update_pending_valid = false;
  return true;
}

bool update_check_latest_release(release_info& out) {
  std::lock_guard<std::mutex> lk(g_update_mu);
  if (!g_update_latest_valid) return false;
  out = g_update_latest_rel;
  return true;
}

std::string update_current_version() {
#if defined(_WIN32)
  return telemetry_app_version();
#else
  return std::string();
#endif
}

// ---- on-console update download (see update_check.h) ----

namespace {

std::mutex g_dl_mu;
update_download_status g_dl_status;
std::string g_dl_root;
std::string g_dl_pkg_path;
std::string g_dl_cer_path;
std::string g_dl_pkg_name;
bool g_dl_edge = false;
std::atomic<bool> g_dl_running{false};

void dl_store(const update_download_status& s) {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  g_dl_status = s;
}

[[maybe_unused]] void dl_progress(uint64_t done, uint64_t total) {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  if (g_dl_status.state == update_download_state::downloading) {
    g_dl_status.done = done;
    g_dl_status.total = total;
  }
}

void dl_fail(const std::string& version, const char* why) {
  update_download_status s;
  s.state = update_download_state::error;
  s.version = version;
  s.error = why;
  dl_store(s);
  g_dl_running = false;
#if defined(_WIN32)
  char msg[256];
  snprintf(msg, sizeof(msg), "update-download: failed version=%s (%s)",
           version.c_str(), why);
  log_line(msg);
#endif
}

}  // namespace

void update_set_edge_edition(bool edge) {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  g_dl_edge = edge;
}

void update_download_init(const std::string& local_state) {
  namespace fs = std::filesystem;
  const fs::path root = fs::path(local_state) / "update";
  {
    std::lock_guard<std::mutex> lk(g_dl_mu);
    g_dl_root = root.string();
  }
  std::error_code ec;
  if (!fs::is_directory(root, ec)) return;
  // Adopt the newest package a previous run already downloaded, so the
  // /update page keeps serving it after a relaunch.
  version_parts best;
  bool have_best = false;
  for (const auto& dir : fs::directory_iterator(root, ec)) {
    if (!dir.is_directory(ec)) continue;
    const std::string vname = dir.path().filename().string();
    version_parts vp;
    if (!parse_version(vname, vp)) continue;
    if (have_best && compare_versions(vp, best) <= 0) continue;
    std::string pkg, cer;
    uint64_t pkg_size = 0;
    for (const auto& f : fs::directory_iterator(dir.path(), ec)) {
      if (!f.is_regular_file(ec)) continue;
      const std::string n = lower_ascii(f.path().filename().string());
      if (ends_with_str(n, ".msix")) {
        pkg = f.path().string();
        pkg_size = (uint64_t)f.file_size(ec);
      } else if (ends_with_str(n, ".cer")) {
        cer = f.path().string();
      }
    }
    if (pkg.empty()) continue;
    best = vp;
    have_best = true;
    update_download_status s;
    s.state = update_download_state::ready;
    s.version = vname;
    s.done = s.total = pkg_size;
    std::lock_guard<std::mutex> lk(g_dl_mu);
    g_dl_status = s;
    g_dl_pkg_path = pkg;
    g_dl_cer_path = cer;
    g_dl_pkg_name = fs::path(pkg).filename().string();
  }
}

update_download_status update_download_get_status() {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  return g_dl_status;
}

std::string update_download_package_path() {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  return g_dl_status.state == update_download_state::ready ? g_dl_pkg_path
                                                           : std::string();
}

std::string update_download_cert_path() {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  return g_dl_status.state == update_download_state::ready ? g_dl_cer_path
                                                           : std::string();
}

std::string update_download_package_name() {
  std::lock_guard<std::mutex> lk(g_dl_mu);
  return g_dl_status.state == update_download_state::ready ? g_dl_pkg_name
                                                           : std::string();
}

bool update_download_start(const release_info& rel) {
  bool edge;
  std::string root;
  {
    std::lock_guard<std::mutex> lk(g_dl_mu);
    edge = g_dl_edge;
    root = g_dl_root;
  }
  release_asset pkg, cer;
  const bool have_pkg = select_update_assets(rel, edge, pkg, cer);
  const bool have_cer = have_pkg && !cer.url.empty();
  if (!have_pkg) {
    dl_fail(rel.version, "release has no package for this edition");
    return false;
  }
  if (root.empty()) {
    dl_fail(rel.version, "download not initialized");
    return false;
  }
  if (g_dl_running.exchange(true)) return false;
  {
    update_download_status s;
    s.state = update_download_state::downloading;
    s.version = rel.version;
    s.total = pkg.size + (have_cer ? cer.size : 0);
    dl_store(s);
  }
#if defined(_WIN32)
  const uint64_t total = pkg.size + (have_cer ? cer.size : 0);
  std::thread([rel, pkg, cer, have_cer, root, total]() {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::path(root) / rel.version;
    fs::create_directories(dir, ec);
    auto fetch = [&](const release_asset& a, const fs::path& dest,
                     uint64_t base) -> bool {
      try {
        using namespace winrt::Windows::Web::Http;
        using namespace winrt::Windows::Storage::Streams;
        HttpClient http;
        HttpRequestMessage req(
            HttpMethod::Get(),
            winrt::Windows::Foundation::Uri(winrt::to_hstring(a.url)));
        req.Headers().Append(L"User-Agent", L"Tiramisu-Updater");
        auto resp = http
                        .SendRequestAsync(req, HttpCompletionOption::
                                                   ResponseHeadersRead)
                        .get();
        if (!resp.IsSuccessStatusCode()) return false;
        auto stream = resp.Content().ReadAsInputStreamAsync().get();
        DataReader reader(stream);
        reader.InputStreamOptions(InputStreamOptions::Partial);
        const fs::path part = dest.string() + ".part";
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        uint64_t got = 0;
        while (true) {
          const uint32_t loaded = reader.LoadAsync(1u << 20).get();
          if (loaded == 0) break;
          std::vector<uint8_t> chunk(loaded);
          reader.ReadBytes(chunk);
          out.write(reinterpret_cast<const char*>(chunk.data()), loaded);
          if (!out) return false;
          got += loaded;
          dl_progress(base + got, total);
        }
        out.close();
        std::error_code fec;
        if (a.size != 0 && got != a.size) {
          fs::remove(part, fec);
          return false;
        }
        fs::remove(dest, fec);
        fs::rename(part, dest, fec);
        return !fec;
      } catch (...) {
        return false;
      }
    };
    const fs::path pkg_dest = dir / pkg.name;
    if (!fetch(pkg, pkg_dest, 0)) {
      dl_fail(rel.version, "package download failed");
      return;
    }
    std::string cer_path;
    if (have_cer) {
      const fs::path cer_dest = dir / cer.name;
      if (fetch(cer, cer_dest, pkg.size)) cer_path = cer_dest.string();
    }
    {
      std::lock_guard<std::mutex> lk(g_dl_mu);
      g_dl_pkg_path = pkg_dest.string();
      g_dl_cer_path = cer_path;
      g_dl_pkg_name = pkg.name;
      g_dl_status.state = update_download_state::ready;
      g_dl_status.done = g_dl_status.total;
      g_dl_status.error.clear();
    }
    g_dl_running = false;
    char msg[256];
    snprintf(msg, sizeof(msg),
             "update-download: ready version=%s package=%s",
             rel.version.c_str(), pkg.name.c_str());
    log_line(msg);
  }).detach();
  return true;
#else
  dl_fail(rel.version, "unsupported on this platform");
  return false;
#endif
}

}  // namespace longan
