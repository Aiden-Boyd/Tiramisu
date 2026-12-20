// tests/test_wine_apiset_winrt.cpp
// Unit tests for Lane 10 Wine POSIX-to-MSIX API-set redirects, combase/WinRT
// HSTRING & Ro*/Co* exports, shcore/version additions, actctx/ntdll Rtl*
// activation context exports, sys_extras (powrprof/wtsapi32/userenv/propsys/wer),
// and module_table MSIX/Wine DLL aliases.
#include "../src/trt/apiset.h"
#include "../src/trt/bridge_actctx.h"
#include "../src/trt/bridge_ole.h"
#include "../src/trt/bridge_sys_extras.h"
#include "../src/trt/bridge_winrt.h"
#include "../src/trt/thunk.h"
#include "../src/trt/trt.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

int g_pass = 0;
int g_fail = 0;

#define CHECK(cond, msg)                                                 \
  do {                                                                   \
    if (cond) {                                                          \
      ++g_pass;                                                          \
    } else {                                                             \
      ++g_fail;                                                          \
      fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));  \
    }                                                                    \
  } while (0)

void* be_alloc(size_t bytes, u64) { return malloc(bytes); }
int be_protect(void*, size_t, unsigned) { return 0; }
void be_release(void* p, size_t) { free(p); }
void be_log(const char*) {}

bool u16_eq_ascii(const u16* s, u32 len, const char* ascii) {
  if (!s) return len == 0 && ascii[0] == 0;
  const size_t n = strlen(ascii);
  if (len != n) return false;
  for (size_t i = 0; i < n; ++i)
    if (s[i] != (u16)(unsigned char)ascii[i]) return false;
  return true;
}

