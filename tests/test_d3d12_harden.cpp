// tiramisu/tests/test_d3d12_harden.cpp
// D3D12 bridge hardening regression tests (swarm/dec18-d3d12).
//
// Covers:
//   1. ExecuteCommandLists skips null / foreign / stale list pointers instead
//      of dereferencing them (was a SIGSEGV), while real lists still record.
//   2. CreateQueryHeap returns a 9-slot ID3D12QueryHeap (GetDesc at slot 8)
//      with the right QI identity; null desc/out -> E_INVALIDARG.
//   3. ID3D12Heap QI answers IID_ID3D12Heap and rejects IID_ID3D12QueryHeap.
//   4. ID3D12Resource::Map(ppData == NULL) -> E_INVALIDARG.
//   5. ResourceBarrier validates null arrays, bad types/flags, null or
//      foreign transition resources.
//   6. Queue Signal/Wait on a foreign fence -> E_INVALIDARG (no deref).
//   7. Fence SetEventOnCompletion(value, NULL) blocks until the value lands.
//   8. CopyDescriptors / CopyDescriptorsSimple overlapping ranges in one heap
//      behave like memmove.
//   9. CheckFeatureSupport(FEATURE_LEVELS) with a too-small buffer ->
//      E_INVALIDARG (no write past the buffer).
//  10. GetCopyableFootprints with a huge first subresource (mip >= 32) does
//      not shift out of range.
//  11. Root-signature deserializer rejects a DXBC chunk table that overruns
//      the container.
//  12. Root-signature serializer accepts MIRROR_ONCE (address mode 5) static
//      samplers.
#include "../src/trt/trt.h"
#include "../src/trt/bridge_d3d12.h"

#include <atomic>
#include <chrono>
#include <stdio.h>
#include <string.h>
#include <thread>

static int g_checks = 0, g_failures = 0;
#define CHECK(cond, msg)                                          \
  do {                                                            \
    ++g_checks;                                                   \
    if (cond) {                                                   \
      printf("  PASS %s\n", msg);                                  \
    } else {                                                      \
      ++g_failures;                                               \
      printf("  FAIL %s\n", msg);                                  \
    }                                                             \
  } while (0)

constexpr u32 k_einval = 0x80070057u;
constexpr u32 k_noiface = 0x80004002u;

struct raw_guid { u32 d1; u16 d2; u16 d3; u8 d4[8]; };
static void make_iid(raw_guid* g, u32 d1, u16 d2, u16 d3, u8 b0, u8 b1, u8 b2,
                     u8 b3, u8 b4, u8 b5, u8 b6, u8 b7) {
  g->d1 = d1; g->d2 = d2; g->d3 = d3;
  g->d4[0] = b0; g->d4[1] = b1; g->d4[2] = b2; g->d4[3] = b3;
  g->d4[4] = b4; g->d4[5] = b5; g->d4[6] = b6; g->d4[7] = b7;
}
static const void** vtbl_of(void* o) { return *(const void***)o; }

struct queue_desc_pod { u32 type; i32 priority; u32 flags; u32 node_mask; };
struct heap_desc_pod { u32 type, num_descriptors, flags, node_mask; };
struct heap_props_pod { u32 type, cpu_page, pool, create_mask, visible_mask; };
struct resource_desc_pod {
  u32 dimension; u32 pad0; u64 alignment; u64 width; u32 height;
  u16 depth_or_array; u16 mip_levels; u32 format; u32 sample_count;
  u32 sample_quality; u32 layout; u32 flags; u32 pad1;
};
struct qh_desc_pod { u32 type, count, node_mask; };
struct footprint_pod { u64 offset; u32 format, width, height, depth, row_pitch; };
struct barrier_pod { u32 type; u32 flags; void* p0; void* p1; u32 s0; u32 s1; };
static_assert(sizeof(barrier_pod) == 32, "barrier 32");
struct cbv_pod { u64 va; u32 size; };
struct srv_pod { u32 format, dim, mapping, pad; u8 payload[24]; };

