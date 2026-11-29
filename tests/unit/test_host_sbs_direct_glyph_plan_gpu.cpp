// Direct Glyph on the GPU: the plan, the gate before publication, the publication, and the
// passes of the palette transport. Synthetic records stand for one completed observation.
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>
#include <dxgi1_2.h>
#include <src/host_sbs_direct_glyph_tiles.h>
#include <src/host_sbs_resolution.h>
#include <src/host_sbs_shader_cache.h>
#include <src/host_sbs_direct_glyph_publication_gpu.h>
namespace {
namespace cache=models::host_sbs_shader_cache;
using Microsoft::WRL::ComPtr;using bytes=std::vector<std::uint8_t>;
struct tex_t {ComPtr<ID3D11Texture2D> texture;ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11UnorderedAccessView> uav;};
struct buf_t {ComPtr<ID3D11Buffer> buffer;ComPtr<ID3D11ShaderResourceView> srv;ComPtr<ID3D11UnorderedAccessView> uav;};
class HostSbsDirectGlyphPlanGpuTest:public ::testing::Test {
protected:
 ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
 std::string error;
 static void need(bool x,const char *why){if(!x)throw std::runtime_error(why);}
 static void hr(HRESULT h){need(SUCCEEDED(h),"Direct Glyph fixture D3D failure");}
 static void unbind(ID3D11DeviceContext *c){ID3D11ShaderResourceView *s[16]{};ID3D11UnorderedAccessView *u[8]{};ID3D11Buffer *b[3]{};c->CSSetShaderResources(0,16,s);c->CSSetUnorderedAccessViews(0,8,u,nullptr);c->CSSetConstantBuffers(0,3,b);}
 void SetUp()override {
  D3D_FEATURE_LEVEL level{},wanted[]{D3D_FEATURE_LEVEL_11_0};
  hr(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,wanted,1,D3D11_SDK_VERSION,&device,&level,&context));need(level==D3D_FEATURE_LEVEL_11_0,"Feature level");
 }
 void TearDown()override {if(context)unbind(context.Get());}
 template<std::size_t N>static bytes pack(const std::array<UINT,N>&v){bytes b(sizeof(v));std::memcpy(b.data(),v.data(),b.size());return b;}
 static std::vector<UINT> words(const bytes &b){need(b.size()%4==0,"Word bytes");std::vector<UINT> out(b.size()/4);std::memcpy(out.data(),b.data(),b.size());return out;}
 template<class T>ComPtr<ID3D11Buffer> constants(const T&v){static_assert(sizeof(T)%16==0);D3D11_BUFFER_DESC d{};d.ByteWidth=sizeof(T);d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA init{&v,0,0};ComPtr<ID3D11Buffer> b;hr(device->CreateBuffer(&d,&init,&b));return b;}
 buf_t buffer(UINT count,bool raw=false,bool indirect=false,bool writable=false,const void *initial=nullptr){
  buf_t b;D3D11_BUFFER_DESC d{};d.ByteWidth=count*4;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(writable?D3D11_BIND_UNORDERED_ACCESS:0);
  d.MiscFlags=(raw?D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS:D3D11_RESOURCE_MISC_BUFFER_STRUCTURED)|(indirect?D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS:0);d.StructureByteStride=raw?0:4;
  D3D11_SUBRESOURCE_DATA init{initial,0,0};hr(device->CreateBuffer(&d,initial?&init:nullptr,&b.buffer));
  D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.Format=raw?DXGI_FORMAT_R32_TYPELESS:DXGI_FORMAT_UNKNOWN;s.ViewDimension=raw?D3D11_SRV_DIMENSION_BUFFEREX:D3D11_SRV_DIMENSION_BUFFER;
  if(raw){s.BufferEx.NumElements=count;s.BufferEx.Flags=D3D11_BUFFEREX_SRV_FLAG_RAW;}else s.Buffer.NumElements=count;
  hr(device->CreateShaderResourceView(b.buffer.Get(),&s,&b.srv));
  if(writable){D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=s.Format;u.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;u.Buffer.NumElements=count;u.Buffer.Flags=raw?D3D11_BUFFER_UAV_FLAG_RAW:0;hr(device->CreateUnorderedAccessView(b.buffer.Get(),&u,&b.uav));}
  return b;
 }
 tex_t texture(UINT w,UINT h,DXGI_FORMAT f,bool writable,const void *initial=nullptr,UINT pitch=0){
  tex_t t;D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=f;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|(writable?D3D11_BIND_UNORDERED_ACCESS:0);
  D3D11_SUBRESOURCE_DATA init{initial,pitch,0};hr(device->CreateTexture2D(&d,initial?&init:nullptr,&t.texture));hr(device->CreateShaderResourceView(t.texture.Get(),nullptr,&t.srv));if(writable)hr(device->CreateUnorderedAccessView(t.texture.Get(),nullptr,&t.uav));return t;
 }
 bytes read(ID3D11Resource *r,UINT pixelbytes=4){
  D3D11_RESOURCE_DIMENSION kind{};r->GetType(&kind);ComPtr<ID3D11Resource> staging;UINT row=0,rows=1;
  if(kind==D3D11_RESOURCE_DIMENSION_BUFFER){ComPtr<ID3D11Buffer>b;hr(r->QueryInterface(IID_PPV_ARGS(&b)));D3D11_BUFFER_DESC d{};b->GetDesc(&d);row=d.ByteWidth;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=d.MiscFlags=d.StructureByteStride=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Buffer>x;hr(device->CreateBuffer(&d,nullptr,&x));staging=x;}
  else{ComPtr<ID3D11Texture2D>t;hr(r->QueryInterface(IID_PPV_ARGS(&t)));D3D11_TEXTURE2D_DESC d{};t->GetDesc(&d);row=d.Width*pixelbytes;rows=d.Height;d.Usage=D3D11_USAGE_STAGING;d.BindFlags=d.MiscFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;ComPtr<ID3D11Texture2D>x;hr(device->CreateTexture2D(&d,nullptr,&x));staging=x;}
  context->CopyResource(staging.Get(),r);D3D11_MAPPED_SUBRESOURCE m{};hr(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&m));bytes b(std::size_t(row)*rows);
  for(UINT y=0;y<rows;++y)std::memcpy(b.data()+std::size_t(y)*row,static_cast<const char*>(m.pData)+std::size_t(y)*(kind==D3D11_RESOURCE_DIMENSION_BUFFER?row:m.RowPitch),row);
  context->Unmap(staging.Get(),0);return b;
 }
 bytes readView(ID3D11ShaderResourceView *v,UINT pixelbytes=4){ComPtr<ID3D11Resource>r;v->GetResource(&r);return read(r.Get(),pixelbytes);}
};