void test_apiset_redirects() {
  struct Case { const char* contract; const char* expected; };
  const Case cases[] = {
      // Case-insensitive -L1-2-0 tail handling
      {"API-MS-WIN-CORE-SYNCH-L1-2-0.DLL", "kernel32.dll"},
      {"api-ms-win-core-sidebyside-l1-1-0.dll", "kernel32.dll"},
      {"api-ms-win-core-normalization-l1-1-0.dll", "normaliz.dll"},
      {"api-ms-win-core-stringloader-l1-1-1.dll", "user32.dll"},
      {"api-ms-win-core-stringansi-l1-1-0.dll", "user32.dll"},
      {"api-ms-win-core-shlwapi-legacy-l1-1-0.dll", "shlwapi.dll"},
      {"api-ms-win-core-url-l1-1-0.dll", "shlwapi.dll"},
      {"api-ms-win-core-versionansi-l1-1-0.dll", "version.dll"},
      {"api-ms-win-core-winrt-roparameterizediid-l1-1-0.dll", "combase.dll"},
      {"api-ms-win-ro-typeresolution-l1-1-0.dll", "combase.dll"},
      {"api-ms-win-core-com-midlproxystub-l1-1-0.dll", "combase.dll"},
      {"api-ms-win-appmodel-identity-l1-2-0.dll", "kernel32.dll"},
      {"api-ms-win-appmodel-state-l1-2-0.dll", "kernelbase.dll"},
      {"api-ms-win-security-appcontainer-l1-1-0.dll", "kernelbase.dll"},
      {"api-ms-win-security-grouppolicy-l1-1-0.dll", "userenv.dll"},
      {"api-ms-win-eventing-classicprovider-l1-1-0.dll", "advapi32.dll"},
      {"api-ms-win-service-winsvc-l1-1-0.dll", "sechost.dll"},
      {"api-ms-win-networking-iphlpapi-l1-1-0.dll", "iphlpapi.dll"},
      {"api-ms-win-rpc-async-l1-1-0.dll", "rpcrt4.dll"},
      {"api-ms-win-shcore-stream-l1-1-0.dll", "shcore.dll"},
      {"api-ms-win-downlevel-bcrypt-l1-1-0.dll", "bcrypt.dll"},
      {"api-ms-win-downlevel-ws2_32-l1-1-0.dll", "ws2_32.dll"},
      {"api-ms-win-rtcore-gdi-l1-1-0.dll", "gdi32.dll"},
      {"api-ms-win-mm-time-l1-1-0.dll", "winmm.dll"},
      {"api-ms-win-devices-config-l1-1-1.dll", "cfgmgr32.dll"},
      {"api-ms-win-winhttp-l1-1-0.dll", "winhttp.dll"},
      // ext-ms-win-* Wine/MSIX extensions
      {"ext-ms-win-com-combase-l1-1-0.dll", "combase.dll"},
      {"ext-ms-win-com-ole32-l1-1-0.dll", "ole32.dll"},
      {"ext-ms-win-dx-d3dkmt-l1-1-0.dll", "gdi32.dll"},
      {"ext-ms-win-dx-l1-1-0.dll", "d3d11.dll"},
      {"ext-ms-win-kernelbase-l1-1-0.dll", "kernelbase.dll"},
      {"ext-ms-win-ntdll-l1-1-0.dll", "ntdll.dll"},
      {"ext-ms-win-rtcore-minuser-l1-1-0.dll", "user32.dll"},
      {"ext-ms-win-imm-l1-1-0.dll", "imm32.dll"},
      {"ext-ms-win-wer-l1-1-0.dll", "wer.dll"},
      {"ext-ms-win-propsys-l1-1-0.dll", "propsys.dll"},
      {"ext-ms-win-userenv-l1-1-0.dll", "userenv.dll"},
      {"ext-ms-win-gaming-xinput-l1-1-0.dll", "xinput1_4.dll"},
      // Dash-boundary check: api-ms-win-core-comm must NOT fall onto -com
      {"api-ms-win-core-comm-l1-1-0.dll", "kernel32.dll"},
      {"api-ms-win-core-com-l1-1-0.dll", "combase.dll"},
  };
  for (const auto& c : cases) {
    const char* got = trt_apiset_target(c.contract);
    CHECK(got && strcmp(got, c.expected) == 0, c.contract);
  }
  // Dash-boundary negative check: unknown sibling prefix must not bleed
  CHECK(trt_apiset_target("api-ms-win-core-comfoo-l1-1-0.dll") == nullptr,
        "no prefix bleed across non-dash boundary");
}

void test_module_table_aliases() {
  CHECK(trt_module_route("api-ms-win-core-sidebyside-l1-1-0.dll") ==
            TRT_ROUTE_BUILTIN,
        "apiset route resolves to BUILTIN");
  CHECK(trt_module_route("api-ms-win-core-winrt-roparameterizediid-l1-1-0.dll") ==
            TRT_ROUTE_BUILTIN,
        "winrt roparameterizediid route is BUILTIN");
  CHECK(trt_module_route("kernel32legacy.dll") == TRT_ROUTE_BUILTIN,
        "kernel32legacy canonicalizes to kernel32");
  CHECK(trt_module_route("ole32legacy.dll") == TRT_ROUTE_BUILTIN,
        "ole32legacy canonicalizes to ole32");
  CHECK(trt_module_serviceable("mincore.dll") == 1, "mincore.dll serviceable");
  CHECK(trt_module_serviceable("onecoreuap.dll") == 1, "onecoreuap.dll serviceable");
  CHECK(trt_module_serviceable("ucrtbased.dll") == 1, "ucrtbased.dll serviceable");
  CHECK(trt_module_serviceable("vcruntime140d.dll") == 1, "vcruntime140d.dll serviceable");
}

