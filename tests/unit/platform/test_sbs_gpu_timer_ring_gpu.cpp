/**
 * @file tests/unit/platform/test_sbs_gpu_timer_ring_gpu.cpp
 * @brief The Host SBS GPU timer ring on a software Direct3D 11 device.
 */
#include "../../tests_common.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <src/platform/windows/sbs_gpu_timer_ring.h>
#include <thread>
#include <vector>
#include <wrl/client.h>

namespace {
  using Microsoft::WRL::ComPtr;
  using platf::dxgi::sbs_gpu_timer_ring_t;
  using sample_t = sbs_gpu_timer_ring_t::sample_t;

  // A device whose CreateQuery fails from one call on and otherwise creates real queries.
  // The ring calls nothing else on a device.
  class failing_query_device_t final: public ID3D11Device {
  public:
    failing_query_device_t(ID3D11Device *real, const unsigned fail_from):
        real_ {real},
        fail_from_ {fail_from} {
    }

    unsigned calls = 0;

    HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC *desc, ID3D11Query **query) override {
      return ++calls >= fail_from_ ? E_OUTOFMEMORY : real_->CreateQuery(desc, query);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override {
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
      return 1u;
    }

    ULONG STDMETHODCALLTYPE Release() override {
      return 1u;
    }

    HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC *, const D3D11_SUBRESOURCE_DATA *, ID3D11Buffer **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC *, const D3D11_SUBRESOURCE_DATA *, ID3D11Texture1D **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC *, const D3D11_SUBRESOURCE_DATA *, ID3D11Texture2D **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC *, const D3D11_SUBRESOURCE_DATA *, ID3D11Texture3D **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource *, const D3D11_SHADER_RESOURCE_VIEW_DESC *, ID3D11ShaderResourceView **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource *, const D3D11_UNORDERED_ACCESS_VIEW_DESC *, ID3D11UnorderedAccessView **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource *, const D3D11_RENDER_TARGET_VIEW_DESC *, ID3D11RenderTargetView **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource *, const D3D11_DEPTH_STENCIL_VIEW_DESC *, ID3D11DepthStencilView **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC *, UINT, const void *, SIZE_T, ID3D11InputLayout **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateVertexShader(const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11VertexShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateGeometryShader(const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11GeometryShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(const void *, SIZE_T, const D3D11_SO_DECLARATION_ENTRY *, UINT, const UINT *, UINT, UINT, ID3D11ClassLinkage *, ID3D11GeometryShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreatePixelShader(const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11PixelShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateHullShader(const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11HullShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateDomainShader(const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11DomainShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateComputeShader(const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11ComputeShader **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateClassLinkage(ID3D11ClassLinkage **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC *, ID3D11BlendState **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC *, ID3D11DepthStencilState **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC *, ID3D11RasterizerState **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC *, ID3D11SamplerState **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC *, ID3D11Predicate **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC *, ID3D11Counter **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT, ID3D11DeviceContext **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE OpenSharedResource(HANDLE, REFIID, void **) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT, UINT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT, UINT, UINT *) override {
      return E_NOTIMPL;
    }

    void STDMETHODCALLTYPE CheckCounterInfo(D3D11_COUNTER_INFO *) override {
    }

    HRESULT STDMETHODCALLTYPE CheckCounter(const D3D11_COUNTER_DESC *, D3D11_COUNTER_TYPE *, UINT *, LPSTR, UINT *, LPSTR, UINT *, LPSTR, UINT *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE, void *, UINT) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT *, void *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void *) override {
      return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown *) override {
      return E_NOTIMPL;
    }

    D3D_FEATURE_LEVEL STDMETHODCALLTYPE GetFeatureLevel() override {
      return real_->GetFeatureLevel();
    }

    UINT STDMETHODCALLTYPE GetCreationFlags() override {
      return 0u;
    }

    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override {
      return S_OK;
    }

    void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext **context) override {
      *context = nullptr;
    }

    HRESULT STDMETHODCALLTYPE SetExceptionMode(UINT) override {
      return E_NOTIMPL;
    }

    UINT STDMETHODCALLTYPE GetExceptionMode() override {
      return 0u;
    }

  private:
    ID3D11Device *real_;
    unsigned fail_from_;
  };

  class SbsGpuTimerRingTest: public testing::Test {
  protected:
    void SetUp() override {
      constexpr D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_0};
      D3D_FEATURE_LEVEL actual {};
      ASSERT_EQ(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, requested, 1u, D3D11_SDK_VERSION, device.GetAddressOf(), &actual, context.GetAddressOf()), S_OK);
    }

    // One conversion's marks in the converter's order, with nothing drawn between them.
    sbs_gpu_timer_ring_t::slot_t *convert(const std::uint64_t generation, const bool copy_submitted, const bool composite) {
      auto *slot = ring.begin(context.Get(), generation);
      if (slot) {
        ring.mark_matched_copy_end(context.Get(), slot, copy_submitted);
        ring.mark_warp_start(context.Get(), slot, composite);
        ring.mark_warp_end(context.Get(), slot);
        ring.end(context.Get(), slot);
      }
      return slot;
    }

    void resolve() {
      ring.resolve(context.Get(), [this](const sample_t &sample) {
        samples.push_back(sample);
      });
    }

    // What the converter's teardown does: one flush, then nonblocking reads until nothing is pending.
    [[nodiscard]] bool drain() {
      context->Flush();
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      do {
        resolve();
        if (ring.pending_count() == 0u) {
          return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      } while (std::chrono::steady_clock::now() < deadline);
      return false;
    }

    // A finished slot whose interval the device calls disjoint gives no sample, so a conversion
    // is repeated until one is measured.
    [[nodiscard]] std::optional<sample_t> measured(const std::uint64_t generation, const bool copy_submitted, const bool composite) {
      for (int attempt = 0; attempt < 8; ++attempt) {
        samples.clear();
        if (!convert(generation, copy_submitted, composite) || !drain()) {
          return std::nullopt;
        }
        if (!samples.empty()) {
          EXPECT_EQ(samples.size(), 1u);
          return samples.front();
        }
      }
      return std::nullopt;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    sbs_gpu_timer_ring_t ring;
    std::vector<sample_t> samples;
  };
}  // namespace

TEST_F(SbsGpuTimerRingTest, ARingThatWasNotEnabledTimesNothing) {
  EXPECT_FALSE(ring.ready()) << "before initialize";
  EXPECT_EQ(ring.begin(context.Get(), 1u), nullptr);

  ring.initialize(device.Get(), false);
  EXPECT_FALSE(ring.ready());
  auto *slot = ring.begin(context.Get(), 1u);
  EXPECT_EQ(slot, nullptr);
  // Every mark accepts the null slot of an untimed conversion.
  ring.mark_matched_copy_start(context.Get(), slot);
  ring.mark_matched_copy_end(context.Get(), slot, true);
  ring.mark_warp_start(context.Get(), slot, true);
  ring.mark_warp_end(context.Get(), slot);
  ring.end(context.Get(), slot);
  EXPECT_EQ(ring.pending_count(), 0u);
  resolve();
  EXPECT_TRUE(samples.empty());
}

TEST_F(SbsGpuTimerRingTest, AnEndedSlotStaysPendingUntilItsQueriesAreReadyAndIsThenReportedOnce) {
  ring.initialize(device.Get(), true);
  ASSERT_TRUE(ring.ready());
  EXPECT_EQ(ring.pending_count(), 0u);

  auto *slot = ring.begin(context.Get(), 11u);
  ASSERT_NE(slot, nullptr);
  EXPECT_EQ(ring.pending_count(), 0u) << "an open slot is not pending";
  resolve();
  EXPECT_TRUE(samples.empty()) << "an open slot is not read";
  ring.mark_matched_copy_start(context.Get(), slot);
  ring.mark_matched_copy_end(context.Get(), slot, true);
  ring.mark_warp_start(context.Get(), slot, true);
  ring.mark_warp_end(context.Get(), slot);
  ring.end(context.Get(), slot);
  EXPECT_EQ(ring.pending_count(), 1u);

  // Nothing was flushed. A read that finds the queries not ready leaves the slot as it is.
  resolve();
  if (samples.empty() && ring.pending_count() == 1u) {
    resolve();
    EXPECT_LE(samples.size() + ring.pending_count(), 1u);
  }
  ASSERT_TRUE(drain());
  EXPECT_LE(samples.size(), 1u) << "a slot is reported at most once";
  resolve();
  EXPECT_LE(samples.size(), 1u);

  const auto sample = samples.empty() ? measured(11u, true, true) : std::optional {samples.front()};
  ASSERT_TRUE(sample) << "no conversion was measured";
  EXPECT_TRUE(sample->has_matched_copy);
  EXPECT_TRUE(sample->has_sbs_composite);
  EXPECT_EQ(sample->perf_generation, 11u);
  for (const double ms : {sample->matched_copy_ms, sample->warp_ms, sample->output_ms}) {
    EXPECT_TRUE(std::isfinite(ms));
    EXPECT_GE(ms, 0.0);
    EXPECT_LT(ms, 10'000.0);
  }
}

TEST_F(SbsGpuTimerRingTest, ASampleSaysWhetherACopyWasSubmittedAndACompositeDrawn) {
  ring.initialize(device.Get(), true);
  ASSERT_TRUE(ring.ready());

  auto none = measured(1u, false, false);
  ASSERT_TRUE(none);
  EXPECT_FALSE(none->has_matched_copy);
  EXPECT_FALSE(none->has_sbs_composite);
  EXPECT_EQ(none->perf_generation, 1u);

  // The copy interval is closed once. A later close cannot reopen it, and neither order of a
  // submitted and a rejected close loses the fact that a copy was submitted.
  for (const bool submitted_first : {true, false}) {
    std::optional<sample_t> sample;
    for (int attempt = 0; attempt < 8 && !sample; ++attempt) {
      samples.clear();
      auto *slot = ring.begin(context.Get(), 2u);
      ASSERT_NE(slot, nullptr);
      ring.mark_matched_copy_start(context.Get(), slot);
      ring.mark_matched_copy_start(context.Get(), slot);
      ring.mark_matched_copy_end(context.Get(), slot, submitted_first);
      ring.mark_matched_copy_end(context.Get(), slot, !submitted_first);
      ring.mark_warp_start(context.Get(), slot, true);
      ring.mark_warp_end(context.Get(), slot);
      ring.end(context.Get(), slot);
      ASSERT_TRUE(drain());
      if (!samples.empty()) {
        sample = samples.front();
      }
    }
    ASSERT_TRUE(sample) << submitted_first;
    EXPECT_TRUE(sample->has_matched_copy) << submitted_first;
    EXPECT_TRUE(sample->has_sbs_composite);
  }

  // A slot's flags are its own conversion's, not the previous user's.
  for (std::size_t reuse = 0; reuse < sbs_gpu_timer_ring_t::ring_size; ++reuse) {
    ASSERT_NE(convert(3u, true, true), nullptr);
    ASSERT_TRUE(drain());
  }
  none = measured(4u, false, false);
  ASSERT_TRUE(none);
  EXPECT_FALSE(none->has_matched_copy);
  EXPECT_FALSE(none->has_sbs_composite);
  EXPECT_EQ(none->perf_generation, 4u);
}

TEST_F(SbsGpuTimerRingTest, AFullRingRefusesAConversionAndWrapsOnceSlotsAreRead) {
  ring.initialize(device.Get(), true);
  ASSERT_TRUE(ring.ready());

  // Nothing reads the ring here, so every conversion takes the next slot.
  std::set<const sbs_gpu_timer_ring_t::slot_t *> slots;
  for (std::size_t i = 0; i < sbs_gpu_timer_ring_t::ring_size; ++i) {
    auto *slot = convert(100u + i, true, true);
    ASSERT_NE(slot, nullptr) << i;
    slots.insert(slot);
    EXPECT_EQ(ring.pending_count(), i + 1u);
  }
  EXPECT_EQ(slots.size(), sbs_gpu_timer_ring_t::ring_size);

  // The ring is full: the next conversion is not timed, and the ring does not wait for a slot.
  EXPECT_EQ(ring.begin(context.Get(), 200u), nullptr);
  EXPECT_EQ(ring.pending_count(), sbs_gpu_timer_ring_t::ring_size);

  ASSERT_TRUE(drain());
  EXPECT_LE(samples.size(), sbs_gpu_timer_ring_t::ring_size);
  EXPECT_FALSE(samples.empty());
  for (const auto &sample : samples) {
    EXPECT_GE(sample.perf_generation, 100u);
    EXPECT_LT(sample.perf_generation, 100u + sbs_gpu_timer_ring_t::ring_size);
  }

  // Read slots are used again, round after round.
  for (std::size_t i = 0; i < 3u * sbs_gpu_timer_ring_t::ring_size + 5u; ++i) {
    auto *slot = convert(300u + i, false, true);
    ASSERT_NE(slot, nullptr) << i;
    EXPECT_TRUE(slots.contains(slot));
    ASSERT_TRUE(drain());
  }

  // A slot still in flight is skipped, not reused: the conversions around it take other slots.
  auto *open = ring.begin(context.Get(), 400u);
  ASSERT_NE(open, nullptr);
  ring.mark_matched_copy_end(context.Get(), open, false);
  ring.mark_warp_start(context.Get(), open, false);
  ring.mark_warp_end(context.Get(), open);
  ring.end(context.Get(), open);
  for (std::size_t i = 0; i + 1u < sbs_gpu_timer_ring_t::ring_size; ++i) {
    auto *slot = ring.begin(context.Get(), 401u + i);
    ASSERT_NE(slot, nullptr) << i;
    EXPECT_NE(slot, open);
    ring.mark_matched_copy_end(context.Get(), slot, false);
    ring.mark_warp_start(context.Get(), slot, false);
    ring.mark_warp_end(context.Get(), slot);
    ring.end(context.Get(), slot);
  }
  EXPECT_EQ(ring.begin(context.Get(), 500u), nullptr);
  ASSERT_TRUE(drain());
}

TEST_F(SbsGpuTimerRingTest, AQueryThatCannotBeCreatedLeavesTimingOff) {
  // A device that creates every query tells how many the whole ring needs.
  failing_query_device_t counting {device.Get(), ~0u};
  ring.initialize(&counting, true);
  EXPECT_TRUE(ring.ready());
  const unsigned all_queries = counting.calls;
  ASSERT_GT(all_queries, sbs_gpu_timer_ring_t::ring_size);
  EXPECT_EQ(all_queries % sbs_gpu_timer_ring_t::ring_size, 0u) << "every slot needs the same number";

  // The first slot's disjoint query, one of its timestamp queries, and the last slot's last query.
  for (const unsigned fail_from : {1u, 4u, all_queries}) {
    failing_query_device_t failing {device.Get(), fail_from};
    ring.initialize(&failing, true);
    EXPECT_EQ(failing.calls, fail_from) << "creation stops at the first failure";
    EXPECT_FALSE(ring.ready()) << fail_from;
    EXPECT_EQ(ring.begin(context.Get(), 1u), nullptr);
    EXPECT_EQ(ring.pending_count(), 0u);
    resolve();
    EXPECT_TRUE(samples.empty());
  }

  // A later output on a working device times again, and one without diagnostics does not.
  ring.initialize(device.Get(), true);
  ASSERT_TRUE(ring.ready());
  EXPECT_TRUE(measured(9u, true, true));
  ring.initialize(device.Get(), false);
  EXPECT_FALSE(ring.ready());
  EXPECT_EQ(ring.begin(context.Get(), 1u), nullptr);
}