// The plan is the entry of the mask line: it joins the root, the constants, the contour
// identity, the detector's record and the band's seal, and says what this observation is: one
// with captions, one without, one whose earlier publication is held, or one it cannot use.
TEST_F(HostSbsDirectGlyphPlanGpuTest, PlanTellsACaptionFromAnEmptyPictureAndFromWhatItCannotUse) {
  namespace model = models::host_sbs_direct_glyph_publication;
  namespace v2 = models::depth_coordinate_v2;
  model::resources_t direct;
  ASSERT_TRUE(direct.load_direct(device.Get(), SUNSHINE_SHADERS_DIR, error)) << error;
  constexpr UINT width = 257u, height = 65u, field_w = 770u, field_h = 434u;
  const UINT band = models::subtitle_ocr_source_crop_height(width, height);
  const UINT crop = height - band;
  const auto start = v2::subtitle_ocr_project_row_ceil(width, height, field_w, field_h, v2::subtitle_ocr_safe_row_top);
  const auto end = v2::subtitle_ocr_project_row_ceil(width, height, field_w, field_h, v2::subtitle_ocr_safe_row_bottom);
  ASSERT_TRUE(start && end && start.value < end.value);
  constexpr UINT unavailable = 0u, empty = 1u, active = 2u, held = 3u;

  struct records_t {
    std::array<UINT, 24u> constants {};
    std::array<UINT, 64u> root {};
    std::array<UINT, 32u> identity {};
    std::array<UINT, v2::subtitle_ocr_record_word_count> detector {};
    std::array<UINT, v2::subtitle_condition_param_word_count> condition {};
    std::array<UINT, 40u> plane {};
    std::array<UINT, model::band_proof_word_count> seal {};
    bool with_seal = true;
    std::uint64_t frame = 0u, token = 0u;
  };
  // One completed observation with `lines` captions (0 or 1), every record its own.
  const auto author = [&](UINT lines, std::uint64_t frame = 0x100000007ull) {
    records_t r;
    r.frame = frame;
    r.token = 0xf000000000001000ull + frame;
    r.constants = {width, height, crop, band, field_w, field_h, start.value, end.value, 0u, 0u, field_w, field_h,
                   UINT(frame), UINT(frame >> 32u), 0x11u, 2u, 0x60000007u, 3u, 0u, 0u, 1u, 27u, 0u, 0u};
    const UINT lo = UINT(r.token), hi = UINT(r.token >> 32u);
    r.root[0u] = 1u;
    r.root[1u] = 1u ^ 0xd1ec15a5u ^ 0x52434f4fu;
    r.root[2u] = lo;
    r.root[3u] = hi;
    r.root[4u] = lo ^ 0xa3756c91u;
    r.root[5u] = hi ^ 0x5c8a936eu;
    r.root[6u] = 0x47524243u;
    r.root[7u] = 0x52434f4fu;
    std::copy_n(r.root.begin() + 2u, 4u, r.root.begin() + 8u);
    r.root[12u] = 0x54535152u;
    r.root[13u] = 1u;
    r.root[14u] = 1u ^ 0x6f435257u;
    r.root[44u] = (field_w + 15u) / 16u;
    r.root[45u] = (field_h + 15u) / 16u;
    r.root[46u] = 1u;
    r.root[52u] = r.root[53u] = r.root[54u] = 1u;
    r.root[57u] = r.root[58u] = 1u;
    r.root[60u] = r.root[61u] = r.root[62u] = 1u;
    r.identity[0u] = 5u;
    r.identity[1u] = 0x35544353u;
    r.identity[2u] = lines ? 1u : 0u;
    std::copy_n(r.constants.begin() + 12u, 4u, r.identity.begin() + 4u);
    std::copy_n(r.constants.begin(), 12u, r.identity.begin() + 8u);
    r.identity[20u] = r.constants[16u];
    r.identity[21u] = r.constants[17u];
    r.identity[22u] = 27u;
    r.identity[23u] = 1u;
    r.detector[0u] = v2::subtitle_ocr_record_schema;
    r.detector[1u] = v2::subtitle_ocr_record_tag;
    r.detector[2u] = 1u;
    r.detector[3u] = r.detector[4u] = lines;
    std::copy_n(r.constants.begin() + 12u, 4u, r.detector.begin() + 5u);
    std::copy_n(r.constants.begin(), 2u, r.detector.begin() + 9u);
    std::copy_n(r.constants.begin() + 4u, 4u, r.detector.begin() + 11u);
    if (lines) {
      const std::array<UINT, 8u> core {380u, start.value + 8u, 390u, start.value + 12u, std::bit_cast<UINT>(1.0f), 0u, 1u, 0u};
      const std::array<UINT, 8u> cover {370u, start.value + 4u, 400u, start.value + 16u, std::bit_cast<UINT>(1.0f), 0u, 1u, 0u};
      std::copy(core.begin(), core.end(), r.detector.begin() + v2::subtitle_ocr_raw_box_offset);
      std::copy(cover.begin(), cover.end(), r.detector.begin() + v2::subtitle_ocr_final_box_offset);
    }
    r.condition = {v2::subtitle_condition_param_schema, v2::subtitle_condition_param_tag, lines, lines, lines ? 2u : 0u, 0u};
    r.plane[0u] = 4u;
    r.plane[1u] = 0x34504955u;
    r.plane[2u] = 1u;
    r.plane[3u] = lines;
    std::copy_n(r.constants.begin() + 12u, 4u, r.plane.begin() + 4u);
    r.plane[8u] = r.constants[16u];
    r.plane[9u] = r.constants[17u];
    r.plane[10u] = width;
    r.plane[11u] = height;
    std::copy_n(r.constants.begin() + 4u, 8u, r.plane.begin() + 12u);
    r.seal = {0x31444e42u, 1u, 0u, 0u};
    std::copy_n(r.constants.begin() + 12u, 4u, r.seal.begin() + 4u);
    return r;
  };

  struct outcome_t {
    std::vector<UINT> work, receipt;
    bytes matte;
  };
  // Plans the observation, then publishes it without a score, which closes it.
  const auto run = [&](const records_t &r) {
    const auto constants_buffer = constants(r.constants);
    const auto root = buffer(64u, true, true, false, r.root.data());
    const auto identity = buffer(32u, false, false, false, r.identity.data());
    const auto detector = buffer(UINT(r.detector.size()), false, false, false, r.detector.data());
    const auto condition = buffer(UINT(r.condition.size()), false, false, false, r.condition.data());
    const auto plane = buffer(UINT(r.plane.size()), false, false, false, r.plane.data());
    const auto seal = buffer(UINT(r.seal.size()), false, false, false, r.seal.data());
    const model::request_t input {
      .width = width, .height = band, .frame = r.frame,
      .observation_us = (std::uint64_t(r.constants[17u]) << 32u) | r.constants[16u],
      .analysis_generation = (std::uint64_t(r.constants[15u]) << 32u) | r.constants[14u], .token = r.token,
      .current_constants = constants_buffer.Get(), .ocr = detector.srv.Get(), .sct = identity.srv.Get(),
      .condition = condition.srv.Get(), .root = root.srv.Get(), .postprocess_mode = 2u, .expected_work = 1u,
      .uip = plane.srv.Get(), .band_proof = r.with_seal ? seal.srv.Get() : nullptr
    };
    outcome_t outcome;
    auto *work = direct.plan_direct(context.Get(), input, error);
    if (!work) {
      ADD_FAILURE() << error;
      return outcome;
    }
    outcome.work = words(read(work));
    EXPECT_TRUE(direct.publish_direct(context.Get(), input, nullptr));
    const auto views = direct.views();
    outcome.receipt = words(readView(views.receipt.Get()));
    outcome.matte = readView(views.matte.Get());
    return outcome;
  };
  const auto expect_plan = [&](const records_t &r, UINT state, const char *what) {
    auto outcome = run(r);
    if (outcome.work.size() != model::direct_work_word_count) {
      ADD_FAILURE() << what << ": no plan";
      outcome.work.assign(model::direct_work_word_count, ~0u);
      outcome.receipt.assign(64u, ~0u);
      return outcome;
    }
    EXPECT_EQ(outcome.work[0u], state) << what;
    if (state != active) {
      EXPECT_TRUE(std::all_of(outcome.work.begin() + 4u, outcome.work.end(), [](UINT word) { return word == 0u; })) << what;
    }
    return outcome;
  };
  const bytes no_protection(std::size_t(width) * band * 4u, 0u);

  // A caption: one line, with its rectangle on the band.
  const auto caption = expect_plan(author(1u), active, "one line");
  EXPECT_EQ(caption.work[1u], 1u);
  EXPECT_LT(caption.work[4u], caption.work[6u]);
  EXPECT_LT(caption.work[5u], caption.work[7u]);
  EXPECT_LE(caption.work[6u], width);
  EXPECT_LE(caption.work[7u], band);
  // Without a score there is nothing to publish from it.
  EXPECT_EQ(caption.receipt[2u], 1u);
  EXPECT_EQ(caption.matte, no_protection);

  // No caption: a current publication of no protection. The band is not read, so its seal is
  // not asked for, and the classifier's history at the end of the record is not the boxes'.
  auto records = author(0u);
  const auto none = expect_plan(records, empty, "no caption");
  EXPECT_EQ(std::vector<UINT>(none.work.begin(), none.work.begin() + 4u), (std::vector<UINT> {empty, 0u, 0u, 0u}));
  ASSERT_EQ(none.receipt.size(), 64u);
  EXPECT_EQ(none.receipt[2u], 4u);
  EXPECT_EQ(none.receipt[3u], 0u);
  EXPECT_EQ(none.receipt[60u], UINT(records.token));
  EXPECT_EQ(none.receipt[61u], UINT(records.token >> 32u));
  EXPECT_EQ(none.receipt[62u], 4u);
  EXPECT_TRUE(std::equal(records.constants.begin(), records.constants.end(), none.receipt.begin() + 4u));
  EXPECT_TRUE(std::equal(records.identity.begin(), records.identity.end(), none.receipt.begin() + 28u));
  EXPECT_EQ(none.matte, no_protection);
  records.with_seal = false;
  records.detector[v2::subtitle_ocr_record_word_count - 1u] = 7u;
  expect_plan(records, empty, "no caption, no seal, classifier history");

  // A held root publishes nothing new: the earlier receipt stays.
  records = author(0u, 0x100000008ull);
  records.root[60u] = 0u;
  const auto kept = expect_plan(records, held, "held root");
  EXPECT_EQ(kept.receipt, none.receipt);

  // What the gate before the publication refuses is not published as current, with or
  // without a caption.
  records = author(0u, 0x100000009ull);
  records.condition = {};
  EXPECT_EQ(expect_plan(records, empty, "no caption, condition of another observation").receipt[2u], 1u);
  records = author(0u, 0x10000000aull);
  records.plane[3u] = 1u;
  EXPECT_EQ(expect_plan(records, empty, "no caption, plane that claims a line").receipt[2u], 1u);

  // The band's seal: this observation's own copy, with no texel that is not display colour.
  for (UINT fault = 0u; fault < 9u; ++fault) {
    SCOPED_TRACE(fault);
    records = author(1u);
    UINT expected = unavailable;
    switch (fault) {
      case 0u: records.with_seal = false; break;
      case 1u: records.seal[0u] ^= 1u; break;
      case 2u: records.seal[1u] = 0u; break;
      case 3u: case 4u: case 5u: case 6u: records.seal[fault + 1u] ^= 1u; break;
      case 7u:  // A texel of this frame that is not display colour.
        records.seal[2u] = records.constants[12u];
        records.seal[3u] = records.constants[13u];
        break;
      case 8u:  // The stamp an earlier frame left changes nothing.
        records.seal[2u] = records.constants[12u] - 1u;
        records.seal[3u] = records.constants[13u];
        expected = active;
        break;
    }
    const auto outcome = expect_plan(records, expected, "seal");
    if (expected == unavailable) {
      EXPECT_EQ(outcome.work[2u], 2u);
    }
  }

  // An observation without a caption is one the detector ran for and left no box in.
  for (UINT fault = 0u; fault < 7u; ++fault) {
    SCOPED_TRACE(fault);
    records = author(0u);
    switch (fault) {
      case 0u: records.detector[v2::subtitle_ocr_raw_box_offset] = 1u; break;
      case 1u: records.detector[v2::subtitle_ocr_record_word_count - 49u] = 1u; break;
      case 2u: records.identity[2u] = 1u; break;
      case 3u: records.identity[3u] = 1u; break;
      case 4u: records.root[56u] = 1u; break;  // The detector's own record was not scheduled.
      case 5u: records.root[44u] += 1u; break;
      case 6u: records.detector[2u] = 0u; break;
    }
    EXPECT_EQ(expect_plan(records, unavailable, "not an empty observation").work[2u], 2u);
  }

  // The joins of the entry: constants, identity and root name one observation.
  for (UINT word = 0u; word < 24u; ++word) {
    if (word == 18u) {
      continue;  // The input-domain reset flag is either value.
    }
    SCOPED_TRACE(word);
    records = author(1u);
    records.constants[word] ^= 1u;
    expect_plan(records, unavailable, "constants");
  }
  for (UINT word = 0u; word < 32u; ++word) {
    if (word == 3u) {
      continue;  // Reserved zero that only an observation without a caption is held to.
    }
    SCOPED_TRACE(word);
    records = author(1u);
    records.identity[word] ^= 1u;
    expect_plan(records, unavailable, "identity");
  }
  for (const UINT word : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 20u, 52u, 53u, 54u, 55u, 63u}) {
    SCOPED_TRACE(word);
    records = author(1u);
    records.root[word] ^= 1u;
    expect_plan(records, unavailable, "root");
  }
  for (const UINT word : {5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u}) {
    SCOPED_TRACE(word);
    records = author(1u);
    records.detector[word] ^= 1u;
    EXPECT_EQ(expect_plan(records, unavailable, "detector record").work[2u], 2u);
  }
}

