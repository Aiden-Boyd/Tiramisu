// tiramisu/tests/test_comctl.cpp
// The comctl32 bridge: a freestanding guest imports InitCommonControlsEx
// through the IAT, the bridge accepts it and LOGS the dwICC flags; the
// harness observes the log lines and the guest's return bits.
#include "../src/trt/trt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
int trt_bridge_register_kernel32(void);
int trt_bridge_register_user32(void);
int trt_bridge_register_comctl(void);
}

namespace {

// ---- log capture: the flags line is the host-side proof ----
char g_log[128][256];
int g_log_count = 0;
bool log_contains(const char* needle) {
  for (int i = 0; i < g_log_count; ++i)
    if (strstr(g_log[i], needle)) return true;
  return false;
}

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
void linux_log(const char* line) {
  printf("  [trt] %s\n", line);
  if (g_log_count < 128)
    snprintf(g_log[g_log_count++], sizeof(g_log[0]), "%s", line);
}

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
    printf("usage: test_comctl <guest.exe>\n");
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
  trt_bridge_register_comctl();

  printf("tiramisu comctl32 bridge test\n");

  // the bridge must be registered BUILTIN before the guest maps
  CHECK(trt_module_route("comctl32.dll") == TRT_ROUTE_BUILTIN,
        "comctl32.dll routes BUILTIN");

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (comctl32 bound through the IAT)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s (%s)\n", trt_errstr(rc),
           img ? img->last_detail : "no image");
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");

  const u64 ret = win64_call(img->base + img->entry_rva, 0, 0, 0);
  printf("  guest returned 0x%llx (want 0xfff)\n", (unsigned long long)ret);

  CHECK((ret & 0x01u) != 0, "InitCommonControls ran through the IAT");
  CHECK((ret & 0x02u) != 0, "InitCommonControlsEx(ICC_BAR_CLASSES) -> TRUE");
  CHECK((ret & 0x04u) != 0,
        "InitCommonControlsEx(STANDARD|DATE) -> TRUE");
  CHECK((ret & 0x08u) != 0, "InitCommonControlsEx(NULL) -> FALSE");
  CHECK((ret & 0x10u) != 0, "ImageList_Create -> non-null handle");
  CHECK((ret & 0x20u) != 0, "ImageList_Add -> 0, count 1, cell 32x32");
  CHECK((ret & 0x40u) != 0, "ImageList_SetIconSize -> 16x16 cell");
  CHECK((ret & 0x80u) != 0, "ImageList_GetIcon + GetImageInfo rc 16x16");
  CHECK((ret & 0x100u) != 0, "ImageList_ReplaceIcon + Remove empties list");
  CHECK((ret & 0x200u) != 0, "ImageList BkColor set/get round-trip");
  CHECK((ret & 0x400u) != 0, "ImageList drag sequence Begin/Enter/Move/Leave");
  CHECK((ret & 0x800u) != 0, "ImageList Draw/DrawEx accept, Destroy frees");

  // host-side: the flags reached the log (the named-log rule)
  CHECK(log_contains("comctl32: InitCommonControlsEx dwICC=0x4 (Bar)"),
        "log names dwICC=0x4 as Bar");
  CHECK(log_contains("dwICC=0x4100 (Date+Standard)"),
        "log names multi-flag request as Standard+Date");
  CHECK(log_contains("InitCommonControls (all classes accepted)"),
        "log names the no-arg call");


  // Lane 6: Wine POSIX-to-MSIX comctl32 export completion tests (38 exports)
  {
    const char* k_new_cc[] = {
        "GetWindowSubclass", "ImageList_AddIcon", "ImageList_Duplicate", "ImageList_Copy",
        "ImageList_GetImageRect", "ImageList_GetFlags", "ImageList_SetFlags",
        "ImageList_SetOverlayImage", "ImageList_GetDragImage", "ImageList_DrawIndirect",
        "ImageList_Replace",
        "DPA_Create", "DPA_CreateEx", "DPA_Destroy", "DPA_DestroyCallback",
        "DPA_Grow", "DPA_Clone", "DPA_GetPtr", "DPA_GetPtrIndex",
        "DPA_InsertPtr", "DPA_SetPtr", "DPA_DeletePtr", "DPA_DeleteAllPtrs",
        "DPA_EnumCallback", "DPA_Sort", "DPA_Search",
        "DSA_Create", "DSA_Destroy", "DSA_DestroyCallback",
        "DSA_GetItem", "DSA_GetItemPtr", "DSA_InsertItem", "DSA_SetItem",
        "DSA_DeleteItem", "DSA_DeleteAllItems", "DSA_EnumCallback",
        "InitMUILanguage", "GetMUILanguage",
    };
    int all_resolved = 1;
    for (size_t i = 0; i < sizeof(k_new_cc) / sizeof(k_new_cc[0]); ++i) {
      if (!trt_resolve_module(nullptr, "comctl32.dll", k_new_cc[i], 0)) {
        printf("  FAIL resolve comctl32!%s\n", k_new_cc[i]);
        all_resolved = 0;
      }
    }
    CHECK(all_resolved == 1, "all 38 new comctl32 exports resolve");

    // GetWindowSubclass + SetWindowSubclass in-place update
    typedef int (TRT_GUEST_ABI * fn_setsub)(void*, void*, u64, u64);
    typedef int (TRT_GUEST_ABI * fn_getsub)(void*, void*, u64, u64*);
    typedef int (TRT_GUEST_ABI * fn_remsub)(void*, void*, u64);
    auto setsub = (fn_setsub)trt_resolve_module(nullptr, "comctl32.dll", "SetWindowSubclass", 0);
    auto getsub = (fn_getsub)trt_resolve_module(nullptr, "comctl32.dll", "GetWindowSubclass", 0);
    auto remsub = (fn_remsub)trt_resolve_module(nullptr, "comctl32.dll", "RemoveWindowSubclass", 0);
    u64 rd = 0;
    CHECK(setsub((void*)0x100, (void*)0x200, 7, 42) == 1 &&
              getsub((void*)0x100, (void*)0x200, 7, &rd) == 1 && rd == 42,
          "SetWindowSubclass/GetWindowSubclass round-trip");
    CHECK(setsub((void*)0x100, (void*)0x200, 7, 99) == 1 &&
              getsub((void*)0x100, (void*)0x200, 7, &rd) == 1 && rd == 99,
          "SetWindowSubclass updates refdata in place");
    CHECK(remsub((void*)0x100, (void*)0x200, 7) == 1 &&
              getsub((void*)0x100, (void*)0x200, 7, &rd) == 0,
          "RemoveWindowSubclass removes entry");

    // ImageList_Duplicate / GetFlags / GetImageRect / SetOverlayImage
    typedef void* (TRT_GUEST_ABI * fn_il_create)(int, int, u32, int, int);
    typedef int (TRT_GUEST_ABI * fn_il_add)(void*, void*, void*);
    typedef void* (TRT_GUEST_ABI * fn_il_dup)(void*);
    typedef u32 (TRT_GUEST_ABI * fn_il_flags)(void*);
    typedef int (TRT_GUEST_ABI * fn_il_rect)(void*, int, int*);
    typedef int (TRT_GUEST_ABI * fn_il_ovl)(void*, int, int);
    typedef int (TRT_GUEST_ABI * fn_il_cnt)(void*);
    typedef int (TRT_GUEST_ABI * fn_il_del)(void*);
    auto il_cr = (fn_il_create)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_Create", 0);
    auto il_ad = (fn_il_add)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_Add", 0);
    auto il_du = (fn_il_dup)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_Duplicate", 0);
    auto il_fl = (fn_il_flags)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_GetFlags", 0);
    auto il_rc = (fn_il_rect)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_GetImageRect", 0);
    auto il_ov = (fn_il_ovl)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_SetOverlayImage", 0);
    auto il_cn = (fn_il_cnt)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_GetImageCount", 0);
    auto il_ds = (fn_il_del)trt_resolve_module(nullptr, "comctl32.dll", "ImageList_Destroy", 0);
    void* il1 = il_cr(24, 24, 0x20u, 2, 2);
    il_ad(il1, nullptr, nullptr);
    void* il2 = il_du(il1);
    int rc[4] = {};
    CHECK(il2 != nullptr && il_cn(il2) == 1 && il_fl(il2) == 0x20u, "ImageList_Duplicate preserves count and flags");
    CHECK(il_rc(il2, 0, rc) == 1 && rc[2] == 24 && rc[3] == 24, "ImageList_GetImageRect returns 24x24");
    CHECK(il_ov(il2, 0, 1) == 1, "ImageList_SetOverlayImage accepts valid slot");
    il_ds(il1); il_ds(il2);

    // DPA sort + binary search
    typedef void* (TRT_GUEST_ABI * fn_dpa_cr)(int);
    typedef int (TRT_GUEST_ABI * fn_dpa_ins)(void*, int, void*);
    typedef void* (TRT_GUEST_ABI * fn_dpa_get)(void*, i64);
    typedef int (TRT_GUEST_ABI * fn_dpa_sort)(void*, void*, i64);
    typedef int (TRT_GUEST_ABI * fn_dpa_srch)(void*, void*, int, void*, i64, u32);
    typedef int (TRT_GUEST_ABI * fn_dpa_dst)(void*);
    auto dpa_cr = (fn_dpa_cr)trt_resolve_module(nullptr, "comctl32.dll", "DPA_Create", 0);
    auto dpa_ins = (fn_dpa_ins)trt_resolve_module(nullptr, "comctl32.dll", "DPA_InsertPtr", 0);
    auto dpa_get = (fn_dpa_get)trt_resolve_module(nullptr, "comctl32.dll", "DPA_GetPtr", 0);
    auto dpa_sort = (fn_dpa_sort)trt_resolve_module(nullptr, "comctl32.dll", "DPA_Sort", 0);
    auto dpa_srch = (fn_dpa_srch)trt_resolve_module(nullptr, "comctl32.dll", "DPA_Search", 0);
    auto dpa_dst = (fn_dpa_dst)trt_resolve_module(nullptr, "comctl32.dll", "DPA_Destroy", 0);
    struct cmp_helper {
      static int TRT_GUEST_ABI cmp(void* a, void* b, i64) {
        uintptr_t ua = (uintptr_t)a, ub = (uintptr_t)b;
        return ua < ub ? -1 : (ua > ub ? 1 : 0);
      }
    };
    void* dpa = dpa_cr(4);
    dpa_ins(dpa, 0x7fffffff, (void*)30);
    dpa_ins(dpa, 0x7fffffff, (void*)10);
    dpa_ins(dpa, 0x7fffffff, (void*)20);
    CHECK(dpa_sort(dpa, (void*)&cmp_helper::cmp, 0) == 1 &&
              dpa_get(dpa, 0) == (void*)10 && dpa_get(dpa, 2) == (void*)30,
          "DPA_Sort orders elements with TRT_GUEST_ABI comparator");
    CHECK(dpa_srch(dpa, (void*)20, 0, (void*)&cmp_helper::cmp, 0, 1u /* DPAS_SORTED */) == 1,
          "DPA_Search finds element via binary search");
    dpa_dst(dpa);

    // DSA CRUD + MUI language
    typedef void* (TRT_GUEST_ABI * fn_dsa_cr)(int, int);
    typedef int (TRT_GUEST_ABI * fn_dsa_ins)(void*, int, const void*);
    typedef int (TRT_GUEST_ABI * fn_dsa_get)(void*, int, void*);
    typedef int (TRT_GUEST_ABI * fn_dsa_del)(void*, int);
    typedef int (TRT_GUEST_ABI * fn_dsa_dst)(void*);
    typedef void (TRT_GUEST_ABI * fn_set_mui)(u16);
    typedef u16 (TRT_GUEST_ABI * fn_get_mui)(void);
    auto dsa_cr = (fn_dsa_cr)trt_resolve_module(nullptr, "comctl32.dll", "DSA_Create", 0);
    auto dsa_ins = (fn_dsa_ins)trt_resolve_module(nullptr, "comctl32.dll", "DSA_InsertItem", 0);
    auto dsa_get = (fn_dsa_get)trt_resolve_module(nullptr, "comctl32.dll", "DSA_GetItem", 0);
    auto dsa_del = (fn_dsa_del)trt_resolve_module(nullptr, "comctl32.dll", "DSA_DeleteItem", 0);
    auto dsa_dst = (fn_dsa_dst)trt_resolve_module(nullptr, "comctl32.dll", "DSA_Destroy", 0);
    auto set_mui = (fn_set_mui)trt_resolve_module(nullptr, "comctl32.dll", "InitMUILanguage", 0);
    auto get_mui = (fn_get_mui)trt_resolve_module(nullptr, "comctl32.dll", "GetMUILanguage", 0);
    void* dsa = dsa_cr(sizeof(int), 4);
    int v1 = 111, v2 = 222, out = 0;
    dsa_ins(dsa, 0, &v1);
    dsa_ins(dsa, 1, &v2);
    CHECK(dsa_get(dsa, 1, &out) == 1 && out == 222, "DSA_InsertItem/DSA_GetItem round-trip");
    CHECK(dsa_del(dsa, 0) == 1 && dsa_get(dsa, 0, &out) == 1 && out == 222, "DSA_DeleteItem shifts remaining");
    dsa_dst(dsa);
    set_mui(0x0411u);
    CHECK(get_mui() == 0x0411u, "InitMUILanguage/GetMUILanguage round-trip");
  }

  trt_unmap(&be, img);
  free(file);
  if (failures) {
    printf("RESULT: %d FAIL\n", failures);
    return 1;
  }
  printf("RESULT: ALL PASS\n");
  return 0;
}