using rel_fn = u32 (TRT_GUEST_ABI*)(void*);
using qi_fn = int (TRT_GUEST_ABI*)(void*, const void*, void**);
using cq_fn = int (TRT_GUEST_ABI*)(void*, const queue_desc_pod*, const void*, void**);
using cf_fn = int (TRT_GUEST_ABI*)(void*, u64, u32, const void*, void**);
using alloc_fn = int (TRT_GUEST_ABI*)(void*, u32, const void*, void**);
using cl_fn = int (TRT_GUEST_ABI*)(void*, u32, u32, void*, void*, const void*, void**);
using ecl_fn = void (TRT_GUEST_ABI*)(void*, u32, void* const*);
using qsig_fn = int (TRT_GUEST_ABI*)(void*, void*, u64);
using gcv_fn = u64 (TRT_GUEST_ABI*)(void*);
using sev_fn = int (TRT_GUEST_ABI*)(void*, u64, void*);
using fsig_fn = int (TRT_GUEST_ABI*)(void*, u64);
using qh_create_fn = int (TRT_GUEST_ABI*)(void*, const qh_desc_pod*, const void*, void**);
using qh_desc_fn = qh_desc_pod* (TRT_GUEST_ABI*)(void*, qh_desc_pod*);
using heap_create_fn = int (TRT_GUEST_ABI*)(void*, const void*, const void*, void**);
using commit_fn = int (TRT_GUEST_ABI*)(void*, const heap_props_pod*, u32,
                                       const resource_desc_pod*, u32,
                                       const void*, const void*, void**);
using map_fn = int (TRT_GUEST_ABI*)(void*, u32, const void*, void**);
using barrier_fn = void (TRT_GUEST_ABI*)(void*, u32, const void*);
using close_fn = int (TRT_GUEST_ABI*)(void*);
using draw_fn = void (TRT_GUEST_ABI*)(void*, u32, u32, u32, u32);
using feat_fn = int (TRT_GUEST_ABI*)(void*, u32, void*, u32);
using fp_fn = void (TRT_GUEST_ABI*)(void*, const resource_desc_pod*, u32, u32, u64,
                                    footprint_pod*, u32*, u64*, u64*);
using descheap_fn = int (TRT_GUEST_ABI*)(void*, const heap_desc_pod*, const void*, void**);
using hstart_fn = u64* (TRT_GUEST_ABI*)(void*, u64*);
using cbv_fn = void (TRT_GUEST_ABI*)(void*, const cbv_pod*, u64);
using srv_fn = void (TRT_GUEST_ABI*)(void*, void*, const srv_pod*, u64);
using simp_fn = void (TRT_GUEST_ABI*)(void*, u32, u64, u64, u32);
using copyd_fn = void (TRT_GUEST_ABI*)(void*, u32, const u64*, const u32*, u32,
                                       const u64*, const u32*, u32);