void test_winrt_hstring_and_ro() {
  using CreateStr_t = i32(TRT_GUEST_ABI*)(const u16*, u32, void**);
  using DelStr_t = i32(TRT_GUEST_ABI*)(void*);
  using RawBuf_t = const u16*(TRT_GUEST_ABI*)(void*, u32*);
  using Sub_t = i32(TRT_GUEST_ABI*)(void*, u32, void**);
  using SubLen_t = i32(TRT_GUEST_ABI*)(void*, u32, u32, void**);
  using Trim_t = i32(TRT_GUEST_ABI*)(void*, void*, void**);
  using HasNull_t = i32(TRT_GUEST_ABI*)(void*, i32*);
  using Prealloc_t = i32(TRT_GUEST_ABI*)(u32, u16**, void**);
  using Promote_t = i32(TRT_GUEST_ABI*)(void*, void**);
  using DelBuf_t = i32(TRT_GUEST_ABI*)(void*);
  using Replace_t = i32(TRT_GUEST_ABI*)(void*, void*, void*, void**);
  using Inspect_t = i32(TRT_GUEST_ABI*)(uintptr_t, u16, void*, void*, u32*, uintptr_t*);

  auto fn_create = (CreateStr_t)trt_resolve_module(nullptr, "api-ms-win-core-winrt-string-l1-1-1.dll", "WindowsCreateString", 0);
  auto fn_del = (DelStr_t)trt_resolve_module(nullptr, "combase.dll", "WindowsDeleteString", 0);
  auto fn_raw = (RawBuf_t)trt_resolve_module(nullptr, "combase.dll", "WindowsGetStringRawBuffer", 0);
  auto fn_sub = (Sub_t)trt_resolve_module(nullptr, "combase.dll", "WindowsSubstring", 0);
  auto fn_sublen = (SubLen_t)trt_resolve_module(nullptr, "combase.dll", "WindowsSubstringWithSpecifiedLength", 0);
  auto fn_trims = (Trim_t)trt_resolve_module(nullptr, "combase.dll", "WindowsTrimStringStart", 0);
  auto fn_trime = (Trim_t)trt_resolve_module(nullptr, "combase.dll", "WindowsTrimStringEnd", 0);
  auto fn_hasnull = (HasNull_t)trt_resolve_module(nullptr, "combase.dll", "WindowsStringHasEmbeddedNull", 0);
  auto fn_pre = (Prealloc_t)trt_resolve_module(nullptr, "combase.dll", "WindowsPreallocateStringBuffer", 0);
  auto fn_prom = (Promote_t)trt_resolve_module(nullptr, "combase.dll", "WindowsPromoteStringBuffer", 0);
  auto fn_delbuf = (DelBuf_t)trt_resolve_module(nullptr, "combase.dll", "WindowsDeleteStringBuffer", 0);
  auto fn_rep = (Replace_t)trt_resolve_module(nullptr, "combase.dll", "WindowsReplaceString", 0);
  auto fn_insp = (Inspect_t)trt_resolve_module(nullptr, "combase.dll", "WindowsInspectString", 0);

  CHECK(fn_create && fn_del && fn_raw && fn_sub && fn_sublen && fn_trims &&
            fn_trime && fn_hasnull && fn_pre && fn_prom && fn_delbuf &&
            fn_rep && fn_insp,
        "all HSTRING functions resolved");

  const u16 kHello[] = {'_','_','H','e','l','l','o','_','_',0};
  const u16 kUnder[] = {'_',0};
  const u16 kEll[] = {'e','l','l',0};
  const u16 kXyz[] = {'X','Y','Z',0};
  void *h = nullptr, *h_u = nullptr, *h_sub = nullptr, *h_ts = nullptr,
       *h_te = nullptr, *h_rep = nullptr, *h_ell = nullptr, *h_xyz = nullptr;
  CHECK(fn_create(kHello, 9, &h) == 0 && h != nullptr, "create __Hello__");
  CHECK(fn_create(kUnder, 1, &h_u) == 0, "create _");
  CHECK(fn_create(kEll, 3, &h_ell) == 0, "create ell");
  CHECK(fn_create(kXyz, 3, &h_xyz) == 0, "create XYZ");

  u32 len = 0;
  CHECK(fn_sub(h, 2, &h_sub) == 0, "WindowsSubstring(2)");
  CHECK(u16_eq_ascii(fn_raw(h_sub, &len), len, "Hello__"), "substring content");
  fn_del(h_sub);

  CHECK(fn_sublen(h, 2, 5, &h_sub) == 0, "WindowsSubstringWithSpecifiedLength(2,5)");
  CHECK(u16_eq_ascii(fn_raw(h_sub, &len), len, "Hello"), "sublen content");
  CHECK(fn_sublen(h, 8, 5, &h_ts) == (i32)0x8000000B, "sublen OOB -> E_BOUNDS");

  CHECK(fn_trims(h, h_u, &h_ts) == 0, "WindowsTrimStringStart");
  CHECK(u16_eq_ascii(fn_raw(h_ts, &len), len, "Hello__"), "trim start content");
  CHECK(fn_trime(h_ts, h_u, &h_te) == 0, "WindowsTrimStringEnd");
  CHECK(u16_eq_ascii(fn_raw(h_te, &len), len, "Hello"), "trim end content");

  CHECK(fn_rep(h_te, h_ell, h_xyz, &h_rep) == 0, "WindowsReplaceString");
  CHECK(u16_eq_ascii(fn_raw(h_rep, &len), len, "HXYZo"), "replace content");

  i32 has_null = 1;
  CHECK(fn_hasnull(h_rep, &has_null) == 0 && has_null == 0, "no embedded null");
  const u16 kEmb[] = {'A', 0, 'B', 0};
  void* h_emb = nullptr;
  CHECK(fn_create(kEmb, 3, &h_emb) == 0, "create embedded-null HSTRING");
  CHECK(fn_hasnull(h_emb, &has_null) == 0 && has_null == 1, "detects embedded null");
  fn_del(h_emb);

  u32 insp_len = 0;
  uintptr_t insp_addr = 0;
  CHECK(fn_insp((uintptr_t)h_rep, 0x8664, nullptr, nullptr, &insp_len, &insp_addr) == 0 &&
            insp_len == 5 && insp_addr != 0,
        "WindowsInspectString");

  u16* pre_buf = nullptr;
  void* buf_handle = nullptr;
  void* promoted = nullptr;
  CHECK(fn_pre(3, &pre_buf, &buf_handle) == 0 && pre_buf && buf_handle, "Preallocate");
  pre_buf[0] = 'O'; pre_buf[1] = 'K'; pre_buf[2] = '!';
  CHECK(fn_prom(buf_handle, &promoted) == 0 && promoted, "Promote");
  CHECK(u16_eq_ascii(fn_raw(promoted, &len), len, "OK!"), "promoted content");
  fn_del(promoted);

  // Also test unpromoted buffer delete
  CHECK(fn_pre(2, &pre_buf, &buf_handle) == 0, "Preallocate 2");
  CHECK(fn_delbuf(buf_handle) == 0, "WindowsDeleteStringBuffer");

  fn_del(h); fn_del(h_u); fn_del(h_sub); fn_del(h_ts); fn_del(h_te);
  fn_del(h_rep); fn_del(h_ell); fn_del(h_xyz);

  // Ro* / Co* combase exports
  using SetFlags_t = i32(TRT_GUEST_ABI*)(u32);
  using GetFlags_t = i32(TRT_GUEST_ABI*)(u32*);
  using GetApt_t = i32(TRT_GUEST_ABI*)(u64*);
  using RegShut_t = i32(TRT_GUEST_ABI*)(void*, u64*, void**);
  using UnregShut_t = i32(TRT_GUEST_ABI*)(void*);
  using GetCtxTok_t = i32(TRT_GUEST_ABI*)(uintptr_t*);
  using GetCurProc_t = u32(TRT_GUEST_ABI*)(void);
  auto fn_setf = (SetFlags_t)trt_resolve_module(nullptr, "combase.dll", "RoSetErrorReportingFlags", 0);
  auto fn_getf = (GetFlags_t)trt_resolve_module(nullptr, "combase.dll", "RoGetErrorReportingFlags", 0);
  auto fn_apt = (GetApt_t)trt_resolve_module(nullptr, "combase.dll", "RoGetApartmentIdentifier", 0);
  auto fn_regs = (RegShut_t)trt_resolve_module(nullptr, "combase.dll", "RoRegisterForApartmentShutdown", 0);
  auto fn_unregs = (UnregShut_t)trt_resolve_module(nullptr, "combase.dll", "RoUnregisterForApartmentShutdown", 0);
  auto fn_tok = (GetCtxTok_t)trt_resolve_module(nullptr, "combase.dll", "CoGetContextToken", 0);
  auto fn_proc = (GetCurProc_t)trt_resolve_module(nullptr, "combase.dll", "CoGetCurrentProcess", 0);
  CHECK(fn_setf && fn_getf && fn_apt && fn_regs && fn_unregs && fn_tok && fn_proc, "Ro*/Co* resolved");
  u32 flags = 0;
  CHECK(fn_setf(0x0Cu) == 0 && fn_getf(&flags) == 0 && flags == 0x0Cu, "RoGet/SetErrorReportingFlags");
  u64 apt = 0;
  CHECK(fn_apt(&apt) == 0 && apt != 0, "RoGetApartmentIdentifier");
  void* scookie = nullptr;
  CHECK(fn_regs(nullptr, &apt, &scookie) == 0 && scookie != nullptr, "RoRegisterForApartmentShutdown");
  CHECK(fn_unregs(scookie) == 0, "RoUnregisterForApartmentShutdown");
  uintptr_t tok = 0;
  CHECK(fn_tok(&tok) == 0 && tok != 0, "CoGetContextToken");
  CHECK(fn_proc() != 0, "CoGetCurrentProcess");

  // shcore & version additions
  using ScaleDev_t = i32(TRT_GUEST_ABI*)(i32);
  using VerSizeExA_t = u32(TRT_GUEST_ABI*)(u32, const char*, u32*);
  auto fn_sdev = (ScaleDev_t)trt_resolve_module(nullptr, "api-ms-win-shcore-scaling-l1-1-1.dll", "GetScaleFactorForDevice", 0);
  auto fn_vsea = (VerSizeExA_t)trt_resolve_module(nullptr, "api-ms-win-core-versionansi-l1-1-0.dll", "GetFileVersionInfoSizeExA", 0);
  CHECK(fn_sdev && fn_sdev(0) == 100, "shcore GetScaleFactorForDevice == 100");
  u32 vh = 123;
  CHECK(fn_vsea && fn_vsea(0, "game.exe", &vh) > 0 && vh == 0, "version GetFileVersionInfoSizeExA");
}