TEST_F(HostSbsDirectGlyphPlanGpuTest, DirectPublishesNativeScoresOnlyInCurrentWork) {
  const auto &specs = cache::direct_glyph_plan_specs;
  const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, specs);
  ASSERT_TRUE(sources);
  ASSERT_EQ(cache::source_closure_sha256(sources), cache::direct_glyph_plan_source_closure_sha256);
  const auto bytecode = cache::get(sources, specs[1u]);
  ASSERT_TRUE(bytecode);
  ComPtr<ID3D11ComputeShader> shader;
  hr(device->CreateComputeShader(bytecode->data(), bytecode->size(), nullptr, &shader));

  constexpr UINT width = 7u, height = 5u;
  const auto model_request = constants(std::array<UINT, 12u> {width, height, 38u});
  const auto contour_constants = constants(std::array<UINT, 24u> {width, height, 0u, height});
  const auto current_sct = buffer(32u);
  const auto receipt = buffer(64u, false, false, true);
  const auto matte = texture(width, height, DXGI_FORMAT_R32_UINT, true);
  const auto output = texture(width, height, DXGI_FORMAT_R32_UINT, true);
  std::vector<UINT> codes(width * height);
  for (UINT y = 0u; y < height; ++y) {
    for (UINT x = 0u; x < width; ++x) {
      codes[y * width + x] = 30u + x + y;
    }
  }
  const auto candidate = texture(width, height, DXGI_FORMAT_R32_UINT, false, codes.data(), width * 4u);

  // Only the palette decoder's native score proof (1) is current; any other lattice word is stale.
  for (const UINT scale : {1u, 0u, 2u, 4u}) {
    SCOPED_TRACE(scale);
    const std::array<UINT, 36u> work_words {2u, 1u, 0u, scale, 1u, 0u, width, height - 1u};
    const auto work = buffer(work_words.size(), true, false, false, work_words.data());
    ID3D11Buffer *const cbuffers[] {model_request.Get(), contour_constants.Get()};
    std::array<ID3D11ShaderResourceView *, 16u> in {};
    in[7u] = work.srv.Get();
    in[13u] = current_sct.srv.Get();
    in[15u] = candidate.srv.Get();
    ID3D11UnorderedAccessView *const out[] {matte.uav.Get(), nullptr, nullptr,
                                          output.uav.Get(), nullptr, receipt.uav.Get()};
    context->CSSetShader(shader.Get(), nullptr, 0u);
    context->CSSetConstantBuffers(0u, 2u, cbuffers);
    context->CSSetShaderResources(0u, in.size(), in.data());
    context->CSSetUnorderedAccessViews(0u, std::size(out), out, nullptr);
    context->Dispatch(1u, 1u, 1u);
    unbind(context.Get());

    const auto alpha = words(read(output.texture.Get()));
    const auto selected = words(read(matte.texture.Get()));
    const auto receipt_words = words(read(receipt.buffer.Get()));
    EXPECT_EQ(receipt_words[2u], scale == 1u ? 4u : 1u);
    EXPECT_EQ(receipt_words[3u], scale == 1u ? 0u : 1u);
    EXPECT_EQ(receipt_words[62u], 4u);
    for (UINT y = 0u; y < height; ++y) {
      for (UINT x = 0u; x < width; ++x) {
        const UINT expected = scale == 1u && x >= 1u && y < height - 1u ? codes[y * width + x] : 0u;
        EXPECT_EQ(alpha[y * width + x], expected) << x << "," << y;
        EXPECT_EQ(selected[y * width + x], expected >= 38u ? 1u : 0u) << x << "," << y;
      }
    }
  }
}

