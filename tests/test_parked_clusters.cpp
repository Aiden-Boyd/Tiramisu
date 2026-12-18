#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "../src/host/crash_report.h"
#include "../src/host/telemetry.h"
#include "../src/trt/bridge_ntdll.h"
#include "../src/trt/trt.h"

extern "C" {
int TRT_STDCALL trt_CloseHandle(void* h);
u32 TRT_STDCALL trt_GetLastError(void);
void TRT_STDCALL trt_SetLastError(u32 e);
void TRT_STDCALL trt_OutputDebugStringA(const char* s);
}

namespace {
int g_pass = 0;
int g_fail = 0;
std::vector<std::string>* g_logs = nullptr;

void capture_log(const char* s) {
  if (g_logs && s) g_logs->emplace_back(s);
}

void check(bool cond, const char* msg) {
  if (cond) {
    ++g_pass;
  } else {
    ++g_fail;
    fprintf(stderr, "FAIL: %s\n", msg);
  }
}

std::string read_all_queued(const std::filesystem::path& root) {
  std::string all;
  if (!std::filesystem::exists(root)) return all;
  for (const auto& e : std::filesystem::recursive_directory_iterator(root)) {
    if (!e.is_regular_file()) continue;
    const auto name = e.path().filename().string();
    if (name.find(".json") == std::string::npos) continue;
    FILE* f = fopen(e.path().c_str(), "rb");
    if (!f) continue;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string buf(sz > 0 ? static_cast<size_t>(sz) : 0, '\0');
    if (sz > 0) (void)fread(buf.data(), 1, static_cast<size_t>(sz), f);
    fclose(f);
    all += buf;
    all += '\n';
  }
  return all;
}
}  // namespace

