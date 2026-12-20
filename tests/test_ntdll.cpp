// tiramisu/tests/test_ntdll.cpp
// The ntdll native surface (work-order item 16 / spec 1K): a guest PE64
// opens and reads a host-written file through NtCreateFile/NtReadFile on the
// VFS, round-trips a write, exercises the Nt event surface (which must share
// kernel32's sync objects), writes PASS/FAIL lines to C:\results.txt, and
// finally calls RaiseFailFastException — honored via the boot exit trap
// (longjmp back here), the same fatal path ExitProcess uses.
#include "../src/trt/trt.h"
#include "../src/trt/x86_cpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <thread>
#include <atomic>

extern "C" {
int trt_bridge_register_kernel32(void);
int trt_bridge_register_ntdll(void);
int trt_bridge_register_xinput(void);
u32 x86_dispatch_import(x86_context*, int, const char*, const char*, int*, int*);
}

namespace {

struct extent { void* base; size_t len; };
extent g_extents[16];
int g_extent_count = 0;

void* linux_alloc(size_t bytes, u64 preferred_base) {
  void* p = nullptr;
  if (preferred_base) {
    // ASan's shadow gap swallows the guest's usual preferred bases
    // (0x140000000 is INSIDE it — measured "unknown-crash" false positives):
    // under sanitizers, let the kernel pick and let the loader relocate.
#if defined(__SANITIZE_ADDRESS__) || (defined(__has_feature) && \
    (defined(__clang__) && __has_feature(address_sanitizer)))
    const uintptr_t gap_lo = 0x00008fff7000ull, gap_hi = 0x02008fff6fffull;
    if (preferred_base >= gap_lo && preferred_base <= gap_hi) preferred_base = 0;
#endif
    if (preferred_base)
      p = mmap((void*)(uintptr_t)preferred_base, bytes, PROT_READ | PROT_WRITE,
               MAP_FIXED_NOREPLACE | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  }
  if (!p || p == MAP_FAILED)
    p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return nullptr;
  if (g_extent_count < 16) {
    g_extents[g_extent_count].base = p;
    g_extents[g_extent_count].len = bytes;
    ++g_extent_count;
  }
  return p;
}
int linux_protect(void* base, size_t bytes, unsigned prot) {
  int p = 0;
  if (prot & TRT_PROT_R) p |= PROT_READ;
  if (prot & TRT_PROT_W) p |= PROT_WRITE;
  if (prot & TRT_PROT_X) p |= PROT_EXEC;
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  const uintptr_t b = (uintptr_t)base & ~(uintptr_t)(page - 1);
  const size_t len = ((uintptr_t)base + bytes - b + page - 1) & ~(uintptr_t)(page - 1);
  return mprotect((void*)b, len, p);
}
void linux_release(void* base, size_t) {
  for (int i = 0; i < g_extent_count; ++i)
    if (g_extents[i].base == base) {
      munmap(base, g_extents[i].len);
      g_extents[i].base = nullptr;
      return;
    }
}
void linux_log(const char* line) { printf("  [trt] %s\n", line); }

u8* read_file(const char* path, size_t* size) {
  FILE* f = fopen(path, "rb");
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  const long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  u8* buf = (u8*)malloc((size_t)n);
  const size_t got = fread(buf, 1, (size_t)n, f);
  fclose(f);
  *size = got;
  return buf;
}

// call a Win64 guest: shadow space + rcx/rdx/r8, result in rax
u64 win64_call(void* fn, u64 a, u64 b, u64 c) {
  u64 args[3] = {a, b, c};
  u64 ret;
  asm volatile(
    "movq %[a0], %%rcx\n"
    "movq %[a1], %%rdx\n"
    "movq %[a2], %%r8\n"
    "subq $48, %%rsp\n"
    "call *%[fn]\n"
    "addq $48, %%rsp\n"
    : "=a"(ret)
    : [a0] "m"(args[0]), [a1] "m"(args[1]), [a2] "m"(args[2]),
      [fn] "r"(fn)
    : "rcx", "rdx", "r8", "r9", "r10", "r11",
      "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "memory", "cc");
  return ret;
}

int failures = 0;
#define CHECK(cond, msg)                                             \
  do {                                                               \
    if (cond) printf("  PASS %s\n", msg);                            \
    else { printf("  FAIL %s\n", msg); ++failures; }                 \
  } while (0)

// ---- fail-fast trap: RaiseFailFastException must longjmp back here, the
// same way the offline boot harness catches ExitProcess ----
jmp_buf g_ff_back;
volatile int g_ff_trapped = 0;
volatile int g_ff_code = -1;

void ff_trap(int code) {
  g_ff_trapped = 1;
  g_ff_code = code;
  longjmp(g_ff_back, 1);
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc < 2) {
    printf("usage: test_ntdll <guest.exe>\n");
    return 2;
  }

  printf("tiramisu ntdll native surface test — %s\n", argv[1]);

  trt_backend be{&linux_alloc, &linux_protect, &linux_release, &linux_log,
                 nullptr};
  trt_bridge_boot(&be);
  trt_bridge_register_kernel32();
  trt_bridge_register_ntdll();

  // VFS: C:\ -> scratch drive_c, Z:\ -> the test's own dir
  char drive_c[] = "/tmp/tiramisu-ntdll.XXXXXX";
  mkdtemp(drive_c);
  char exe_dir[512];
  snprintf(exe_dir, sizeof(exe_dir), "%s", argv[1]);
  *(strrchr(exe_dir, '/')) = 0;
  trt_vfs_mount("c:", drive_c);
  trt_vfs_mount("z:", exe_dir);
  trt_bridge_set_exe_path("Z:\\guest_ntdll.exe");

  // the probe file the guest must read through NtCreateFile/NtReadFile:
  // 32 bytes, byte i == 0x40 + i
  {
    std::string probe = std::string(drive_c) + "/ntprobe.txt";
    FILE* pf = fopen(probe.c_str(), "wb");
    if (!pf) { printf("cannot write probe file\n"); return 2; }
    for (u32 i = 0; i < 32; ++i) fputc((int)(0x40u + i), pf);
    fclose(pf);
  }

  {
    const std::string asset_dir = std::string(drive_c) + "/assets";
    CHECK(mkdir(asset_dir.c_str(), 0700) == 0, "create directory fixture");
    for (const char* name : {"Level1.pak", "Level2.PAK", "notes.txt"}) {
      if (FILE* file = fopen((asset_dir + "/" + name).c_str(), "wb")) {
        fwrite("asset", 1, 5, file);
        fclose(file);
      }
    }

    struct unicode { u16 length, max; const char16_t* text; };
    struct attributes { u32 length; void* root; unicode* path; u32 flags; void* sd; void* qos; };
    struct io_status { u64 status, info; };
    using open_fn = u32 (TRT_GUEST_ABI *)(void**, u32, void*, void*, u32, u32);
    using query_fn = u32 (TRT_GUEST_ABI *)(void*, void*, void*, void*, void*,
                                            void*, u32, u32, u8, const void*, u8);
    using query_ex_fn = u32 (TRT_GUEST_ABI *)(void*, void*, void*, void*, void*,
                                               void*, u32, u32, u32, const void*);
    using close_fn = u32 (TRT_GUEST_ABI *)(void*);
    const auto open = (open_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtOpenFile", 0);
    const auto query = (query_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtQueryDirectoryFile", 0);
    const auto query_ex = (query_ex_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtQueryDirectoryFileEx", 0);
    const auto close = (close_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtClose", 0);
    CHECK(open && query && query_ex && close, "NT directory entry points resolve");
    if (open && query && query_ex && close) {
      unicode path{18, 20, u"C:\\assets"};
      attributes oa{sizeof(attributes), nullptr, &path, 0, nullptr, nullptr};
      io_status ios{};
      void* handle = nullptr;
      CHECK(open(&handle, 1, &oa, &ios, 7, 1) == 0 && handle && ios.status == 0,
            "NtOpenFile opens a mounted directory");
      if (handle) {
        unicode filter{10, 12, u"*.pak"};
        unicode ignored{18, 20, u"notes.txt"};
        alignas(u64) u8 buf[224]{};
        const auto read32 = [&](size_t offset) {
          u32 value;
          memcpy(&value, buf + offset, sizeof(value));
          return value;
        };
        const auto read64 = [&](size_t offset) {
          u64 value;
          memcpy(&value, buf + offset, sizeof(value));
          return value;
        };
        const auto call = [&](u32 length, u32 cls, u8 single, const unicode* mask, u8 restart) {
          return query(handle, nullptr, nullptr, nullptr, &ios, buf, length, cls,
                       single, mask, restart);
        };
        CHECK(call(19, 12, 0, &filter, 0) == 0x80000005u &&
                  ios.info == 18 && read32(8) == 20,
              "short buffer reports partial UTF-16 filename and full filename length");
        CHECK(call(sizeof(buf), 12, 0, &ignored, 0) == 0 && ios.info == 64 &&
                  read32(0) == 32 && read32(32) == 0 &&
                  read32(8) == 20 && read32(40) == 20,
              "directory query resumes with the first wildcard and packs two linked names");
        const std::u16string first((const char16_t*)(buf + 12), 10);
        const std::u16string second((const char16_t*)(buf + 44), 10);
        CHECK((first == u"Level1.pak" && second == u"Level2.PAK") ||
                  (first == u"Level2.PAK" && second == u"Level1.pak"),
              "directory results contain the two real mixed-case asset names");
        CHECK(call(sizeof(buf), 12, 0, nullptr, 0) == 0x80000006u && !ios.info,
              "directory exhaustion reports STATUS_NO_MORE_FILES");
        CHECK(query_ex(handle, nullptr, nullptr, nullptr, &ios, buf, sizeof(buf),
                       3, 3, nullptr) == 0 && read32(0) == 0 &&
                  read32(60) == 20 && read64(40) == 5 && ios.info == 114,
              "Ex restart and single-entry flags return file size and a full name");
        CHECK(close(handle) == 0, "NtClose releases the directory cursor");
        CHECK(call(sizeof(buf), 12, 0, nullptr, 0) == 0xC0000008u,
              "closed directory handle reports STATUS_INVALID_HANDLE");
      }
    }
    if (close) {
      x86_context cpu{};
      x86_cpu_init(&cpu);
      constexpr u32 guest = 0x00030000;
      x86_mem_commit(&cpu, guest, 4096);
      cpu.regs.esp = guest;
      const auto call32 = [&](const char* symbol, std::initializer_list<u32> args) {
        u32 index = 1;
        for (const u32 arg : args) x86_mem_write32(&cpu, guest + 4 * index++, arg);
        int nargs = 0, cdecl_call = 0;
        return x86_dispatch_import(&cpu, -1, "ntdll", symbol, &nargs, &cdecl_call);
      };
      const auto write = [&](u32 offset, u32 value) {
        x86_mem_write32(&cpu, guest + offset, value);
      };
      const auto read = [&](u32 offset) { return x86_mem_read32(&cpu, guest + offset); };
      write(88, 0x11223344);
      write(96, 24);
      write(104, guest + 128);
      write(128, (20u << 16) | 18);
      write(132, guest + 144);
      memcpy(cpu.mem.base + guest + 144, u"C:\\assets", 20);
      const auto open_status = call32("NtOpenFile", {guest + 76, 1, guest + 96, guest + 80, 7, 1});
      CHECK(open_status == 0 && read(76) && read(80) == 0 && read(88) == 0x11223344,
            "PE32 NtOpenFile returns a 32-bit handle and an eight-byte status block");
      if (open_status == 0 && read(76)) {
        write(168, (12u << 16) | 10);
        write(172, guest + 176);
        memcpy(cpu.mem.base + guest + 176, u"*.pak", 12);
        CHECK(call32("NtQueryDirectoryFileEx", {read(76), 0, 0, 0, guest + 80,
                  guest + 192, 64, 12, 2, guest + 168}) == 0 &&
                  read(80) == 0 && read(84) == 32 && read(88) == 0x11223344 &&
                  read(200) == 20,
              "PE32 NtQueryDirectoryFileEx returns a real filename without touching adjacent guest memory");
        close((void*)(uintptr_t)read(76));
      }
      x86_mem_free(&cpu);
    }
    for (const char* name : {"Level1.pak", "Level2.PAK", "notes.txt"})
      unlink((asset_dir + "/" + name).c_str());
    rmdir(asset_dir.c_str());
  }

  size_t size = 0;
  u8* file = read_file(argv[1], &size);
  if (!file) { printf("cannot read %s\n", argv[1]); return 2; }

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (kernel32+ntdll bound)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s\n", trt_errstr(rc));
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");

  // RaiseFailFastException is called LAST by the guest: arm the trap, run,
  // and expect the longjmp — a normal return means fail-fast was ignored.
  // The guest's return value never reaches the host in that flow, so the
  // guest writes "BITS 0x????????\n" into results.txt before the fail-fast.
  trt_boot_exit_trap = &ff_trap;
  u64 ret = 0;
  if (setjmp(g_ff_back) == 0) {
    ret = win64_call(img->base + img->entry_rva, 0, 0, 0);
  }
  trt_boot_exit_trap = nullptr;

  CHECK(g_ff_trapped == 1,
        "RaiseFailFastException -> fail-fast honored (exit trap fired)");
  CHECK(g_ff_code == 0x09, "fail-fast exit code 0x09 (0xC0000409 low byte)");
  if (g_ff_trapped != 1) {
    char d[96];
    snprintf(d, sizeof(d), "guest RETURNED 0x%08llx (fail-fast ignored!)",
             (unsigned long long)ret);
    CHECK((ret & 0x80000000u) == 0, d);
  }

  // the guest wrote PASS/FAIL lines through the VFS — verify ON DISK
  std::string res_path = std::string(drive_c) + "/results.txt";
  FILE* rf = fopen(res_path.c_str(), "rb");
  CHECK(rf != nullptr, "guest created C:\\results.txt through the VFS");
  if (rf) {
    fseek(rf, 0, SEEK_END);
    const long n = ftell(rf);
    fseek(rf, 0, SEEK_SET);
    std::string text((size_t)n, 0);
    const size_t got = fread(&text[0], 1, (size_t)n, rf);
    fclose(rf);
    text.resize(got);

    // recover the guest's verdict bitmask ("BITS 0x????????\n")
    u32 bits = 0;
    const size_t bp = text.find("BITS 0x");
    if (bp != std::string::npos && bp + 7 + 8 <= text.size()) {
      for (int i = 0; i < 8; ++i) {
        const char c = text[bp + 7 + i];
        const u32 v = (c >= '0' && c <= '9') ? (u32)(c - '0')
                                            : (u32)(c - 'A' + 10);
        bits = (bits << 4) | (v & 0xFu);
      }
    }
    printf("  guest bits (from results.txt): 0x%08x (want 0x00001fff)\n",
           bits);
    CHECK(bits == 0x1FFFu, "guest bitmask exact-match (all ntdll checks)");

    CHECK(bits & 0x0001u, "NtCreateFile(\\??\\C:\\ntprobe.txt FILE_OPEN) -> STATUS_SUCCESS");
    CHECK(bits & 0x0002u, "NtReadFile -> exact host-written bytes, IOSB info=32");
    CHECK(bits & 0x0004u, "NtReadFile at EOF -> STATUS_END_OF_FILE");
    CHECK(bits & 0x0008u, "NtClose -> STATUS_SUCCESS");
    CHECK(bits & 0x0010u, "NtCreateFile FILE_CREATE existing -> STATUS_OBJECT_NAME_COLLISION");
    CHECK(bits & 0x0020u, "NtCreateFile FILE_OPEN missing -> STATUS_OBJECT_NAME_NOT_FOUND");
    CHECK(bits & 0x0040u, "NtCreateFile+NtWriteFile+NtReadFile round-trip");
    CHECK(bits & 0x0080u, "NtQueryInformationFile(FileStandardInformation) on Nt handle");
    CHECK(bits & 0x0100u, "NtCreateEvent (nameless) -> STATUS_SUCCESS");
    CHECK(bits & 0x0200u, "NtWaitForSingleObject 50ms unsignaled -> STATUS_TIMEOUT");
    CHECK(bits & 0x0400u, "NtSetEvent -> previous state 0, wait then succeeds");
    CHECK(bits & 0x0800u, "NtSignalAndWaitForSingleObject -> STATUS_SUCCESS");
    CHECK(bits & 0x1000u, "NtWaitForSingleObject bad handle -> STATUS_INVALID_HANDLE");

    static const char* k_lines[] = {
        "nt-create-open",   "nt-read-bytes",    "nt-read-eof",
        "nt-query-std-info", "nt-close",        "nt-create-collision",
        "nt-create-missing", "nt-write-roundtrip", "nt-create-event",
        "nt-wait-timeout",  "nt-set-event",     "nt-signal-and-wait",
        "nt-wait-bad-handle",
    };
    for (const char* name : k_lines) {
      std::string want = std::string("PASS ") + name + "\n";
      char d[128];
      snprintf(d, sizeof(d), "results.txt: PASS %s", name);
      CHECK(text.find(want) != std::string::npos, d);
    }
    CHECK(text.find("FAIL ") == std::string::npos,
          "results.txt: zero FAIL lines");
    CHECK(text.find("DONE\n") != std::string::npos,
          "results.txt: DONE written before the fail-fast");
  }

  trt_unmap(&be, img);
  free(file);

  // ---- Host-side module-table checks for NtQuery*, SetFileCompletion*, XInputGetStateEx
  trt_bridge_register_xinput();
  typedef u32(TRT_GUEST_ABI * nt_qsys_fn)(u32, void*, u32, u32*);
  typedef u32(TRT_GUEST_ABI * nt_qproc_fn)(void*, u32, void*, u32, u32*);
  typedef u32(TRT_GUEST_ABI * nt_qvm_fn)(void*, const void*, u32, void*, u64, u64*);
  typedef int(TRT_STDCALL * set_fcnm_fn)(void*, u8);
  typedef void*(TRT_STDCALL * valloc_fn)(void*, u64, u32, u32);
  typedef int(TRT_STDCALL * vfree_fn)(void*, u64, u32);

  auto* qsys = (nt_qsys_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtQuerySystemInformation", 0);
  auto* qproc = (nt_qproc_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtQueryInformationProcess", 0);
  auto* qvm = (nt_qvm_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtQueryVirtualMemory", 0);
  auto* fcnm = (set_fcnm_fn)trt_resolve_module(nullptr, "kernel32.dll", "SetFileCompletionNotificationModes", 0);
  auto* va_fn = (valloc_fn)trt_resolve_module(nullptr, "kernel32.dll", "VirtualAlloc", 0);
  auto* vf_fn = (vfree_fn)trt_resolve_module(nullptr, "kernel32.dll", "VirtualFree", 0);
  CHECK(qsys && qproc && qvm, "NtQuerySystem/Process/VirtualMemory registered in ntdll.dll");
  CHECK(fcnm != nullptr, "SetFileCompletionNotificationModes registered in kernel32.dll");
  CHECK(trt_resolve_module(nullptr, "xinput1_4.dll", "XInputGetStateEx", 0) != nullptr &&
            trt_resolve_module(nullptr, "xinput1_3.dll", "#100", 0) != nullptr &&
            trt_resolve_module(nullptr, "xinput1_4.dll", "#101", 0) != nullptr &&
            trt_resolve_module(nullptr, "xinput1_4.dll", "#108", 0) != nullptr &&
            trt_resolve_module(nullptr, "xinput1_4.dll", "XInputGetBaseBusInformation", 0) != nullptr,
        "XInputGetStateEx + #100/#101/#108 registered in xinput");

  if (qsys) {
    u8 sbi[64]{};
    u32 rlen = 0;
    CHECK(qsys(0, sbi, sizeof(sbi), &rlen) == 0 && rlen == 64 && *(u32*)(sbi + 8) == 4096u,
          "NtQuerySystemInformation(SystemBasicInformation) -> page_size=4096");
    u32 need = 0;
    CHECK(qsys(73, nullptr, 0, &need) == 0xC0000004u && need > 0,
          "NtQuerySystemInformation(LogicalProcInfo, 0) -> STATUS_INFO_LENGTH_MISMATCH + need");
    u8 lpi[64]{};
    CHECK(qsys(73, lpi, need, &rlen) == 0 && *(u64*)lpi != 0,
          "NtQuerySystemInformation(LogicalProcInfo) -> non-zero mask");
    CHECK(qsys(9999, sbi, sizeof(sbi), &rlen) == 0xC0000002u,
          "NtQuerySystemInformation(unknown) -> STATUS_NOT_IMPLEMENTED");
  }
  if (qproc) {
    u64 dbg_port = 0xDEADBEEFULL;
    u32 rlen = 0;
    CHECK(qproc(nullptr, 7, &dbg_port, sizeof(dbg_port), &rlen) == 0 && dbg_port == 0,
          "NtQueryInformationProcess(DebugPort) -> 0");
    u64 dbg_obj = 1;
    CHECK(qproc(nullptr, 30, &dbg_obj, sizeof(dbg_obj), &rlen) == 0xC0000353u && dbg_obj == 0,
          "NtQueryInformationProcess(DebugObjectHandle) -> STATUS_PORT_NOT_SET");
    u32 dbg_flags = 0;
    CHECK(qproc(nullptr, 31, &dbg_flags, sizeof(dbg_flags), &rlen) == 0 && dbg_flags == 1,
          "NtQueryInformationProcess(DebugFlags) -> 1");
    u8 img_buf[128]{};
    CHECK(qproc(nullptr, 43, img_buf, sizeof(img_buf), &rlen) == 0 && rlen > 16,
          "NtQueryInformationProcess(ImageFileNameWin32) -> Z:\\game.exe");
  }
  if (qvm && va_fn && vf_fn) {
    void* p = va_fn(nullptr, 4096, 0x3000u, 0x04u);
    u8 mbi[48]{};
    u64 rlen = 0;
    CHECK(p != nullptr && qvm(nullptr, p, 0, mbi, sizeof(mbi), &rlen) == 0 && rlen == 48,
          "NtQueryVirtualMemory(MemoryBasicInformation) on VirtualAlloc page");
    if (p) vf_fn(p, 0, 0x8000u);
  }
  if (fcnm) {
    // Real Windows semantics (the modes are STORED per handle since the
    // ok-stub became real): a REAL file handle accepts valid mode flags,
    // an unknown handle and null fail with ERROR_INVALID_HANDLE, and an
    // invalid flag combination fails with ERROR_INVALID_PARAMETER.
    typedef void*(TRT_STDCALL * create_file_fn)(const u16*, u32, u32, void*,
                                                u32, u32, void*);
    typedef int(TRT_STDCALL * close_handle_fn)(void*);
    typedef u32(TRT_STDCALL * get_last_err_fn)(void);
    auto* cf = (create_file_fn)trt_resolve_module(nullptr, "kernel32.dll",
                                                  "CreateFileW", 0);
    auto* ch = (close_handle_fn)trt_resolve_module(nullptr, "kernel32.dll",
                                                   "CloseHandle", 0);
    auto* gle = (get_last_err_fn)trt_resolve_module(nullptr, "kernel32.dll",
                                                    "GetLastError", 0);
    CHECK(fcnm(nullptr, 1) == 0,
          "SetFileCompletionNotificationModes(null) fails");
    CHECK(fcnm((void*)(uintptr_t)0x1234, 1) == 0 &&
              (gle ? gle() : 6u) == 6u,
          "SetFileCompletionNotificationModes(unknown handle) -> ERROR_INVALID_HANDLE");
    if (cf && ch) {
      const u16 skip_path[] = {L'c', L':', L'\\', L's', L'k', L'i', L'p',
                               L'.',  L't', L'x',  L't', 0};
      void* sf = cf(skip_path, 0x40000000u /*GENERIC_WRITE*/, 0, nullptr,
                    2 /*CREATE_ALWAYS*/, 0x80u, nullptr);
      CHECK(sf != nullptr, "skip-mode probe file created");
      CHECK(sf && fcnm(sf, 1) == 1,
            "real handle accepts FILE_SKIP_COMPLETION_PORT_ON_SUCCESS");
      CHECK(sf && fcnm(sf, 0x4) == 0 && (gle ? gle() : 87u) == 87u,
            "invalid flag combination -> ERROR_INVALID_PARAMETER");
      CHECK(sf && fcnm(sf, 0) == 1, "modes reset accepted");
      ch(sf);
    }
  }

  // ---- Strict handle isolation + Process32 + CompareObjectHandles checks
  {
    typedef u32(TRT_GUEST_ABI * nt_qobj_fn)(void*, u32, void*, u32, u32*);
    typedef u32(TRT_GUEST_ABI * nt_sobj_fn)(void*, u32, void*, u32);
    typedef int(TRT_STDCALL * cmp_hdl_fn)(void*, void*);
    typedef int(TRT_STDCALL * p32_fn)(void*, void*);

    auto* qobj = (nt_qobj_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtQueryObject", 0);
    auto* sobj = (nt_sobj_fn)trt_resolve_module(nullptr, "ntdll.dll", "NtSetInformationObject", 0);
    auto* cmph = (cmp_hdl_fn)trt_resolve_module(nullptr, "kernel32.dll", "CompareObjectHandles", 0);
    auto* p32f = (p32_fn)trt_resolve_module(nullptr, "kernel32.dll", "Process32FirstW", 0);
    CHECK(qobj && sobj && cmph && p32f,
          "NtQueryObject/NtSetInformationObject/CompareObjectHandles/Process32FirstW registered");
    if (qobj && sobj) {
      u32 rlen = 0;
      u8 info[32]{};
      void* fake_tag = (void*)(uintptr_t)0x5B001234u;
      void* bad_tag = (void*)(uintptr_t)0x1234u;
      CHECK(qobj(fake_tag, 4 /*ObjectHandleFlagInformation*/, info, 2, &rlen) == 0 && rlen == 2,
            "NtQueryObject(ObjectHandleFlagInformation) handles tagged Tiramisu handles safely");
      CHECK(qobj(bad_tag, 4, info, 2, &rlen) == 0xC0000008u,
            "NtQueryObject rejects arbitrary invalid handle with STATUS_INVALID_HANDLE");
      u8 flag_buf[2] = {1, 0};
      CHECK(sobj(fake_tag, 4, flag_buf, sizeof(flag_buf)) == 0 &&
                sobj(bad_tag, 4, flag_buf, sizeof(flag_buf)) == 0xC0000008u,
            "NtSetInformationObject isolates tagged vs invalid handles");
    }
    if (cmph) {
      void* h1 = (void*)(uintptr_t)0x77700001u;
      void* h2 = (void*)(uintptr_t)0x77700002u;
      CHECK(cmph(h1, h1) == 1 && cmph(h1, h2) == 0 &&
                cmph((void*)(uintptr_t)-1, (void*)(uintptr_t)-1) == 1,
            "CompareObjectHandles checks Tiramisu/pseudo handles without OS call");
    }
    if (p32f) {
      u8 pe32w[568]{};
      *(u32*)pe32w = sizeof(pe32w);
      CHECK(p32f((void*)(uintptr_t)0x1, pe32w) == 0,
            "Process32FirstW returns 0 safely instead of failing stub");
    }
  }


  // ---- Wine POSIX-to-MSIX ntdll completion suite (Lane 2) ----
  {
    auto res_nt = [](const char* name) {
      return trt_resolve_module(nullptr, "ntdll.dll", name, 0);
    };

    struct ustr_t { u16 len; u16 max_len; u32 pad; u16* buf; };
    struct oa_t { u32 len; u32 pad0; void* root; ustr_t* name; u32 attrs; u32 pad1; void* sd; void* qos; };
    struct iosb_t { u64 status; u64 info; };
    struct guid_t { u32 d1; u16 d2; u16 d3; u8 d4[8]; };

    typedef u32(TRT_GUEST_ABI *fn_close)(void*);
    typedef u32(TRT_GUEST_ABI *fn_create_ev)(void**, u32, void*, u32, u8);
    typedef u32(TRT_GUEST_ABI *fn_open_ev)(void**, u32, void*);
    typedef u32(TRT_GUEST_ABI *fn_set_ev)(void*, i32*);
    typedef u32(TRT_GUEST_ABI *fn_clear_ev)(void*);
    typedef u32(TRT_GUEST_ABI *fn_query_ev)(void*, u32, void*, u32, u32*);
    typedef u32(TRT_GUEST_ABI *fn_create_mut)(void**, u32, void*, u8);
    typedef u32(TRT_GUEST_ABI *fn_open_mut)(void**, u32, void*);
    typedef u32(TRT_GUEST_ABI *fn_rel_mut)(void*, i32*);
    typedef u32(TRT_GUEST_ABI *fn_create_sem)(void**, u32, void*, i32, i32);
    typedef u32(TRT_GUEST_ABI *fn_open_sem)(void**, u32, void*);
    typedef u32(TRT_GUEST_ABI *fn_rel_sem)(void*, i32, i32*);
    typedef u32(TRT_GUEST_ABI *fn_wait_one)(void*, u8, const i64*);
    typedef u32(TRT_GUEST_ABI *fn_wait_multi)(u32, void* const*, u32, u8, const i64*);

    auto* pClose = (fn_close)res_nt("ZwClose");
    auto* pCreateEv = (fn_create_ev)res_nt("ZwCreateEvent");
    auto* pOpenEv = (fn_open_ev)res_nt("NtOpenEvent");
    auto* pSetEv = (fn_set_ev)res_nt("ZwSetEvent");
    auto* pResetEv = (fn_set_ev)res_nt("NtResetEvent");
    auto* pClearEv = (fn_clear_ev)res_nt("NtClearEvent");
    auto* pPulseEv = (fn_set_ev)res_nt("NtPulseEvent");
    auto* pQueryEv = (fn_query_ev)res_nt("NtQueryEvent");
    auto* pCreateMut = (fn_create_mut)res_nt("NtCreateMutant");
    auto* pOpenMut = (fn_open_mut)res_nt("NtOpenMutant");
    auto* pRelMut = (fn_rel_mut)res_nt("NtReleaseMutant");
    auto* pCreateSem = (fn_create_sem)res_nt("NtCreateSemaphore");
    auto* pOpenSem = (fn_open_sem)res_nt("NtOpenSemaphore");
    auto* pRelSem = (fn_rel_sem)res_nt("NtReleaseSemaphore");
    auto* pWaitOne = (fn_wait_one)res_nt("ZwWaitForSingleObject");
    auto* pWaitMulti = (fn_wait_multi)res_nt("NtWaitForMultipleObjects");

    CHECK(pClose && pCreateEv && pOpenEv && pSetEv && pResetEv && pClearEv &&
          pPulseEv && pQueryEv && pCreateMut && pOpenMut && pRelMut &&
          pCreateSem && pOpenSem && pRelSem && pWaitOne && pWaitMulti,
          "all Nt/Zw event, mutant, semaphore, and multi-wait exports resolved");

    // Events + NtQueryEvent + NtOpenEvent + NtResetEvent/NtClearEvent/NtPulseEvent
    {
      u16 ename[] = {'L','a','n','e','2','E','v',0};
      ustr_t us{14, 16, 0, ename};
      oa_t oa{}; oa.len = sizeof(oa); oa.name = &us;
      void* ev1 = nullptr; void* ev2 = nullptr;
      CHECK(pCreateEv(&ev1, 0x1F0003u, &oa, 0, 1) == 0 && ev1 != nullptr,
            "ZwCreateEvent(named, manual, signaled)");
      CHECK(pOpenEv(&ev2, 0x1F0003u, &oa) == 0 && ev2 != nullptr,
            "NtOpenEvent opens named event");
      u32 qinfo[2]{99, 99}; u32 qlen = 0;
      CHECK(pQueryEv(ev1, 0, qinfo, sizeof(qinfo), &qlen) == 0 && qinfo[1] == 1 && qlen == 8,
            "NtQueryEvent reports signaled state");
      i32 prev = -1;
      CHECK(pResetEv(ev1, &prev) == 0 && prev == 1, "NtResetEvent clears and returns prev=1");
      CHECK(pQueryEv(ev1, 0, qinfo, sizeof(qinfo), &qlen) == 0 && qinfo[1] == 0,
            "NtQueryEvent reports unsignaled after reset");
      CHECK(pSetEv(ev1, &prev) == 0 && prev == 0, "ZwSetEvent sets and returns prev=0");
      CHECK(pClearEv(ev1) == 0, "NtClearEvent succeeds");
      CHECK(pPulseEv(ev1, &prev) == 0 && prev == 0, "NtPulseEvent succeeds");
      pClose(ev2); pClose(ev1);
    }

    // Mutants + Semaphores + NtWaitForMultipleObjects
    {
      u16 mname[] = {'L','a','n','e','2','M','u','t',0};
      ustr_t mus{16, 18, 0, mname};
      oa_t moa{}; moa.len = sizeof(moa); moa.name = &mus;
      void* m1 = nullptr; void* m2 = nullptr;
      CHECK(pCreateMut(&m1, 0x1F0001u, &moa, 1) == 0 && m1 != nullptr, "NtCreateMutant");
      CHECK(pOpenMut(&m2, 0x1F0001u, &moa) == 0 && m2 != nullptr, "NtOpenMutant");
      i32 prev = -1;
      CHECK(pRelMut(m1, &prev) == 0, "NtReleaseMutant succeeds");
      pClose(m2); pClose(m1);

      u16 sname[] = {'L','a','n','e','2','S','e','m',0};
      ustr_t sus{16, 18, 0, sname};
      oa_t soa{}; soa.len = sizeof(soa); soa.name = &sus;
      void* s1 = nullptr; void* s2 = nullptr;
      CHECK(pCreateSem(&s1, 0x1F0003u, &soa, 1, 3) == 0 && s1 != nullptr, "NtCreateSemaphore");
      CHECK(pOpenSem(&s2, 0x1F0003u, &soa) == 0 && s2 != nullptr, "NtOpenSemaphore");
      CHECK(pRelSem(s1, 1, &prev) == 0 && prev == 1, "NtReleaseSemaphore returns prev=1");
      i64 zero_to = 0;
      void* hs[2] = {s1, s2};
      CHECK(pWaitMulti(2, hs, 1 /*WaitAny*/, 0, &zero_to) == 0, "NtWaitForMultipleObjects(WaitAny)");
      CHECK(pWaitMulti(2, hs, 0 /*WaitAll*/, 0, &zero_to) == 0x102u,
            "NtWaitForMultipleObjects(WaitAll) times out when count exhausted");
      pClose(s2); pClose(s1);
    }

    // Keyed Events
    {
      typedef u32(TRT_GUEST_ABI *fn_create_ke)(void**, u32, void*, u32);
      typedef u32(TRT_GUEST_ABI *fn_open_ke)(void**, u32, void*);
      typedef u32(TRT_GUEST_ABI *fn_ke_op)(void*, const void*, u8, const i64*);
      auto* pCreateKE = (fn_create_ke)res_nt("NtCreateKeyedEvent");
      auto* pOpenKE = (fn_open_ke)res_nt("NtOpenKeyedEvent");
      auto* pWaitKE = (fn_ke_op)res_nt("NtWaitForKeyedEvent");
      auto* pRelKE = (fn_ke_op)res_nt("NtReleaseKeyedEvent");
      CHECK(pCreateKE && pOpenKE && pWaitKE && pRelKE, "KeyedEvent exports resolved");
      u16 kname[] = {'L','a','n','e','2','K','E',0};
      ustr_t kus{14, 16, 0, kname};
      oa_t koa{}; koa.len = sizeof(koa); koa.name = &kus;
      void* ke1 = nullptr; void* ke2 = nullptr;
      CHECK(pCreateKE(&ke1, 3, &koa, 0) == 0 && ke1 != nullptr, "NtCreateKeyedEvent");
      CHECK(pOpenKE(&ke2, 3, &koa) == 0 && ke2 != nullptr, "NtOpenKeyedEvent");
      i64 zero_to = 0;
      CHECK(pWaitKE(ke1, (void*)0x101, 0, &zero_to) == 0xC00000EFu, "KeyedEvent rejects odd key");
      CHECK(pWaitKE(ke1, (void*)0x100, 0, &zero_to) == 0x102u, "KeyedEvent zero timeout -> STATUS_TIMEOUT");
      std::atomic<u32> peer_rc{0xFFFFFFFFu};
      std::thread t([&] {
        i64 to = -5000000LL;  // 500ms
        peer_rc.store(pRelKE(ke2, (void*)0x200, 0, &to));
      });
      i64 to = -5000000LL;
      const u32 wrc = pWaitKE(ke1, (void*)0x200, 0, &to);
      t.join();
      CHECK(wrc == 0 && peer_rc.load() == 0, "KeyedEvent waiter/releaser rendezvous succeeds");
      pClose(ke2); pClose(ke1);
    }

    // RtlWaitOnAddress NTSTATUS + SRWLock + CondVar + CriticalSection + RunOnce
    {
      typedef u32(TRT_STDCALL *fn_woa)(volatile void*, void*, u64, const i64*);
      typedef void(TRT_GUEST_ABI *fn_srw)(void*);
      typedef u8(TRT_GUEST_ABI *fn_try_srw)(void*);
      typedef u32(TRT_GUEST_ABI *fn_sleep_srw)(void*, void*, const i64*, u32);
      typedef u32(TRT_GUEST_ABI *fn_cs)(void*);
      typedef u32(TRT_GUEST_ABI *fn_cs_spin)(void*, u32);
      typedef u32(TRT_GUEST_ABI *fn_cs_ex)(void*, u32, u32);
      typedef u8(TRT_GUEST_ABI *fn_try_cs)(void*);
      typedef void(TRT_GUEST_ABI *fn_ro_init)(void*);
      typedef u32(TRT_GUEST_ABI *fn_ro_begin)(void*, u32, void**);
      typedef u32(TRT_GUEST_ABI *fn_ro_done)(void*, u32, void*);

      auto* pWoa = (fn_woa)res_nt("RtlWaitOnAddress");
      volatile u32 val = 42, cmp = 42, diff = 7;
      i64 short_to = -10000LL;  // 1ms
      CHECK(pWoa && pWoa(&val, (void*)&diff, 4, &short_to) == 0,
            "RtlWaitOnAddress returns STATUS_SUCCESS when value differs");
      CHECK(pWoa(&val, (void*)&cmp, 4, &short_to) == 0x102u,
            "RtlWaitOnAddress returns STATUS_TIMEOUT on timeout");
      CHECK(pWoa(&val, (void*)&cmp, 3, &short_to) == 0xC000000Du,
            "RtlWaitOnAddress rejects invalid size");

      auto* pInitSRW = (fn_srw)res_nt("RtlInitializeSRWLock");
      auto* pAcqEx = (fn_srw)res_nt("RtlAcquireSRWLockExclusive");
      auto* pRelEx = (fn_srw)res_nt("RtlReleaseSRWLockExclusive");
      auto* pTryEx = (fn_try_srw)res_nt("RtlTryAcquireSRWLockExclusive");
      auto* pAcqSh = (fn_srw)res_nt("RtlAcquireSRWLockShared");
      auto* pRelSh = (fn_srw)res_nt("RtlReleaseSRWLockShared");
      auto* pTrySh = (fn_try_srw)res_nt("RtlTryAcquireSRWLockShared");
      auto* pInitCV = (fn_srw)res_nt("RtlInitializeConditionVariable");
      auto* pSleepSRW = (fn_sleep_srw)res_nt("RtlSleepConditionVariableSRW");
      auto* pWakeCV = (fn_srw)res_nt("RtlWakeConditionVariable");
      auto* pWakeAllCV = (fn_srw)res_nt("RtlWakeAllConditionVariable");
      u64 srw = 0, cv = 0;
      pInitSRW(&srw); pInitCV(&cv);
      CHECK(pTryEx(&srw) == 1 && pTryEx(&srw) == 0, "RtlTryAcquireSRWLockExclusive");
      CHECK(pSleepSRW(&cv, &srw, &short_to, 0) == 0x102u, "RtlSleepConditionVariableSRW timeout -> STATUS_TIMEOUT");
      pRelEx(&srw);
      pAcqEx(&srw); pRelEx(&srw);
      pAcqSh(&srw); CHECK(pTrySh(&srw) == 1, "RtlTryAcquireSRWLockShared"); pRelSh(&srw); pRelSh(&srw);
      pWakeCV(&cv); pWakeAllCV(&cv);

      auto* pInitCS = (fn_cs)res_nt("RtlInitializeCriticalSection");
      auto* pInitCSSpin = (fn_cs_spin)res_nt("RtlInitializeCriticalSectionAndSpinCount");
      auto* pInitCSEx = (fn_cs_ex)res_nt("RtlInitializeCriticalSectionEx");
      auto* pEnterCS = (fn_cs)res_nt("RtlEnterCriticalSection");
      auto* pTryCS = (fn_try_cs)res_nt("RtlTryEnterCriticalSection");
      auto* pLeaveCS = (fn_cs)res_nt("RtlLeaveCriticalSection");
      auto* pDelCS = (fn_cs)res_nt("RtlDeleteCriticalSection");
      u8 cs_buf[64]{};
      CHECK(pInitCS(cs_buf) == 0 && pEnterCS(cs_buf) == 0 && pTryCS(cs_buf) == 1 &&
            pLeaveCS(cs_buf) == 0 && pLeaveCS(cs_buf) == 0 && pDelCS(cs_buf) == 0,
            "Rtl*CriticalSection full lifecycle");
      CHECK(pInitCSSpin(cs_buf, 100) == 0 && pDelCS(cs_buf) == 0, "RtlInitializeCriticalSectionAndSpinCount");
      CHECK(pInitCSEx(cs_buf, 100, 0) == 0 && pDelCS(cs_buf) == 0, "RtlInitializeCriticalSectionEx");

      auto* pRoInit = (fn_ro_init)res_nt("RtlRunOnceInitialize");
      auto* pRoBegin = (fn_ro_begin)res_nt("RtlRunOnceBeginInitialize");
      auto* pRoDone = (fn_ro_done)res_nt("RtlRunOnceComplete");
      uintptr_t ro = 0; void* ctx = nullptr;
      pRoInit(&ro);
      CHECK(pRoBegin(&ro, 1 /*CHECK_ONLY*/, &ctx) == 0xC0000001u, "RtlRunOnce CHECK_ONLY before init");
      CHECK(pRoBegin(&ro, 0, &ctx) == 0x103u, "RtlRunOnceBeginInitialize -> STATUS_PENDING");
      void* sentinel = (void*)(uintptr_t)0x12340u;
      CHECK(pRoDone(&ro, 0, sentinel) == 0, "RtlRunOnceComplete succeeds");
      CHECK(pRoBegin(&ro, 0, &ctx) == 0 && ctx == sentinel, "RtlRunOnce returns cached context");
    }

    // Timing, QPC, Delay, Yield
    {
      typedef u32(TRT_GUEST_ABI *fn_delay)(u8, const i64*);
      typedef u32(TRT_GUEST_ABI *fn_yield)(void);
      typedef u32(TRT_GUEST_ABI *fn_nt_qpc)(i64*, i64*);
      typedef u8(TRT_GUEST_ABI *fn_rtl_qpc)(i64*);
      typedef u32(TRT_GUEST_ABI *fn_sys_time)(i64*);
      typedef i64(TRT_GUEST_ABI *fn_precise)(void);
      auto* pDelay = (fn_delay)res_nt("NtDelayExecution");
      auto* pYield = (fn_yield)res_nt("NtYieldExecution");
      auto* pNtQpc = (fn_nt_qpc)res_nt("NtQueryPerformanceCounter");
      auto* pRtlQpc = (fn_rtl_qpc)res_nt("RtlQueryPerformanceCounter");
      auto* pRtlQpf = (fn_rtl_qpc)res_nt("RtlQueryPerformanceFrequency");
      auto* pSysTime = (fn_sys_time)res_nt("NtQuerySystemTime");
      auto* pPrecise = (fn_precise)res_nt("RtlGetSystemTimePrecise");
      i64 zero_iv = 0, c1 = 0, freq = 0, c2 = 0, f2 = 0, st1 = 0;
      CHECK(pDelay(0, &zero_iv) == 0, "NtDelayExecution(0)");
      CHECK(pYield() == 0 || pYield() == 0x40000024u, "NtYieldExecution");
      CHECK(pNtQpc(&c1, &freq) == 0 && c1 > 0 && freq > 0, "NtQueryPerformanceCounter");
      CHECK(pRtlQpc(&c2) == 1 && c2 >= c1 && pRtlQpf(&f2) == 1 && f2 == freq,
            "RtlQueryPerformanceCounter/Frequency");
      CHECK(pSysTime(&st1) == 0 && st1 > 116444736000000000LL && pPrecise() >= st1,
            "NtQuerySystemTime & RtlGetSystemTimePrecise");
    }

    // Sections (NtCreateSection / NtOpenSection / NtMapViewOfSection / NtFlushVirtualMemory / NtUnmapViewOfSection)
    {
      typedef u32(TRT_GUEST_ABI *fn_csec)(void**, u32, void*, const i64*, u32, u32, void*);
      typedef u32(TRT_GUEST_ABI *fn_osec)(void**, u32, void*);
      typedef u32(TRT_GUEST_ABI *fn_map)(void*, void*, void**, u64, u64, i64*, u64*, u32, u32, u32);
      typedef u32(TRT_GUEST_ABI *fn_unmap)(void*, void*);
      typedef u32(TRT_GUEST_ABI *fn_flush)(void*, void**, u64*, void*);
      auto* pCSec = (fn_csec)res_nt("NtCreateSection");
      auto* pOSec = (fn_osec)res_nt("NtOpenSection");
      auto* pMap = (fn_map)res_nt("NtMapViewOfSection");
      auto* pUnmap = (fn_unmap)res_nt("NtUnmapViewOfSection");
      auto* pFlush = (fn_flush)res_nt("NtFlushVirtualMemory");
      u16 secname[] = {'L','a','n','e','2','S','e','c',0};
      ustr_t sus{16, 18, 0, secname};
      oa_t soa{}; soa.len = sizeof(soa); soa.name = &sus;
      void* sh1 = nullptr; void* sh2 = nullptr;
      i64 max_sz = 4096;
      CHECK(pCSec(&sh1, 0xF001Fu, &soa, &max_sz, 0x04u, 0x08000000u, nullptr) == 0 && sh1,
            "NtCreateSection");
      CHECK(pOSec(&sh2, 0xF001Fu, &soa) == 0 && sh2, "NtOpenSection");
      void* base = nullptr; u64 vsz = 4096; iosb_t iosb{};
      CHECK(pMap(sh1, (void*)-1, &base, 0, 0, nullptr, &vsz, 2, 0, 0x04u) == 0 && base != nullptr,
            "NtMapViewOfSection");
      ((u8*)base)[0] = 0x5Au;
      CHECK(pFlush((void*)-1, &base, &vsz, &iosb) == 0, "NtFlushVirtualMemory");
      CHECK(pUnmap((void*)-1, base) == 0, "NtUnmapViewOfSection");
      pClose(sh2); pClose(sh1);
    }

    // QuerySystemInformation / QueryInformationProcess / QueryInformationThread
    {
      typedef u32(TRT_GUEST_ABI *fn_qsi)(u32, void*, u32, u32*);
      typedef u32(TRT_GUEST_ABI *fn_qip)(void*, u32, void*, u32, u32*);
      auto* pQsi = (fn_qsi)res_nt("NtQuerySystemInformation");
      auto* pQip = (fn_qip)res_nt("NtQueryInformationProcess");
      auto* pQit = (fn_qip)res_nt("NtQueryInformationThread");
      u8 buf[64]{}; u32 rlen = 0;
      CHECK(pQsi(3, buf, 48, &rlen) == 0 && ((u64*)buf)[1] > 116444736000000000ULL,
            "NtQuerySystemInformation(SystemTimeOfDayInformation) returns real FILETIME");
      CHECK(pQsi(55, buf, 4, &rlen) == 0 && *(u32*)buf == 0,
            "NtQuerySystemInformation(SystemNumaHighestNodeNumber)");
      CHECK(pQsi(107, buf, 48, &rlen) == 0 && rlen == 48,
            "NtQuerySystemInformation(SystemLogicalProcessorInformationEx)");
      CHECK(pQip((void*)-1, 4, buf, 32, &rlen) == 0 && ((u64*)buf)[0] > 0,
            "NtQueryInformationProcess(ProcessTimes)");
      CHECK(pQip((void*)-1, 36, buf, 4, &rlen) == 0 && *(u32*)buf != 0,
            "NtQueryInformationProcess(ProcessCookie)");
      CHECK(pQit((void*)-2, 0, buf, 48, &rlen) == 0 && ((u32*)buf)[0] == 259u,
            "NtQueryInformationThread(ThreadBasicInformation)");
      CHECK(pQit((void*)-2, 16, buf, 4, &rlen) == 0, "NtQueryInformationThread(ThreadIsIoPending)");
    }

    // RTL Strings, Paths, GUID, CRC32, Random, Version, Heap, Wine compat
    {
      typedef u32(TRT_GUEST_ABI *fn_init_ex)(ustr_t*, const u16*);
      typedef u32(TRT_GUEST_ABI *fn_app_w)(ustr_t*, const u16*);
      typedef u32(TRT_GUEST_ABI *fn_app_u)(ustr_t*, const ustr_t*);
      typedef void(TRT_GUEST_ABI *fn_copy_u)(ustr_t*, const ustr_t*);
      typedef u8(TRT_GUEST_ABI *fn_create_u)(ustr_t*, const u16*);
      typedef void(TRT_GUEST_ABI *fn_free_u)(ustr_t*);
      typedef u16(TRT_GUEST_ABI *fn_case_c)(u16);
      typedef u32(TRT_GUEST_ABI *fn_case_s)(ustr_t*, const ustr_t*, u8);
      typedef u32(TRT_GUEST_ABI *fn_path_type)(const u16*);
      typedef u8(TRT_GUEST_ABI *fn_dos2nt)(const u16*, ustr_t*, u16**, void*);
      typedef u32(TRT_GUEST_ABI *fn_dos2nt_st)(const u16*, ustr_t*, u16**, void*);
      typedef u32(TRT_GUEST_ABI *fn_sfg)(const void*, ustr_t*);
      typedef u32(TRT_GUEST_ABI *fn_gfs)(const ustr_t*, void*);
      typedef u32(TRT_GUEST_ABI *fn_crc32)(u32, const u8*, u32);
      typedef u32(TRT_GUEST_ABI *fn_rand)(u32*);
      typedef void(TRT_GUEST_ABI *fn_ntver)(u32*, u32*, u32*);
      typedef void*(TRT_GUEST_ABI *fn_halloc)(void*, u32, u64);
      typedef void*(TRT_GUEST_ABI *fn_hrealloc)(void*, u32, void*, u64);
      typedef u64(TRT_GUEST_ABI *fn_hsize)(void*, u32, void*);
      typedef u8(TRT_GUEST_ABI *fn_hfree)(void*, u32, void*);
      typedef const char*(TRT_GUEST_ABI *fn_bid)(void);
      typedef void(TRT_GUEST_ABI *fn_hver)(const char**, const char**);

      auto* pInitEx = (fn_init_ex)res_nt("RtlInitUnicodeStringEx");
      auto* pAppW = (fn_app_w)res_nt("RtlAppendUnicodeToString");
      auto* pAppU = (fn_app_u)res_nt("RtlAppendUnicodeStringToString");
      auto* pCopyU = (fn_copy_u)res_nt("RtlCopyUnicodeString");
      auto* pCreateU = (fn_create_u)res_nt("RtlCreateUnicodeString");
      auto* pFreeU = (fn_free_u)res_nt("RtlFreeUnicodeString");
      auto* pUpC = (fn_case_c)res_nt("RtlUpcaseUnicodeChar");
      auto* pDnC = (fn_case_c)res_nt("RtlDowncaseUnicodeChar");
      auto* pUpS = (fn_case_s)res_nt("RtlUpcaseUnicodeString");
      auto* pDnS = (fn_case_s)res_nt("RtlDowncaseUnicodeString");
      auto* pPathType = (fn_path_type)res_nt("RtlDetermineDosPathNameType_U");
      auto* pDos2Nt = (fn_dos2nt)res_nt("RtlDosPathNameToNtPathName_U");
      auto* pDos2NtSt = (fn_dos2nt_st)res_nt("RtlDosPathNameToNtPathName_U_WithStatus");
      auto* pSfg = (fn_sfg)res_nt("RtlStringFromGUID");
      auto* pGfs = (fn_gfs)res_nt("RtlGUIDFromString");
      auto* pCrc32 = (fn_crc32)res_nt("RtlComputeCrc32");
      auto* pRand = (fn_rand)res_nt("RtlRandom");
      auto* pRandEx = (fn_rand)res_nt("RtlRandomEx");
      auto* pNtVer = (fn_ntver)res_nt("RtlGetNtVersionNumbers");
      auto* pHAlloc = (fn_halloc)res_nt("RtlAllocateHeap");
      auto* pHReAlloc = (fn_hrealloc)res_nt("RtlReAllocateHeap");
      auto* pHSize = (fn_hsize)res_nt("RtlSizeHeap");
      auto* pHFree = (fn_hfree)res_nt("RtlFreeHeap");
      auto* pBid = (fn_bid)res_nt("wine_get_build_id");
      auto* pHVer = (fn_hver)res_nt("wine_get_host_version");

      u16 hi[] = {'H','i',0}; u16 wbuf[16]{};
      ustr_t u1{}, u2{0, 32, 0, wbuf};
      CHECK(pInitEx(&u1, hi) == 0 && u1.len == 4, "RtlInitUnicodeStringEx");
      CHECK(pAppU(&u2, &u1) == 0 && pAppW(&u2, hi) == 0 && u2.len == 8,
            "RtlAppendUnicodeStringToString & RtlAppendUnicodeToString");
      ustr_t u3{};
      CHECK(pCreateU(&u3, hi) == 1 && u3.len == 4, "RtlCreateUnicodeString");
      pCopyU(&u2, &u3);
      CHECK(u2.len == 4, "RtlCopyUnicodeString");
      CHECK(pUpC('a') == 'A' && pDnC('Z') == 'z', "RtlUpcase/DowncaseUnicodeChar");
      ustr_t up{}, dn{};
      CHECK(pUpS(&up, &u3, 1) == 0 && up.buf[1] == 'I', "RtlUpcaseUnicodeString");
      CHECK(pDnS(&dn, &up, 1) == 0 && dn.buf[0] == 'h', "RtlDowncaseUnicodeString");
      pFreeU(&up); pFreeU(&dn); pFreeU(&u3);

      u16 dpath[] = {'C',':','\\','g','a','m','e','\\','a','.','b',0};
      CHECK(pPathType(dpath) == 2u, "RtlDetermineDosPathNameType_U(DriveAbsolute)");
      ustr_t ntp{}; u16* part = nullptr;
      CHECK(pDos2Nt(dpath, &ntp, &part, nullptr) == 1 && ntp.len == 30 && part && part[0] == 'a',
            "RtlDosPathNameToNtPathName_U");
      pFreeU(&ntp);
      CHECK(pDos2NtSt(dpath, &ntp, &part, nullptr) == 0 && ntp.buf[0] == '\\' && ntp.buf[1] == '?',
            "RtlDosPathNameToNtPathName_U_WithStatus");
      pFreeU(&ntp);

      guid_t g1{0x12345678u, 0x9ABCu, 0xDEF0u, {0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88}};
      guid_t g2{}; ustr_t gs{};
      CHECK(pSfg(&g1, &gs) == 0 && gs.len == 76 && pGfs(&gs, &g2) == 0 &&
            memcmp(&g1, &g2, sizeof(g1)) == 0, "RtlStringFromGUID & RtlGUIDFromString roundtrip");
      pFreeU(&gs);

      const u8 vec[9] = {'1','2','3','4','5','6','7','8','9'};
      CHECK(pCrc32(0, vec, 9) == 0xCBF43926u, "RtlComputeCrc32 IEEE 802.3 vector");

      u32 seed = 12345u;
      const u32 r1 = pRand(&seed), r2 = pRandEx(&seed);
      CHECK(r1 != 0 && r2 != r1, "RtlRandom & RtlRandomEx");

      u32 maj = 0, min = 0, bld = 0;
      pNtVer(&maj, &min, &bld);
      CHECK(maj == 10 && min == 0 && (bld & 0xFFFFu) == 19045u, "RtlGetNtVersionNumbers");

      void* hp = pHAlloc(nullptr, 0x08u /*HEAP_ZERO_MEMORY*/, 128);
      CHECK(hp != nullptr && pHSize(nullptr, 0, hp) >= 128, "RtlAllocateHeap & RtlSizeHeap");
      hp = pHReAlloc(nullptr, 0, hp, 256);
      CHECK(hp != nullptr && pHSize(nullptr, 0, hp) >= 256 && pHFree(nullptr, 0, hp) == 1,
            "RtlReAllocateHeap & RtlFreeHeap");

      const char* sn = nullptr; const char* rl = nullptr;
      pHVer(&sn, &rl);
      CHECK(pBid() && strlen(pBid()) > 0 && sn && rl, "wine_get_build_id & wine_get_host_version");
    }
  }

  printf(failures ? "\nRESULT: %d FAILURES\n" : "\nRESULT: ALL PASS\n",
         failures);
  return failures ? 1 : 0;
}