// The one place where the depth decides for the subtitle line. A plan stays as it is when the
// condition parameters and the subtitle plane are this observation's; otherwise it becomes an
// unavailable one, with no rectangle left, before anything is published from it.
TEST_F(HostSbsDirectGlyphPlanGpuTest, PublicationGateRevokesAPlanWhoseDepthIsNotThisObservations) {
  const auto &specs = cache::direct_glyph_plan_specs;
  const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, specs);
  ASSERT_TRUE(sources);
  ASSERT_EQ(cache::source_closure_sha256(sources), cache::direct_glyph_plan_source_closure_sha256);
  const auto bytecode = cache::get(sources, specs[2u]);
  ASSERT_TRUE(bytecode);
  ComPtr<ID3D11ComputeShader> shader;
  hr(device->CreateComputeShader(bytecode->data(), bytecode->size(), nullptr, &shader));

  constexpr UINT epoch = 9u;
  const std::array<UINT, 24u> contour_words {
    1920u, 1080u, 0u, 0u,  // source
    960u, 540u, 400u, 520u,  // field
    0u, 0u, 960u, 540u,  // content
    11u, 12u, 13u, 14u,  // model
    0x1234u, 1u, 0u, 0u,  // observation
  };
  const auto model_request = constants(std::array<UINT, 12u> {7u, 5u, 38u});
  const auto contour_constants = constants(contour_words);
  std::array<UINT, 32u> sct_words {};
  sct_words[3u] = epoch;
  const auto current_sct = buffer(sct_words.size(), false, false, false, sct_words.data());

  // What the gate leaves in Work for a plan of `count` lines (0: a current empty plan).
  const auto gated = [&](UINT count, const std::function<void(std::array<UINT, 6u> &, std::array<UINT, 40u> &)> &fault,
                         bool with_condition = true, bool with_plane = true) {
    const UINT lines = (1u << count) - 1u;
    std::array<UINT, 6u> condition_words {4u, 0x34504353u, count, lines, count ? 2u : 0u, count ? 7u : 0u};
    std::array<UINT, 40u> plane_words {4u, 0x34504955u, 1u, lines};
    std::copy_n(contour_words.begin() + 12u, 4u, plane_words.begin() + 4u);
    std::copy_n(contour_words.begin() + 16u, 2u, plane_words.begin() + 8u);
    std::copy_n(contour_words.begin(), 2u, plane_words.begin() + 10u);
    std::copy_n(contour_words.begin() + 4u, 8u, plane_words.begin() + 12u);
    plane_words[20u] = count ? epoch : 0u;
    if (fault) {
      fault(condition_words, plane_words);
    }
    std::array<UINT, 36u> work_words {count ? 2u : 1u, count, 0u, count ? 1u : 0u};
    for (UINT slot = 0u; slot < count; ++slot) {
      const std::array<UINT, 4u> rectangle {slot, 0u, slot + 3u, 4u};
      std::copy(rectangle.begin(), rectangle.end(), work_words.begin() + 4u + 4u * slot);
    }
    const auto work = buffer(work_words.size(), true, false, true, work_words.data());
    const auto condition = buffer(condition_words.size(), false, false, false, condition_words.data());
    const auto plane = buffer(plane_words.size(), false, false, false, plane_words.data());
    ID3D11Buffer *const cbuffers[] {model_request.Get(), contour_constants.Get()};
    std::array<ID3D11ShaderResourceView *, 19u> in {};
    in[13u] = current_sct.srv.Get();
    in[14u] = with_condition ? condition.srv.Get() : nullptr;
    in[18u] = with_plane ? plane.srv.Get() : nullptr;
    ID3D11UnorderedAccessView *const out[] {nullptr, nullptr, work.uav.Get()};
    context->CSSetShader(shader.Get(), nullptr, 0u);
    context->CSSetConstantBuffers(0u, 2u, cbuffers);
    context->CSSetShaderResources(0u, UINT(in.size()), in.data());
    context->CSSetUnorderedAccessViews(0u, UINT(std::size(out)), out, nullptr);
    context->Dispatch(1u, 1u, 1u);
    ID3D11ShaderResourceView *const no_inputs[19u] {};
    context->CSSetShaderResources(0u, 19u, no_inputs);
    unbind(context.Get());
    const auto after = words(read(work.buffer.Get()));
    return std::pair {std::vector<UINT>(work_words.begin(), work_words.end()), after};
  };
  std::vector<UINT> revoked(36u);
  revoked[2u] = 2u;

  for (const UINT count : {0u, 1u, 2u, 8u}) {
    SCOPED_TRACE(count);
    const auto [before, kept] = gated(count, {});
    EXPECT_EQ(kept, before) << "a plan whose depth is this observation's is published as planned";
    // Without the condition parameters, or without the plane, there is nothing to stand on.
    EXPECT_EQ(gated(count, {}, false, true).second, revoked);
    EXPECT_EQ(gated(count, {}, true, false).second, revoked);

    for (UINT word = 0u; word < 6u; ++word) {
      if (count != 0u && word == 5u) {
        continue;  // The condition's own value: any is legal for a plan with lines.
      }
      SCOPED_TRACE(word);
      EXPECT_EQ(gated(count, [&](auto &condition, auto &) {
        condition[word] ^= word == 3u ? 1u << count : 0x100u;
      }).second, revoked) << "condition";
    }
    for (const UINT word : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u, 17u, 18u, 19u, 20u, 22u, 23u}) {
      SCOPED_TRACE(word);
      EXPECT_EQ(gated(count, [&](auto &, auto &plane) {
        plane[word] ^= 0x100u;
      }).second, revoked) << "plane";
    }
    if (count == 0u) {
      EXPECT_EQ(gated(count, [&](auto &, auto &plane) {
        plane[21u] = 1u;
      }).second, revoked) << "an empty plan's plane holds no count";
    }
  }

  // Work that is no plan at all is left alone: unavailable stays unavailable, with its reason.
  std::array<UINT, 36u> unavailable {0u, 0u, 1u, 0u, 5u, 6u, 7u, 8u};
  const auto work = buffer(unavailable.size(), true, false, true, unavailable.data());
  ID3D11UnorderedAccessView *const out[] {nullptr, nullptr, work.uav.Get()};
  context->CSSetShader(shader.Get(), nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, UINT(std::size(out)), out, nullptr);
  context->Dispatch(1u, 1u, 1u);
  unbind(context.Get());
  EXPECT_EQ(words(read(work.buffer.Get())), std::vector<UINT>(unavailable.begin(), unavailable.end()));
}