int main() {
  trt_backend boot_be{};
  boot_be.log = &capture_log;
  trt_bridge_boot(&boot_be);
  trt_bridge_register_kernel32();

  // ---- 1. Cluster 1: 0xc0000008 invalid handle guards + kernel32legacy routing ----
  {
    trt_SetLastError(0);
    check(trt_CloseHandle(nullptr) == 0 && trt_GetLastError() == 6u,
          "c1: CloseHandle(NULL) returns 0 with ERROR_INVALID_HANDLE");
    trt_SetLastError(0);
    check(trt_CloseHandle(reinterpret_cast<void*>(static_cast<uintptr_t>(-1))) == 0 &&
              trt_GetLastError() == 6u,
          "c1: CloseHandle(INVALID_HANDLE_VALUE) returns 0 with ERROR_INVALID_HANDLE");
    trt_SetLastError(0);
    check(trt_CloseHandle(reinterpret_cast<void*>(static_cast<uintptr_t>(0x77700001u))) == 0 &&
              trt_GetLastError() == 6u,
          "c1: CloseHandle(synthetic 0x777xxxxx) returns 0 with ERROR_INVALID_HANDLE");
    using nt_close_fn = u32(TRT_GUEST_ABI*)(void*);
    auto fn_nt_close = reinterpret_cast<nt_close_fn>(
        trt_resolve_module(nullptr, "ntdll.dll", "NtClose", 0));
    check(fn_nt_close != nullptr, "c1: ntdll.dll!NtClose resolves");
    if (fn_nt_close) {
      check(fn_nt_close(nullptr) == 0xC0000008u,
            "c1: NtClose(NULL) returns STATUS_INVALID_HANDLE without raising");
      check(fn_nt_close(reinterpret_cast<void*>(static_cast<uintptr_t>(-1))) == 0xC0000008u,
            "c1: NtClose(-1) returns STATUS_INVALID_HANDLE without raising");
    }
    void* k32_legacy_close = trt_resolve_module(nullptr, "kernel32legacy.dll", "CloseHandle", 0);
    check(k32_legacy_close == reinterpret_cast<void*>(&trt_CloseHandle),
          "c1: kernel32legacy.dll!CloseHandle routes to handle-guarded trt_CloseHandle");
  }

  // ---- 2. Cluster 2: WINMM mciGetErrorStringA/W already resolved & working ----
  {
    using mci_a_fn = u32(TRT_GUEST_ABI*)(u32, char*, u32);
    auto fn = reinterpret_cast<mci_a_fn>(
        trt_resolve_module(nullptr, "WINMM.dll", "mciGetErrorStringA", 0));
    check(fn != nullptr, "c2: WINMM.dll!mciGetErrorStringA resolves");
    if (fn) {
      char buf[128] = {};
      check(fn(261u, buf, sizeof(buf)) != 0 && buf[0] != '\0',
            "c2: mciGetErrorStringA(261) returns non-empty error string");
      check(fn(0xdeadbeefu, buf, sizeof(buf)) == 0,
            "c2: mciGetErrorStringA(unknown) returns FALSE");
    }
  }

  // ---- 3. Cluster 3: Detail-free host_fault / guest_fault + backtrace + v1/v2 fault detail ----
  const auto tmp = std::filesystem::temp_directory_path() / "tiramisu_test_parked_clusters";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);
  const std::string state = tmp.string();

  {
    // v2 round-trip with fault_module, fault_offset, and frames
    longan::launch_fault_detail w{};
    w.code = 0xC0000005u;
    w.addr = 0x7ff612345678ull;
    w.tid = 4242u;
    snprintf(w.fault_module, sizeof(w.fault_module), "[HOST] tiramisu.exe");
    snprintf(w.fault_offset, sizeof(w.fault_offset), "0x5678");
    w.frame_count = 2;
    snprintf(w.frames[0], sizeof(w.frames[0]), "tiramisu.exe+0x5678");
    snprintf(w.frames[1], sizeof(w.frames[1]), "UnityPlayer.dll+0x1234");
    check(longan::launch_fault_detail_write(state, w), "c3: launch_fault_detail v2 write");
    longan::launch_fault_detail r{};
    check(longan::launch_fault_detail_read(state, &r), "c3: launch_fault_detail v2 read");
    check(r.code == w.code && r.addr == w.addr && r.tid == w.tid &&
              std::string(r.fault_module) == "[HOST] tiramisu.exe" &&
              std::string(r.fault_offset) == "0x5678" &&
              r.frame_count == 2 &&
              std::string(r.frames[0]) == "tiramisu.exe+0x5678" &&
              std::string(r.frames[1]) == "UnityPlayer.dll+0x1234",
          "c3: launch_fault_detail v2 fields preserved");

    // Legacy v1 backwards compatibility (20-byte magic 0x31444654)
    const auto v1path = tmp / "launch-fault-detail.bin";
    FILE* f = fopen(v1path.c_str(), "wb");
    const uint32_t v1[5] = {0x31444654u, 0xC0000005u, 0x89abcdefu, 0x00007ff6u, 99u};
    fwrite(v1, sizeof(v1), 1, f);
    fclose(f);
    longan::launch_fault_detail r1{};
    check(longan::launch_fault_detail_read(state, &r1), "c3: legacy v1 launch_fault_detail reads cleanly");
    check(r1.code == 0xC0000005u && r1.addr == 0x00007ff689abcdefull && r1.tid == 99u &&
              r1.fault_module[0] == '\0' && r1.frame_count == 0,
          "c3: legacy v1 fields decoded with empty module/frames");
  }

  {
    // telemetry_record_launch: fault_code present even with empty fault_module + backtrace serialized
    longan::telemetry_begin_session("WebfishingTest", "webfishing.exe");
    longan::telemetry_launch_input in{};
    in.phase = longan::launch_phase::native_entry;
    in.outcome = longan::launch_outcome::guest_fault;
    in.code = 0xC0000005u;
    in.backtrace = {"ntdll.dll+0x1642aa", "tiramisu.exe+0x1234"};
    check(longan::telemetry_record_launch(state, true, in),
          "c3: telemetry_record_launch(guest_fault, empty module) queued");
    const std::string q = read_all_queued(tmp);
    check(q.find("\"fault_code\":\"0xc0000005\"") != std::string::npos,
          "c3: guest_fault with empty fault_module still emits fault_code");
    check(q.find("\"backtrace\":[\"ntdll.dll+0x1642aa\",\"tiramisu.exe+0x1234\"]") !=
              std::string::npos,
          "c3: launch record serializes backtrace when provided");
  }

  {
    // host_fault with backtrace
    longan::telemetry_purge_queue(state);
    longan::telemetry_begin_session("HalfLifeTest", "hl.exe");
    longan::telemetry_launch_input in{};
    in.phase = longan::launch_phase::x86_execution;
    in.outcome = longan::launch_outcome::host_fault;
    in.code = 0xC0000005u;
    in.fault_module = "[HOST] tiramisu.exe";
    in.fault_offset = "0x6988e4";
    in.backtrace = {"tiramisu.exe+0x6988e4", "tiramisu.exe+0x1000"};
    check(longan::telemetry_record_launch(state, true, in),
          "c3: telemetry_record_launch(host_fault) queued");
    const std::string q = read_all_queued(tmp);
    check(q.find("\"outcome\":\"host_fault\"") != std::string::npos &&
              q.find("\"backtrace\":[\"tiramisu.exe+0x6988e4\",\"tiramisu.exe+0x1000\"]") !=
                  std::string::npos,
          "c3: host_fault launch record carries backtrace");
  }

  // ---- 4. Cluster 4: Code-1 exit instrumentation (guest-dbg + exit-diag -> last_events) ----
  {
    longan::telemetry_purge_queue(state);
    trt_telemetry_reset_guest_dbg();
    trt_OutputDebugStringA("Fatal:\nmissing shader.bin\r\n");
    check(std::string(trt_telemetry_last_guest_dbg()) == "Fatal: missing shader.bin",
          "c4: OutputDebugStringA sanitizes and stores last guest debug line");

    longan::telemetry_begin_session("Code1Test", "game.exe");
    longan::telemetry_observe_log("exit-diag: code=0 err=0 api=ExitProcess");
    longan::telemetry_observe_log("exit-diag: code=1 err=2 dbg=Fatal: missing shader.bin");
    const auto evs = longan::telemetry_session_last_events();
    bool has_code1 = false;
    bool has_code0 = false;
    for (const auto& e : evs) {
      if (e.find("exit:code=1 err=2 dbg=Fatal: missing shader.bin") != std::string::npos) has_code1 = true;
      if (e.find("exit:code=0") != std::string::npos) has_code0 = true;
    }
    check(has_code1 && !has_code0,
          "c4: exit-diag non-zero captured in last_events; code=0 ignored");
  }

  // ---- 5. Cluster 5: Mono 0xe0000001 enhanced diagnostics (count=0, flags, err, api, dbg) ----
  {
    std::vector<std::string> logs;
    g_logs = &logs;
    trt_telemetry_reset_guest_dbg();
    trt_OutputDebugStringA("GC VirtualAlloc reserve failed");
    trt_SetLastError(8u);  // ERROR_NOT_ENOUGH_MEMORY
    trt_mono_log_unhandled_ex(1u, nullptr, 0u);

    bool found_unreadable = false;
    bool found_dbg = false;
    longan::telemetry_begin_session("MonoTest", "Lethal Company.exe");
    for (const auto& l : logs) {
      longan::telemetry_observe_log(l.c_str());
      if (l.find("mono: unhandled exception (object unreadable at 0x0) n=0 f=0x1 err=8") !=
          std::string::npos)
        found_unreadable = true;
      if (l.find("mono: unhandled dbg: GC VirtualAlloc reserve failed") != std::string::npos)
        found_dbg = true;
    }
    check(found_unreadable, "c5: Mono 0xe0000001 count=0 logs n=0, flags, err, and api");
    check(found_dbg, "c5: Mono 0xe0000001 logs last guest debug string");

    const auto evs = longan::telemetry_session_last_events();
    bool ev_mono = false, ev_dbg = false;
    for (const auto& e : evs) {
      if (e.find("mono:(object unreadable at 0x0) n=0 f=0x1 err=8") != std::string::npos) ev_mono = true;
      if (e.find("monodbg:GC VirtualAlloc reserve failed") != std::string::npos) ev_dbg = true;
    }
    check(ev_mono && ev_dbg,
          "c5: Both mono diagnostic and monodbg lines captured in telemetry last_events");

    // Backwards-compatibility check for existing test_telemetry_fixes assertion
    logs.clear();
    const u64 args1[1] = {0x1234ull};
    trt_mono_log_unhandled(args1, 1);
    bool compat = false;
    for (const auto& l : logs) {
      if (l.find("mono: unhandled exception (object unreadable at 0x1234)") != std::string::npos)
        compat = true;
    }
    check(compat, "c5: trt_mono_log_unhandled preserves existing unreadable-object prefix");
    g_logs = nullptr;
  }

  std::filesystem::remove_all(tmp);
  printf("test_parked_clusters: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
