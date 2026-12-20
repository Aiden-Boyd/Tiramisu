// tiramisu/tests/test_shlwapi.cpp
// The shlwapi bridge: a guest runs the path-assembly work every engine
// does at boot (Combine/FindFileName/Append/StripPath/extension helpers/
// IsRelative) through the IAT, plus VFS-backed existence checks.
#include "../src/trt/trt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
int trt_bridge_register_kernel32(void);
int trt_bridge_register_user32(void);
int trt_bridge_register_shlwapi(void);
void trt_vfs_mount(const char* drive_prefix, const char* host_path);
}

// ---- bridge entry points (STAGE 6b) ----
// The bridges are TRT_STDCALL = ms_abi (Win64) on the Linux test host — the
// same ABI the guest uses — so the guest IAT binds the bridge addresses
// DIRECTLY (exactly like the console). The old Win64->SysV asm trampolines
// are gone.
extern "C" {
void* TRT_STDCALL trt_CreateFileW(const u16*, u32, u32, void*, u32, u32, void*);
int TRT_STDCALL trt_CloseHandle(void*);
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
  if (argc < 2) {
    printf("usage: test_shlwapi <guest.exe>\n");
    return 2;
  }
  size_t size = 0;
  u8* file = read_file(argv[1], &size);
  if (!file) { printf("cannot read %s\n", argv[1]); return 2; }

  trt_backend be{&linux_alloc, &linux_protect, &linux_release, &linux_log,
                 nullptr};
  trt_bridge_boot(&be);
  trt_bridge_register_kernel32();
  trt_bridge_register_user32();
  trt_bridge_register_shlwapi();

  char drive[64];
  snprintf(drive, sizeof(drive), "/tmp/opencode/shlwapi-test-%d", getpid());
  mkdir(drive, 0755);  // the mount root must exist for CreateFileW
  trt_vfs_mount("c:", drive);
  {
    static const trt_named_fn k_k32_extra[] = {
        {"CreateFileW", (void*)&trt_CreateFileW},
        {"CloseHandle", (void*)&trt_CloseHandle},
    };
    trt_module_register("kernel32.dll", TRT_ROUTE_BUILTIN, k_k32_extra,
                        (int)(sizeof(k_k32_extra) / sizeof(k_k32_extra[0])));
  }

  printf("tiramisu shlwapi bridge test\n");

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (shlwapi bound)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s\n", trt_errstr(rc));
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");

  const u64 ret = win64_call(img->base + img->entry_rva, 0, 0, 0);
  printf("  guest returned 0x%llx (want 0x7ffff)\n", (unsigned long long)ret);

  CHECK(ret & 0x001u, "PathCombineW -> C:\\dir\\file.txt");
  CHECK(ret & 0x002u, "PathFindFileNameW -> engine.dll");
  CHECK(ret & 0x004u, "PathAppendW -> C:\\sv\\config");
  CHECK(ret & 0x008u, "PathStripPathW -> data.bin");
  CHECK(ret & 0x010u, "PathFindExtensionW -> .cfg");
  CHECK(ret & 0x020u, "PathRemoveExtensionW -> settings");
  CHECK(ret & 0x040u, "PathIsRelativeW: absolute no, relative yes");
  CHECK(ret & 0x080u, "PathFileExistsW TRUE for a file the guest created");
  CHECK(ret & 0x100u, "PathFileExistsW FALSE for a missing file");
  CHECK(ret & 0x200u, "PathIsDirectoryW: file is not a directory");
  CHECK(ret & 0x400u, "StrCmpW ordering + StrCmpIW case-insensitive");
  CHECK(ret & 0x800u, "StrStrW/StrChrW find world at offset 6");
  CHECK(ret & 0x1000u, "PathIsUNCW: UNC yes, local no");
  CHECK(ret & 0x2000u, "PathIsRootW: C:\\ yes, C:\\x no");
  CHECK(ret & 0x4000u, "UrlCanonicalizeW resolves a/../b");
  CHECK(ret & 0x8000u, "PathAppendA -> C:\\sv\\config");
  CHECK(ret & 0x10000u, "StrToIntW: 42 and -7");
  CHECK(ret & 0x20000u, "PathGetArgsW -> /a b");
  CHECK(ret & 0x40000u, "UrlIsW: http yes, local path no");

  // One-argument StrDup and the pointer-returning SHCreateMemStream: both
  // differ from their HRESULT-shaped neighbours, so pin the real signatures.
  {
    typedef u16* (TRT_GUEST_ABI * fn_strdupw)(const u16*);
    typedef char* (TRT_GUEST_ABI * fn_strdupa)(const char*);
    typedef void* (TRT_GUEST_ABI * fn_memstream)(const u8*, u32);
    const fn_strdupw dupw = (fn_strdupw)trt_resolve_module(
        nullptr, "shlwapi.dll", "StrDupW", 0);
    const fn_strdupa dupa = (fn_strdupa)trt_resolve_module(
        nullptr, "shlwapi.dll", "StrDupA", 0);
    const fn_memstream mem = (fn_memstream)trt_resolve_module(
        nullptr, "shlwapi.dll", "SHCreateMemStream", 0);
    CHECK(dupw && dupa && mem, "StrDupW/StrDupA/SHCreateMemStream resolve");
    if (dupw && dupa && mem) {
      const u16 src[] = {'h', 'i', 0};
      u16* copy = dupw(src);
      CHECK(copy && copy != src && copy[0] == 'h' && copy[1] == 'i' &&
                copy[2] == 0,
            "StrDupW(src) -> independent copy");
      char* acopy = dupa("ok");
      CHECK(acopy && acopy[0] == 'o' && acopy[1] == 'k' && acopy[2] == 0,
            "StrDupA(src) -> independent copy");
      const u8 init[] = {1, 2, 3, 4};
      void* stream = mem(init, 4);
      CHECK(stream != nullptr, "SHCreateMemStream(bytes, 4) -> IStream");
      if (stream) {
        void** vt = *(void***)stream;
        typedef i32 (TRT_GUEST_ABI * fn_read)(void*, void*, u32, u32*);
        typedef u32 (TRT_GUEST_ABI * fn_release)(void*);
        u8 buf[4] = {};
        u32 got = 0;
        CHECK(((fn_read)vt[3])(stream, buf, 4, &got) == 0 && got == 4 &&
                  buf[0] == 1 && buf[3] == 4,
              "IStream::Read returns the initial bytes");
        CHECK(((fn_release)vt[2])(stream) == 0, "IStream::Release -> 0");
      }
    }
  }


  // Lane 6: Wine POSIX-to-MSIX shlwapi export completion tests (86 exports)
  {
    const char* k_new_shw[] = {
        "PathCombineA", "PathCanonicalizeA", "PathRemoveExtensionA", "PathIsRelativeA",
        "PathStripPathA", "PathGetDriveNumberA", "PathAddExtensionW", "PathAddExtensionA",
        "PathRenameExtensionW", "PathRenameExtensionA", "PathBuildRootW", "PathBuildRootA",
        "PathCommonPrefixW", "PathCommonPrefixA", "PathFindNextComponentW", "PathFindNextComponentA",
        "PathIsDirectoryEmptyW", "PathIsDirectoryEmptyA", "PathIsFileSpecW", "PathIsFileSpecA",
        "PathIsPrefixW", "PathIsPrefixA", "PathRelativePathToW", "PathRelativePathToA",
        "PathRemoveArgsW", "PathRemoveArgsA", "PathRemoveBlanksW", "PathRemoveBlanksA",
        "PathSearchAndQualifyW", "PathSearchAndQualifyA", "PathCreateFromUrlW", "PathCreateFromUrlA",
        "PathIsValidCharA", "SHStrDupA", "StrToIntExW", "StrToIntExA",
        "StrToInt64ExW", "StrToInt64ExA", "StrFormatByteSizeW", "StrFormatByteSize64A",
        "StrFormatByteSizeA", "StrCatBuffW", "StrCatBuffA", "StrCSpnW", "StrCSpnA",
        "StrCSpnIW", "StrCSpnIA", "StrSpnW", "StrSpnA", "StrPBrkW", "StrPBrkA",
        "StrCmpLogicalW", "StrRStrIW", "StrRStrIA", "ChrCmpIW", "ChrCmpIA",
        "StrRetToBufW", "StrRetToBufA", "StrRetToStrA", "SHAnsiToUnicode", "SHUnicodeToAnsi",
        "UrlCompareW", "UrlCompareA", "UrlGetLocationW", "UrlGetLocationA",
        "UrlApplySchemeW", "UrlApplySchemeA", "HashData", "IsOS",
        "SHGetValueW", "SHGetValueA", "SHSetValueW", "SHSetValueA",
        "SHDeleteValueW", "SHDeleteValueA", "SHQueryValueExW", "SHQueryValueExA",
        "SHRegGetValueW", "SHRegGetValueA",
        "SHCreateStreamOnFileW", "SHCreateStreamOnFileA", "SHCreateStreamOnFileEx",
        "IStream_Read", "IStream_Write", "IStream_Reset", "IStream_Size",
    };
    int all_resolved = 1;
    for (size_t i = 0; i < sizeof(k_new_shw) / sizeof(k_new_shw[0]); ++i) {
      if (!trt_resolve_module(nullptr, "shlwapi.dll", k_new_shw[i], 0)) {
        printf("  FAIL resolve shlwapi!%s\n", k_new_shw[i]);
        all_resolved = 0;
      }
    }
    CHECK(all_resolved == 1, "all 86 new shlwapi exports resolve");

    // Path helpers
    typedef char* (TRT_GUEST_ABI * fn_pcomb_a)(char*, const char*, const char*);
    typedef int (TRT_GUEST_ABI * fn_paddext_a)(char*, const char*);
    typedef int (TRT_GUEST_ABI * fn_prenext_a)(char*, const char*);
    typedef char* (TRT_GUEST_ABI * fn_pbroot_a)(char*, int);
    typedef int (TRT_GUEST_ABI * fn_pcomm_a)(const char*, const char*, char*);
    typedef int (TRT_GUEST_ABI * fn_prel_a)(char*, const char*, u32, const char*, u32);
    typedef int (TRT_GUEST_ABI * fn_pfromurl_a)(const char*, char*, u32*, u32);
    auto pcomb = (fn_pcomb_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathCombineA", 0);
    auto padd = (fn_paddext_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathAddExtensionA", 0);
    auto pren = (fn_prenext_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathRenameExtensionA", 0);
    auto pbroot = (fn_pbroot_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathBuildRootA", 0);
    auto pcomm = (fn_pcomm_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathCommonPrefixA", 0);
    auto prel = (fn_prel_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathRelativePathToA", 0);
    auto pfromurl = (fn_pfromurl_a)trt_resolve_module(nullptr, "shlwapi.dll", "PathCreateFromUrlA", 0);

    char pb[260] = {};
    CHECK(pcomb(pb, "C:\\Games", "save") && strcmp(pb, "C:\\Games\\save") == 0, "PathCombineA");
    CHECK(padd(pb, ".dat") == 1 && strcmp(pb, "C:\\Games\\save.dat") == 0, "PathAddExtensionA");
    CHECK(pren(pb, ".bak") == 1 && strcmp(pb, "C:\\Games\\save.bak") == 0, "PathRenameExtensionA");
    CHECK(pbroot(pb, 2) && strcmp(pb, "C:\\") == 0, "PathBuildRootA(2) -> C:\\");
    CHECK(pcomm("C:\\Games\\A\\x", "C:\\Games\\B\\y", pb) == 8 && strcmp(pb, "C:\\Games") == 0, "PathCommonPrefixA");
    CHECK(prel(pb, "C:\\Games\\A", 0x10u, "C:\\Games\\B\\f.txt", 0) == 1 && strcmp(pb, "..\\B\\f.txt") == 0, "PathRelativePathToA");
    u32 ulen = sizeof(pb);
    CHECK(pfromurl("file:///C:/Games/My%20Save.dat", pb, &ulen, 0) == 0 && strcmp(pb, "C:\\Games\\My Save.dat") == 0, "PathCreateFromUrlA");

    // String & logical compare & HashData & IsOS
    typedef int (TRT_GUEST_ABI * fn_logical_w)(const u16*, const u16*);
    typedef int (TRT_GUEST_ABI * fn_s2i64_a)(const char*, u32, i64*);
    typedef char* (TRT_GUEST_ABI * fn_fmt_bs_a)(i64, char*, u32);
    typedef int (TRT_GUEST_ABI * fn_hash)(const u8*, u32, u8*, u32);
    typedef int (TRT_GUEST_ABI * fn_isos)(u32);
    auto logical_w = (fn_logical_w)trt_resolve_module(nullptr, "shlwapi.dll", "StrCmpLogicalW", 0);
    auto s2i64 = (fn_s2i64_a)trt_resolve_module(nullptr, "shlwapi.dll", "StrToInt64ExA", 0);
    auto fmt_bs = (fn_fmt_bs_a)trt_resolve_module(nullptr, "shlwapi.dll", "StrFormatByteSize64A", 0);
    auto hash_fn = (fn_hash)trt_resolve_module(nullptr, "shlwapi.dll", "HashData", 0);
    auto isos = (fn_isos)trt_resolve_module(nullptr, "shlwapi.dll", "IsOS", 0);
    const u16 f2[] = {'f', 'i', 'l', 'e', '2', 0};
    const u16 f10[] = {'f', 'i', 'l', 'e', '1', '0', 0};
    CHECK(logical_w(f2, f10) < 0 && logical_w(f10, f2) > 0, "StrCmpLogicalW orders file2 < file10");
    i64 hv = 0;
    CHECK(s2i64("0x1A2B", 1, &hv) == 1 && hv == 0x1A2B, "StrToInt64ExA parses hex");
    fmt_bs(2048, pb, sizeof(pb));
    CHECK(strstr(pb, "2.0 KB") != nullptr, "StrFormatByteSize64A formats KB");
    u8 h1[4] = {}, h2[4] = {};
    const u8 msg1[] = {'a', 'b', 'c'}, msg2[] = {'a', 'b', 'd'};
    CHECK(hash_fn(msg1, 3, h1, 4) == 0 && hash_fn(msg2, 3, h2, 4) == 0 && memcmp(h1, h2, 4) != 0,
          "HashData produces deterministic distinct hashes");
    CHECK(isos(0) == 1 && isos(1) == 1, "IsOS(OS_WINDOWS/OS_NT) -> TRUE");

    // SHCreateStreamOnFileA + IStream_Write / Reset / Size / Read
    typedef int (TRT_GUEST_ABI * fn_fstm_a)(const char*, u32, void**);
    typedef int (TRT_GUEST_ABI * fn_is_w)(void*, const void*, u32);
    typedef int (TRT_GUEST_ABI * fn_is_r)(void*, void*, u32);
    typedef int (TRT_GUEST_ABI * fn_is_rst)(void*);
    typedef int (TRT_GUEST_ABI * fn_is_sz)(void*, u64*);
    auto fstm_a = (fn_fstm_a)trt_resolve_module(nullptr, "shlwapi.dll", "SHCreateStreamOnFileA", 0);
    auto is_w = (fn_is_w)trt_resolve_module(nullptr, "shlwapi.dll", "IStream_Write", 0);
    auto is_r = (fn_is_r)trt_resolve_module(nullptr, "shlwapi.dll", "IStream_Read", 0);
    auto is_rst = (fn_is_rst)trt_resolve_module(nullptr, "shlwapi.dll", "IStream_Reset", 0);
    auto is_sz = (fn_is_sz)trt_resolve_module(nullptr, "shlwapi.dll", "IStream_Size", 0);
    void* stm = nullptr;
    CHECK(fstm_a("C:\\lane6_stream.bin", 0x1002u /* STGM_CREATE|STGM_READWRITE */, &stm) == 0 && stm != nullptr,
          "SHCreateStreamOnFileA creates VFS stream");
    if (stm) {
      const char payload[] = "MSIX_OK";
      u64 sz = 0;
      char rbuf[16] = {};
      CHECK(is_w(stm, payload, 7) == 0 && is_sz(stm, &sz) == 0 && sz == 7,
            "IStream_Write + IStream_Size -> 7");
      CHECK(is_rst(stm) == 0 && is_r(stm, rbuf, 7) == 0 && memcmp(rbuf, "MSIX_OK", 7) == 0,
            "IStream_Reset + IStream_Read round-trips payload");
      void** vt = *(void***)stm;
      typedef u32 (TRT_GUEST_ABI * fn_rel)(void*);
      ((fn_rel)vt[2])(stm);
    }
  }

  free(file);
  if (failures) {
    printf("RESULT: %d FAIL\n", failures);
    return 1;
  }
  printf("RESULT: ALL PASS\n");
  return 0;
}
