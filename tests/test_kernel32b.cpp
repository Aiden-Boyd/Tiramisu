// tiramisu/tests/test_kernel32b.cpp
// Work-order item 12 remainder: job objects, console attach, the toolhelp
// MODULE32 walk over the REAL guest image registry, the mitigation-policy /
// stack-guarantee surface, and the nvapi/nvml/atiadl honest-stub modules.
// The guest PE (tests/guest_kernel32b.c) runs the whole sequence through the
// IAT + LoadLibraryW/GetProcAddress and writes its checksum to C:\results.txt
// through the VFS; this host verifies every bit and the on-disk bytes.
#include "../src/trt/trt.h"
#include "../src/trt/images.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string>

extern "C" {
int trt_bridge_register_kernel32(void);
int trt_bridge_register_nvapi(void);
int TRT_STDCALL trt_GetLocaleInfoEx(const u16* locale, u32 lctype, u16* out, int cch);
int TRT_STDCALL trt_ResolveLocaleName(const u16* name, u16* out, int cch);
int TRT_STDCALL trt_EnumSystemLocalesEx(void* cb, u32 flags, i64 lparam, void* reserved);
int TRT_STDCALL trt_IsValidLocaleName(const u16* name);
// ktmw32 bridge (discord_game_sdk.dll imports CreateTransaction/Commit)
void* TRT_STDCALL trt_CreateTransaction(void* attrs, const void* uow,
                                        u32 create_options, u32 isolation_level,
                                        u32 isolation_flags, u32 timeout,
                                        const u16* description);
int TRT_STDCALL trt_CommitTransaction(void* handle);
int TRT_STDCALL trt_RollbackTransaction(void* handle);
int TRT_STDCALL trt_GetTransactionId(void* handle, void* guid_out);
u32 TRT_STDCALL trt_GetLastError(void);
void* trt_ws2_resolve(const char* symbol);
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
// (arguments read through MEMORY constraints BEFORE %rsp moves — see
// test_game_boot.cpp for why)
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

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  if (argc < 2) {
    printf("usage: test_kernel32b <guest_kernel32b.exe>\n");
    return 2;
  }
  size_t size = 0;
  u8* file = read_file(argv[1], &size);
  if (!file) { printf("cannot read %s\n", argv[1]); return 2; }

  trt_backend be{&linux_alloc, &linux_protect, &linux_release, &linux_log,
                 nullptr};
  trt_bridge_boot(&be);
  trt_bridge_register_kernel32();
  trt_bridge_register_nvapi();

  printf("tiramisu kernel32b (jobs/console/toolhelp/mitigation + GPU stubs) "
         "test\n");

  // VFS: C:\ -> scratch drive_c, Z:\ -> the test's own dir
  char drive_c[] = "/tmp/tiramisu-k32b.XXXXXX";
  mkdtemp(drive_c);
  char exe_dir[512];
  snprintf(exe_dir, sizeof(exe_dir), "%s", argv[1]);
  *(strrchr(exe_dir, '/')) = 0;
  trt_vfs_mount("c:", drive_c);
  trt_vfs_mount("z:", exe_dir);
  trt_bridge_set_exe_path("Z:\\guest_kernel32b.exe");

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (kernel32 gap surface bound)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s\n", trt_errstr(rc));
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");
  // the module list the toolhelp snapshot walks: entry 0 = the main exe
  trt_images_register_main(img, "guest_kernel32b.exe");

  const u64 ret = win64_call(img->base + img->entry_rva,
                             (u64)(uintptr_t)img->base, 1, 0);
  char det[96];
  snprintf(det, sizeof(det), "guest returned 0x%08llx",
           (unsigned long long)ret);
  CHECK(ret == 0x3FFFu, det);

  CHECK(ret & 0x0001u, "job: CreateJobObjectW + Assign(self) + SetInfo(EXTENDED, PROCESS_MEMORY) + Terminate + IsProcessInJob");
  CHECK(ret & 0x0002u, "job: OpenJobObjectW honest-fails NULL + ERROR_FILE_NOT_FOUND");
  CHECK(ret & 0x0004u, "console: AllocConsole -> TRUE");
  CHECK(ret & 0x0008u, "console: GetConsoleCP -> 437");
  CHECK(ret & 0x0010u, "console: FreeConsole -> TRUE");
  CHECK(ret & 0x0020u, "toolhelp: CreateToolhelp32Snapshot(TH32CS_SNAPMODULE) -> valid handle");
  CHECK(ret & 0x0040u, "toolhelp: Module32FirstW -> exe module with nonzero base/size/name");
  CHECK(ret & 0x0080u, "toolhelp: Module32NextW terminates FALSE + ERROR_NO_MORE_FILES");
  CHECK(ret & 0x0100u, "toolhelp: CloseToolhelp32Snapshot -> TRUE");
  CHECK(ret & 0x0200u, "mitigation: GetProcessMitigationPolicy -> TRUE, all-zero buffer");
  CHECK(ret & 0x0400u, "nvapi: NvAPI_Initialize -> -160 + QueryInterface -> NULL");
  CHECK(ret & 0x0800u, "nvml: nvmlInit_v2 -> NVML_ERROR_NOT_SUPPORTED (9)");
  CHECK(ret & 0x1000u, "atiadl: ADL2_Main_Control_Create -> ADL_ERR_NOT_SUPPORTED (-9)");
  CHECK(ret & 0x2000u, "threading: Set/GetThreadStackGuarantee round-trip");

  // the guest wrote its checksum through the VFS — verify ON DISK
  std::string res_path = std::string(drive_c) + "/results.txt";
  FILE* rf = fopen(res_path.c_str(), "rb");
  CHECK(rf != nullptr, "guest created C:\\results.txt through the VFS");
  if (rf) {
    u32 stored = 0;
    if (fread(&stored, 4, 1, rf) == 1) {}
    fclose(rf);
    char d2[96];
    snprintf(d2, sizeof(d2), "stored checksum == returned (0x%08x)", stored);
    CHECK(stored == (u32)ret, d2);
  }

  trt_unmap(&be, img);
  free(file);

  // verify locale resolution surface (Sekiro UCRT setlocale unblocker)
  {
    u16 out_buf[128] = {};
    const u16 q_jp[] = {'J','a','p','a','n','e','s','e',0};
    int r = trt_ResolveLocaleName(q_jp, out_buf, 128);
    CHECK(r == 6 && out_buf[0] == 'j' && out_buf[1] == 'a' && out_buf[2] == '-' &&
          out_buf[3] == 'J' && out_buf[4] == 'P' && out_buf[5] == 0,
          "locale: ResolveLocaleName(Japanese) -> ja-JP");

    const u16 ja_jp[] = {'j','a','-','J','P',0};
    r = trt_GetLocaleInfoEx(ja_jp, 0x1001 /*LOCALE_SENGLISHLANGUAGENAME*/, out_buf, 128);
    CHECK(r == 9 && out_buf[0] == 'J' && out_buf[1] == 'a' && out_buf[2] == 'p' &&
          out_buf[3] == 'a' && out_buf[4] == 'n' && out_buf[5] == 'e' &&
          out_buf[6] == 's' && out_buf[7] == 'e' && out_buf[8] == 0,
          "locale: GetLocaleInfoEx(ja-JP, LOCALE_SENGLISHLANGUAGENAME) -> Japanese");

    u32 cp = 0;
    r = trt_GetLocaleInfoEx(ja_jp, 0x1004 | 0x20000000u /*LOCALE_IDEFAULTANSICODEPAGE numeric*/, (u16*)&cp, 2);
    CHECK(r == 2 && cp == 932, "locale: GetLocaleInfoEx(ja-JP, ANSI_CP) -> 932");

    static bool s_saw_jp = false;
    s_saw_jp = false;
    auto enum_cb = [](const u16* loc, u32 flags, i64 lp) TRT_STDCALL -> int {
      (void)flags;
      (void)lp;
      if (loc && loc[0] == 'j' && loc[1] == 'a' && loc[2] == '-' && loc[3] == 'J' && loc[4] == 'P') {
        s_saw_jp = true;
      }
      return 1;
    };
    trt_EnumSystemLocalesEx((void*)(intptr_t)+enum_cb, 0, 0, nullptr);
    CHECK(s_saw_jp, "locale: EnumSystemLocalesEx yields ja-JP");
  }

  // verify wldap32 fallback resolving (Sekiro LDAP unblocker)
  {
    void* fn_ord27 = trt_resolve_module(nullptr, "wldap32.dll", nullptr, 27);
    CHECK(fn_ord27 != nullptr, "wldap32: resolve by ordinal #27 (ldap_next_entry)");
    void* fn_name = trt_resolve_module(nullptr, "wldap32.dll", "ldap_init", 0);
    CHECK(fn_name != nullptr, "wldap32: resolve by name ldap_init");
    void* fn_vol = trt_resolve_module(nullptr, "winmm.dll", "waveOutSetVolume", 0);
    CHECK(fn_vol != nullptr, "winmm: resolve waveOutSetVolume");
  }

  // ktmw32: discord_game_sdk.dll imports 2 transaction exports at LOAD time
  {
    CHECK(trt_resolve_module(nullptr, "ktmw32.dll", "CreateTransaction", 0) !=
                  nullptr &&
              trt_resolve_module(nullptr, "ktmw32.dll", "CommitTransaction", 0) !=
                  nullptr,
          "ktmw32: CreateTransaction/CommitTransaction resolve");
    void* tx = trt_CreateTransaction(nullptr, nullptr, 0, 0, 0, 0, nullptr);
    CHECK(tx != nullptr && tx != (void*)(uintptr_t)~0ull,
          "ktmw32: CreateTransaction -> real handle");
    u8 guid[16] = {};
    CHECK(trt_GetTransactionId(tx, guid) == 1,
          "ktmw32: GetTransactionId fills a UOW");
    bool guid_nonzero = false;
    for (int i = 0; i < 16; ++i)
      if (guid[i]) guid_nonzero = true;
    CHECK(guid_nonzero, "ktmw32: transaction id is non-zero/stable");
    CHECK(trt_CommitTransaction(tx) == 1,
          "ktmw32: CommitTransaction -> TRUE (writes already durable)");
    CHECK(trt_CommitTransaction((void*)(uintptr_t)0xdeadbeef) == 0 &&
              trt_GetLastError() == 6,
          "ktmw32: commit on a garbage handle -> FALSE + ERROR_INVALID_HANDLE");
    CHECK(trt_RollbackTransaction(tx) == 0 && trt_GetLastError() == 120,
          "ktmw32: rollback -> FALSE + ERROR_CALL_NOT_IMPLEMENTED (named)");
  }

  // corpus-measured Win32 ANSI & Proton-parity exports resolve & behave honestly
  {
    const char* k32_syms[] = {
        "GetVersionExA", "GetDriveTypeA", "GetFullPathNameA",
        "FindFirstFileExA", "GetWindowsDirectoryA", "ExpandEnvironmentStringsA",
        "GetDiskFreeSpaceExA", "VerifyVersionInfoA", "GlobalMemoryStatus",
        "GetSystemTimeAdjustment", "SetSystemTime", "SetThreadExecutionState",
        "FreeLibraryWhenCallbackReturns", "SignalObjectAndWait",
        "CreateDirectoryExW", "GetFileInformationByHandleExW",
        "SetFileInformationByHandleW", "GetEnvironmentStrings",
        "GetStringTypeA", "LCMapStringA", "lstrcpyA",
    };
    for (const char* s : k32_syms) {
      CHECK(trt_resolve_module(nullptr, "kernel32.dll", s, 0) != nullptr, s);
    }
    CHECK(trt_resolve_module(nullptr, "advapi32.dll", "RegisterEventSourceA", 0) != nullptr,
          "advapi32: RegisterEventSourceA resolves");
    CHECK(trt_resolve_module(nullptr, "advapi32.dll", "ReportEventA", 0) != nullptr,
          "advapi32: ReportEventA resolves");
    CHECK(trt_resolve_module(nullptr, "advapi32.dll", "RegCreateKeyTransactedW", 0) != nullptr,
          "advapi32: RegCreateKeyTransactedW resolves");
    CHECK(trt_resolve_module(nullptr, "winhttp.dll", "WinHttpSetStatusCallback", 0) != nullptr,
          "winhttp: WinHttpSetStatusCallback resolves");
    CHECK(trt_ws2_resolve("WSARecvFrom") != nullptr,
          "ws2_32: trt_ws2_resolve(WSARecvFrom) resolves");

    using fn_get_ver_a = u32 (TRT_STDCALL *)(void*);
    auto get_ver_a = reinterpret_cast<fn_get_ver_a>(
        trt_resolve_module(nullptr, "kernel32.dll", "GetVersionExA", 0));
    u32 osvi[39] = {};  // 156 bytes (OSVERSIONINFOEXA)
    osvi[0] = sizeof(osvi);
    CHECK(get_ver_a(osvi) == 1 && osvi[1] == 10 && osvi[4] == 2,
          "GetVersionExA reports Win10 NT");

    using fn_exec_state = u32 (TRT_STDCALL *)(u32);
    auto set_exec = reinterpret_cast<fn_exec_state>(
        trt_resolve_module(nullptr, "kernel32.dll", "SetThreadExecutionState", 0));
    u32 prev_es = set_exec(0x80000003u /*ES_CONTINUOUS|DISPLAY|SYSTEM*/);
    CHECK(prev_es != 0, "SetThreadExecutionState returns non-zero previous state");
    CHECK(set_exec(0x80000000u) == 0x80000003u,
          "SetThreadExecutionState tracks updated execution state");

    using fn_mem = void (TRT_STDCALL *)(void*);
    auto glob_mem = reinterpret_cast<fn_mem>(
        trt_resolve_module(nullptr, "kernel32.dll", "GlobalMemoryStatus", 0));
    u32 ms32[8] = {};
    ms32[0] = 32u;
    glob_mem(ms32);
    CHECK(ms32[1] == 25u && ms32[2] > 0, "GlobalMemoryStatus handles 32-bit struct");

    using fn_adj = int (TRT_STDCALL *)(u32*, u32*, int*);
    auto get_adj = reinterpret_cast<fn_adj>(
        trt_resolve_module(nullptr, "kernel32.dll", "GetSystemTimeAdjustment", 0));
    u32 ta = 0, ti = 0;
    int dis = 0;
    CHECK(get_adj(&ta, &ti, &dis) == 1 && ta > 0 && ti > 0 && dis == 1,
          "GetSystemTimeAdjustment reports valid clock increment");

    using fn_full_a = u32 (TRT_STDCALL *)(const char*, u32, char*, char**);
    auto full_a = reinterpret_cast<fn_full_a>(
        trt_resolve_module(nullptr, "kernel32.dll", "GetFullPathNameA", 0));
    char fp_buf[260] = {};
    char* fp_part = nullptr;
    u32 fp_len = full_a("C:\\Temp\\demo.txt", sizeof(fp_buf), fp_buf, &fp_part);
    CHECK(fp_len > 0 && strcmp(fp_buf, "C:\\Temp\\demo.txt") == 0 &&
              fp_part && strcmp(fp_part, "demo.txt") == 0,
          "GetFullPathNameA resolves full path and filepart");

    CHECK(trt_resolve_module(nullptr, "dstorage.dll", "DStorageGetFactory", 0) != nullptr &&
              trt_resolve_module(nullptr, "oo2core_6_win64.dll", "OodleLZ_Decompress", 0) != nullptr,
          "kernel32 boot registers dstorage + oodle fallbacks");
  }


  // ---- Wine POSIX-to-MSIX kernel32/kernelbase export completion tests ----
  {
    const char* k_new_exports[] = {
      "RemoveDirectoryFromAppW", "ReplaceFileFromAppW", "SetFileAttributesFromAppW",
      "GetFileAttributesFromAppW", "GetTempPath2A", "GetPackagePathByFullName",
      "GetPackageFullName", "GetPackageFamilyName", "GetApplicationUserModelId",
      "GetVolumePathNameA", "GetVolumePathNamesForVolumeNameA",
      "GetVolumeNameForVolumeMountPointW", "GetVolumeNameForVolumeMountPointA",
      "FindFirstVolumeA", "FindNextVolumeA", "DefineDosDeviceW", "DefineDosDeviceA",
      "CreateSymbolicLinkA", "CreateHardLinkA", "CopyFileExA",
      "MoveFileWithProgressW", "MoveFileWithProgressA", "ReplaceFileA",
      "CreateDirectoryExA", "GetCompressedFileSizeW", "GetCompressedFileSizeA",
      "GetBinaryTypeA", "CheckNameLegalDOS8Dot3W", "CheckNameLegalDOS8Dot3A",
      "SetFileShortNameW", "SetFileShortNameA", "NeedCurrentDirectoryForExePathA",
      "GetDllDirectoryA", "CallNamedPipeW", "CallNamedPipeA",
      "GetNamedPipeClientSessionId", "GetNamedPipeServerSessionId", "SetStdHandleEx",
      "GetNumberFormatW", "GetNumberFormatA", "GetNumberFormatEx",
      "GetCurrencyFormatA", "GetCurrencyFormatEx", "GetStringTypeExW", "GetStringTypeExA",
      "FoldStringW", "FoldStringA", "GetCalendarInfoW", "GetCalendarInfoA",
      "GetCalendarInfoEx", "EnumDateFormatsW", "EnumDateFormatsA",
      "EnumDateFormatsExW", "EnumDateFormatsExA", "EnumDateFormatsExEx",
      "EnumTimeFormatsW", "EnumTimeFormatsA", "EnumTimeFormatsEx",
      "GetUserDefaultGeoName", "GetGeoInfoEx", "GetProcessPreferredUILanguages",
      "SetProcessPreferredUILanguages", "GetThreadPreferredUILanguages",
      "SetThreadPreferredUILanguages", "GetSystemPreferredUILanguages",
      "SetEnvironmentStringsW", "GetProductInfo", "QueryIdleProcessorCycleTime",
      "QueryIdleProcessorCycleTimeEx", "EnumSystemFirmwareTables",
      "GetSystemFirmwareTable", "GetFirmwareEnvironmentVariableW",
      "GetFirmwareEnvironmentVariableA", "CreateFileTransactedW", "CreateFileTransactedA",
      "DeleteFileTransactedW", "DeleteFileTransactedA", "MoveFileTransactedW",
      "MoveFileTransactedA", "CopyFileTransactedW", "CopyFileTransactedA",
      "CreateDirectoryTransactedW", "CreateDirectoryTransactedA",
      "RemoveDirectoryTransactedW", "RemoveDirectoryTransactedA",
      "GetFileAttributesTransactedW", "GetFileAttributesTransactedA",
      "SetFileAttributesTransactedW", "SetFileAttributesTransactedA",
      "GetFullPathNameTransactedW", "GetFullPathNameTransactedA",
      "GetLongPathNameTransactedW", "GetLongPathNameTransactedA",
      "GetCompressedFileSizeTransactedW", "GetCompressedFileSizeTransactedA",
      "CreateHardLinkTransactedW", "CreateHardLinkTransactedA",
      "CreateSymbolicLinkTransactedW", "CreateSymbolicLinkTransactedA",
      "FindFirstFileTransactedW", "FindFirstFileTransactedA",
    };
    int all_resolved = 1;
    for (const char* sym : k_new_exports) {
      if (!trt_resolve_module(nullptr, "kernel32.dll", sym, 0) ||
          !trt_resolve_module(nullptr, "kernelbase.dll", sym, 0)) {
        printf("MISSING export: %s\n", sym);
        all_resolved = 0;
      }
    }
    CHECK(all_resolved == 1,
          "all 101 new Wine POSIX-to-MSIX exports resolve in kernel32.dll and kernelbase.dll");

    // 1. Upgraded GetFileInformationByHandleEx + GetFinalPathNameByHandleW/A
    using fn_cf_a = void* (TRT_STDCALL *)(const char*, u32, u32, void*, u32, u32, void*);
    using fn_wf = int (TRT_STDCALL *)(void*, const void*, u32, u32*, void*);
    using fn_ch = int (TRT_STDCALL *)(void*);
    using fn_gfi_ex = int (TRT_STDCALL *)(void*, int, void*, u32);
    using fn_gfp_w = u32 (TRT_STDCALL *)(void*, u16*, u32, u32);
    using fn_gfp_a = u32 (TRT_STDCALL *)(void*, char*, u32, u32);
    auto cf_a = reinterpret_cast<fn_cf_a>(trt_resolve_module(nullptr, "kernel32.dll", "CreateFileA", 0));
    auto wf_fn = reinterpret_cast<fn_wf>(trt_resolve_module(nullptr, "kernel32.dll", "WriteFile", 0));
    auto ch_fn = reinterpret_cast<fn_ch>(trt_resolve_module(nullptr, "kernel32.dll", "CloseHandle", 0));
    auto gfi_ex = reinterpret_cast<fn_gfi_ex>(trt_resolve_module(nullptr, "kernel32.dll", "GetFileInformationByHandleEx", 0));
    auto gfp_w = reinterpret_cast<fn_gfp_w>(trt_resolve_module(nullptr, "kernel32.dll", "GetFinalPathNameByHandleW", 0));
    auto gfp_a = reinterpret_cast<fn_gfp_a>(trt_resolve_module(nullptr, "kernel32.dll", "GetFinalPathNameByHandleA", 0));

    void* fh = cf_a("C:\\wine_lane1_probe.txt", 0xC0000000u, 0, nullptr, 2u /*CREATE_ALWAYS*/, 0x80u, nullptr);
    CHECK(fh && fh != (void*)(uintptr_t)-1, "CreateFileA creates VFS probe file");
    if (fh && fh != (void*)(uintptr_t)-1) {
      u32 written = 0;
      const char payload[] = "hello-msix-vfs";
      CHECK(wf_fn(fh, payload, (u32)(sizeof(payload) - 1), &written, nullptr) == 1 && written == 14u,
            "WriteFile writes 14 bytes to VFS probe file");

      // FileStreamInfo (7), FileCompressionInfo (8), FileAttributeTagInfo (9),
      // FileStandardLinkInfo (11), FileStorageInfo (16), FileAlignmentInfo (17), FileIdInfo (18)
      u8 sbuf[64] = {};
      CHECK(gfi_ex(fh, 7, sbuf, sizeof(sbuf)) == 1 && *(u64*)(sbuf + 8) == 14u,
            "GetFileInformationByHandleEx(FileStreamInfo) reports 14-byte ::$DATA stream");
      u8 cbuf[16] = {};
      CHECK(gfi_ex(fh, 8, cbuf, sizeof(cbuf)) == 1 && *(u64*)cbuf == 14u,
            "GetFileInformationByHandleEx(FileCompressionInfo) reports size");
      u32 tbuf[2] = {};
      CHECK(gfi_ex(fh, 9, tbuf, sizeof(tbuf)) == 1 && tbuf[0] == 0x80u && tbuf[1] == 0u,
            "GetFileInformationByHandleEx(FileAttributeTagInfo) reports normal file");
      u32 lbuf[3] = {};
      CHECK(gfi_ex(fh, 11, lbuf, sizeof(lbuf)) == 1 && lbuf[0] == 1u && lbuf[1] == 1u,
            "GetFileInformationByHandleEx(FileStandardLinkInfo) reports 1 link");
      u32 stbuf[7] = {};
      CHECK(gfi_ex(fh, 16, stbuf, sizeof(stbuf)) == 1 && stbuf[0] == 512u && stbuf[1] == 4096u,
            "GetFileInformationByHandleEx(FileStorageInfo) reports 512/4096 sectors");
      u32 abuf = 99u;
      CHECK(gfi_ex(fh, 17, &abuf, sizeof(abuf)) == 1 && abuf == 0u,
            "GetFileInformationByHandleEx(FileAlignmentInfo) reports byte alignment");
      u64 idbuf[3] = {};
      CHECK(gfi_ex(fh, 18, idbuf, sizeof(idbuf)) == 1 && idbuf[0] == 0x54525431ULL && idbuf[1] != 0,
            "GetFileInformationByHandleEx(FileIdInfo) reports deterministic 128-bit FileId");

      // VOLUME_NAME_GUID (0x1) & GetFinalPathNameByHandleA ERROR_INSUFFICIENT_BUFFER
      u16 guid_path[256] = {};
      u32 glen = gfp_w(fh, guid_path, 256u, 0x1u);
      CHECK(glen > 40u && guid_path[4] == 'V' && guid_path[5] == 'o',
            "GetFinalPathNameByHandleW(VOLUME_NAME_GUID) returns Volume{...} path");
      char tiny[4] = {};
      u32 need = gfp_a(fh, tiny, sizeof(tiny), 0u);
      CHECK(need > sizeof(tiny) && trt_GetLastError() == 122u,
            "GetFinalPathNameByHandleA sets ERROR_INSUFFICIENT_BUFFER on tiny buffer");

      ch_fn(fh);
    }

    // 2. GetCompressedFileSizeA, MoveFileWithProgressA, CopyFileTransactedA, DeleteFileTransactedA
    using fn_gcfs_a = u32 (TRT_STDCALL *)(const char*, u32*);
    auto gcfs_a = reinterpret_cast<fn_gcfs_a>(trt_resolve_module(nullptr, "kernel32.dll", "GetCompressedFileSizeA", 0));
    u32 hi_sz = 99u;
    CHECK(gcfs_a("C:\\wine_lane1_probe.txt", &hi_sz) == 14u && hi_sz == 0u,
          "GetCompressedFileSizeA returns real VFS file size");

    using fn_copy_tx = int (TRT_STDCALL *)(const char*, const char*, void*, void*, int*, u32, void*);
    auto copy_tx = reinterpret_cast<fn_copy_tx>(trt_resolve_module(nullptr, "kernel32.dll", "CopyFileTransactedA", 0));
    CHECK(copy_tx("C:\\wine_lane1_probe.txt", "C:\\wine_lane1_copy.txt", nullptr, nullptr, nullptr, 0, nullptr) == 1,
          "CopyFileTransactedA copies VFS file");

    using fn_mv_prog = int (TRT_STDCALL *)(const char*, const char*, void*, void*, u32);
    auto mv_prog = reinterpret_cast<fn_mv_prog>(trt_resolve_module(nullptr, "kernel32.dll", "MoveFileWithProgressA", 0));
    CHECK(mv_prog("C:\\wine_lane1_copy.txt", "C:\\wine_lane1_moved.txt", nullptr, nullptr, 0x1u) == 1,
          "MoveFileWithProgressA moves VFS file");

    using fn_del_tx = int (TRT_STDCALL *)(const char*, void*);
    auto del_tx = reinterpret_cast<fn_del_tx>(trt_resolve_module(nullptr, "kernel32.dll", "DeleteFileTransactedA", 0));
    CHECK(del_tx("C:\\wine_lane1_moved.txt", nullptr) == 1 && del_tx("C:\\wine_lane1_probe.txt", nullptr) == 1,
          "DeleteFileTransactedA cleans up VFS probe files");

    // 3. Volume, Mount Point, DOS Device, 8.3 Legal Name, TempPath2A, AppModel
    using fn_vol_mp = int (TRT_STDCALL *)(const char*, char*, u32);
    auto vol_mp = reinterpret_cast<fn_vol_mp>(trt_resolve_module(nullptr, "kernel32.dll", "GetVolumeNameForVolumeMountPointA", 0));
    char vol_buf[80] = {};
    CHECK(vol_mp("C:\\", vol_buf, sizeof(vol_buf)) == 1 && strstr(vol_buf, "Volume{54525431") != nullptr,
          "GetVolumeNameForVolumeMountPointA returns VFS volume GUID");

    using fn_ffv_a = void* (TRT_STDCALL *)(char*, u32);
    using fn_fnv_a = int (TRT_STDCALL *)(void*, char*, u32);
    auto ffv_a = reinterpret_cast<fn_ffv_a>(trt_resolve_module(nullptr, "kernel32.dll", "FindFirstVolumeA", 0));
    auto fnv_a = reinterpret_cast<fn_fnv_a>(trt_resolve_module(nullptr, "kernel32.dll", "FindNextVolumeA", 0));
    char fvb[80] = {};
    void* vh = ffv_a(fvb, sizeof(fvb));
    CHECK(vh != (void*)(uintptr_t)-1 && strstr(fvb, "Volume{54525431") != nullptr &&
          fnv_a(vh, fvb, sizeof(fvb)) == 0 && trt_GetLastError() == 18u,
          "FindFirstVolumeA / FindNextVolumeA enumerate single VFS volume");

    using fn_ddd_a = int (TRT_STDCALL *)(u32, const char*, const char*);
    auto ddd_a = reinterpret_cast<fn_ddd_a>(trt_resolve_module(nullptr, "kernel32.dll", "DefineDosDeviceA", 0));
    CHECK(ddd_a(0u, "X:", "\\Device\\HarddiskVolume1") == 1 &&
          ddd_a(0x2u /*DDD_REMOVE_DEFINITION*/, "X:", nullptr) == 1,
          "DefineDosDeviceA adds and removes virtual DOS device");

    using fn_83_a = int (TRT_STDCALL *)(const char*, char*, u32, int*, int*);
    auto chk83 = reinterpret_cast<fn_83_a>(trt_resolve_module(nullptr, "kernel32.dll", "CheckNameLegalDOS8Dot3A", 0));
    int sp = -1, leg = -1;
    CHECK(chk83("README.TXT", nullptr, 0, &sp, &leg) == 1 && leg == 1 && sp == 0,
          "CheckNameLegalDOS8Dot3A accepts legal 8.3 name");
    CHECK(chk83("LONGFILENAME.TEXT", nullptr, 0, &sp, &leg) == 1 && leg == 0,
          "CheckNameLegalDOS8Dot3A rejects >8.3 name");

    using fn_tp2a = u32 (TRT_STDCALL *)(u32, char*);
    auto tp2a = reinterpret_cast<fn_tp2a>(trt_resolve_module(nullptr, "kernel32.dll", "GetTempPath2A", 0));
    char tbuf[128] = {};
    CHECK(tp2a(sizeof(tbuf), tbuf) > 0 && strstr(tbuf, "C:\\") != nullptr,
          "GetTempPath2A returns VFS temp path");

    using fn_pkg = u32 (TRT_STDCALL *)(void*, u32*, u16*);
    auto pkg_full = reinterpret_cast<fn_pkg>(trt_resolve_module(nullptr, "kernel32.dll", "GetPackageFullName", 0));
    u32 plen = 99u;
    CHECK(pkg_full((void*)(uintptr_t)-1, &plen, nullptr) == 15700u && plen == 0u,
          "GetPackageFullName returns APPMODEL_ERROR_NO_PACKAGE for current process");

    // 4. Number & Currency Formatting, FoldString, CalendarInfo, Geo, MUI
    using fn_nf_a = int (TRT_STDCALL *)(u32, u32, const char*, const void*, char*, int);
    auto nf_a = reinterpret_cast<fn_nf_a>(trt_resolve_module(nullptr, "kernel32.dll", "GetNumberFormatA", 0));
    char nbuf[64] = {};
    CHECK(nf_a(0x0409u, 0, "1234567.8", nullptr, nbuf, sizeof(nbuf)) > 0 &&
          strcmp(nbuf, "1,234,567.80") == 0,
          "GetNumberFormatA formats grouped decimal string");

    using fn_cf_a2 = int (TRT_STDCALL *)(u32, u32, const char*, const void*, char*, int);
    auto cf_a2 = reinterpret_cast<fn_cf_a2>(trt_resolve_module(nullptr, "kernel32.dll", "GetCurrencyFormatA", 0));
    char curbuf[64] = {};
    CHECK(cf_a2(0x0409u, 0, "-1234.5", nullptr, curbuf, sizeof(curbuf)) > 0 &&
          strcmp(curbuf, "($1,234.50)") == 0,
          "GetCurrencyFormatA formats negative currency string");

    using fn_fold_w = int (TRT_STDCALL *)(u32, const u16*, int, u16*, int);
    auto fold_w = reinterpret_cast<fn_fold_w>(trt_resolve_module(nullptr, "kernel32.dll", "FoldStringW", 0));
    const u16 fw_in[] = {0xFF11u, 0xFF12u, 0x00DFu, 0};  // fullwidth '1','2' + sharp-s
    u16 fw_out[16] = {};
    int fn_res = fold_w(0x0080u | 0x2000u, fw_in, -1, fw_out, 16);
    CHECK(fn_res == 5 && fw_out[0] == '1' && fw_out[1] == '2' && fw_out[2] == 's' && fw_out[3] == 's',
          "FoldStringW folds fullwidth digits and expands ligatures");

    using fn_cal_a = int (TRT_STDCALL *)(u32, u32, u32, char*, int, u32*);
    auto cal_a = reinterpret_cast<fn_cal_a>(trt_resolve_module(nullptr, "kernel32.dll", "GetCalendarInfoA", 0));
    u32 max_yr = 0;
    char cal_name[64] = {};
    CHECK(cal_a(0x0409u, 1u, 0x20000030u /*CAL_RETURN_NUMBER|CAL_ITWODIGITYEARMAX*/, nullptr, 0, &max_yr) == 2 &&
          max_yr == 2049u,
          "GetCalendarInfoA returns CAL_ITWODIGITYEARMAX=2049");
    CHECK(cal_a(0x0409u, 1u, 0x0002u /*CAL_SCALNAME*/, cal_name, sizeof(cal_name), nullptr) > 0 &&
          strcmp(cal_name, "Gregorian Calendar") == 0,
          "GetCalendarInfoA returns Gregorian Calendar name");

    using fn_geo_n = int (TRT_STDCALL *)(u16*, int);
    auto geo_n = reinterpret_cast<fn_geo_n>(trt_resolve_module(nullptr, "kernel32.dll", "GetUserDefaultGeoName", 0));
    u16 gname[8] = {};
    CHECK(geo_n(gname, 8) == 3 && gname[0] == 'U' && gname[1] == 'S' && gname[2] == 0,
          "GetUserDefaultGeoName returns US");

    using fn_mui_get = int (TRT_STDCALL *)(u32, u32*, u16*, u32*);
    using fn_mui_set = int (TRT_STDCALL *)(u32, const u16*, u32*);
    auto mui_set_t = reinterpret_cast<fn_mui_set>(trt_resolve_module(nullptr, "kernel32.dll", "SetThreadPreferredUILanguages", 0));
    auto mui_get_t = reinterpret_cast<fn_mui_get>(trt_resolve_module(nullptr, "kernel32.dll", "GetThreadPreferredUILanguages", 0));
    const u16 fr_zz[] = {'f','r','-','F','R',0,0};
    u32 nlang = 0, cch_m = 32;
    u16 mbuf[32] = {};
    CHECK(mui_set_t(0x8u, fr_zz, &nlang) == 1 && nlang == 1u &&
          mui_get_t(0x8u, &nlang, mbuf, &cch_m) == 1 && mbuf[0] == 'f' && mbuf[1] == 'r',
          "Set/GetThreadPreferredUILanguages round-trips MUI language list");
    mui_set_t(0x8u, nullptr, &nlang);  // reset to default

    // 5. ProductInfo & QueryIdleProcessorCycleTime
    using fn_prod = int (TRT_STDCALL *)(u32, u32, u32, u32, u32*);
    auto prod = reinterpret_cast<fn_prod>(trt_resolve_module(nullptr, "kernel32.dll", "GetProductInfo", 0));
    u32 ptype = 0;
    CHECK(prod(10u, 0u, 0u, 0u, &ptype) == 1 && ptype == 0x30u,
          "GetProductInfo reports PRODUCT_PROFESSIONAL");

    using fn_idle = int (TRT_STDCALL *)(u32*, u64*);
    auto idle_fn = reinterpret_cast<fn_idle>(trt_resolve_module(nullptr, "kernel32.dll", "QueryIdleProcessorCycleTime", 0));
    u32 ilen = 0;
    CHECK(idle_fn(&ilen, nullptr) == 1 && ilen == 64u,
          "QueryIdleProcessorCycleTime reports 8-CPU buffer size");
    u64 itimes[8] = {};
    CHECK(idle_fn(&ilen, itimes) == 1 && itimes[0] > 0,
          "QueryIdleProcessorCycleTime fills per-CPU idle cycle times");
  }

  if (failures) {
    printf("\nRESULT: %d FAIL\n", failures);
    return 1;
  }
  printf("\nRESULT: ALL PASS\n");
  return 0;
}