class HostSbsDirectGlyphPublishGpuTest: public HostSbsDirectGlyphPlanGpuTest {
protected:
  buf_t structured(UINT count, UINT stride, const void *initial) {
    buf_t b;
    D3D11_BUFFER_DESC d {count * stride, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0u, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, stride};
    D3D11_SUBRESOURCE_DATA data {initial, 0, 0};
    hr(device->CreateBuffer(&d, initial ? &data : nullptr, &b.buffer));
    hr(device->CreateShaderResourceView(b.buffer.Get(), nullptr, &b.srv));
    hr(device->CreateUnorderedAccessView(b.buffer.Get(), nullptr, &b.uav));
    return b;
  }

  void SetUp() override {
    constexpr auto level = D3D_FEATURE_LEVEL_11_0;
    ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, &level, 1u,
      D3D11_SDK_VERSION, &device, nullptr, &context)));
  }
};

TEST_F(HostSbsDirectGlyphPublishGpuTest, BatchedRolesKeepTheOwnedColumnsAndPartialLastTile) {
  const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::direct_glyph_palette_specs);
  ASSERT_TRUE(sources);
  const auto code = cache::get(sources, cache::host_sbs_direct_glyph_palette_export_roles);
  ASSERT_TRUE(code);
  ComPtr<ID3D11ComputeShader> shader;
  hr(device->CreateComputeShader(code->data(), code->size(), nullptr, &shader));

  constexpr auto tile = models::host_sbs_direct_glyph_gpu::palette_tile;
  constexpr UINT width = 881, cells = tile.height * tile.width;
  for (const UINT rows : {28u, 37u, tile.height}) {
    SCOPED_TRACE(rows);
    const UINT top = (tile.height - rows) / 2u;
    std::vector<float> logits(2 * 4 * cells, -12.0f);
    for (UINT y = 0; y < rows; ++y) {
      for (UINT x = 0; x < 440; ++x) {
        const UINT index = (top + y) * tile.width + 36 + x;
        logits[cells + index] = 12.0f;
        logits[4 * cells + 2 * cells + index] = 12.0f;
      }
    }
    const auto input = buffer(UINT(logits.size()), false, false, false, logits.data());
    using roles_t = std::array<float, 4>;
    const std::vector<roles_t> zero(width * rows + 1);
    D3D11_BUFFER_DESC desc {UINT(zero.size() * sizeof(roles_t)), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS,
      0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(roles_t)};
    D3D11_SUBRESOURCE_DATA data {zero.data(), 0, 0};
    ComPtr<ID3D11Buffer> output;
    ComPtr<ID3D11UnorderedAccessView> target;
    hr(device->CreateBuffer(&desc, &data, &output));
    hr(device->CreateUnorderedAccessView(output.Get(), nullptr, &target));
    const auto cb = constants(std::array<UINT, 8> {0, width, 0, 440, 0, 0, 0, rows});
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
    context->CSSetShaderResources(12, 1, input.srv.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, target.GetAddressOf(), nullptr);
    context->Dispatch(28, (rows + 7u) / 8u, 2);
    context->ClearState();
    const auto values = words(read(output.Get()));
    for (UINT y : {0u, rows - 1u}) {
      EXPECT_EQ(values[(y * width + 439) * 4 + 1], 0u);
      for (UINT x : {440u, 879u}) EXPECT_GT(std::bit_cast<float>(values[(y * width + x) * 4 + 1]), .99f);
      EXPECT_GT(std::bit_cast<float>(values[(y * width + 880) * 4 + 2]), .99f);
    }
    EXPECT_EQ(values[width * rows * 4], 0u);
  }
}

