// tiramisu/tests/test_ole.cpp
// The minimal COM boot + OLEAUT bridge: a guest runs the boot sequence a
// COM-heavy engine runs (CoInitializeEx, task memory, CoCreateInstance,
// BSTRs, variants, safe arrays) through the IAT.
#include "../src/trt/trt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

extern "C" {
int trt_bridge_register_kernel32(void);
int trt_bridge_register_user32(void);
int trt_bridge_register_ole(void);
int trt_bridge_register_msi(void);
int trt_bridge_register_dbghelp(void);
int trt_bridge_register_psapi(void);
int trt_bridge_register_version(void);

// sync primitive shared with the kernel32 bridge (bridge_thread.cpp) —
// used to create the events CoWaitForMultipleHandles waits on
u64 TRT_STDCALL trt_CreateEventW(void* attrs, bool manual, bool initial,
                                 const u16* name);

// the STA wait under test (bridge_ole.cpp, declared in bridge_ole.h)
int TRT_GUEST_ABI ole_CoWaitForMultipleHandles(u32 flags, u32 timeout_ms,
                                               u32 count, const void* handles,
                                               u32* index_out);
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


// ---- Lane 9: Comprehensive unit tests for all new/upgraded Wine POSIX-to-MSIX exports ----
static int test_lane9_wine_msix_exports() {
  trt_bridge_register_msi();
  trt_bridge_register_dbghelp();
  trt_bridge_register_psapi();
  trt_bridge_register_version();

  int fail = 0;
  auto chk = [&](bool cond, const char* msg) {
    if (!cond) { printf("FAIL [lane9]: %s\n", msg); ++fail; }
  };
  auto res = [](const char* dll, const char* name) -> void* {
    return trt_resolve_export(dll, name, 0);
  };

  // --- 1. ole32.dll ---
  {
    using IsEqGuid_t = int(TRT_GUEST_ABI*)(const void*, const void*);
    auto pIsEq = (IsEqGuid_t)res("ole32.dll", "IsEqualGUID");
    chk(pIsEq != nullptr, "ole32: IsEqualGUID resolves");
    u8 g1[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    u8 g2[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    u8 g3[16] = {0};
    if (pIsEq) {
      chk(pIsEq(g1, g2) == 1 && pIsEq(g1, g3) == 0, "ole32: IsEqualGUID compares 16 bytes");
    }

    using StrFromIID_t = int(TRT_GUEST_ABI*)(const void*, u16**);
    using FreeMem_t = void(TRT_GUEST_ABI*)(void*);
    auto pStrIID = (StrFromIID_t)res("ole32.dll", "StringFromIID");
    auto pFree = (FreeMem_t)res("ole32.dll", "CoTaskMemFree");
    u16* iid_str = nullptr;
    chk(pStrIID && pStrIID(g1, &iid_str) == 0 && iid_str && iid_str[0] == u'{', "ole32: StringFromIID");
    if (iid_str && pFree) pFree(iid_str);

    // CreateStreamOnHGlobal + GetHGlobalFromStream real IStream round-trip
    using CreateStm_t = int(TRT_GUEST_ABI*)(void*, int, void**);
    using GetHG_t = int(TRT_GUEST_ABI*)(void*, void**);
    auto pCreateStm = (CreateStm_t)res("ole32.dll", "CreateStreamOnHGlobal");
    auto pGetHG = (GetHG_t)res("ole32.dll", "GetHGlobalFromStream");
    void* stm = nullptr;
    chk(pCreateStm && pCreateStm(nullptr, 1, &stm) == 0 && stm != nullptr, "ole32: CreateStreamOnHGlobal");
    if (stm) {
      void** vt = *(void***)stm;
      using Write_t = int(TRT_GUEST_ABI*)(void*, const void*, u32, u32*);
      using Seek_t = int(TRT_GUEST_ABI*)(void*, i64, u32, u64*);
      using Read_t = int(TRT_GUEST_ABI*)(void*, void*, u32, u32*);
      using Rel_t = u32(TRT_GUEST_ABI*)(void*);
      u32 wr = 0, rd = 0; u64 pos = 99;
      const char payload[] = "HelloMSIX";
      char rbuf[16] = {0};
      chk(((Write_t)vt[4])(stm, payload, 9, &wr) == 0 && wr == 9, "ole32: IStream::Write");
      chk(((Seek_t)vt[5])(stm, 0, 0, &pos) == 0 && pos == 0, "ole32: IStream::Seek");
      chk(((Read_t)vt[3])(stm, rbuf, 9, &rd) == 0 && rd == 9 && memcmp(rbuf, payload, 9) == 0, "ole32: IStream::Read");
      void* hg = nullptr;
      chk(pGetHG && pGetHG(stm, &hg) == 0 && hg != nullptr, "ole32: GetHGlobalFromStream");
      chk(((Rel_t)vt[2])(stm) == 0, "ole32: IStream::Release");
    }

    // CreateBindCtx
    using CreateBC_t = int(TRT_GUEST_ABI*)(u32, void**);
    auto pCreateBC = (CreateBC_t)res("ole32.dll", "CreateBindCtx");
    void* bc = nullptr;
    chk(pCreateBC && pCreateBC(0, &bc) == 0 && bc != nullptr, "ole32: CreateBindCtx");
    if (bc) {
      void** vt = *(void***)bc;
      using Rel_t = u32(TRT_GUEST_ABI*)(void*);
      ((Rel_t)vt[2])(bc);
    }

    // Call cancellation + TreatAs + FreePropVariantArray + CoIsOle1Class + Impersonate/Revert
    using EnCancel_t = int(TRT_GUEST_ABI*)(void*);
    auto pEn = (EnCancel_t)res("ole32.dll", "CoEnableCallCancellation");
    auto pDis = (EnCancel_t)res("ole32.dll", "CoDisableCallCancellation");
    chk(pEn && pDis && pEn(nullptr) == 0 && pDis(nullptr) == 0, "ole32: CoEnable/DisableCallCancellation");

    using TreatAs_t = int(TRT_GUEST_ABI*)(const void*, void*);
    auto pTreat = (TreatAs_t)res("ole32.dll", "CoGetTreatAsClass");
    u8 g_out[16] = {0};
    chk(pTreat && pTreat(g1, g_out) == 1 && memcmp(g1, g_out, 16) == 0, "ole32: CoGetTreatAsClass");

    using FreePVA_t = int(TRT_GUEST_ABI*)(u32, void*);
    auto pFPVA = (FreePVA_t)res("ole32.dll", "FreePropVariantArray");
    u8 pva[48] = {0};
    chk(pFPVA && pFPVA(2, pva) == 0, "ole32: FreePropVariantArray");

    chk(res("ole32.dll", "CoRegisterClassObject") != nullptr, "ole32: CoRegisterClassObject");
    chk(res("ole32.dll", "CoRevokeClassObject") != nullptr, "ole32: CoRevokeClassObject");
    chk(res("ole32.dll", "CoLockObjectExternal") != nullptr, "ole32: CoLockObjectExternal");
    chk(res("ole32.dll", "CoDisconnectObject") != nullptr, "ole32: CoDisconnectObject");
    chk(res("ole32.dll", "CoAllowSetForegroundWindow") != nullptr, "ole32: CoAllowSetForegroundWindow");
    chk(res("ole32.dll", "CoIsOle1Class") != nullptr, "ole32: CoIsOle1Class");
    chk(res("ole32.dll", "CoImpersonateClient") != nullptr, "ole32: CoImpersonateClient");
    chk(res("ole32.dll", "CoRevertToSelf") != nullptr, "ole32: CoRevertToSelf");
    chk(res("ole32.dll", "CoRegisterMessageFilter") != nullptr, "ole32: CoRegisterMessageFilter");
    chk(res("ole32.dll", "StgIsStorageFile") != nullptr, "ole32: StgIsStorageFile");
    chk(res("ole32.dll", "OleIsCurrentClipboard") != nullptr, "ole32: OleIsCurrentClipboard");
    chk(res("ole32.dll", "OleLockRunning") != nullptr, "ole32: OleLockRunning");
    chk(res("ole32.dll", "CreateILockBytesOnHGlobal") != nullptr, "ole32: CreateILockBytesOnHGlobal");
    chk(res("ole32.dll", "GetHGlobalFromILockBytes") != nullptr, "ole32: GetHGlobalFromILockBytes");
  }

  // --- 2. oleaut32.dll ---
  {
    using VarI4Str_t = i32(TRT_GUEST_ABI*)(const u16*, u32, u32, i32*);
    using VarR8Str_t = i32(TRT_GUEST_ABI*)(const u16*, u32, u32, double*);
    using VarBoolStr_t = i32(TRT_GUEST_ABI*)(const u16*, u32, u32, i16*);
    using VarBstrI4_t = i32(TRT_GUEST_ABI*)(i32, u32, u32, u16**);
    using SysFree_t = void(TRT_GUEST_ABI*)(u16*);
    auto pI4S = (VarI4Str_t)res("oleaut32.dll", "VarI4FromStr");
    auto pR8S = (VarR8Str_t)res("oleaut32.dll", "VarR8FromStr");
    auto pBS = (VarBoolStr_t)res("oleaut32.dll", "VarBoolFromStr");
    auto pB4 = (VarBstrI4_t)res("oleaut32.dll", "VarBstrFromI4");
    auto pSysFree = (SysFree_t)res("oleaut32.dll", "SysFreeString");
    i32 iv = 0; double dv = 0; i16 bv = 0; u16* bstr = nullptr;
    chk(pI4S && pI4S((const u16*)u"-42", 0, 0, &iv) == 0 && iv == -42, "oleaut32: VarI4FromStr");
    chk(pR8S && pR8S((const u16*)u"3.5", 0, 0, &dv) == 0 && dv == 3.5, "oleaut32: VarR8FromStr");
    chk(pBS && pBS((const u16*)u"True", 0, 0, &bv) == 0 && bv == -1, "oleaut32: VarBoolFromStr");
    chk(pB4 && pB4(123, 0, 0, &bstr) == 0 && bstr && bstr[0] == u'1' && bstr[2] == u'3', "oleaut32: VarBstrFromI4");
    if (bstr && pSysFree) pSysFree(bstr);

    // Variant math & comparison
    using VarBin_t = i32(TRT_GUEST_ABI*)(const void*, const void*, void*);
    using VarCmp_t = i32(TRT_GUEST_ABI*)(const void*, const void*, u32, u32);
    auto pAdd = (VarBin_t)res("oleaut32.dll", "VarAdd");
    auto pSub = (VarBin_t)res("oleaut32.dll", "VarSub");
    auto pMul = (VarBin_t)res("oleaut32.dll", "VarMul");
    auto pDiv = (VarBin_t)res("oleaut32.dll", "VarDiv");
    auto pCmp = (VarCmp_t)res("oleaut32.dll", "VarCmp");
    u8 v1[24] = {0}, v2[24] = {0}, vr[24] = {0};
    *(u16*)v1 = 3; *(i32*)(v1 + 8) = 10;
    *(u16*)v2 = 3; *(i32*)(v2 + 8) = 4;
    chk(pAdd && pAdd(v1, v2, vr) == 0 && *(i32*)(vr + 8) == 14, "oleaut32: VarAdd");
    chk(pSub && pSub(v1, v2, vr) == 0 && *(i32*)(vr + 8) == 6, "oleaut32: VarSub");
    chk(pMul && pMul(v1, v2, vr) == 0 && *(double*)(vr + 8) == 40.0, "oleaut32: VarMul");
    chk(pDiv && pDiv(v1, v2, vr) == 0 && *(double*)(vr + 8) == 2.5, "oleaut32: VarDiv");
    chk(pCmp && pCmp(v1, v2, 0, 0) == 2, "oleaut32: VarCmp GT");

    // SafeArrayGetElemsize + VectorFromBstr / BstrFromVector
    using VecFromB_t = i32(TRT_GUEST_ABI*)(u16*, void**);
    using BFromVec_t = i32(TRT_GUEST_ABI*)(void*, u16**);
    using SaElemSz_t = u32(TRT_GUEST_ABI*)(void*);
    using SaDestroy_t = i32(TRT_GUEST_ABI*)(void*);
    using SysAlloc_t = u16*(TRT_GUEST_ABI*)(const u16*);
    auto pVFB = (VecFromB_t)res("oleaut32.dll", "VectorFromBstr");
    auto pBFV = (BFromVec_t)res("oleaut32.dll", "BstrFromVector");
    auto pESz = (SaElemSz_t)res("oleaut32.dll", "SafeArrayGetElemsize");
    auto pSaD = (SaDestroy_t)res("oleaut32.dll", "SafeArrayDestroy");
    auto pSysA = (SysAlloc_t)res("oleaut32.dll", "SysAllocString");
    u16* s0 = pSysA((const u16*)u"AB");
    void* psa = nullptr; u16* s1 = nullptr;
    chk(pVFB && pVFB(s0, &psa) == 0 && psa && pESz(psa) == 1, "oleaut32: VectorFromBstr + SafeArrayGetElemsize");
    chk(pBFV && pBFV(psa, &s1) == 0 && s1 && s1[0] == u'A' && s1[1] == u'B', "oleaut32: BstrFromVector");
    if (psa && pSaD) pSaD(psa);
    if (s0 && pSysFree) pSysFree(s0);
    if (s1 && pSysFree) pSysFree(s1);

    // LHashValOfNameSysA/W + DosDateTimeToVariantTime + OleTranslateColor + CreateErrorInfo
    using HashA_t = u32(TRT_GUEST_ABI*)(u32, u32, const char*);
    using HashW_t = u32(TRT_GUEST_ABI*)(u32, u32, const u16*);
    auto pHA = (HashA_t)res("oleaut32.dll", "LHashValOfNameSysA");
    auto pHW = (HashW_t)res("oleaut32.dll", "LHashValOfNameSys");
    chk(pHA && pHW && pHA(1, 0, "Foo") == pHW(1, 0, (const u16*)u"foo"), "oleaut32: LHashValOfNameSys case-insensitive");

    using DosToVt_t = int(TRT_GUEST_ABI*)(u16, u16, double*);
    using VtToDos_t = int(TRT_GUEST_ABI*)(double, u16*, u16*);
    auto pD2V = (DosToVt_t)res("oleaut32.dll", "DosDateTimeToVariantTime");
    auto pV2D = (VtToDos_t)res("oleaut32.dll", "VariantTimeToDosDateTime");
    double vt_d = 0; u16 dd = 0, dt = 0;
    u16 in_dd = (u16)(((2026 - 1980) << 9) | (12 << 5) | 20);
    u16 in_dt = (u16)((4 << 11) | (15 << 5) | 0);
    chk(pD2V && pV2D && pD2V(in_dd, in_dt, &vt_d) == 1 && pV2D(vt_d, &dd, &dt) == 1 && dd == in_dd && dt == in_dt,
        "oleaut32: DosDateTime <-> VariantTime round-trip");

    using TransClr_t = int(TRT_GUEST_ABI*)(u32, void*, u32*);
    auto pClr = (TransClr_t)res("oleaut32.dll", "OleTranslateColor");
    u32 cref = 0;
    chk(pClr && pClr(0x00112233u, nullptr, &cref) == 0 && cref == 0x00112233u, "oleaut32: OleTranslateColor");

    using CreateEI_t = int(TRT_GUEST_ABI*)(void**);
    auto pCEI = (CreateEI_t)res("oleaut32.dll", "CreateErrorInfo");
    void* cei = nullptr;
    chk(pCEI && pCEI(&cei) == 0 && cei != nullptr, "oleaut32: CreateErrorInfo");
    if (cei) {
      void** vt = *(void***)cei;
      using Rel_t = u32(TRT_GUEST_ABI*)(void*);
      ((Rel_t)vt[2])(cei);
    }
  }

  // --- 3. dbghelp.dll ---
  {
    using ApiVer_t = void*(TRT_GUEST_ABI*)(void);
    auto pApi = (ApiVer_t)res("dbghelp.dll", "ImagehlpApiVersion");
    chk(pApi && pApi() != nullptr, "dbghelp: ImagehlpApiVersion");

    using Undec_t = u32(TRT_GUEST_ABI*)(const char*, char*, u32, u32);
    auto pUndec = (Undec_t)res("dbghelp.dll", "UnDecorateSymbolName");
    char ubuf[64] = {0};
    chk(pUndec && pUndec("?Foo@Bar@@QAEXXZ", ubuf, 64, 0) > 0 && strcmp(ubuf, "Bar::Foo") == 0,
        "dbghelp: UnDecorateSymbolName");

    using MatchA_t = int(TRT_GUEST_ABI*)(const char*, const char*, int);
    auto pMatch = (MatchA_t)res("dbghelp.dll", "SymMatchStringA");
    chk(pMatch && pMatch("TiramisuEngine", "tira*eng*", 0) == 1 && pMatch("Tiramisu", "xbox*", 0) == 0,
        "dbghelp: SymMatchStringA");

    // Synthetic PE32+ image for ImageNtHeader / ImageDirectoryEntryToDataEx / GetTimestampForLoadedLibrary
    u8 fake_pe[512] = {0};
    fake_pe[0] = 'M'; fake_pe[1] = 'Z';
    *(u32*)(fake_pe + 0x3C) = 0x80;
    *(u32*)(fake_pe + 0x80) = 0x00004550u;  // PE  
    *(u32*)(fake_pe + 0x88) = 0x65432100u;  // TimeDateStamp
    *(u16*)(fake_pe + 0x98) = 0x20B;        // PE32+
    *(u32*)(fake_pe + 0x98 + 108) = 16;     // NumberOfRvaAndSizes
    *(u32*)(fake_pe + 0x98 + 112) = 0x180;  // DataDirectory[0].VirtualAddress
    *(u32*)(fake_pe + 0x98 + 116) = 32;     // DataDirectory[0].Size
    using NtHdr_t = void*(TRT_GUEST_ABI*)(void*);
    using Ts_t = u32(TRT_GUEST_ABI*)(void*);
    using Ide_t = void*(TRT_GUEST_ABI*)(void*, int, u16, u32*);
    auto pNt = (NtHdr_t)res("dbghelp.dll", "ImageNtHeader");
    auto pTs = (Ts_t)res("dbghelp.dll", "GetTimestampForLoadedLibrary");
    auto pIde = (Ide_t)res("dbghelp.dll", "ImageDirectoryEntryToData");
    u32 dsz = 0;
    chk(pNt && pNt(fake_pe) == fake_pe + 0x80, "dbghelp: ImageNtHeader");
    chk(pTs && pTs(fake_pe) == 0x65432100u, "dbghelp: GetTimestampForLoadedLibrary");
    chk(pIde && pIde(fake_pe, 1, 0, &dsz) == fake_pe + 0x180 && dsz == 32, "dbghelp: ImageDirectoryEntryToData");
  }

  // --- 4. psapi.dll ---
  {
    using EmptyWS_t = int(TRT_GUEST_ABI*)(void*);
    using ProcImgA_t = u32(TRT_GUEST_ABI*)(void*, char*, u32);
    auto pEWS = (EmptyWS_t)res("psapi.dll", "EmptyWorkingSet");
    auto pImgA = (ProcImgA_t)res("psapi.dll", "GetProcessImageFileNameA");
    char img_buf[64] = {0};
    chk(pEWS && pEWS((void*)-1) == 1, "psapi: EmptyWorkingSet");
    chk(pImgA && pImgA((void*)-1, img_buf, 64) > 0, "psapi: GetProcessImageFileNameA");
    chk(res("psapi.dll", "EnumProcessModulesEx") != nullptr, "psapi: EnumProcessModulesEx");
    chk(res("psapi.dll", "K32EnumProcessModulesEx") != nullptr, "psapi: K32EnumProcessModulesEx");
    chk(res("psapi.dll", "GetMappedFileNameA") != nullptr, "psapi: GetMappedFileNameA");
    chk(res("psapi.dll", "GetWsChanges") != nullptr, "psapi: GetWsChanges");
  }

  // --- 5. msi.dll ---
  {
    using EvalA_t = u32(TRT_GUEST_ABI*)(u32, const char*);
    using LastErr_t = u32(TRT_GUEST_ABI*)(void);
    using EnumComp_t = u32(TRT_GUEST_ABI*)(u32, char*);
    auto pEval = (EvalA_t)res("msi.dll", "MsiEvaluateConditionA");
    auto pLast = (LastErr_t)res("msi.dll", "MsiGetLastErrorRecord");
    auto pEnum = (EnumComp_t)res("msi.dll", "MsiEnumComponentsA");
    chk(pEval && pEval(0, "") == 3 && pEval(0, "1") == 1 && pEval(0, "0") == 0, "msi: MsiEvaluateConditionA");
    chk(pLast && pLast() == 0, "msi: MsiGetLastErrorRecord");
    chk(pEnum && pEnum(0, nullptr) == 259, "msi: MsiEnumComponentsA -> ERROR_NO_MORE_ITEMS");
    chk(res("msi.dll", "MsiRecordSetStreamW") != nullptr && res("msi.dll", "#123") != nullptr, "msi: MsiRecordSetStreamW + #123");
    chk(res("msi.dll", "MsiGetFileHashW") != nullptr && res("msi.dll", "#219") != nullptr, "msi: MsiGetFileHashW + #219");
  }

  printf("lane9_wine_msix_exports: %s (%d failures)\n", fail ? "FAILED" : "PASS", fail);
  return fail;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: test_ole <guest.exe>\n");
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
  trt_bridge_register_ole();

  printf("tiramisu OLE (COM boot + OLEAUT) bridge test\n");

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (ole32+oleaut32 bound)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s\n", trt_errstr(rc));
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");

  const u64 ret = win64_call(img->base + img->entry_rva, 0, 0, 0);
  printf("  guest returned 0x%llx (want 0x3ff)\n", (unsigned long long)ret);

  CHECK(ret & 0x001u, "CoInitializeEx -> S_OK");
  CHECK(ret & 0x002u, "CoInitializeEx nesting -> S_FALSE");
  CHECK(ret & 0x004u, "CoTaskMemAlloc/Free round-trip");
  CHECK(ret & 0x008u, "CoCreateInstance unregistered -> REGDB_E_CLASSNOTREG (fail-visible)");
  CHECK(ret & 0x010u, "SysAllocString/SysStringLen/SysFreeString round-trip");
  CHECK(ret & 0x020u, "VariantInit -> VT_EMPTY + VariantClear");
  CHECK(ret & 0x040u, "SafeArray bounds + element put/get round-trip");
  CHECK(ret & 0x080u, "SafeArrayDestroy");
  CHECK(ret & 0x100u, "OleInitialize after MTA -> RPC_E_CHANGED_MODE");
  CHECK(ret & 0x200u, "OleInitialize fresh STA S_OK/S_FALSE + unwind");

  // ---- CoWaitForMultipleHandles: the STA wait (work-order item 16) ----
  // Called directly on the host — the bridge is TRT_GUEST_ABI (ms_abi), the
  // same ABI the guest uses, so the host can exercise it without a guest PE.
  {
    u64 ev_sig = trt_CreateEventW(nullptr, true, true, nullptr);
    u64 ev_uns = trt_CreateEventW(nullptr, true, false, nullptr);
    u32 idx = 0xDEADBEEFu;

    const int hr_ok =
        ole_CoWaitForMultipleHandles(0, 1000, 1, &ev_sig, &idx);
    CHECK(hr_ok == 0 && idx == 0,
          "CoWaitForMultipleHandles signaled event -> S_OK index 0");

    struct timespec ts0, ts1;
    clock_gettime(CLOCK_MONOTONIC, &ts0);
    const int hr_pend =
        ole_CoWaitForMultipleHandles(0, 50, 1, &ev_uns, &idx);
    clock_gettime(CLOCK_MONOTONIC, &ts1);
    const long dt_ms = (ts1.tv_sec - ts0.tv_sec) * 1000 +
                       (ts1.tv_nsec - ts0.tv_nsec) / 1000000;
    CHECK(hr_pend == (int)0x80010127,
          "CoWaitForMultipleHandles 50ms unsignaled -> RPC_S_CALLPENDING");
    CHECK(dt_ms >= 45 && dt_ms < 2000,
          "CoWaitForMultipleHandles timeout honored (~50ms wall)");

    const u64 bad = 0;
    CHECK(ole_CoWaitForMultipleHandles(0, 10, 1, &bad, &idx) == (int)0x80070006,
          "CoWaitForMultipleHandles invalid handle -> E_HANDLE");
    CHECK(ole_CoWaitForMultipleHandles(0, 10, 0, &ev_sig, &idx) ==
              (int)0x80070057,
          "CoWaitForMultipleHandles zero handles -> E_INVALIDARG");

    // COWAIT_WAITALL on two signaled events -> S_OK
    u64 both[2] = {ev_sig, ev_sig};
    CHECK(ole_CoWaitForMultipleHandles(1, 100, 2, both, &idx) == 0,
          "CoWaitForMultipleHandles WAITALL on signaled pair -> S_OK");
  }

  free(file);
  if (failures) {
    printf("RESULT: %d FAIL\n", failures);
    return 1;
  }
  printf("RESULT: ALL PASS\n");
  if (test_lane9_wine_msix_exports() != 0) return 1;
  return 0;
}