void test_actctx_ntdll() {
  trt_actctx_reset();
  using RtlCreate_t = i32(TRT_STDCALL*)(u32, const void*, u32, void*, void*, void**);
  using RtlAct_t = i32(TRT_STDCALL*)(u32, void*, u64*);
  using RtlDeact_t = i32(TRT_STDCALL*)(u32, u64);
  using RtlIsAct_t = int(TRT_STDCALL*)(void*);
  using RtlGetAct_t = i32(TRT_STDCALL*)(void**);
  using RtlRel_t = void(TRT_STDCALL*)(void*);
  auto fn_cr = (RtlCreate_t)trt_resolve_module(nullptr, "ntdll.dll", "RtlCreateActivationContext", 0);
  auto fn_act = (RtlAct_t)trt_resolve_module(nullptr, "ntdll.dll", "RtlActivateActivationContext", 0);
  auto fn_deact = (RtlDeact_t)trt_resolve_module(nullptr, "ntdll.dll", "RtlDeactivateActivationContext", 0);
  auto fn_isact = (RtlIsAct_t)trt_resolve_module(nullptr, "ntdll.dll", "RtlIsActivationContextActive", 0);
  auto fn_get = (RtlGetAct_t)trt_resolve_module(nullptr, "ntdll.dll", "RtlGetActiveActivationContext", 0);
  auto fn_rel = (RtlRel_t)trt_resolve_module(nullptr, "ntdll.dll", "RtlReleaseActivationContext", 0);
  CHECK(fn_cr && fn_act && fn_deact && fn_isact && fn_get && fn_rel, "ntdll Rtl*ActivationContext resolved");
  void* ctx = nullptr;
  CHECK(fn_cr(0, nullptr, 0, nullptr, nullptr, &ctx) == 0 && ctx != nullptr, "RtlCreateActivationContext");
  u64 cookie = 0;
  CHECK(fn_act(0, ctx, &cookie) == 0 && cookie != 0, "RtlActivateActivationContext");
  CHECK(fn_isact(ctx) == 1, "RtlIsActivationContextActive == 1");
  void* cur = nullptr;
  CHECK(fn_get(&cur) == 0 && cur == ctx, "RtlGetActiveActivationContext");
  fn_rel(cur);
  CHECK(fn_deact(0, cookie) == 0, "RtlDeactivateActivationContext");
  CHECK(fn_isact(ctx) == 0, "RtlIsActivationContextActive == 0 after deactivate");
  fn_rel(ctx);
  CHECK(trt_resolve_module(nullptr, "api-ms-win-core-sidebyside-l1-1-0.dll", "QueryActCtxSettingsA", 0) != nullptr,
        "sidebyside QueryActCtxSettingsA resolved");
}