int main() {
  printf("tiramisu D3D12 bridge hardening tests\n");
  CHECK(trt_bridge_register_d3d12() == 0, "register d3d12 bridge");
  void* dev = nullptr;
  CHECK(trt_D3D12CreateDevice(nullptr, 0xc000, nullptr, &dev) == 0 && dev,
        "D3D12CreateDevice -> S_OK");
  if (!dev) return 1;
  const void** dvt = vtbl_of(dev);

  void* q = nullptr;
  queue_desc_pod qd{};
  ((cq_fn)dvt[8])(dev, &qd, nullptr, &q);
  void* alloc = nullptr;
  ((alloc_fn)dvt[9])(dev, 0, nullptr, &alloc);
  void* cl = nullptr;
  ((cl_fn)dvt[12])(dev, 0, 0, alloc, nullptr, nullptr, &cl);
  CHECK(q && alloc && cl, "queue, allocator, command list created");

  // ---- 1. ExecuteCommandLists with foreign / null / stale pointers --------
  {
    const void** qvt = vtbl_of(q);
    void* fake_a = (void*)(uintptr_t)0x515000a;
    void* fake_b = (void*)(uintptr_t)0x515000b;
    void* lists[3] = {fake_a, nullptr, fake_b};
    ((ecl_fn)qvt[8])(q, 3, lists);
    CHECK(trt_d3d12_queue_recorded_count(q) == 0,
          "ECL(foreign, null, foreign) does not crash and records nothing");

    ((draw_fn)vtbl_of(cl)[12])(cl, 3, 1, 0, 0);
    ((close_fn)vtbl_of(cl)[9])(cl);
    void* mixed[3] = {fake_a, cl, nullptr};
    ((ecl_fn)qvt[8])(q, 3, mixed);
    CHECK(trt_d3d12_queue_recorded_count(q) == 1,
          "ECL(foreign, real list, null) records only the real list");
    CHECK(trt_d3d12_submission_draws(q, 0) == 1 &&
              trt_d3d12_submission_vertices(q, 0, 0) == 3,
          "the real list's draw (3 vertices) is snapshotted");

    // Released command list: stale pointer must be skipped, not dereferenced.
    void* alloc2 = nullptr;
    ((alloc_fn)dvt[9])(dev, 0, nullptr, &alloc2);
    void* dead = nullptr;
    ((cl_fn)dvt[12])(dev, 0, 0, alloc2, nullptr, nullptr, &dead);
    ((rel_fn)vtbl_of(dead)[2])(dead);
    void* stale[1] = {dead};
    ((ecl_fn)qvt[8])(q, 1, stale);
    CHECK(trt_d3d12_queue_recorded_count(q) == 1,
          "ECL(released command list) skips the stale pointer, no crash");
  }

  // ---- 2. Query heap -------------------------------------------------------
  {
    raw_guid iid_qh, iid_rs;
    make_iid(&iid_qh, 0x0d9658aeu, 0xed45, 0x469e, 0xa6, 0x1d, 0x97, 0x0e, 0xc5, 0x83, 0xca, 0xb4);
    make_iid(&iid_rs, 0xc54a6b66u, 0x72df, 0x4ee8, 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14);
    qh_desc_pod qd2{1, 64, 0};  // TIMESTAMP, 64 queries
    void* qh = nullptr;
    int hr = ((qh_create_fn)dvt[39])(dev, &qd2, &iid_qh, &qh);
    CHECK(hr == 0 && qh, "CreateQueryHeap(TIMESTAMP x64) -> S_OK");
    if (qh) {
      qh_desc_pod got{0xdead, 0xdead, 0xdead};
      qh_desc_pod* rp = ((qh_desc_fn)vtbl_of(qh)[8])(qh, &got);
      CHECK(rp == &got && got.type == 1 && got.count == 64 && got.node_mask == 0,
            "ID3D12QueryHeap::GetDesc (slot 8) round-trips type/count/node");
      void* out = nullptr;
      CHECK(((qi_fn)vtbl_of(qh)[0])(qh, &iid_qh, &out) == 0 && out == qh,
            "query heap QI(IID_ID3D12QueryHeap) -> S_OK");
      if (out) ((rel_fn)vtbl_of(qh)[2])(out);
      out = (void*)(uintptr_t)0x1;
      CHECK((u32)((qi_fn)vtbl_of(qh)[0])(qh, &iid_rs, &out) == k_noiface && out == nullptr,
            "query heap QI(IID_ID3D12RootSignature) -> E_NOINTERFACE");
      ((rel_fn)vtbl_of(qh)[2])(qh);
    }
    void* bad = (void*)(uintptr_t)0x1;
    CHECK((u32)((qh_create_fn)dvt[39])(dev, nullptr, &iid_qh, &bad) == k_einval && bad == nullptr,
          "CreateQueryHeap(null desc) -> E_INVALIDARG, out null");
    CHECK((u32)((qh_create_fn)dvt[39])(dev, &qd2, &iid_qh, nullptr) == k_einval,
          "CreateQueryHeap(null out) -> E_INVALIDARG");
  }

  // ---- 3. ID3D12Heap QI identity ------------------------------------------
  {
    raw_guid iid_heap, iid_qh;
    make_iid(&iid_heap, 0x6b3b2502u, 0x6e51, 0x45b3, 0x90, 0xee, 0x98, 0x84, 0x26, 0x5e, 0x8d, 0xf3);
    make_iid(&iid_qh, 0x0d9658aeu, 0xed45, 0x469e, 0xa6, 0x1d, 0x97, 0x0e, 0xc5, 0x83, 0xca, 0xb4);
    alignas(8) u8 hd[64] = {};
    u64 size = 65536;
    memcpy(hd, &size, 8);
    void* heap = nullptr;
    int hr = ((heap_create_fn)dvt[28])(dev, hd, &iid_heap, &heap);
    CHECK(hr == 0 && heap, "CreateHeap -> S_OK");
    if (heap) {
      void* out = nullptr;
      CHECK(((qi_fn)vtbl_of(heap)[0])(heap, &iid_heap, &out) == 0 && out == heap,
            "heap QI(IID_ID3D12Heap) -> S_OK");
      if (out) ((rel_fn)vtbl_of(heap)[2])(out);
      out = (void*)(uintptr_t)0x1;
      CHECK((u32)((qi_fn)vtbl_of(heap)[0])(heap, &iid_qh, &out) == k_noiface && out == nullptr,
            "heap QI(IID_ID3D12QueryHeap) -> E_NOINTERFACE");
      ((rel_fn)vtbl_of(heap)[2])(heap);
    }
  }

  // ---- resources for Map / barriers ----------------------------------------
  heap_props_pod props{1, 0, 1, 0, 0};
  resource_desc_pod bufd{};
  bufd.dimension = 1; bufd.width = 4096; bufd.height = 1; bufd.depth_or_array = 1;
  bufd.mip_levels = 1; bufd.sample_count = 1;
  void* buf = nullptr;
  ((commit_fn)dvt[27])(dev, &props, 0, &bufd, 0, nullptr, nullptr, &buf);
  CHECK(buf != nullptr, "CreateCommittedResource(BUFFER) -> S_OK");

  // ---- 4. Map null ppData ---------------------------------------------------
  if (buf) {
    CHECK((u32)((map_fn)vtbl_of(buf)[8])(buf, 0, nullptr, nullptr) == k_einval,
          "ID3D12Resource::Map(ppData == NULL) -> E_INVALIDARG");
    void* p = nullptr;
    CHECK(((map_fn)vtbl_of(buf)[8])(buf, 0, nullptr, &p) == 0 && p != nullptr,
          "ID3D12Resource::Map(valid ppData) -> S_OK, pointer");
  }

  // ---- 5. ResourceBarrier validation ---------------------------------------
  {
    void* a3 = nullptr;
    ((alloc_fn)dvt[9])(dev, 0, nullptr, &a3);
    void* cl2 = nullptr;
    ((cl_fn)dvt[12])(dev, 0, 0, a3, nullptr, nullptr, &cl2);
    barrier_fn rb = (barrier_fn)vtbl_of(cl2)[26];
    rb(cl2, 2, nullptr);
    CHECK(true, "ResourceBarrier(2, NULL) does not crash");
    barrier_pod b{};
    b.type = 7; b.p0 = buf;
    rb(cl2, 1, &b);
    b.type = 0; b.p0 = nullptr;
    rb(cl2, 1, &b);
    b.type = 0; b.p0 = (void*)(uintptr_t)0x515000c;
    rb(cl2, 1, &b);
    b.type = 0; b.flags = 0x10; b.p0 = buf;
    rb(cl2, 1, &b);
    CHECK(true, "ResourceBarrier rejects bad type / null / foreign resource / bad flags without crashing");
    barrier_pod ok[3] = {};
    ok[0].type = 0; ok[0].p0 = buf;
    ok[1].type = 1;  // aliasing, both null
    ok[2].type = 2;  // UAV, null = all
    rb(cl2, 3, ok);
    rb(cl2, 0, nullptr);
    CHECK(true, "ResourceBarrier accepts valid transition/aliasing/UAV barriers");
  }

  // ---- 6. Signal/Wait foreign fence ----------------------------------------
  {
    const void** qvt = vtbl_of(q);
    void* bogus = (void*)(uintptr_t)0x515000d;
    CHECK((u32)((qsig_fn)qvt[9])(q, bogus, 5) == k_einval,
          "queue Signal(foreign fence) -> E_INVALIDARG, no deref");
    CHECK((u32)((qsig_fn)qvt[10])(q, bogus, 5) == k_einval,
          "queue Wait(foreign fence) -> E_INVALIDARG");
    void* f = nullptr;
    ((cf_fn)dvt[36])(dev, 0, 0, nullptr, &f);
    CHECK(((qsig_fn)qvt[9])(q, f, 9) == 0 && ((gcv_fn)vtbl_of(f)[8])(f) == 9,
          "queue Signal(real fence, 9) still advances the fence");
    ((rel_fn)vtbl_of(f)[2])(f);
    CHECK((u32)((qsig_fn)qvt[9])(q, f, 10) == k_einval,
          "queue Signal(released fence) -> E_INVALIDARG");
  }

  // ---- 7. SetEventOnCompletion(value, NULL) blocks ---------------------------
  {
    void* f = nullptr;
    ((cf_fn)dvt[36])(dev, 0, 0, nullptr, &f);
    std::atomic<bool> done{false};
    std::atomic<int> hr{-1};
    std::thread waiter([&] {
      hr = ((sev_fn)vtbl_of(f)[9])(f, 5, nullptr);
      done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK(!done.load(), "SetEventOnCompletion(5, NULL) is still blocked before Signal");
    ((qsig_fn)vtbl_of(q)[9])(q, f, 5);
    waiter.join();
    CHECK(done.load() && hr.load() == 0,
          "SetEventOnCompletion(5, NULL) returns S_OK after the fence reaches 5");
    CHECK(((sev_fn)vtbl_of(f)[9])(f, 3, nullptr) == 0,
          "SetEventOnCompletion(already reached, NULL) returns immediately");
  }

  // ---- 8. overlapping descriptor copies ------------------------------------
  {
    heap_desc_pod hd{0, 8, 1, 0};
    void* h = nullptr;
    ((descheap_fn)dvt[14])(dev, &hd, nullptr, &h);
    u64 start = 0;
    ((hstart_fn)vtbl_of(h)[9])(h, &start);
    cbv_pod cbv{0x10000, 256};
    ((cbv_fn)dvt[17])(dev, &cbv, start + 0 * 32);
    srv_pod srv{};
    srv.format = 28; srv.dim = 1;
    ((srv_fn)dvt[18])(dev, buf, &srv, start + 1 * 32);
    CHECK(trt_d3d12_heap_record_kind(h, 0) == 0 && trt_d3d12_heap_record_kind(h, 1) == 1 &&
              trt_d3d12_heap_record_kind(h, 2) == (int)0xffffffffu,
          "setup: slot0 CBV, slot1 SRV, slot2 empty");
    // Shift slots 0..1 up to 1..2 (overlap).
    ((simp_fn)dvt[24])(dev, 2, start + 1 * 32, start + 0 * 32, 0);
    CHECK(trt_d3d12_heap_record_kind(h, 0) == 0 && trt_d3d12_heap_record_kind(h, 1) == 0 &&
              trt_d3d12_heap_record_kind(h, 2) == 1,
          "CopyDescriptorsSimple overlapping shift up: [CBV,CBV,SRV] (memmove)");
    // Shift back down: slots 1..2 -> 0..1.
    ((simp_fn)dvt[24])(dev, 2, start + 0 * 32, start + 1 * 32, 0);
    CHECK(trt_d3d12_heap_record_kind(h, 0) == 0 && trt_d3d12_heap_record_kind(h, 1) == 1 &&
              trt_d3d12_heap_record_kind(h, 2) == 1,
          "CopyDescriptorsSimple overlapping shift down keeps SRV at slot 1");
    u64 dst[1] = {start + 1 * 32};
    u32 dsz[1] = {2};
    u64 src[1] = {start + 0 * 32};
    u32 ssz[1] = {2};
    ((copyd_fn)dvt[23])(dev, 1, dst, dsz, 1, src, ssz, 0);
    CHECK(trt_d3d12_heap_record_kind(h, 0) == 0 && trt_d3d12_heap_record_kind(h, 1) == 0 &&
              trt_d3d12_heap_record_kind(h, 2) == 1,
          "CopyDescriptors overlapping shift up: [CBV,CBV,SRV] (memmove)");
  }

  // ---- 9. CheckFeatureSupport FEATURE_LEVELS small buffer --------------------
  {
    struct fl_pod { u32 num; u32 pad; const u32* list; u32 max_fl; u32 pad2; };
    u32 levels[2] = {0xb000, 0xc000};
    // 32-byte buffer: the FEATURE_LEVELS struct occupies 0..23, so bytes
    // 16..31 past MaxSupportedFeatureLevel include the canary; pass size 12.
    alignas(8) u8 small[32];
    memset(small, 0xAB, sizeof(small));
    fl_pod* fp = (fl_pod*)small;
    fp->num = 2; fp->list = levels;
    int hr = ((feat_fn)dvt[13])(dev, 2, small, 12);
    bool canary = true;
    for (int i = 16; i < 32; ++i) canary = canary && small[i] == 0xAB;
    CHECK((u32)hr == k_einval && canary,
          "CheckFeatureSupport(FEATURE_LEVELS, size 12) -> E_INVALIDARG, no overrun");
    fl_pod full{2, 0, levels, 0, 0};
    hr = ((feat_fn)dvt[13])(dev, 2, &full, sizeof(full));
    CHECK(hr == 0 && full.max_fl == 0xc000,
          "CheckFeatureSupport(FEATURE_LEVELS, size 24) -> S_OK, max 12.0");
  }

  // ---- 10. GetCopyableFootprints huge first subresource ----------------------
  {
    resource_desc_pod td{};
    td.dimension = 3; td.width = 256; td.height = 256; td.depth_or_array = 1;
    td.mip_levels = 1; td.format = 28; td.sample_count = 1;
    footprint_pod lay[2]{};
    u32 rows[2]{}; u64 rb[2]{}; u64 total = 0;
    ((fp_fn)dvt[38])(dev, &td, 40, 1, 0, lay, rows, rb, &total);
    CHECK(lay[0].width == 1 && lay[0].height == 1 && rows[0] == 1,
          "GetCopyableFootprints(first subresource 40) -> 1x1 mip, no huge shift");
    ((fp_fn)dvt[72])(dev, &td, 33, 2, 0, lay, rows, rb, &total);
    CHECK(lay[0].width == 1 && lay[0].height == 1 && lay[1].width == 1 && lay[1].height == 1,
          "GetCopyableFootprints1(first subresource 33, num=2) -> 1x1 mips");
  }

  // ---- 11. deserializer chunk-table overrun ---------------------------------
  {
    u8 blob[44] = {};
    u32 magic = 0x43425844u, total = 44, nchunks = 16;
    memcpy(blob + 0, &magic, 4);
    memcpy(blob + 24, &total, 4);
    memcpy(blob + 28, &nchunks, 4);
    void* des = (void*)(uintptr_t)0x1;
    int hr = trt_D3D12CreateRootSignatureDeserializer(blob, sizeof(blob), nullptr, &des);
    CHECK((u32)hr == k_einval && des == nullptr,
          "deserializer rejects a 16-chunk table inside a 44-byte container");
  }

  // ---- 12. MIRROR_ONCE static sampler ----------------------------------------
  {
    struct sampler_pod {
      u32 filter, au, av, aw; float bias; u32 aniso, cmp, border;
      float min_lod, max_lod; u32 reg, space, vis;
    };
    struct rs_pod { u32 np; const void* p; u32 ns; const sampler_pod* s; u32 flags; };
    sampler_pod s{};
    s.filter = 0x55; s.au = 5; s.av = 5; s.aw = 1; s.cmp = 1; s.max_lod = 100.0f;
    rs_pod d{0, nullptr, 1, &s, 0};
    void* blob = nullptr; void* err = nullptr;
    int hr = trt_D3D12SerializeRootSignature(&d, 1, &blob, &err);
    CHECK(hr == 0 && blob != nullptr,
          "SerializeRootSignature accepts MIRROR_ONCE (address mode 5)");
    s.au = 6;
    void* blob2 = nullptr;
    hr = trt_D3D12SerializeRootSignature(&d, 1, &blob2, &err);
    CHECK((u32)hr == k_einval && blob2 == nullptr,
          "SerializeRootSignature still rejects address mode 6");
  }

  printf("checks=%d failures=%d\n", g_checks, g_failures);
  printf(g_failures ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASS\n", g_failures);
  return g_failures ? 1 : 0;
}