TEST_F(HostSbsDirectGlyphPublishGpuTest, CommonBackdropDoesNotDisplaceAnOutlineColor) {
  const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::direct_glyph_palette_specs);
  ASSERT_TRUE(sources);
  ASSERT_EQ(cache::source_closure_sha256(sources), cache::direct_glyph_palette_source_closure_sha256);
  const auto code = cache::get(sources, cache::host_sbs_direct_glyph_palette_choose_colors);
  ASSERT_TRUE(code);
  ComPtr<ID3D11ComputeShader> shader;
  hr(device->CreateComputeShader(code->data(), code->size(), nullptr, &shader));

  using RoleVotes = std::array<float, 4>;
  const auto view = [&](const std::vector<RoleVotes> &values) {
    D3D11_BUFFER_DESC desc {};
    desc.ByteWidth = static_cast<UINT>(values.size() * sizeof(RoleVotes));
    desc.StructureByteStride = sizeof(RoleVotes);
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    const D3D11_SUBRESOURCE_DATA data {values.data(), 0, 0};
    ComPtr<ID3D11Buffer> resource;
    hr(device->CreateBuffer(&desc, &data, &resource));
    ComPtr<ID3D11ShaderResourceView> result;
    hr(device->CreateShaderResourceView(resource.Get(), nullptr, &result));
    return result;
  };

  const std::array<UINT, 16> line {};
  const auto plan = structured(1, sizeof(line), line.data());
  enum class PaintCase { common_backdrop, equal_role_fractions, bright_backdrop, broad_outline };
  const auto check_backdrop = [&](UINT glyph, PaintCase paint_case) {
    SCOPED_TRACE(glyph);
    SCOPED_TRACE(static_cast<int>(paint_case));
    const UINT backdrop = 4912u - glyph;
    std::vector<RoleVotes> votes(2 * 4913), posterior(4913);
    if (paint_case == PaintCase::equal_role_fractions || paint_case == PaintCase::bright_backdrop) {
      // Bright background can collect stronger fill votes than the thin ink itself.
      votes[backdrop] = paint_case == PaintCase::bright_backdrop ? RoleVotes {400, 500, 100, 0} : RoleVotes {800, 100, 100, 0};
      votes[glyph] = {320, 40, 40, 0};
      votes[4913 + backdrop] = {390, 610, 0, 0};
      votes[4913 + glyph] = {0, 400, 0, 0};
    } else if (paint_case == PaintCase::broad_outline) {
      // The more frequent outline receives more total fill votes, even though their fraction is low.
      votes[backdrop] = {612, 48, 130, 10};
      votes[glyph] = {50, 28, 1, 1};
    } else {
      votes[backdrop] = {9950, 10, 40, 0};
      votes[glyph] = {984, 1000, 16, 0};
      for (UINT bin = 1; bin <= 200; ++bin)
        votes[bin] = {9.87f, 0, .13f, 0};
    }
    for (size_t bin = 0; bin < posterior.size(); ++bin) {
      const auto &v = votes[bin];
      const auto total = v[0] + v[1] + v[2] + v[3];
      for (size_t role = 0; role < v.size(); ++role)
        posterior[bin][role] = (v[role] + .12f) / (total + .48f);
    }
    ASSERT_GT(votes[backdrop][2] * posterior[backdrop][2], votes[glyph][2] * posterior[glyph][2]);
    const auto histogram = view(votes);
    const auto palette = view(posterior);
    const auto winners = buffer(2, false, false, true);
    const auto setup = constants(std::array<UINT, 8> {0, 0, 0, 0, 1, 390, 1010, 0});
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, setup.GetAddressOf());
    context->CSSetShaderResources(4, 1, palette.GetAddressOf());
    context->CSSetShaderResources(10, 1, histogram.GetAddressOf());
    context->CSSetShaderResources(11, 1, plan.srv.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, winners.uav.GetAddressOf(), nullptr);
    context->Dispatch(1, 1, 1);
    context->ClearState();
    const UINT outline = paint_case == PaintCase::broad_outline ? backdrop : glyph;
    EXPECT_EQ(words(read(winners.buffer.Get())), (std::vector<UINT> {glyph, outline}));
  };
  for (const UINT glyph : {0u, 4912u}) {
    for (const auto paint_case : {PaintCase::common_backdrop, PaintCase::equal_role_fractions, PaintCase::bright_backdrop, PaintCase::broad_outline}) {
      check_backdrop(glyph, paint_case);
    }
  }
}