void test_sys_extras() {
  // powrprof
  using GetPwrCap_t = int(TRT_GUEST_ABI*)(void*);
  using IsPwr_t = u8(TRT_GUEST_ABI*)(void);
  using PwrReg_t = u32(TRT_GUEST_ABI*)(const void*, u32, void*, void**);
  using PwrUnreg_t = u32(TRT_GUEST_ABI*)(void*);
  auto fn_cap = (GetPwrCap_t)trt_resolve_module(nullptr, "powrprof.dll", "GetPwrCapabilities", 0);
  auto fn_susp = (IsPwr_t)trt_resolve_module(nullptr, "powrprof.dll", "IsPwrSuspendAllowed", 0);
  auto fn_preg = (PwrReg_t)trt_resolve_module(nullptr, "powrprof.dll", "PowerSettingRegisterNotification", 0);
  auto fn_punreg = (PwrUnreg_t)trt_resolve_module(nullptr, "powrprof.dll", "PowerSettingUnregisterNotification", 0);
  CHECK(fn_cap && fn_susp && fn_preg && fn_punreg, "powrprof exports resolved");
  u8 spc[76] = {};
  CHECK(fn_cap(spc) == 1 && spc[0] == 1 && spc[71] == 100, "GetPwrCapabilities");
  CHECK(fn_susp() == 1, "IsPwrSuspendAllowed");
  void* ph = nullptr;
  CHECK(fn_preg(nullptr, 0, nullptr, &ph) == 0 && ph != nullptr, "PowerSettingRegisterNotification");
  CHECK(fn_punreg(ph) == 0, "PowerSettingUnregisterNotification");

  // wtsapi32
  using WtsEnumA_t = int(TRT_GUEST_ABI*)(void*, u32, u32, void**, u32*);
  using WtsFree_t = void(TRT_GUEST_ABI*)(void*);
  auto fn_wts = (WtsEnumA_t)trt_resolve_module(nullptr, "wtsapi32.dll", "WTSEnumerateSessionsA", 0);
  auto fn_wfree = (WtsFree_t)trt_resolve_module(nullptr, "wtsapi32.dll", "WTSFreeMemory", 0);
  CHECK(fn_wts && fn_wfree, "wtsapi32 exports resolved");
  void* sess = nullptr;
  u32 cnt = 0;
  CHECK(fn_wts(nullptr, 0, 1, &sess, &cnt) == 1 && sess != nullptr && cnt == 1, "WTSEnumerateSessionsA");
  fn_wfree(sess);

  // userenv
  using GetDefA_t = int(TRT_GUEST_ABI*)(char*, u32*);
  auto fn_def = (GetDefA_t)trt_resolve_module(nullptr, "userenv.dll", "GetDefaultUserProfileDirectoryA", 0);
  CHECK(fn_def != nullptr, "userenv GetDefaultUserProfileDirectoryA resolved");
  char dir[64] = {};
  u32 dcch = sizeof(dir);
  CHECK(fn_def(dir, &dcch) == 1 && strcmp(dir, "C:\\Users\\Default") == 0, "GetDefaultUserProfileDirectoryA");

  // propsys
  using InitU32_t = i32(TRT_GUEST_ABI*)(u32, void*);
  using ToU32Def_t = u32(TRT_GUEST_ABI*)(const void*, u32);
  using InitStr_t = i32(TRT_GUEST_ABI*)(const u16*, void*);
  using ToStrDef_t = const u16*(TRT_GUEST_ABI*)(const void*, const u16*);
  auto fn_iu = (InitU32_t)trt_resolve_module(nullptr, "propsys.dll", "InitPropVariantFromUInt32", 0);
  auto fn_tu = (ToU32Def_t)trt_resolve_module(nullptr, "propsys.dll", "PropVariantToUInt32WithDefault", 0);
  auto fn_is = (InitStr_t)trt_resolve_module(nullptr, "propsys.dll", "InitPropVariantFromString", 0);
  auto fn_ts = (ToStrDef_t)trt_resolve_module(nullptr, "propsys.dll", "PropVariantToStringWithDefault", 0);
  CHECK(fn_iu && fn_tu && fn_is && fn_ts, "propsys exports resolved");
  u8 pv[24] = {};
  CHECK(fn_iu(42u, pv) == 0 && fn_tu(pv, 99u) == 42u, "InitPropVariantFromUInt32 + ToUInt32WithDefault");
  const u16 kVal[] = {'O','K',0};
  const u16 kDef[] = {'N','O',0};
  CHECK(fn_is(kVal, pv) == 0, "InitPropVariantFromString");
  const u16* got = fn_ts(pv, kDef);
  CHECK(got && got[0] == 'O' && got[1] == 'K', "PropVariantToStringWithDefault");
  ole_PropVariantClear(pv);

  // wer
  using WerCr_t = i32(TRT_GUEST_ABI*)(const u16*, u32, const void*, void**);
  using WerSub_t = i32(TRT_GUEST_ABI*)(void*, u32, u32, u32*);
  using WerCl_t = i32(TRT_GUEST_ABI*)(void*);
  auto fn_wcr = (WerCr_t)trt_resolve_module(nullptr, "wer.dll", "WerReportCreate", 0);
  auto fn_wsub = (WerSub_t)trt_resolve_module(nullptr, "wer.dll", "WerReportSubmit", 0);
  auto fn_wcl = (WerCl_t)trt_resolve_module(nullptr, "wer.dll", "WerReportCloseHandle", 0);
  CHECK(fn_wcr && fn_wsub && fn_wcl, "wer exports resolved");
  void* wh = nullptr;
  u32 wres = 0;
  CHECK(fn_wcr(kVal, 0, nullptr, &wh) == 0 && wh != nullptr, "WerReportCreate");
  CHECK(fn_wsub(wh, 0, 0, &wres) == 0 && wres == 1u, "WerReportSubmit");
  CHECK(fn_wcl(wh) == 0, "WerReportCloseHandle");
}

}  // namespace

int main() {
  trt_backend be = {};
  be.alloc = be_alloc;
  be.protect = be_protect;
  be.release = be_release;
  be.log = be_log;
  trt_bridge_boot(&be);
  trt_bridge_register_ole();
  trt_bridge_register_winrt();
  trt_bridge_register_actctx();
  trt_bridge_register_sys_extras();

  test_apiset_redirects();
  test_module_table_aliases();
  test_winrt_hstring_and_ro();
  test_actctx_ntdll();
  test_sys_extras();

  printf("test_wine_apiset_winrt: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
