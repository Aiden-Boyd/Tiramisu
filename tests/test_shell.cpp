// tiramisu/tests/test_shell.cpp
// The shell32 bridge: a guest runs the folder-lookup boot path
// (SHGetFolderPath W/A, SHGetKnownFolderPath, IMalloc, ShellExecute)
// through the IAT; the VFS verifies the created directory works.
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
int trt_bridge_register_shell(void);
void trt_vfs_mount(const char* drive_prefix, const char* host_path);
}

// ---- bridge entry points (STAGE 6b) ----
// The bridges are TRT_STDCALL = ms_abi (Win64) on the Linux test host — the
// same ABI the guest uses — so the guest IAT binds the bridge addresses
// DIRECTLY (exactly like the console). The old Win64->SysV asm trampolines
// are gone.
extern "C" {
void* TRT_STDCALL trt_CreateFileW(const u16*, u32, u32, void*, u32, u32, void*);
int TRT_STDCALL trt_WriteFile(void*, const void*, u32, u32*, void*);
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
    printf("usage: test_shell <guest.exe>\n");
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
  trt_bridge_register_shell();

  // mount C: into a scratch dir so FLAG_CREATE lands somewhere real
  char drive[64];
  snprintf(drive, sizeof(drive), "/tmp/opencode/shell-test-%d", getpid());
  trt_vfs_mount("c:", drive);

  // the guest binds the bridge addresses DIRECTLY (ms_abi = guest ABI,
  // exactly like the console IAT)
  {
    static const trt_named_fn k_k32_extra[] = {
        {"CreateFileW", (void*)&trt_CreateFileW},
        {"WriteFile", (void*)&trt_WriteFile},
        {"CloseHandle", (void*)&trt_CloseHandle},
    };
    trt_module_register("kernel32.dll", TRT_ROUTE_BUILTIN, k_k32_extra,
                        (int)(sizeof(k_k32_extra) / sizeof(k_k32_extra[0])));
  }

  printf("tiramisu shell32 bridge test\n");

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (shell32 bound)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s\n", trt_errstr(rc));
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");

  const u64 ret = win64_call(img->base + img->entry_rva, 0, 0, 0);
  printf("  guest returned 0x%llx (want 0x1fffd)\n", (unsigned long long)ret);

  // dump the whole guest .data (0x50 bytes at RVA 0x3000) as u32s

  CHECK(ret & 0x001u, "SHGetFolderPathW(MYDOCUMENTS) -> Documents path");
  CHECK(ret & 0x004u, "SHGetFolderPathW(LOCAL_APPDATA) -> AppData/Local");
  CHECK(ret & 0x008u, "SHGetFolderPathA matches the W form");
  CHECK(ret & 0x010u, "SHGetKnownFolderPath(SavedGames) -> Saved Games");
  CHECK(ret & 0x020u, "unknown csidl -> E_FAIL (fail-visible)");
  CHECK(ret & 0x040u, "SHGetMalloc -> Alloc/Free round-trip");
  CHECK(ret & 0x080u, "ShellExecuteExW -> FALSE (no shell, named)");
  CHECK(ret & 0x100u, "FLAG_CREATE: save.cfg written into the created dir");
  CHECK(ret & 0x200u, "SHGetFolderPathW(PROGRAM_FILES) -> C:\\Program Files");
  CHECK(ret & 0x400u, "SHGetSpecialFolderPathW(APPDATA) -> AppData\\Roaming");
  CHECK(ret & 0x800u, "SHGetFileInfoW(save.cfg) display name -> save.cfg");
  CHECK(ret & 0x1000u, "SHGetSpecialFolderLocation -> non-null PIDL");
  CHECK(ret & 0x2000u, "SHGetPathFromIDListW round-trips the PIDL");
  CHECK(ret & 0x4000u, "SHCreateDirectoryExW nested dir + file inside it");
  CHECK(ret & 0x8000u, "SHGetDiskFreeSpaceExW -> non-zero free space");
  CHECK(ret & 0x10000u, "SHGetSettings ran (SHELLFLAGSTATE read path)");

  // host-side observation: the directory tree really exists
  char docs[128], save[160];
  snprintf(docs, sizeof(docs), "%s/users/player/Documents", drive);
  snprintf(save, sizeof(save), "%s/users/player/Documents/save.cfg", drive);
  struct stat st;
  CHECK(stat(docs, &st) == 0, "host: Documents dir exists on the VFS mount");
  CHECK(stat(save, &st) == 0 && st.st_size == 4,
        "host: save.cfg exists with 4 bytes");
  char nested[192];
  snprintf(nested, sizeof(nested), "%s/users/player/Documents/nested/deep",
           drive);
  CHECK(stat(nested, &st) == 0, "host: nested/deep dir exists on the VFS mount");

  // icon extraction: SDL2 imports ExtractIconExW at LOAD time, so the
  // export must exist AND answer honestly (zero icons, out-params cleared).
  {
    typedef u32 (TRT_GUEST_ABI * fn_extractex)(const u16*, int, void**, void**, u32);
    typedef void* (TRT_GUEST_ABI * fn_extractone)(void*, const u16*, u32);
    const fn_extractex ex = (fn_extractex)trt_resolve_module(
        nullptr, "shell32.dll", "ExtractIconExW", 0);
    const fn_extractone one = (fn_extractone)trt_resolve_module(
        nullptr, "shell32.dll", "ExtractIconW", 0);
    CHECK(ex != nullptr && one != nullptr,
          "shell32!ExtractIconExW/ExtractIconW resolve (SDL2 load path)");
    if (ex && one) {
      void* large = (void*)(uintptr_t)1;
      void* small = (void*)(uintptr_t)1;
      const u16 fake[] = {'C', ':', '\\', 'x', '.', 'e', 'x', 'e', 0};
      CHECK(ex(fake, 0, &large, &small, 1) == 0 && !large && !small,
            "ExtractIconExW -> 0 icons, both out-params cleared");
      CHECK(one(nullptr, fake, 0) == nullptr,
            "ExtractIconW -> NULL (no icon extraction on console)");
      CHECK(ex(nullptr, 0, nullptr, nullptr, 0) == 0,
            "ExtractIconExW(NULL file, no out-params) -> 0, no crash");
    }
  }

  // new shell32 exports resolve and answer honestly from the host side
  {
    typedef u32 (TRT_GUEST_ABI * fn_dragq)(void*, u32, u16*, u32);
    typedef void (TRT_GUEST_ABI * fn_settings)(u32*, u32);
    const fn_dragq dq = (fn_dragq)trt_resolve_module(
        nullptr, "shell32.dll", "DragQueryFileW", 0);
    const fn_settings ss = (fn_settings)trt_resolve_module(
        nullptr, "shell32.dll", "SHGetSettings", 0);
    CHECK(dq != nullptr, "shell32!DragQueryFileW resolves");
    CHECK(ss != nullptr, "shell32!SHGetSettings resolves");
    if (dq) {
      CHECK(dq(nullptr, 0xFFFFFFFFu, nullptr, 0) == 0,
            "DragQueryFileW(NULL hdrop, count) -> 0, no crash");
    }
    if (ss) {
      u32 flags = 0;
      ss(&flags, 0x1u);
      CHECK(true, "SHGetSettings(&flags, SSF_SHOWALLOBJECTS) runs, no crash");
    }
  }


  // Lane 6: Wine POSIX-to-MSIX shell32 export completion tests (31 exports)
  {
    const char* k_new_shell[] = {
        "ILGetSize", "ILGetNext", "ILFindLastID", "ILRemoveLastID", "ILClone",
        "ILCloneFirst", "ILCombine", "ILIsEqual", "ILIsParent", "ILFindChild",
        "ILCreateFromPathW", "ILCreateFromPathA", "SHILCreateFromPath",
        "SHGetKnownFolderIDList", "SHGetFolderPathAndSubDirW", "SHGetFolderPathAndSubDirA",
        "SHGetPathFromIDListEx", "SHCreateDirectory", "SHGetDiskFreeSpaceExA",
        "SHGetDiskFreeSpaceA", "SHAlloc", "SHFree", "SHFreeNameMappings",
        "IsUserAnAdmin", "SHRestricted", "DoEnvironmentSubstW", "DoEnvironmentSubstA",
        "FindExecutableW", "FindExecutableA", "SHQueryRecycleBinW", "SHQueryRecycleBinA",
    };
    int all_resolved = 1;
    for (size_t i = 0; i < sizeof(k_new_shell) / sizeof(k_new_shell[0]); ++i) {
      if (!trt_resolve_module(nullptr, "shell32.dll", k_new_shell[i], 0)) {
        printf("  FAIL resolve shell32!%s\n", k_new_shell[i]);
        all_resolved = 0;
      }
    }
    CHECK(all_resolved == 1, "all 31 new shell32 exports resolve");

    // PIDL round-trip & hierarchy ops
    typedef void* (TRT_GUEST_ABI * fn_il_create_a)(const char*);
    typedef void* (TRT_GUEST_ABI * fn_il_clone)(const void*);
    typedef void* (TRT_GUEST_ABI * fn_il_combine)(const void*, const void*);
    typedef u32 (TRT_GUEST_ABI * fn_il_size)(const void*);
    typedef int (TRT_GUEST_ABI * fn_il_eq)(const void*, const void*);
    typedef int (TRT_GUEST_ABI * fn_il_parent)(const void*, const void*, int);
    typedef void* (TRT_GUEST_ABI * fn_il_child)(const void*, const void*);
    typedef int (TRT_GUEST_ABI * fn_il_rmlast)(void*);
    typedef void (TRT_GUEST_ABI * fn_il_free)(void*);
    typedef int (TRT_GUEST_ABI * fn_path_ex)(const void*, u16*, u32, u32);
    auto il_create = (fn_il_create_a)trt_resolve_module(nullptr, "shell32.dll", "ILCreateFromPathA", 0);
    auto il_clone = (fn_il_clone)trt_resolve_module(nullptr, "shell32.dll", "ILClone", 0);
    auto il_combine = (fn_il_combine)trt_resolve_module(nullptr, "shell32.dll", "ILCombine", 0);
    auto il_size = (fn_il_size)trt_resolve_module(nullptr, "shell32.dll", "ILGetSize", 0);
    auto il_eq = (fn_il_eq)trt_resolve_module(nullptr, "shell32.dll", "ILIsEqual", 0);
    auto il_parent = (fn_il_parent)trt_resolve_module(nullptr, "shell32.dll", "ILIsParent", 0);
    auto il_child = (fn_il_child)trt_resolve_module(nullptr, "shell32.dll", "ILFindChild", 0);
    auto il_rmlast = (fn_il_rmlast)trt_resolve_module(nullptr, "shell32.dll", "ILRemoveLastID", 0);
    auto il_free = (fn_il_free)trt_resolve_module(nullptr, "shell32.dll", "ILFree", 0);
    auto path_ex = (fn_path_ex)trt_resolve_module(nullptr, "shell32.dll", "SHGetPathFromIDListEx", 0);

    void* p1 = il_create("C:\\users\\player");
    void* p2 = il_create("Documents");
    void* c1 = il_clone(p1);
    void* comb = il_combine(p1, p2);
    CHECK(p1 && p2 && c1 && comb, "ILCreateFromPathA/ILClone/ILCombine succeed");
    CHECK(il_eq(p1, c1) == 1 && il_eq(p1, p2) == 0, "ILIsEqual compares PIDLs");
    CHECK(il_size(comb) == il_size(p1) + il_size(p2) - 2, "ILGetSize matches combined length");
    CHECK(il_parent(p1, comb, 1) == 1 && il_child(p1, comb) != nullptr, "ILIsParent/ILFindChild match prefix");
    CHECK(il_rmlast(comb) == 1 && il_eq(p1, comb) == 1, "ILRemoveLastID restores parent");
    u16 wpath[260] = {};
    CHECK(path_ex(p1, wpath, 260, 0) == 1 && wpath[0] == 'C' && wpath[1] == ':', "SHGetPathFromIDListEx decodes PIDL");
    il_free(p1); il_free(p2); il_free(c1); il_free(comb);

    // SHGetKnownFolderIDList + SHGetFolderPathAndSubDirA
    typedef int (TRT_GUEST_ABI * fn_kf_idlist)(const u8*, u32, void*, void**);
    typedef int (TRT_GUEST_ABI * fn_subdir_a)(void*, u32, void*, u32, const char*, char*);
    auto kf_idlist = (fn_kf_idlist)trt_resolve_module(nullptr, "shell32.dll", "SHGetKnownFolderIDList", 0);
    auto subdir_a = (fn_subdir_a)trt_resolve_module(nullptr, "shell32.dll", "SHGetFolderPathAndSubDirA", 0);
    const u8 k_docs_guid[16] = {0xD0, 0x9A, 0xD3, 0xFD, 0x8F, 0x23, 0xAF, 0x46,
                                0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7};
    void* kpidl = nullptr;
    CHECK(kf_idlist(k_docs_guid, 0, nullptr, &kpidl) == 0 && kpidl != nullptr, "SHGetKnownFolderIDList(Documents) -> S_OK");
    if (kpidl) il_free(kpidl);
    char sbuf[260] = {};
    CHECK(subdir_a(nullptr, 0x8005u /* CSIDL_PERSONAL|CREATE */, nullptr, 0, "MyGame\\Saves", sbuf) == 0 &&
              strstr(sbuf, "Documents\\MyGame\\Saves") != nullptr,
          "SHGetFolderPathAndSubDirA appends subdir and creates folder");

    // DoEnvironmentSubstA / IsUserAnAdmin / SHRestricted / SHQueryRecycleBinA / SHAlloc
    typedef u32 (TRT_GUEST_ABI * fn_env_a)(char*, u32);
    typedef int (TRT_GUEST_ABI * fn_admin)(void);
    typedef u32 (TRT_GUEST_ABI * fn_restr)(u32);
    typedef void* (TRT_GUEST_ABI * fn_shalloc)(u64);
    typedef void (TRT_GUEST_ABI * fn_shfree)(void*);
    struct rb_info { u32 cbSize; i64 i64Size; i64 i64NumItems; };
    typedef int (TRT_GUEST_ABI * fn_qrb_a)(const char*, rb_info*);
    auto env_a = (fn_env_a)trt_resolve_module(nullptr, "shell32.dll", "DoEnvironmentSubstA", 0);
    auto is_admin = (fn_admin)trt_resolve_module(nullptr, "shell32.dll", "IsUserAnAdmin", 0);
    auto restr = (fn_restr)trt_resolve_module(nullptr, "shell32.dll", "SHRestricted", 0);
    auto shalloc = (fn_shalloc)trt_resolve_module(nullptr, "shell32.dll", "SHAlloc", 0);
    auto shfree = (fn_shfree)trt_resolve_module(nullptr, "shell32.dll", "SHFree", 0);
    auto qrb_a = (fn_qrb_a)trt_resolve_module(nullptr, "shell32.dll", "SHQueryRecycleBinA", 0);
    char ebuf[260];
    snprintf(ebuf, sizeof(ebuf), "%%LOCALAPPDATA%%\\TestGame");
    u32 er = env_a(ebuf, sizeof(ebuf));
    CHECK((er >> 16) == 1 && strcmp(ebuf, "C:\\users\\player\\AppData\\Local\\TestGame") == 0,
          "DoEnvironmentSubstA expands %LOCALAPPDATA% to MSIX C: path");
    CHECK(is_admin() == 0 && restr(1) == 0, "IsUserAnAdmin=0 and SHRestricted=0 in MSIX");
    void* m = shalloc(64);
    CHECK(m != nullptr, "SHAlloc/SHFree work");
    shfree(m);
    rb_info rbi = {sizeof(rb_info), -1, -1};
    CHECK(qrb_a("C:\\", &rbi) == 0 && rbi.i64Size == 0 && rbi.i64NumItems == 0,
          "SHQueryRecycleBinA returns S_OK with empty bin");
  }

  free(file);
  if (failures) {
    printf("RESULT: %d FAIL\n", failures);
    return 1;
  }
  printf("RESULT: ALL PASS\n");
  return 0;
}