TEST_F(HostSbsDirectGlyphPublishGpuTest, WeakLineCanBeConfirmedByInkAnywhereInItsOwnedEncoderCells) {
  const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::direct_glyph_palette_specs);
  ASSERT_TRUE(sources);
  const auto code = cache::get(sources, cache::host_sbs_direct_glyph_palette_choose_colors);
  ASSERT_TRUE(code);
  ComPtr<ID3D11ComputeShader> shader;
  hr(device->CreateComputeShader(code->data(), code->size(), nullptr, &shader));

  using Roles = std::array<float, 4>; // background, fill, outline, shadow
  constexpr UINT count = 512;
  const std::vector<Roles> bins(2 * 4913);
  const auto histogram = structured(static_cast<UINT>(bins.size()), sizeof(Roles), bins.data());
  const auto classify = [&](bool weak, float last_outline) {
    std::array<UINT, 16> line {};
    line[15] = weak;
    const auto plan = structured(1, sizeof(line), line.data());
    std::vector<Roles> predictions(count + 1, {0.05f, 0.10f, 0.10f, 0.75f});
    predictions[count - 1] = {0.5f - last_outline, 0.2f, last_outline, 0.3f};
    predictions[count] = {0, 1, 0, 0}; // Stale capacity past the end of this line.
    const auto roles = structured(count + 1, sizeof(Roles), predictions.data());
    const auto winners = buffer(2, false, false, true);
    const auto setup = constants(std::array<UINT, 8> {0, count / 2, 0, 0, 1, 1, 1, 2});
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetConstantBuffers(0, 1, setup.GetAddressOf());
    context->CSSetShaderResources(1, 1, roles.srv.GetAddressOf());
    context->CSSetShaderResources(4, 1, histogram.srv.GetAddressOf());
    context->CSSetShaderResources(10, 1, histogram.srv.GetAddressOf());
    context->CSSetShaderResources(11, 1, plan.srv.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 1, winners.uav.GetAddressOf(), nullptr);
    context->Dispatch(1, 1, 1);
    context->ClearState();
    return words(read(winners.buffer.Get()))[0];
  };
  EXPECT_EQ(classify(true, 0.19f), 0xffffffffu);
  EXPECT_EQ(classify(true, 0.20f), 0u);
  EXPECT_EQ(classify(false, 0.19f), 0u);
}

TEST_F(HostSbsDirectGlyphPublishGpuTest, NativeHistoryRequiresOneMatchingCueInsideTheCurrentDetectorCap) {
  constexpr UINT width = 96, height = 48;
  const auto &specs = cache::direct_glyph_palette_specs;
  const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, specs);
  ASSERT_TRUE(sources);
  ASSERT_EQ(cache::source_closure_sha256(sources), cache::direct_glyph_palette_source_closure_sha256);
  const auto load = [&](const cache::shader_spec &spec) {
    const auto code = cache::get(sources, spec);
    need(bool(code), "Missing glyph history shader");
    ComPtr<ID3D11ComputeShader> shader;
    hr(device->CreateComputeShader(code->data(), code->size(), nullptr, &shader));
    return shader;
  };
  const auto begin = load(cache::host_sbs_direct_glyph_begin_history);
  const auto confirm = load(cache::host_sbs_direct_glyph_confirm_history);
  const auto finish = load(cache::host_sbs_direct_glyph_finish_windows);
  const auto confirm_mask = load(cache::host_sbs_direct_glyph_confirm_mask_history);
  const auto scatter = load(cache::host_sbs_direct_glyph_publish_line);
  const std::array<UINT, 4> old_box {10, 8, 82, 40}, current_box {16, 10, 80, 38}, cap_box {12, 6, 84, 42};
  std::array<UINT, 8 * 16> old {};
  const std::array<UINT, 2> ink_bins {0u, 4912u}; // Black fill and white outline.
  old[15] = ink_bins[1] << 13;
  const auto palette = structured(2, sizeof(UINT), ink_bins.data());
  for (UINT at : {0u, 4u, 8u}) {
    std::copy(old_box.begin(), old_box.end(), old.begin() + at);
  }
  const auto prior_lines = structured(8, 64, old.data());
  const auto current = structured(8, 64, nullptr);
  const auto sizes = structured(17, 2 * sizeof(UINT), nullptr);
  using opacity_t = std::array<float, 2>; // Raw model alpha, then published alpha.
  const std::vector<opacity_t> past(width * height, {1.0f, 1.0f});
  const auto prior_alpha = structured(width * height, sizeof(opacity_t), past.data());
  auto left_ink = past;
  const UINT old_width = old_box[2] - old_box[0];
  for (UINT i = 0; i < left_ink.size(); ++i) {
    if (old_box[0] + i % old_width >= width / 2) left_ink[i] = {0.0f, 0.0f};
  }
  const auto prior_left = structured(width * height, sizeof(opacity_t), left_ink.data());
  const std::vector<float> clear(width * height, 0.0f), solid(width * height, 1.0f);
  const auto new_alpha = structured(width * height, sizeof(float), clear.data());
  const auto solid_alpha = structured(width * height, sizeof(float), solid.data());
  const auto remembered = structured(width * height, sizeof(opacity_t), past.data());
  const auto output = texture(width, height, DXGI_FORMAT_R32_UINT, true);
  std::vector<std::uint16_t> a(width * height * 4u), b(a.size());
  for (UINT i = 0; i < width * height; ++i) {
    const bool white = ((i % width) / 4u) % 2u == 0u;
    for (UINT c = 0; c < 3; ++c) {
      a[4 * i + c] = white ? 0x3c00u : 0u;
      b[4 * i + c] = white ? 0u : 0x3c00u;
    }
  }
  const auto previous_rgb = texture(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, false, a.data(), width * 8);
  const auto swapped_rgb = texture(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, false, b.data(), width * 8);
  for (UINT y = 0; y < height; ++y) {
    std::copy_n(a.begin() + 4u * y * width, 2u * width, b.begin() + 4u * y * width);
  }
  const auto appended_rgb = texture(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, false, b.data(), width * 8);
  const auto exercise = [&](UINT count, UINT cap_token, bool swap, UINT center_twice = 0, bool append = false, UINT has_previous = 1, bool held = false) {
    const auto cb = constants(std::array<UINT, 8> {width, height, 17, 0, 1, has_previous, 0, center_twice});
    std::array<UINT, 36> work {count ? 2u : 1u, count}, caps {1u, count, cap_token, 0u};
    if (held) work[0] = 3u;
    for (UINT slot = 0; slot < count; ++slot) {
      std::copy(current_box.begin(), current_box.end(), work.begin() + 4u + 4u * slot);
      std::copy(cap_box.begin(), cap_box.end(), caps.begin() + 4u + 4u * slot);
    }
    const auto current_work = buffer(work.size(), true, false, true, work.data());
    const auto detector = buffer(caps.size(), true, false, false, caps.data());
    auto *rgb = append ? appended_rgb.srv.Get() : (swap ? swapped_rgb.srv.Get() : previous_rgb.srv.Get());
    auto *old_mask = append ? prior_left.srv.Get() : prior_alpha.srv.Get();
    auto *current_mask = append ? solid_alpha.srv.Get() : new_alpha.srv.Get();
    auto pass = [&](ID3D11ComputeShader *shader, UINT gx, UINT gy, std::array<ID3D11ShaderResourceView *, 8> in, std::array<ID3D11UnorderedAccessView *, 5> out) {
      context->CSSetConstantBuffers(0, 1, cb.GetAddressOf());
      context->CSSetShader(shader, nullptr, 0);
      context->CSSetShaderResources(0, in.size(), in.data());
      context->CSSetUnorderedAccessViews(0, out.size(), out.data(), nullptr);
      context->Dispatch(gx, gy, 1);
      unbind(context.Get());
    };
    const std::array<UINT, 4> zero {};
    context->ClearUnorderedAccessViewUint(output.uav.Get(), zero.data());
    pass(begin.Get(), 1, 1, {detector.srv.Get(), prior_lines.srv.Get()}, {current_work.uav.Get(), current.uav.Get(), sizes.uav.Get()});
    pass(confirm.Get(), 8, 1, {nullptr, prior_lines.srv.Get(), previous_rgb.srv.Get(), rgb, old_mask}, {nullptr, current.uav.Get()});
    pass(finish.Get(), 1, 1, {}, {current_work.uav.Get(), current.uav.Get(), sizes.uav.Get()});
    pass(confirm_mask.Get(), 1, 1, {nullptr, prior_lines.srv.Get(), previous_rgb.srv.Get(), rgb, old_mask, current_mask, nullptr, palette.srv.Get()}, {nullptr, current.uav.Get()});
    pass(scatter.Get(), 6, 6, {nullptr, prior_lines.srv.Get(), previous_rgb.srv.Get(), rgb, old_mask, current_mask, current.srv.Get()}, {current_work.uav.Get(), nullptr, nullptr, remembered.uav.Get(), output.uav.Get()});
    return std::array {words(read(current_work.buffer.Get())), words(read(current.buffer.Get())), words(read(output.texture.Get()))};
  };
  const auto same = exercise(1, 17, false);
  EXPECT_EQ((std::vector<UINT>(same[0].begin() + 4, same[0].begin() + 8)), (std::vector<UINT> {12, 6, 82, 42}));
  EXPECT_EQ(same[1][14], 1u);
  EXPECT_EQ(same[2][24u * width + 35u], 242u);
  EXPECT_EQ(same[2][24u * width + 11u], 0u);
  const auto stored = words(read(remembered.buffer.Get()));
  const UINT pixel = (24u - cap_box[1]) * 70u + (35u - 12u);
  EXPECT_FLOAT_EQ(std::bit_cast<float>(stored[2u * pixel]), 0.0f);
  EXPECT_FLOAT_EQ(std::bit_cast<float>(stored[2u * pixel + 1u]), .95f);
  const auto onset = exercise(1, 17, false, 0, false, 0);
  EXPECT_EQ(onset[0][5], cap_box[1]);
  EXPECT_EQ(onset[0][7], cap_box[3]);
  const auto schedule = words(read(sizes.buffer.Get()));
  EXPECT_EQ(schedule[1], cap_box[3] - cap_box[1]);
  EXPECT_EQ(schedule[18], 32u); // The expanded OCR work height still sets the sampling scale.
  EXPECT_EQ(onset[1][14], 0u);
  EXPECT_EQ(onset[1][15], ink_bins[1] << 13);
  const auto swap = exercise(1, 17, true);
  EXPECT_EQ((std::vector<UINT>(swap[0].begin() + 4, swap[0].begin() + 8)), (std::vector<UINT> {14, 6, 82, 42}));
  EXPECT_EQ(swap[1][14], 0u);
  EXPECT_EQ(swap[2][24u * width + 35u], 0u);
  // The previous strokes and RGB agree on the left. New strokes on the right must veto the blend.
  const auto append = exercise(1, 17, false, 0, true);
  EXPECT_EQ(append[0], same[0]);
  EXPECT_EQ(append[1][14], 0u);
  for (UINT y : {cap_box[1], 24u, cap_box[3] - 1u}) {
    EXPECT_EQ(append[2][y * width + 65u], 255u);
  }
  // Swapped RGB prevents history from extending the current box.
  const auto left = exercise(1, 17, true, 90);
  EXPECT_EQ((std::vector<UINT>(left[0].begin() + 4, left[0].begin() + 8)), (std::vector<UINT> {12, 6, 82, 42}));
  const auto right = exercise(1, 17, true, 102);
  EXPECT_EQ((std::vector<UINT>(right[0].begin() + 4, right[0].begin() + 8)), (std::vector<UINT> {14, 6, 84, 42}));
  EXPECT_EQ(exercise(1, 17, true, 20)[0], swap[0]);
  const auto ambiguous = exercise(2, 17, false);
  EXPECT_EQ(ambiguous[1][12], 0u);
  EXPECT_EQ(ambiguous[1][16 + 12], 0u);
  EXPECT_EQ(exercise(0, 17, false)[0][0], 1u);
  EXPECT_EQ(words(read(sizes.buffer.Get()))[16], 0u);
  EXPECT_EQ(exercise(0, 17, false, 0, false, 1, true)[0][0], 3u);
  EXPECT_EQ(words(read(sizes.buffer.Get()))[16], 1u);
  const auto stale = exercise(1, 16, false);
  EXPECT_EQ(stale[0][0], 0u);
  EXPECT_EQ(words(read(sizes.buffer.Get()))[16], 0u);
  EXPECT_NE(stale[0][2], 0u);
  EXPECT_EQ(stale[1][14], 0u);
}
} // namespace
