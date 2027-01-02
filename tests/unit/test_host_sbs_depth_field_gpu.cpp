/**
 * @file tests/unit/test_host_sbs_depth_field_gpu.cpp
 * @brief Runs the production passes from network depth to both eyes' fields on D3D11 WARP.
 */
#include "../tests_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/depth_field.h>
#include <src/video_depth_estimator.h>
#include <tests/fixtures/host_sbs_depth_state.h>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace field = models::host_sbs_depth_field;
  namespace v2 = models::depth_coordinate_v2;
  using values_t = std::vector<float>;

  constexpr float near_depth = 9.0f;

  struct view_t {
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> srv;
  };

  struct decision_buffer_t {
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11UnorderedAccessView> uav;
  };

  /** Everything one picture leaves behind. */
  struct result_t {
    values_t base, eyes, rows, kept;
    field::state_t state {};

    bool operator==(const result_t &other) const {
      return base == other.base && eyes == other.eyes && rows == other.rows && kept == other.kept &&
             std::memcmp(&state, &other.state, sizeof(state)) == 0;
    }
  };

  class DepthFieldGpuTest: public ::testing::Test {
  protected:
    static void SetUpTestSuite() {
      // The programs are compiled once, several at a time.
      std::array<std::future<ComPtr<ID3DBlob>>, field::program_count> jobs;
      for (std::size_t index = 0; index < jobs.size(); ++index) {
        jobs[index] = std::async(std::launch::async, [index] {
          const auto path = std::string {SUNSHINE_SHADERS_DIR} + "/" + std::string {field::programs[index].file};
          ComPtr<ID3DBlob> code, errors;
          const auto status = D3DCompileFromFile(
            std::wstring(path.begin(), path.end()).c_str(),
            nullptr,
            D3D_COMPILE_STANDARD_FILE_INCLUDE,
            std::string {field::programs[index].entry}.c_str(),
            "cs_5_0",
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3,
            0u,
            &code,
            &errors
          );
          EXPECT_TRUE(SUCCEEDED(status)) << field::programs[index].file << ' ' << field::programs[index].entry << ": "
                                         << (errors ? static_cast<const char *>(errors->GetBufferPointer()) : "");
          return code;
        });
      }
      for (auto &job : jobs) {
        code_.push_back(job.get());
      }
    }

    static void TearDownTestSuite() {
      code_.clear();
    }

    void SetUp() override {
      ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_WARP,
        nullptr,
        0u,
        nullptr,
        0u,
        D3D11_SDK_VERSION,
        &device_,
        nullptr,
        &context_
      )));
    }

    bool create(field::chain_t &chain) {
      std::size_t next = 0;
      return chain.create(device_.Get(), [&](const field::program_t &) {
        ComPtr<ID3D11ComputeShader> shader;
        const auto &code = code_[next++];
        if (code) {
          device_->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
        }
        return shader;
      });
    }

    view_t buffer(const values_t &values) {
      view_t result;
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = static_cast<UINT>(values.size() * sizeof(float));
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = sizeof(float);
      const D3D11_SUBRESOURCE_DATA data {values.data(), 0u, 0u};
      EXPECT_TRUE(SUCCEEDED(device_->CreateBuffer(&desc, &data, &result.buffer)));
      EXPECT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(result.buffer.Get(), nullptr, &result.srv)));
      return result;
    }

    /** The decision record of a picture whose fate only the GPU knows, as far as the passes read it. */
    decision_buffer_t decision(const bool run) {
      std::array<std::uint32_t, models::near_identical_gpu_decision_word_count> words {};
      words[models::near_identical_gpu_infer_one_byte_offset / sizeof(std::uint32_t)] = run ? 1u : 0u;
      decision_buffer_t result;
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = sizeof(words);
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
      const D3D11_SUBRESOURCE_DATA data {words.data(), 0u, 0u};
      EXPECT_TRUE(SUCCEEDED(device_->CreateBuffer(&desc, &data, &result.buffer)));
      D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      view.Buffer.NumElements = static_cast<UINT>(words.size());
      view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      EXPECT_TRUE(SUCCEEDED(device_->CreateUnorderedAccessView(result.buffer.Get(), &view, &result.uav)));
      return result;
    }

    values_t read(ID3D11ShaderResourceView *srv) {
      if (!srv) {
        ADD_FAILURE() << "the stage has no such picture";
        return {};
      }
      ComPtr<ID3D11Resource> resource;
      srv->GetResource(&resource);
      ComPtr<ID3D11Texture2D> texture, copy;
      EXPECT_TRUE(SUCCEEDED(resource.As(&texture)));
      D3D11_TEXTURE2D_DESC desc {};
      texture->GetDesc(&desc);
      EXPECT_EQ(desc.Format, DXGI_FORMAT_R32_FLOAT);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      EXPECT_TRUE(SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &copy)));
      context_->CopyResource(copy.Get(), texture.Get());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      EXPECT_TRUE(SUCCEEDED(context_->Map(copy.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
      values_t values(static_cast<std::size_t>(desc.Width) * desc.Height);
      for (UINT y = 0; y < desc.Height; ++y) {
        std::memcpy(
          values.data() + static_cast<std::size_t>(y) * desc.Width,
          static_cast<const std::uint8_t *>(mapped.pData) + static_cast<std::size_t>(y) * mapped.RowPitch,
          desc.Width * sizeof(float)
        );
      }
      context_->Unmap(copy.Get(), 0u);
      return values;
    }

    field::state_t state(const field::chain_t &chain) {
      D3D11_BUFFER_DESC desc {};
      chain.state_buffer()->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0u;
      desc.MiscFlags = 0u;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      ComPtr<ID3D11Buffer> copy;
      EXPECT_TRUE(SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &copy)));
      context_->CopyResource(copy.Get(), chain.state_buffer());
      D3D11_MAPPED_SUBRESOURCE mapped {};
      EXPECT_TRUE(SUCCEEDED(context_->Map(copy.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
      field::state_t result {};
      std::memcpy(&result, mapped.pData, sizeof(result));
      context_->Unmap(copy.Get(), 0u);
      return result;
    }

    result_t result(const field::chain_t &chain) {
      const auto &outputs = chain.outputs();
      return {
        .base = read(outputs.base),
        .eyes = read(outputs.eyes),
        .rows = read(outputs.rows),
        .kept = read(chain.find("kept")),
        .state = state(chain),
      };
    }

    bool record(
      field::chain_t &chain,
      const values_t &depth,
      const values_t &colours,
      const double seconds,
      const float in_front = 5.0f,
      const float behind = 2.0f,
      const field::decision_t *gpu_decision = nullptr,
      const std::array<float, 4> &inset = {}
    ) {
      const auto raw = buffer(depth), input = buffer(colours);
      return chain.record(
        context_.Get(),
        {
          .raw_depth = raw.srv.Get(),
          .model_input = input.srv.Get(),
          .timestamp_us = static_cast<std::uint64_t>(1'000'000.0 + seconds * 1'000'000.0),
          .in_front = in_front,
          .behind = behind,
          .picture_inset = inset,
        },
        gpu_decision
      );
    }

    static inline std::vector<ComPtr<ID3DBlob>> code_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
  };

  constexpr field::area_t whole(const UINT width, const UINT height) {
    return {.field_width = width, .field_height = height, .left = 0u, .top = 0u, .right = width, .bottom = height};
  }

  /** A floor that comes nearer towards the bottom, with a round thing standing on it. */
  values_t scene(const UINT width, const UINT height, const float centre = 0.5f) {
    values_t depth(static_cast<std::size_t>(width) * height);
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
        const float aspect = static_cast<float>(width) / static_cast<float>(height);
        const bool thing = std::hypot((u - centre) * aspect, v - 0.55f) < 0.25f;
        depth[static_cast<std::size_t>(y) * width + x] = 1.0f + 4.0f * v + (thing ? near_depth : 0.0f);
      }
    }
    return depth;
  }

  /** Three colour planes as the network sees them: blocks of one kind of texture per seed. */
  values_t colours(const UINT width, const UINT height, const std::uint32_t seed) {
    values_t planes(static_cast<std::size_t>(width) * height * 3u);
    for (std::uint32_t plane = 0; plane < 3u; ++plane) {
      for (UINT y = 0; y < height; ++y) {
        for (UINT x = 0; x < width; ++x) {
          std::uint32_t hash = (x / 5u) * 73'856'093u ^ (y / 5u) * 19'349'663u ^ (seed * 7u + plane) * 83'492'791u;
          hash = (hash ^ hash >> 13u) * 1'274'126'177u;
          const float level = static_cast<float>((hash >> 16u) & 0xffu) / 255.0f;
          const float mean = seed % 2u ? 0.25f : 0.7f;
          planes[(static_cast<std::size_t>(plane) * height + y) * width + x] = (mean + 0.4f * (level - 0.5f) - 0.45f) / 0.225f;
        }
      }
    }
    return planes;
  }

  /** A grey value of 0 to 255 as the network sees it in one of the three planes. */
  float seen_grey(const float grey, const std::size_t plane) {
    constexpr std::array mean {123.675f, 116.28f, 103.53f}, spread {58.395f, 57.12f, 57.375f};
    return (grey - mean[plane]) / spread[plane];
  }

  constexpr UINT card_width = 1540u, card_height = 868u;
  constexpr std::size_t card_cells = std::size_t {card_width} * card_height;
  constexpr std::size_t card_middle = std::size_t {card_height / 2u} * card_width + card_width / 2u;

  // Fix both ends of the range independently of the test surface. The nearer reference
  // occupies more than a twentieth of the picture, well to the right of the test area.
  values_t anchored_card_depth() {
    values_t depth(card_cells, 2.0f);
    for (int y = -300; y <= 300; ++y) {
      const auto row = static_cast<std::ptrdiff_t>(card_middle) + y * static_cast<std::ptrdiff_t>(card_width);
      std::fill_n(depth.begin() + row + 540, 192, 11.0f);
    }
    return depth;
  }

  /**
   * A textured card before a wall with a round spot of 40 cells raised on it, as depth and as
   * picture. A second, nearer card holds the scene's range still. `distance` is the place of the card
   * between the far and the near end of the scene, `lift` how far the spot stands out of it.
   */
  std::pair<values_t, values_t> spot_on_a_card(const int moved, const float distance, const float lift, const float contrast = 1.0f, const float slope = 0.0f) {
    const auto texture = colours(card_width, card_height, 1u);
    values_t depth(card_cells, 2.0f);
    auto picture = texture;
    for (std::size_t y = 80u; y < 790u; ++y) {
      std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(y * card_width + 1360u), 160, 11.0f);
    }
    for (int down = -242; down < 238; ++down) {
      for (int across = -176; across < 176; ++across) {
        const float x = static_cast<float>(across) / 40.0f, y = static_cast<float>(down) / 40.0f;
        const float spot = std::max(0.0f, 1.0f - x * x - y * y);
        const auto from = card_middle + down * static_cast<std::ptrdiff_t>(card_width) + across;
        const auto here = from + moved;
        depth[here] += 6.0f * (distance + lift * spot * spot);
        depth[here] += slope * across;
        for (std::size_t plane = 0; plane < 3u; ++plane) {
          constexpr float mean = (0.25f - 0.45f) / 0.225f + 0.7f;
          const float value = texture[plane * card_cells + from] + 0.7f + spot * spot;
          picture[plane * card_cells + here] = std::lerp(mean, value, contrast);
        }
      }
    }
    return {std::move(depth), std::move(picture)};
  }

  /** How far the two eyes see a cell apart, in percent of the width. */
  float apart(const values_t &eyes, const std::size_t cell) {
    return 100.0f * (eyes[cell] + eyes[eyes.size() / 2u + cell]);
  }

  /** Steps between neighbours of a row, in cells. */
  struct steps_t {
    float lowest = 0.0f, highest = 0.0f;
  };

  steps_t steps(const values_t &values, const UINT width, const UINT first_row, const UINT rows) {
    steps_t result;
    for (UINT y = first_row; y < first_row + rows; ++y) {
      for (UINT x = 1u; x < width; ++x) {
        const auto here = static_cast<std::size_t>(y) * width + x;
        const float step = (values[here] - values[here - 1u]) * static_cast<float>(width);
        result.lowest = std::min(result.lowest, step);
        result.highest = std::max(result.highest, step);
      }
    }
    return result;
  }

  bool finite(const values_t &values) {
    return !values.empty() && std::ranges::all_of(values, [](const float value) {
      return std::isfinite(value);
    });
  }

  float largest(const values_t &values) {
    return *std::ranges::max_element(values);
  }

  float smallest(const values_t &values) {
    return *std::ranges::min_element(values);
  }

  bool authorised(const field::state_t &state) {
    return state.tag == models::depth_coordinate_v2::contract_tag &&
           state.authorised == models::depth_coordinate_v2::contract_tag;
  }
}  // namespace

TEST_F(DepthFieldGpuTest, FailedProgramReloadDiscardsBorrowedViewsAndCanRetryTheSameArea) {
  field::chain_t chain;
  const auto area = whole(160u, 90u);
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), area));
  ASSERT_NE(chain.find("eyes"), nullptr);
  ASSERT_FALSE(chain.create(device_.Get(), [](const field::program_t &) {
    return ComPtr<ID3D11ComputeShader> {};
  }));
  EXPECT_FALSE(chain.configure(context_.Get(), area));
  EXPECT_EQ(chain.pass_count(), 0u);
  EXPECT_EQ(chain.state_buffer(), nullptr);
  EXPECT_EQ(chain.find("eyes"), nullptr);
  EXPECT_EQ(chain.outputs().eyes, nullptr);
  chain.reset(context_.Get());
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), area));
  EXPECT_NE(chain.outputs().eyes, nullptr);
}

TEST_F(DepthFieldGpuTest, EveryInputLeavesFiniteFieldsThatKeepTheOrder) {
  constexpr float nan = std::numeric_limits<float>::quiet_NaN();
  constexpr float infinity = std::numeric_limits<float>::infinity();
  struct shape_t {
    UINT width, height;
  };

  // The smallest legal dimension can be paired with the largest. The scene-cut
  // grid must still have at least six rows and fit the fixed GPU point buffers.
  for (const auto shape : {shape_t {160u, 90u}, shape_t {72u, 128u}, shape_t {32u, 32u},
                           shape_t {2080u, 32u}, shape_t {32u, 2080u}}) {
    field::chain_t chain;
    ASSERT_TRUE(create(chain));
    ASSERT_TRUE(chain.configure(context_.Get(), whole(shape.width, shape.height)));
    const auto picture = colours(shape.width, shape.height, 1u);
    const auto ordinary = scene(shape.width, shape.height);
    const auto with = [&](const auto &change) {
      auto depth = ordinary;
      for (std::size_t index = 0; index < depth.size(); ++index) {
        const float u = static_cast<float>(index % shape.width) / static_cast<float>(shape.width);
        const float v = static_cast<float>(index / shape.width) / static_cast<float>(shape.height);
        depth[index] = change(depth[index], u, v);
      }
      return depth;
    };
    struct case_t {
      const char *name;
      values_t depth;
      bool usable;
    };
    const std::array cases {
      case_t {"scene", ordinary, true},
      case_t {"flat page", with([](float, float, float) { return 6.0f; }), true},
      case_t {"a corner without numbers", with([&](float d, float u, float v) { return u < 0.3f && v < 0.4f ? nan : d; }), true},
      case_t {"no numbers", with([&](float, float, float) { return nan; }), false},
      case_t {"infinite on one side", with([&](float d, float u, float) { return u < 0.4f ? infinity : d; }), true},
      case_t {"huge", with([](float d, float, float) { return d * 1.0e30f; }), true},
      case_t {"negative", with([](float d, float, float) { return -d; }), true},
      case_t {"zero", with([](float, float, float) { return 0.0f; }), true},
    };
    for (const auto &item : cases) {
      SCOPED_TRACE(std::string {item.name} + " at " + std::to_string(shape.width) + "x" + std::to_string(shape.height));
      chain.reset(context_.Get());
      ASSERT_TRUE(record(chain, item.depth, picture, 0.0));
      ASSERT_TRUE(record(chain, item.depth, picture, 1.0 / 60.0));
      const auto now = result(chain);
      EXPECT_EQ(authorised(now.state), item.usable);
      EXPECT_TRUE(finite(now.base));
      EXPECT_TRUE(finite(now.rows));
      EXPECT_TRUE(finite(now.kept));
      ASSERT_TRUE(finite(now.eyes));
      // One eye looks a little past a thing on its right side, the other on its left. Nothing turns round.
      const auto left = steps(now.eyes, shape.width, 0u, shape.height);
      const auto right = steps(now.eyes, shape.width, shape.height, shape.height);
      constexpr float covered = v2::covered_slope + 0.001f, seen = v2::seen_slope + 0.001f;
      EXPECT_GE(left.lowest, -covered);
      EXPECT_LE(left.highest, seen);
      EXPECT_GE(right.lowest, -seen);
      EXPECT_LE(right.highest, covered);
    }
  }
}

TEST_F(DepthFieldGpuTest, PublishedRowsRemainOrderedWhenTwoSurfacesCloseAVerticalGap) {
  // The forward displacements of two surfaces can overlap inside an occluded
  // strip. Each published inverse must still pick an ordered, valid source row.
  constexpr UINT w = 1540u, h = 866u, stride = (w + 3u) / 4u;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(w, h)));
  const values_t picture(w * h * 3u, 0.5f);
  values_t depth(w * h);
  for (const float z : {5.0f, 15.0f}) {
    SCOPED_TRACE(z);
    for (UINT y = 0u; y < h; ++y) {
      const float dy = std::abs((y + 0.5f) / h - 0.5f);
      for (UINT x = 0u; x < w; ++x) {
        const float dx = std::abs((x + 0.5f) / w - 0.5f);
        depth[y * w + x] = dx < 0.25f && dy > 0.01f && dy < 0.4f ? z : 0.0f;
      }
    }
    chain.reset(context_.Get());
    ASSERT_TRUE(record(chain, depth, picture, 0.0, 12.0f, 0.0f));
    const auto growth = read(chain.outputs().growth);
    const auto rows = read(chain.outputs().rows);
    ASSERT_EQ(rows.size(), stride * ((h + 3u) / 4u));
    ASSERT_EQ(growth.size(), rows.size());
    ASSERT_TRUE(finite(rows));
    ASSERT_TRUE(finite(growth));
    float min_step = 4.0f, residual = 0.0f;
    for (UINT i = stride; i < rows.size(); ++i) {
      min_step = std::min(min_step, 4.0f + h * (rows[i] - rows[i - stride]));
      const float y = (i / stride) * 4.0f + 1.5f;
      const float source = y + h * rows[i];
      if (source < 1.5f || source >= h - 2.5f || y >= h - 1.0f) continue;
      const float knot = (source - 1.5f) / 4.0f;
      const auto lo = static_cast<UINT>(knot);
      const auto a = lo * stride + i % stride;
      const auto lift = std::lerp(growth[a], growth[a + stride], knot - lo);
      residual = std::max(residual, std::abs(source + lift - y));
    }
    EXPECT_GT(min_step, 0.0f);
    EXPECT_LT(residual, 0.001f);
  }
}

TEST_F(DepthFieldGpuTest, SettingPlacesTheNearestInFrontAndTheFarEndBehind) {
  constexpr UINT width = 160u, height = 90u;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  const auto depth = scene(width, height), picture = colours(width, height, 1u);
  const auto run = [&](const float in_front, const float behind) {
    chain.reset(context_.Get());
    EXPECT_TRUE(record(chain, depth, picture, 0.0, in_front, behind));
    return result(chain);
  };
  // The numbers are percent of the width between the eyes, so one eye carries half of them.
  const auto ordinary = run(5.0f, 0.0f), strong = run(8.0f, 0.0f), behind = run(5.0f, 2.0f), flat = run(0.0f, 0.0f);
  EXPECT_NEAR(largest(ordinary.base), 0.025f, 0.004f);
  EXPECT_GT(smallest(ordinary.base), -0.001f);
  EXPECT_NEAR(largest(strong.base) / largest(ordinary.base), host_sbs_test::scene_depth(8.0f) / host_sbs_test::scene_depth(5.0f), 0.05f);
  EXPECT_NEAR(smallest(behind.base), -0.010f, 0.002f);
  // The scene span is nonlinear in the sum. At the same sum, Behind
  // translates the whole scene by half its percentage in each eye.
  const auto same_span = run(7.0f, 0.0f);
  EXPECT_NEAR(largest(behind.base), largest(same_span.base) - 0.01f, 1.0e-5f);
  EXPECT_NEAR(largest(flat.base), 0.0f, 1.0e-6f);
  EXPECT_NEAR(smallest(flat.base), 0.0f, 1.0e-6f);
  EXPECT_EQ(behind.state.in_front, 5.0f);
  EXPECT_EQ(behind.state.behind, 2.0f);
  // Closing the gap around the object also moves rows. At zero depth every row shows itself.
  EXPECT_GT(largest(ordinary.rows) - smallest(ordinary.rows), 0.004f);
  EXPECT_NEAR(largest(flat.rows), 0.0f, 1.0e-6f);
  EXPECT_NEAR(smallest(flat.rows), 0.0f, 1.0e-6f);
}

TEST_F(DepthFieldGpuTest, BehindBoundsBothEyesEvenPastTheAverageFarTail) {
  constexpr UINT width = 640u, height = 360u, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  const auto picture = colours(width, height, 1u);
  values_t depth(count, 4.0f);
  for (UINT i = 0; i < count; ++i) {
    const UINT x = i % width, y = i / width;
    if (x > 400u) depth[i] = 8.0f;
    if (x >= 120u && x < 210u && y >= 150u && y < 210u) depth[i] = 2.0f;
  }
  for (const float behind : {0.0f, 1.7f, 3.0f}) {
    SCOPED_TRACE(behind);
    chain.reset(context_.Get());
    ASSERT_TRUE(record(chain, depth, picture, 0.0, 5.0f, behind));
    const auto now = result(chain);
    ASSERT_TRUE(authorised(now.state));
    // The shared displacement cancels in the signed sum of the two eye pulls.
    float furthest = 0.0f;
    for (UINT i = 0; i < count; ++i) {
      furthest = std::min(furthest, 100.0f * (now.eyes[i] + now.eyes[i + count]));
    }
    EXPECT_NEAR(furthest, -behind, 1.0e-4f);
    const float span = host_sbs_test::scene_depth(5.0f + behind);
    EXPECT_GT(largest(now.base), (span - behind) / 200.0f);
  }
}

TEST_F(DepthFieldGpuTest, RejectedDepthNeitherAdvancesTimeNorSeedsTheNextPicture) {
  constexpr UINT width = 160u, height = 90u, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  const auto picture = colours(width, height, 1u), depth = scene(width, height);
  auto recovery = depth;
  recovery[count / 2] = std::numeric_limits<float>::quiet_NaN();
  ASSERT_TRUE(record(chain, recovery, picture, 0.0));
  const auto clean = result(chain);
  ASSERT_TRUE(authorised(clean.state));
  for (const bool started : {false, true}) {
    SCOPED_TRACE(started);
    chain.reset(context_.Get());
    if (started) {
      ASSERT_TRUE(record(chain, depth, picture, 0.0));
    }
    const auto before = result(chain).state;
    values_t bad(count, std::numeric_limits<float>::quiet_NaN());
    if (started) {
      std::fill_n(bad.begin() + count / 2, count / 4, 80.0f);
    }
    ASSERT_TRUE(record(chain, bad, picture, 1.0 / 60.0));
    const auto rejected = result(chain).state;
    ASSERT_FALSE(authorised(rejected));
    EXPECT_EQ(rejected.pictures, before.pictures);
    EXPECT_EQ(rejected.cuts, before.cuts);
    EXPECT_EQ(rejected.clock_low, before.clock_low);
    EXPECT_EQ(rejected.clock_high, before.clock_high);
    EXPECT_EQ(rejected.far_end, before.far_end);
    if (started) {
      EXPECT_EQ(rejected.scale, before.scale);
    }

    ASSERT_TRUE(record(chain, recovery, picture, 2.0 / 60.0));
    const auto next = result(chain);
    ASSERT_TRUE(authorised(next.state));
    EXPECT_EQ(next.state.pictures, before.pictures + 1u);
    EXPECT_EQ(next.state.cuts, before.cuts + 1u);
    EXPECT_EQ(next.state.far_end, clean.state.far_end);
    EXPECT_EQ(next.state.scale, clean.state.scale);
    EXPECT_TRUE(next.kept == clean.kept);
    EXPECT_TRUE(next.eyes == clean.eyes);
  }
}

TEST_F(DepthFieldGpuTest, AnInterveningLayerOpensAnotherEdgesGapContinuouslyInBothEyes) {
  // Feed the actual gap pass a known projection, independently of depth estimation and widening.
  // Across each row only the second crossing changes. The first crossing owns the opening.
  constexpr UINT width = 1024u;
  constexpr std::array offsets {0.59999f, 0.60001f, 0.9f, 1.19999f, 1.20001f};
  constexpr UINT height = 2u * offsets.size();
  values_t shifts(width * height);
  for (UINT y = 0; y < height; ++y) {
    for (UINT i = 0; i < width; ++i) {
      const UINT x = y % 2 ? width - 1u - i : i;
      const float step = i < 140u ? 0.0f : i < 150u ? 20.0f : i == 150u ? 0.0f : offsets[y / 2];
      shifts[y * width + x] = (10.0f + step) / width;
    }
  }
  const auto &code = code_[field::pull_gaps];
  ASSERT_TRUE(code);
  ComPtr<ID3D11ComputeShader> shader;
  ASSERT_TRUE(SUCCEEDED(device_->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)));
  // DepthFieldPicture b0. Only dimensions, origin and strength enter gaps_main.
  struct {
    UINT cells[2], field[2], origin[2], cut[2], clock[2];
    float front, behind, inset[4];
  } picture {{width, height}, {width, height}, {}, {}, {}, 12.0f, 0.0f, {}};
  static_assert(sizeof(picture) == 64u);
  const D3D11_BUFFER_DESC desc {sizeof(picture), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER};
  const D3D11_SUBRESOURCE_DATA data {&picture};
  ComPtr<ID3D11Buffer> constants;
  ASSERT_TRUE(SUCCEEDED(device_->CreateBuffer(&desc, &data, &constants)));
  const D3D11_TEXTURE2D_DESC texture {
    width, height, 1u, 1u, DXGI_FORMAT_R32_FLOAT, {1u, 0u}, D3D11_USAGE_DEFAULT,
    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS
  };
  const D3D11_SUBRESOURCE_DATA pixels {shifts.data(), width * sizeof(float)};
  ComPtr<ID3D11Texture2D> input, output;
  ComPtr<ID3D11ShaderResourceView> base, gaps;
  ComPtr<ID3D11UnorderedAccessView> target;
  ASSERT_TRUE(SUCCEEDED(device_->CreateTexture2D(&texture, &pixels, &input)));
  ASSERT_TRUE(SUCCEEDED(device_->CreateTexture2D(&texture, nullptr, &output)));
  ASSERT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(input.Get(), nullptr, &base)));
  ASSERT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(output.Get(), nullptr, &gaps)));
  ASSERT_TRUE(SUCCEEDED(device_->CreateUnorderedAccessView(output.Get(), nullptr, &target)));
  context_->CSSetShader(shader.Get(), nullptr, 0u);
  context_->CSSetConstantBuffers(0u, 1u, constants.GetAddressOf());
  context_->CSSetShaderResources(0u, 1u, base.GetAddressOf());
  context_->CSSetUnorderedAccessViews(2u, 1u, target.GetAddressOf(), nullptr);
  context_->Dispatch(height, 1u, 1u);
  context_->ClearState();
  const auto result = read(gaps.Get());
  ASSERT_EQ(result.size(), shifts.size());
  for (const auto eye : {0u, 1u}) {
    const UINT edge = eye ? width - 2u - 139u : 139u;
    const auto gap = [&](UINT row) { return result[(2u * row + eye) * width + edge]; };
    EXPECT_GT(gap(0), 0.0f);
    EXPECT_NEAR(gap(0), gap(1), 0.001f);
    EXPECT_LT(gap(1), gap(2));
    EXPECT_LT(gap(2), gap(3));
    EXPECT_NEAR(gap(3), gap(4), 0.001f);
  }
}

TEST_F(DepthFieldGpuTest, NearThingsReachTwoCellsAllRoundAndCloseNarrowGapsBetweenRows) {
  constexpr UINT width = 320u, height = 180u;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // Two near bars with six rows between them, two more with thirty.
  auto depth = scene(width, height);
  const float closest = largest(depth);
  for (const UINT top : {20u, 40u, 100u, 144u}) {
    for (UINT y = top; y < top + 14u; ++y) {
      std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(y) * width + 20, 60, closest);
    }
  }
  ASSERT_TRUE(record(chain, depth, colours(width, height, 1u), 0.0, 8.0f, 0.0f));
  auto *const spread = chain.find("spread");
  const auto shift = read(spread ? spread : chain.find("shift")), base = read(chain.outputs().base);
  ASSERT_EQ(shift.size(), base.size());
  // The highest within two cells; up to eight rows left between two are then filled up to the lower one.
  const auto over = [&](const std::array<float, height> &line, const int y, const auto &pick) {
    float value = line[static_cast<std::size_t>(y)];
    for (int other = y - 4; other <= y + 4; ++other) {
      value = pick(value, line[static_cast<std::size_t>(std::clamp(other, 0, int(height) - 1))]);
    }
    return value;
  };
  const auto higher = [](const float a, const float b) {
    return std::max(a, b);
  };
  const auto lower = [](const float a, const float b) {
    return std::min(a, b);
  };
  std::size_t raised = 0u, closed = 0u, steps_down = 0u;
  for (UINT x = 0; x < width; ++x) {
    std::array<float, height> reach {}, dilated {};
    for (UINT y = 0; y < height; ++y) {
      float most = -1.0f;
      for (int j = -2; j <= 2; ++j) {
        for (int i = -2; i <= 2; ++i) {
          if (i * i + j * j <= 5) {
            const int from_x = std::clamp(int(x) + i, 0, int(width) - 1), from_y = std::clamp(int(y) + j, 0, int(height) - 1);
            most = std::max(most, shift[static_cast<std::size_t>(from_y) * width + from_x]);
          }
        }
      }
      reach[y] = most;
    }
    for (int y = 0; y < int(height); ++y) {
      dilated[static_cast<std::size_t>(y)] = over(reach, y, higher);
    }
    for (int y = 0; y < int(height); ++y) {
      const auto here = static_cast<std::size_t>(y) * width + x;
      ASSERT_NEAR(base[here], over(dilated, y, lower), 1.0e-6f) << x << ", " << y;
      // A thing keeps at least its own shift; nothing of it is bent towards the background.
      ASSERT_GE(base[here], shift[here]);
      raised += reach[static_cast<std::size_t>(y)] > shift[here] + 2.0f / width;
      closed += base[here] > reach[static_cast<std::size_t>(y)] + 2.0f / width;
      steps_down += y > 0 && base[here - width] > base[here] + 6.0f / width;
    }
  }
  EXPECT_GT(raised, 500u) << "The scene has no outline to test.";
  EXPECT_GT(closed, 50u) << "The narrow gap was not closed.";
  EXPECT_GT(steps_down, 100u) << "Below a thing the background has to begin at once.";
}

TEST_F(DepthFieldGpuTest, BesideSlantedNearThingsTheEyesShowNoSawtooth) {
  // As wide as the field of a 4K picture: the wider the field, the further the pull-in has to reach.
  constexpr UINT width = 1540u, height = 200u;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // A wide and a narrow near thing before a floor, at the strongest setting.
  auto depth = scene(width, height, -1.0f);
  const float closest = largest(depth) + near_depth;
  for (UINT y = 0; y < height; ++y) {
    const auto row = depth.begin() + static_cast<std::ptrdiff_t>(y) * width;
    std::fill_n(row + 420 + static_cast<int>(0.45f * static_cast<float>(y)), 180, closest);
    std::fill_n(row + 1100 - static_cast<int>(0.3f * static_cast<float>(y)), 45, closest);
  }
  const auto picture = colours(width, height, 1u);
  for (int index = 0; index < 3; ++index) {
    ASSERT_TRUE(record(chain, depth, picture, index / 60.0, 8.0f, 0.0f));
  }
  const auto eyes = read(chain.outputs().eyes);
  for (const int eye_sign : {-1, 1}) {
    // Where the eye shows a column, in cells, and whether it shows it at all.
    const auto place = [&](const UINT x, const UINT y) {
      return static_cast<float>(x) - static_cast<float>(eye_sign) * width * eyes[(eye_sign > 0 ? height + y : y) * std::size_t {width} + x];
    };
    const auto shown = [&](const UINT x, const UINT y) {
      return place(x, y) - place(x - 1u, y) > 0.25f && place(x + 1u, y) - place(x, y) > 0.25f;
    };
    std::vector<float> off;
    for (UINT y = 12u; y < height - 12u; ++y) {
      for (UINT x = 200u; x < width - 200u; ++x) {
        if (shown(x, y - 2u) && shown(x, y - 1u) && shown(x, y) && shown(x, y + 1u) && shown(x, y + 2u)) {
          const float smooth = (place(x, y - 2u) + 4.0f * place(x, y - 1u) + 6.0f * place(x, y) + 4.0f * place(x, y + 1u) + place(x, y + 2u)) / 16.0f;
          off.push_back(std::abs(place(x, y) - smooth));
        }
      }
    }
    ASSERT_GT(off.size(), 100'000u);
    const auto worst = off.begin() + static_cast<std::ptrdiff_t>(off.size() * 999 / 1000);
    std::ranges::nth_element(off, worst);
    // One cell is 2.5 pixels of a 4K picture.
    EXPECT_LT(*worst, 0.6f) << (eye_sign < 0 ? "left" : "right") << " eye";
  }
}

TEST_F(DepthFieldGpuTest, ASlopingSurfaceKeepsDisparityWithoutSharedMagnification) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  // A continuous plane spans the depth range. Neither eye uncovers a gap,
  // even at full strength, so there is no reason to move the shared image.
  values_t depth(card_cells);
  for (std::size_t i = 0; i < card_cells; ++i) {
    depth[i] = 2.0f + 9.0f * static_cast<float>(i % card_width) / (card_width - 1u);
  }
  ASSERT_TRUE(record(chain, depth, colours(card_width, card_height, 1u), 0.0, 12.0f, 0.0f));
  const auto eyes = read(chain.outputs().eyes), rows = read(chain.outputs().rows);
  ASSERT_EQ(eyes.size(), 2u * card_cells);
  ASSERT_TRUE(finite(eyes) && finite(rows));
  EXPECT_GT(apart(eyes, card_middle + card_width / 4u) - apart(eyes, card_middle - card_width / 4u),
            0.25f * host_sbs_test::scene_depth(12.0f));
  float sideways = 0.0f;
  for (std::size_t i = 0; i < card_cells; ++i) {
    sideways = std::max(sideways, std::abs(eyes[i] - eyes[i + card_cells]));
  }
  EXPECT_LT(sideways * (0.5f * card_width), 0.001f);
  EXPECT_LT(std::max(largest(rows), -smallest(rows)) * card_height, 0.001f);
}

TEST_F(DepthFieldGpuTest, ThinNearThingsLimitWidthMismatchAndBroadOnesKeepTheirDepth) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  // Before a wall, beside a nearer card that holds the scene's range.
  const auto draw = [&](const float in_front, const auto &thing) {
    values_t depth(card_cells, 2.0f);
    for (int down = -350; down < 350; ++down) {
      const auto row = card_middle + down * static_cast<std::ptrdiff_t>(card_width);
      std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(row + 580u), 160, 11.0f);
      for (int across = -200; across < 200; ++across) {
        depth[row + across] = std::max(2.0f, thing(static_cast<float>(across), static_cast<float>(down)));
      }
    }
    chain.reset(context_.Get());
    EXPECT_TRUE(record(chain, depth, picture, 0.0, in_front, 0.0f));
    return read(chain.outputs().eyes);
  };
  // By how many cells the left eye sees the piece between two cells of a row wider than the right one.
  const auto wider = [](const values_t &eyes, const int from, const int to, const int down) {
    const auto row = card_middle + down * static_cast<std::ptrdiff_t>(card_width);
    return 0.01f * static_cast<float>(card_width) * (apart(eyes, row + to) - apart(eyes, row + from));
  };
  // Nearest at its right side, and the same difference in depth however wide it is.
  const auto panel = [](const int half) {
    return [half](const float across, float) {
      const auto side = static_cast<float>(half);
      return across >= -side && across < side ? 7.0f - 0.4f * (1.0f - across / side) : 0.0f;
    };
  };
  // An arm on a body, with the same slope in both.
  const auto arm = [](const float across, const float down) {
    const float side = down < 0.0f ? 18.0f : 180.0f;
    return across >= -side && across < side ? 7.0f - 0.4f * (1.0f - std::clamp(across / 18.0f, -1.0f, 1.0f)) : 0.0f;
  };
  // Measure the cumulative width mismatch at the endpoints. A local slope
  // bound alone can leave the entire narrow panel skewed. Keep its real tilt.
  float last_gap = 0.0f;
  for (const float in_front : {1.0f, 5.0f, 12.0f}) {
    SCOPED_TRACE(in_front);
    const float gap = wider(draw(in_front, panel(18)), -18, 17, 0);
    EXPECT_GT(gap, last_gap);
    EXPECT_LT(gap, 4.0f);
    last_gap = gap;
  }
  for (const float in_front : {5.0f, 12.0f}) {
    SCOPED_TRACE(in_front);
    EXPECT_GT(wider(draw(in_front, panel(180)), -180, 179, 0), 1.2f * host_sbs_test::scene_depth(in_front));
    // The same slope spans different widths. Nothing jumps between adjacent rows.
    const auto eyes = draw(in_front, arm);
    float jump = 0.0f;
    for (int down = -200; down < 40; ++down) {
      const auto at = card_middle + down * static_cast<std::ptrdiff_t>(card_width) - 15;
      jump = std::max(jump, 0.01f * static_cast<float>(card_width) * std::abs(apart(eyes, at + card_width) - apart(eyes, at)));
    }
    EXPECT_LT(jump, 0.06f * in_front);
  }
}

TEST_F(DepthFieldGpuTest, ATallSurfaceKeepsItsSizeAndAspectAsStrengthChanges) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  // A tall post on a panel, beside a nearer strip that holds the scene's range.
  // Only the sides expose gaps. The ends must still keep pace with the sides.
  values_t depth(card_cells, 2.0f);
  for (std::size_t y = 0; y < card_height; ++y) {
    const auto middle = y * card_width + card_width / 2u;
    std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(middle + 580u), 160, 11.0f);
    std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(middle - 410u), 820, 5.0f);
    for (int x = -80; x <= 80; ++x) {
      const auto u = static_cast<float>(x) / 80.0f;
      depth[middle + x] = 9.0f - u * u;
    }
  }
  float last_width = 0.0f, last_height = 0.0f;
  for (int strength = 0; strength <= 12; ++strength) {
    const auto setting = static_cast<float>(strength);
    SCOPED_TRACE(setting);
    chain.reset(context_.Get());
    ASSERT_TRUE(record(chain, depth, picture, 0.0, setting, 0.0f));
    const auto eyes = read(chain.outputs().eyes), rows = read(chain.outputs().rows);
    constexpr auto stride = (card_width + 3u) / 4u;
    constexpr auto centre = (card_height / 8u) * stride + card_width / 8u;
    ASSERT_EQ(eyes.size(), 2u * card_cells);
    ASSERT_EQ(rows.size(), stride * ((card_height + 3u) / 4u));
    // The mean of the forward eye positions cancels disparity. Rows is the inverse
    // map on every fourth cell, so use the reciprocal for vertical scale.
    const auto mean_shift = [&](const std::size_t at) {
      return 0.5f * static_cast<float>(card_width) * (eyes[at] - eyes[at + card_cells]);
    };
    const auto width_at = [&](const std::size_t at) {
      return 1.0f + (mean_shift(at + 60u) - mean_shift(at - 60u)) / 120.0f;
    };
    const float width = width_at(card_middle);
    // A good average aspect ratio can still hide a post pinched at the waist.
    // Measure the width in output rows from near the top to near the bottom.
    float narrowest = width, widest = width;
    for (std::size_t row = 34u; row < card_height; row += 80u) {
      const float scale = width_at(row * card_width + card_width / 2u);
      narrowest = std::min(narrowest, scale);
      widest = std::max(widest, scale);
    }
    EXPECT_LT(widest - narrowest, 0.01f);
    const float shown = rows[centre + 32u * stride] - rows[centre - 32u * stride];
    const float height = 256.0f / (256.0f + static_cast<float>(card_height) * shown);
    // The gap solve may enlarge or shrink a surface slightly. Bound the
    // absolute scale as well as the ratio so a uniform zoom cannot pass.
    EXPECT_NEAR(width, 1.0f, 0.02f);
    EXPECT_NEAR(height, 1.0f, 0.02f);
    if (strength == 0) {
      EXPECT_NEAR(width, 1.0f, 1.0e-5f);
      EXPECT_NEAR(height, 1.0f, 1.0e-5f);
    } else {
      EXPECT_NEAR(width, last_width, 0.005f);
      EXPECT_NEAR(height, last_height, 0.005f);
    }
    EXPECT_NEAR(width / height, 1.0f, 0.02f);
    last_width = width;
    last_height = height;
  }
}

TEST_F(DepthFieldGpuTest, AFullHeightSurfaceExtendsFurtherThanTheAdjacentPlane) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  values_t depth(card_cells, 2.0f);
  for (std::size_t y = 0; y < card_height; ++y) {
    std::fill_n(depth.begin() + y * card_width + card_width / 2u - 180u, 360, 9.0f);
  }
  ASSERT_TRUE(record(chain, depth, picture, 0.0, 12.0f, 0.0f));
  const auto rows = read(chain.outputs().rows);
  constexpr auto stride = (card_width + 3u) / 4u;
  constexpr auto height = (card_height + 3u) / 4u;
  ASSERT_EQ(rows.size(), stride * height);
  // Inverse offsets toward the interior keep the source covering both ends. An
  // isolated post should extend more than the plane while moving each
  // boundary by less than one depth cell on this four-cell grid.
  for (const auto y : {0u, static_cast<unsigned>(height - 1u)}) {
    const auto middle = y * stride + stride / 2u;
    const float outward = (y == 0u ? 1.0f : -1.0f) * card_height;
    const float extension = outward * rows[middle];
    EXPECT_GT(extension, 0.0f);
    EXPECT_LT(extension, 1.0f);
    for (const auto x : {middle - 64u, middle + 64u}) {
      EXPECT_LT(std::abs(outward * rows[x]), extension);
    }
  }
}

TEST_F(DepthFieldGpuTest, SmallDepthChangesKeepTheProjectedSlitWidthContinuous) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const values_t picture(3u * card_cells, 0.f);
  values_t depth(card_cells, 1.5f);
  for (UINT y = 0; y < card_height; ++y) {
    const auto row = depth.begin() + y * card_width;
    std::fill_n(row, 180, 0.5f);
    std::fill_n(row + card_width - 180, 180, 2.5f);
  }
  // Locate the half-cell rounding boundary in the actual GPU projection.
  // The input depth at that crossing depends on the scene response.
  const auto place = [&](float z) {
    for (UINT y = 0; y < card_height; ++y) {
      std::fill_n(depth.begin() + y * card_width + card_width / 2 - 2, 5, z);
    }
    chain.reset(context_.Get());
    return record(chain, depth, picture, 0.0, 5.f, 0.f);
  };
  float low = 1.0f, high = 1.5f;
  for (int iteration = 0; iteration < 14; ++iteration) {
    const float middle = 0.5f * (low + high);
    ASSERT_TRUE(place(middle));
    const auto base = read(chain.outputs().base);
    ASSERT_EQ(base.size(), card_cells);
    const float step = card_width * (base[card_middle - 1u] - base[card_middle]);
    if (step > 1.5f) low = middle;
    else high = middle;
  }
  const float crossing = 0.5f * (low + high);
  const std::array slit {crossing - 0.00015f, crossing, crossing + 0.00015f};
  std::array<float, 2> previous {};
  for (std::size_t i = 0; i < slit.size(); ++i) {
    SCOPED_TRACE(slit[i]);
    ASSERT_TRUE(place(slit[i]));
    const auto camera = state(chain);
    ASSERT_TRUE(authorised(camera));
    ASSERT_NE(camera.fresh, 0u);
    const auto base = read(chain.outputs().base), eyes = read(chain.outputs().eyes);
    ASSERT_EQ(base.size(), card_cells);
    ASSERT_EQ(eyes.size(), 2u * card_cells);
    for (const auto edge : {card_middle - 1u, card_middle + 1u}) {
      const float step = card_width * (base[edge] - base[card_middle]);
      EXPECT_NEAR(step, 1.5f, 0.01f);
      if (i == 0) {
        EXPECT_GT(step, 1.5f);
      }
      if (i + 1 == slit.size()) {
        EXPECT_LT(step, 1.5f);
      }
    }
    // Compare the two projected endpoints in each eye, including shared
    // placement. Disparity alone cancels the jump in their separation.
    std::array<float, 2> width {};
    for (UINT eye = 0; eye < 2; ++eye) {
      const auto mid = card_middle + eye * card_cells;
      width[eye] = 2.f + (eye ? -1.f : 1.f) * card_width * (eyes[mid + 1] - eyes[mid - 1]);
      ASSERT_TRUE(std::isfinite(width[eye]));
      EXPECT_GE(width[eye], 0.f);
      if (i) {
        EXPECT_NEAR(width[eye], previous[eye], 0.1f) << "eye " << eye;
      }
    }
    EXPECT_NEAR(width[0], width[1], 0.001f);
    previous = width;
  }
}

TEST_F(DepthFieldGpuTest, SubpixelTranslationDoesNotMakeTheSilhouettePulse) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  values_t depth(card_cells), picture(3u * card_cells);
  constexpr float radius = 278.0f;
  float previous = 0.0f;
  // Sweep a full quarter-grid cell in half-cell increments. Reset each time so
  // that a change in width can only come from spatial sampling or the solve.
  for (int phase = 0; phase <= 8; ++phase) {
    SCOPED_TRACE(phase);
    const float center = 0.5f * (card_width + phase);
    for (UINT y = 0; y < card_height; ++y) {
      const float dy = y + 0.5f - 0.5f * card_height;
      for (UINT x = 0; x < card_width; ++x) {
        const float dx = x + 0.5f - center;
        const float cover = std::clamp(0.5f + (radius - std::sqrt(dx * dx + dy * dy)) / 2.0f, 0.0f, 1.0f);
        const auto at = static_cast<std::size_t>(y) * card_width + x;
        depth[at] = 1.0f + 6.0f * cover;
        picture[at] = seen_grey(89.0f + 132.0f * cover, 0);
        picture[at + card_cells] = seen_grey(89.0f - 29.0f * cover, 1);
        picture[at + 2u * card_cells] = seen_grey(89.0f - 29.0f * cover, 2);
      }
    }
    chain.reset(context_.Get());
    ASSERT_TRUE(record(chain, depth, picture, 0.0, 12.0f, 0.0f));
    const auto eyes = read(chain.outputs().eyes);
    ASSERT_EQ(eyes.size(), 2u * card_cells);
    // Track the same two material points just inside the rim. Average the
    // eye positions to remove disparity and interpolate between cell centres.
    const auto offset = [&](float x) {
      const auto cell = static_cast<UINT>(x - 0.5f);
      const auto at = card_middle - card_width / 2u + cell;
      return 0.5f * card_width * std::lerp(eyes[at] - eyes[at + card_cells],
                                         eyes[at + 1] - eyes[at + 1 + card_cells], x - 0.5f - cell);
    };
    const float growth = offset(center + radius - 2.0f) - offset(center - radius + 2.0f);
    EXPECT_GT(growth, 0.0f);
    if (phase > 0) {
      EXPECT_NEAR(growth, previous, 2.0f);  // At most one field cell per side.
    }
    previous = growth;
  }
}

TEST_F(DepthFieldGpuTest, AOneSidedDepthBiasOnARoundedPostIsReducedButAPlaneKeepsItsSlant) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  // The same slope is a real perspective cue on the card and a network error
  // superimposed on the rounded post. Check both directions and the crown itself.
  constexpr int half = 47;
  for (const float direction : {-1.0f, 1.0f}) {
    for (const bool curved : {false, true}) {
      SCOPED_TRACE(testing::Message() << direction << ", curved " << curved);
      values_t depth(card_cells, 2.0f);
      for (std::size_t y = card_height / 2u - 320u; y < card_height / 2u + 320u; ++y) {
        const auto middle = y * card_width + card_width / 2u;
        std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(middle + 580u), 160, 11.0f);
        for (int x = -half; x <= half; ++x) {
          const auto u = static_cast<float>(x) / half;
          depth[middle + x] = 6.4f + direction * 0.6f * u + (curved ? 1.0f - u * u : 0.0f);
        }
      }
      chain.reset(context_.Get());
      ASSERT_TRUE(record(chain, depth, picture, 0.0, 12.0f, 0.0f));
      const auto eyes = read(chain.outputs().eyes);
      ASSERT_EQ(eyes.size(), 2u * card_cells);
      const auto disparity = [&](const int x) {
        return 0.01f * static_cast<float>(card_width) * apart(eyes, card_middle + x);
      };
      // Difference in the widths of the same segment in the two eyes, in cells.
      const float gap = direction * (disparity(half) - disparity(-half));
      // The reference strip fixes the 2..11 range, hence a depth scale
      // of sqrt(4 * 9). Compare to the scene span in cells per depth unit.
      const float unit = host_sbs_test::scene_depth(12.0f) * card_width / (100.0f * 6.0f);
      if (curved) {
        constexpr int side = 4 * half / 5;
        EXPECT_GE(gap, 0.0f);
        EXPECT_LT(gap, 0.6f * unit);
        const float radius = static_cast<float>(side) / half;
        EXPECT_GT(disparity(0) - 0.5f * (disparity(-side) + disparity(side)), 1.3f * radius * radius * unit);
      } else {
        EXPECT_NEAR(gap, 1.2f * unit, 0.1f * unit);
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, TiltFitResolvesBothColumnsOfATwoCellSurface) {
  constexpr UINT width = 2080u, height = 33u;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));

  // Equal and opposite tilts, one straddling a pair and the other inside
  // the last pair. Averaging the latter before fitting hides its tilt.
  constexpr UINT across = 1049u, inside = width - 2u;
  values_t depth(width * height, 2.0f);
  for (UINT y = 0; y < height; ++y) {
    const auto row = y * width;
    std::fill_n(depth.begin() + row, 160, 11.0f);
    depth[row + across] = depth[row + inside + 1u] = 5.0f;
    depth[row + across + 1u] = depth[row + inside] = 5.1f;
  }
  ASSERT_TRUE(record(chain, depth, colours(width, height, 1u), 0.0, 12.0f, 0.0f));
  const auto shift = read(chain.find("shift"));
  ASSERT_EQ(shift.size(), depth.size());

  // Before slope limiting, the uncorrected step exceeds one cell. The
  // short span should retain its direction but only a small part of that
  // step. Check both ends where packed columns could bleed into each other.
  for (const UINT y : {0u, height / 2u, height - 1u}) {
    SCOPED_TRACE(y);
    const auto row = y * width;
    const float rising = width * (shift[row + across + 1u] - shift[row + across]);
    const float falling = width * (shift[row + inside] - shift[row + inside + 1u]);
    EXPECT_GT(rising, 0.02f);
    EXPECT_LT(rising, 0.10f);
    EXPECT_NEAR(falling, rising, 0.01f);
  }
}

TEST_F(DepthFieldGpuTest, ReliefHasNoPreferredAxisOnSymmetricSurfaces) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  // Compare at equal source radii. In Eyes the row is already magnified, while x still
  // identifies a source column. Base is the last field with both axes in source coordinates.
  constexpr int radius = 168;
  for (const float centre : {5.5f, 8.0f}) {
    auto depth = anchored_card_depth();
    for (int y = -radius; y <= radius; ++y) {
      const auto row = card_middle + y * static_cast<std::ptrdiff_t>(card_width);
      for (int x = -radius; x <= radius; ++x) {
        const float r2 = static_cast<float>(x * x + y * y) / (radius * radius);
        if (r2 < 1.0f) {
          depth[row + x] = centre - 0.9f * r2;
        }
      }
    }
    for (const float front : {5.0f, 12.0f}) {
      SCOPED_TRACE(testing::Message() << centre << ", front " << front);
      chain.reset(context_.Get());
      ASSERT_TRUE(record(chain, depth, picture, 0.0, front, 0.0f));
      const auto base = read(chain.outputs().base);
      ASSERT_EQ(base.size(), card_cells);
      const auto rise = [&](const std::size_t stride) {
        const auto side = stride * (radius * 7 / 10);
        return 200.0f * (base[card_middle] - 0.5f * (base[card_middle - side] + base[card_middle + side]));
      };
      const float across = rise(1u), down = rise(card_width);
      EXPECT_GT(across, 0.05f * front);
      EXPECT_NEAR(across, down, 0.05f * across);
    }
  }
}

TEST_F(DepthFieldGpuTest, TiltingACurvedSurfaceDoesNotTakeAwayItsRelief) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  constexpr int half = 140;
  // Adding an affine term along the surface leaves its second derivative unchanged.
  // At y = 0 the input profile is identical for all three tilts.
  for (const float bend : {-0.8f, 0.8f}) {
    float reference = 0.0f;
    for (const float tilt : {0.0f, -1.0f, 1.0f}) {
      SCOPED_TRACE(testing::Message() << "bend " << bend << ", tilt " << tilt);
      auto depth = anchored_card_depth();
      for (int y = -half; y <= half; ++y) {
        const auto row = static_cast<std::ptrdiff_t>(card_middle) + y * static_cast<std::ptrdiff_t>(card_width);
        for (int x = -half; x <= half; ++x) {
          const float u = static_cast<float>(x) / half;
          depth[row + x] = 6.5f + bend * (1.0f - u * u) + tilt * y / half;
        }
      }
      chain.reset(context_.Get());
      ASSERT_TRUE(record(chain, depth, picture, 0.0, 12.0f, 0.0f));
      const auto base = read(chain.outputs().base);
      ASSERT_EQ(base.size(), card_cells);
      constexpr int side = 4 * half / 5;
      const float rise = 200.0f * (base[card_middle] - 0.5f * (base[card_middle - side] + base[card_middle + side]));
      if (tilt == 0.0f) {
        ASSERT_GT(rise * bend, 0.0f);
        reference = rise;
      } else {
        EXPECT_NEAR(rise, reference, 0.10f * std::abs(reference));
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, AChangeOfVisibleWidthDoesNotCreaseAContinuousSurface) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto picture = colours(card_width, card_height, 1u);
  // A part on one side ends halfway down. The middle is unchanged in every row.
  // Test both sides and different distances to the disappearing edge.
  for (const int sign : {-1, 1}) {
    for (const int span : {70, 110, 180}) {
      SCOPED_TRACE(testing::Message() << sign << ", half width " << span);
      auto depth = anchored_card_depth();
      for (int y = -300; y <= 300; ++y) {
        const auto row = card_middle + y * static_cast<std::ptrdiff_t>(card_width);
        for (int x = -span; x <= (y < 0 ? span : span / 2); ++x) {
          const auto u = static_cast<float>(x) / span;
          depth[row + sign * x] = 7.4f + 0.8f * u - u * u;
        }
      }
      chain.reset(context_.Get());
      ASSERT_TRUE(record(chain, depth, picture, 0.0, 12.0f, 0.0f));
      const auto base = read(chain.outputs().base);
      ASSERT_EQ(base.size(), card_cells);
      // Less than a cell and a quarter of disparity change over ten source cells.
      constexpr auto delta = 5u * card_width;
      const float crease = 2.0f * card_width * (base[card_middle - delta] - base[card_middle + delta]);
      EXPECT_LT(std::abs(crease), 1.25f);
    }
  }
}

TEST_F(DepthFieldGpuTest, ASharedDepthStepDoesNotBreakIntoTilesUnderUnevenLight) {
  constexpr UINT width = 384u, height = 256u, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // A broad surface shifts by one tenth of the scene scale. Texture is stable,
  // but the change in light varies smoothly across the surface.
  values_t picture(3u * count);
  for (const bool down : {false, true}) {
    for (const float delta : {-0.25f, 0.25f}) {
      SCOPED_TRACE(testing::Message() << "down=" << down << ", delta=" << delta);
      chain.reset(context_.Get());
      for (int i = 0; i <= 1; ++i) {
        for (UINT cell = 0; cell < count; ++cell) {
          const float x = static_cast<float>(cell % width);
          const float y = static_cast<float>(cell / width);
          const float grain = 15.0f * std::sin(x * 0.17f) * std::cos(y * 0.08f);
          const float grey = 100.0f + grain + i * (4.0f + 4.0f * std::sin((down ? y : x) * 0.05f));
          for (UINT plane = 0; plane < 3u; ++plane) {
            picture[plane * count + cell] = seen_grey(grey, plane);
          }
        }
        ASSERT_TRUE(record(chain, values_t(count, 2.0f + delta * i), picture, i / 30.0));
      }
      ASSERT_EQ(state(chain).fresh, 0u);
      const auto kept = read(chain.find("kept"));
      ASSERT_EQ(kept.size(), count);
      float jump = 0.0f;
      for (UINT y = 16; y < height - 16; ++y) {
        for (UINT x = 16; x < width - 16; ++x) {
          const auto here = y * width + x;
          jump = std::max({jump, std::abs(kept[here] - kept[here + 1]), std::abs(kept[here] - kept[here + width])});
        }
      }
      EXPECT_LT(jump, 0.05f * std::abs(delta));
    }
  }
}

TEST_F(DepthFieldGpuTest, SmoothMovingSurfaceCarriesItsReliefIntoTheStop) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  // A broad cap with a smooth grey ramp. Translation changes the grey level, even
  // where subtracting a local mean leaves identical gradients in both pictures.
  constexpr int radius = 140;
  constexpr float lift = 0.8f;
  float reference = 0.0f;
  for (int i = 0; i <= 9; ++i) {
    SCOPED_TRACE(i);
    const int moved = 20 * std::min(i, 6);
    auto depth = anchored_card_depth();
    values_t picture(3u * card_cells);
    for (std::size_t plane = 0u; plane < 3u; ++plane) {
      std::fill_n(picture.begin() + static_cast<std::ptrdiff_t>(plane * card_cells), card_cells, seen_grey(67.0f, plane));
    }
    for (int y = -radius; y <= radius; ++y) {
      const auto row = card_middle + y * static_cast<std::ptrdiff_t>(card_width);
      for (int x = -radius; x <= radius; ++x) {
        const float u = static_cast<float>(x) / radius;
        const float v = static_cast<float>(y) / radius;
        const float r2 = u * u + v * v;
        if (r2 < 1.0f) {
          const auto here = row + x + moved;
          depth[here] = 7.0f - lift * r2;
          for (std::size_t plane = 0u; plane < 3u; ++plane) {
            picture[plane * card_cells + here] = seen_grey(145.0f + 42.0f * u - 15.0f * v, plane);
          }
        }
      }
    }
    ASSERT_TRUE(record(chain, depth, picture, i / 30.0, 12.0f, 0.0f));
    ASSERT_EQ(state(chain).fresh != 0u, i == 0);
    const auto eyes = read(chain.outputs().eyes);
    ASSERT_EQ(eyes.size(), 2u * card_cells);
    const auto mid = card_middle + moved;
    const float left = apart(eyes, mid) - apart(eyes, mid - radius * 3 / 5);
    const float right = apart(eyes, mid) - apart(eyes, mid + radius * 3 / 5);
    if (i == 0) {
      reference = 0.5f * (left + right);
      EXPECT_GT(reference, 0.5f);
    }
    if (i >= 6) {
      EXPECT_NEAR(left, reference, 0.10f * reference);
      EXPECT_NEAR(right, reference, 0.10f * reference);
      // The first stopped observation is particularly sensitive to a trailing groove.
      // Keep the mean depth error across the inner 60% below one percent of the lift.
      const auto kept = read(chain.find("kept"));
      ASSERT_EQ(kept.size(), card_cells);
      constexpr auto reach = radius * 3 / 5;
      float sum = 0.0f;
      for (int j = -reach; j <= reach; ++j) {
        sum += std::abs(kept[mid + j] - depth[mid + j]);
      }
      EXPECT_LT(sum / (2 * reach + 1), 0.01f * lift);
    }
  }
}

TEST_F(DepthFieldGpuTest, BothEyesSettleWhenAMovingPostStops) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto texture = colours(card_width, card_height, 1u);
  constexpr int radius = 47;
  for (const int step : {-17, 17}) {
    SCOPED_TRACE(step);
    chain.reset(context_.Get());
    values_t arrived;
    for (int i = 0; i <= 7; ++i) {
      const int moved = step * std::min(i, 6);
      values_t depth(card_cells, 2.0f), picture = texture;
      for (std::size_t y = card_height / 2u - 230u; y < card_height / 2u + 230u; ++y) {
        const auto middle = y * card_width + card_width / 2u + moved;
        std::fill_n(depth.begin() + static_cast<std::ptrdiff_t>(y * card_width + 1350u), 160, 11.0f);
        for (int x = -radius; x <= radius; ++x) {
          const auto u = static_cast<float>(x) / radius;
          const auto at = middle + x;
          depth[at] = 6.4f + 0.6f * u + std::sqrt(1.0f - u * u);
          for (std::size_t plane = 0u; plane < 3u; ++plane) {
            const auto pixel = plane * card_cells + at;
            picture[pixel] = texture[pixel - moved] + 1.6f + 0.5f * u;
          }
        }
      }
      ASSERT_TRUE(record(chain, depth, picture, i / 24.0, 12.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, i == 0);
      // The last two inputs are identical. A held-back translation is invisible
      // in disparity, so compare each eye's positions on arrival and at rest.
      if (i == 6) {
        arrived = read(chain.outputs().eyes);
        ASSERT_EQ(arrived.size(), 2u * card_cells);
      } else if (i == 7) {
        const auto still = read(chain.outputs().eyes);
        ASSERT_EQ(still.size(), arrived.size());
        for (const int x : {-radius, 0, radius}) {
          for (std::size_t eye = 0u; eye < 2u; ++eye) {
            const auto at = eye * card_cells + card_middle + moved + x;
            EXPECT_LT(static_cast<float>(card_width) * std::abs(still[at] - arrived[at]), 0.2f);
          }
        }
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, MovingOutlineIsFollowedAtOnceWhereThePictureChangesToo) {
  constexpr UINT width = 320u, height = 180u;
  // A narrow near thing in front of a floor, in the picture as in its depth.
  const auto frame = [](const UINT left, const bool in_colour) {
    auto depth = scene(width, height, 2.0f);
    auto planes = colours(width, height, 1u);
    for (UINT y = 40u; y < 140u; ++y) {
      for (UINT x = left; x < left + 24u; ++x) {
        const auto index = static_cast<std::size_t>(y) * width + x;
        depth[index] = 10.0f;
        for (std::size_t plane = 0; in_colour && plane < 3u; ++plane) {
          planes[plane * width * height + index] = 1.8f;
        }
      }
    }
    return std::pair {depth, planes};
  };
  // Where the thing was and is not any more: how much of its depth is still there one picture later.
  const auto left_behind = [&](const bool in_colour) {
    field::chain_t chain;
    EXPECT_TRUE(create(chain));
    EXPECT_TRUE(chain.configure(context_.Get(), whole(width, height)));
    const auto [depth, planes] = frame(100u, in_colour);
    for (int index = 0; index < 4; ++index) {
      EXPECT_TRUE(record(chain, depth, planes, index / 60.0));
    }
    const auto [next_depth, next_planes] = frame(102u, in_colour);
    EXPECT_TRUE(record(chain, next_depth, next_planes, 4 / 60.0));
    EXPECT_EQ(state(chain).fresh, 0u);
    const auto kept = read(chain.find("kept"));
    double most = 0.0;
    for (UINT y = 60u; y < 120u; ++y) {
      const auto index = static_cast<std::size_t>(y) * width + 100u;
      most = std::max(most, double(kept[index] - next_depth[index]) / (depth[index] - next_depth[index]));
    }
    return most;
  };
  EXPECT_LT(left_behind(true), 0.02);
  EXPECT_GT(left_behind(false), 0.1) << "Without a change of the picture the depth's own change is not believed at once.";
}

TEST_F(DepthFieldGpuTest, NarrowOutlineCanMoveAndReturnWithinOneDepthTile) {
  constexpr UINT width = 320u, height = 180u, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // The two halves of the 8 x 8 tile trade places. Their signed changes sum to zero.
  // The stationary bars keep the neighbourhood stable. Only the local edge can respond, that of a
  // black line as well.
  for (UINT kind = 0u; kind < 8u; ++kind) {
    const UINT offset = kind % 4u;
    const float line = kind < 4u ? 144.0f : 0.0f;
    chain.reset(context_.Get());
    const UINT first = 96u * width + 128u + offset;
    float original = 0.0f;
    for (UINT frame = 0u; frame < 3u; ++frame) {
      SCOPED_TRACE(testing::Message() << "grey " << line << ", offset " << offset << ", frame " << frame);
      const bool moved = frame == 1u;
      values_t depth(count, 2.0f), picture(3u * count);
      for (UINT y = 0u; y < height; ++y) {
        for (UINT x = 0u; x < width; ++x) {
          const auto i = y * width + x;
          const bool tile = x >= 128u && x < 136u && y >= 64u && y < 128u;
          const bool stripe = tile && (x % 4u >= offset) && ((x < 132u) != moved);
          if (stripe || x >= 256u) {
            depth[i] = 8.0f;
          }
          const float bars = (x / 4u) % 2u ? 224.0f : 32.0f;
          const float grey = tile ? (stripe ? line : 112.0f) : bars;
          for (UINT plane = 0u; plane < 3u; ++plane) {
            picture[i + plane * count] = seen_grey(grey, plane);
          }
        }
      }
      ASSERT_TRUE(record(chain, depth, picture, frame / 60.0, 5.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, frame == 0u);
      const auto kept = read(chain.find("kept"));
      EXPECT_NEAR(kept[first], depth[first], 0.02f);
      EXPECT_NEAR(kept[first + 4u], depth[first + 4u], 0.02f);
      const float shift = apart(read(chain.outputs().eyes), first);
      if (frame == 0u) {
        original = shift;
      } else if (moved) {
        EXPECT_LT(shift, original - 0.5f);
      } else {
        EXPECT_NEAR(shift, original, 0.02f);
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, DepthsOfATileFollowByOneWeight) {
  constexpr UINT width = 320u, height = 192u, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // The light changes by little everywhere. How much the depth has changed differs from place to place,
  // but each tile of 4 x 4 cells has one depth in both pictures.
  const auto picture = [](const float grey) {
    values_t planes(3u * count);
    for (std::size_t value = 0; value < planes.size(); ++value) {
      planes[value] = seen_grey(grey, value / count);
    }
    return planes;
  };
  values_t depth(count, 2.0f);
  ASSERT_TRUE(record(chain, depth, picture(100.0f), 0.0));
  for (std::size_t cell = 0; cell < count; ++cell) {
    const auto x = cell % width;
    depth[cell] = x < 56u ? 6.0f : x < 64u ? 1.2f : 2.4f;
  }
  ASSERT_TRUE(record(chain, depth, picture(102.0f), 1 / 60.0));
  ASSERT_EQ(state(chain).fresh, 0u);
  const auto kept = read(chain.find("kept"));
  float apart_in_a_tile = 0.0f;
  for (std::size_t cell = 0; cell < count; ++cell) {
    apart_in_a_tile = std::max(apart_in_a_tile, std::abs(kept[cell] - kept[cell / width / 4u * 4u * width + cell % width / 4u * 4u]));
  }
  EXPECT_LT(apart_in_a_tile, 1.0e-5f);
  const float between = kept[96u * width + 64u];
  EXPECT_GT(between, 2.05f) << "It has not followed at all.";
  EXPECT_LT(between, 2.35f) << "It has followed at once.";
}

TEST_F(DepthFieldGpuTest, MovingSurfaceKeepsTheReliefAndTheWidthItHasStandingStill) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  // It moves by so many cells from picture to picture, and then it stops.
  for (const int speed : {2, 6, 12}) {
    chain.reset(context_.Get());
    float still_relief = 0.0f, still_width = 0.0f;
    for (int index = 0; index < 8; ++index) {
      SCOPED_TRACE(testing::Message() << speed << " cells, picture " << index);
      const int moved = speed * std::min(index, 5);
      const auto [depth, picture] = spot_on_a_card(moved, 1.0f, 0.04f);
      ASSERT_TRUE(record(chain, depth, picture, index / 90.0, 5.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, index == 0);
      const auto eyes = read(chain.outputs().eyes);
      const auto middle = card_middle + moved;
      const auto pulled = [&](const std::size_t cell) {
        return 0.5f * static_cast<float>(card_width) * (eyes[cell] - eyes[card_cells + cell]);
      };
      const float relief = apart(eyes, middle) - 0.5f * (apart(eyes, middle - 48u) + apart(eyes, middle + 48u));
      const float wider = 100.0f * (pulled(middle + 165u) - pulled(middle - 166u)) / 331.0f;
      if (index == 0) {
        still_relief = relief;
        still_width = wider;
        EXPECT_GT(relief, 0.3f);
        // Shared growth now follows the available parallax. Check it against
        // the same surface's vertical scale rather than a fixed percentage.
        const auto rows = read(chain.outputs().rows);
        constexpr auto stride = (card_width + 3u) / 4u;
        ASSERT_EQ(rows.size(), stride * ((card_height + 3u) / 4u));
        const float removed = card_height * (rows[60u * stride + card_width / 8u] - rows[156u * stride + card_width / 8u]);
        EXPECT_GT(wider, 0.0f);
        EXPECT_NEAR(wider, 100.0f * removed / (384.0f - removed), 0.35f);
      } else {
        // Its texture is as fine as grain but stronger, so it has to count.
        EXPECT_NEAR(relief, still_relief, 0.02f * still_relief);
        // Up to 0.3, one cell of 331, comes from where its edges lie on the grid of every fourth cell.
        EXPECT_NEAR(wider, still_width, 0.35f);
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, FaintTextureCarriesItsReliefThroughMotionAndTheStop) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  float reference = 0.0f;
  for (int frame = 0; frame <= 12; ++frame) {
    SCOPED_TRACE(frame);
    const int moved = 12 * std::min(frame, 10);
    const auto [depth, picture] = spot_on_a_card(moved, 1.0f, 0.04f, 0.15f);
    ASSERT_TRUE(record(chain, depth, picture, frame / 90.0, 5.0f, 0.0f));
    ASSERT_EQ(state(chain).fresh != 0u, frame == 0);
    if (frame == 0 || frame == 5 || frame >= 10) {
      const auto eyes = read(chain.outputs().eyes);
      const auto centre = card_middle + moved;
      // The spot has a radius of 40 cells. Lag lifts the flat surface behind it.
      const float lift = apart(eyes, centre) - apart(eyes, centre - 48u);
      if (frame == 0) {
        reference = lift;
        EXPECT_GT(reference, 0.4f);
      } else {
        EXPECT_NEAR(lift, reference, 0.15f * reference);
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, WhatStandsStillInThePictureDoesNotHoldBackWhatMovesBesideIt) {
  field::chain_t chain, alone;
  ASSERT_TRUE(create(chain) && create(alone));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  ASSERT_TRUE(alone.configure(context_.Get(), whole(card_width, card_height)));
  // A film's black bar that ends 19 to 22 cells above the spot, after each row of a tile of four, or
  // letters 12 cells below it (0). The surface itself has far less contrast than either of them.
  for (const UINT bar : {372u, 373u, 374u, 375u, 0u}) {
    const bool letters = bar == 0u;
    for (int index = 0; index < 7; ++index) {
      SCOPED_TRACE(testing::Message() << (letters ? "letters" : "bar of ") << bar << ", picture " << index);
      const int moved = 8 * index;
      auto [depth, picture] = spot_on_a_card(moved, 1.0f, 0.04f, letters ? 0.5f : 0.25f);
      const UINT first = letters ? 486u : 0u, end = letters ? 522u : bar;
      for (UINT y = first; y < end; ++y) {
        for (UINT x = 0u; x < card_width; ++x) {
          const auto cell = std::size_t {y} * card_width + x;
          if (!letters) {
            depth[cell] = 2.0f;
          }
          if (!letters || (x > 500u && x < 1040u && x % 24u < 8u)) {
            for (std::size_t plane = 0; plane < 3u; ++plane) {
              picture[plane * card_cells + cell] = seen_grey(letters ? 255.0f : 0.0f, plane);
            }
          }
        }
      }
      if (index == 0) {
        chain.reset(context_.Get());
      }
      ASSERT_TRUE(record(chain, depth, picture, index / 60.0, 5.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, index == 0);
      if (index < 5) {
        continue;
      }
      alone.reset(context_.Get());
      ASSERT_TRUE(record(alone, depth, picture, 0.0, 5.0f, 0.0f));
      const auto relief = [&](const field::chain_t &seen) {
        const auto eyes = read(seen.outputs().eyes);
        const auto middle = card_middle + moved;
        return apart(eyes, middle) - 0.5f * (apart(eyes, middle - 48u) + apart(eyes, middle + 48u));
      };
      const float expected = relief(alone);
      EXPECT_GT(expected, 0.3f);
      EXPECT_NEAR(relief(chain), expected, 0.2f * expected);
    }
  }
}

TEST_F(DepthFieldGpuTest, LettersThatMoveOnBlackTakeTheirDepthAlong) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  // A film's credits beside a near thing. The strokes are so thin that black lies beside every tile
  // they touch.
  constexpr float ground = 2.0f, lift = 0.5f;
  const auto texture = colours(card_width, card_height, 1u);
  for (UINT index = 0u; index < 8u; ++index) {
    SCOPED_TRACE(testing::Message() << "picture " << index);
    values_t depth(card_cells, ground), picture(3u * card_cells);
    std::vector<std::size_t> letters;
    for (UINT y = 0u; y < card_height; ++y) {
      for (UINT x = 0u; x < card_width; ++x) {
        const auto cell = std::size_t {y} * card_width + x;
        const bool thing = x >= 1360u;
        const bool letter = x >= 400u && x < 1000u && x % 18u < 6u && (y + 4u * index) % 90u < 36u;
        depth[cell] += thing ? near_depth : (letter ? lift : 0.0f);
        for (std::size_t plane = 0; plane < 3u; ++plane) {
          const auto value = plane * card_cells + cell;
          picture[value] = thing ? texture[value] : seen_grey(letter ? 235.0f : 0.0f, plane);
        }
        if (letter) {
          letters.push_back(cell);
        }
      }
    }
    ASSERT_TRUE(record(chain, depth, picture, index / 60.0));
    const auto kept = read(chain.find("kept"));
    float missing = 0.0f;
    for (const auto cell : letters) {
      missing += std::abs(kept[cell] - depth[cell]);
    }
    EXPECT_LT(missing / static_cast<float>(letters.size()), 0.1f * lift);
  }
}

TEST_F(DepthFieldGpuTest, StrengthIncreasesDepthAndReliefWithoutZoomingTheCard) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto [depth, picture] = spot_on_a_card(0, 1.0f, 0.04f);
  struct measure_t {
    float depth, wider, taller, relief, pulled_in;
  };
  const auto at = [&](const float in_front) {
    chain.reset(context_.Get());
    EXPECT_TRUE(record(chain, depth, picture, 0.0, in_front, 0.0f));
    const auto eyes = read(chain.outputs().eyes), rows = read(chain.outputs().rows);
    const auto pulled = [&](const std::size_t cell) {
      return 0.5f * static_cast<float>(card_width) * (eyes[cell] - eyes[card_cells + cell]);
    };
    // Every fourth row. The published map runs from output back to source,
    // so invert the scale to compare the same quantity on both axes.
    const auto shown = [&](const std::size_t row) {
      return static_cast<float>(card_height) * rows[row * ((card_width + 3u) / 4u) + card_width / 8u];
    };
    const float around = 0.5f * (apart(eyes, card_middle - 48u) + apart(eyes, card_middle + 48u));
    const float removed = shown(60u) - shown(156u);
    return measure_t {
      .depth = around,
      .wider = 100.0f * (pulled(card_middle + 165u) - pulled(card_middle - 166u)) / 331.0f,
      .taller = 100.0f * removed / (384.0f - removed),
      .relief = apart(eyes, card_middle) - around,
      // Against the card's own outlines, which move outwards.
      .pulled_in = pulled(card_middle - 300u) - pulled(card_middle - 166u) + pulled(card_middle + 165u) - pulled(card_middle + 300u),
    };
  };
  const auto usual = at(5.0f);
  measure_t last {};
  for (const float in_front : {0.5f, 1.0f, 2.0f, 3.5f, 5.0f, 6.5f, 8.0f, 10.0f, 12.0f}) {
    SCOPED_TRACE(in_front);
    const auto now = at(in_front);
    const float share = in_front / 5.0f, deeper = host_sbs_test::scene_depth(in_front) / host_sbs_test::scene_depth(5.0f);
    // The flat part of the card sees a fixed wall. Its disparity follows
    // the camera calibration. The shared displacement only compensates gaps.
    EXPECT_NEAR(now.depth, deeper * usual.depth, 0.03f * deeper * usual.depth);
    EXPECT_GT(now.depth, last.depth);
    EXPECT_NEAR(now.wider, 0.0f, 1.0f);
    EXPECT_NEAR(now.taller, 0.0f, 1.0f);
    EXPECT_NEAR(now.wider, now.taller, 0.5f);
    // The shallower the picture, the more of its shape is kept.
    EXPECT_GT(now.relief, last.relief + 0.02f);
    if (share < 1.0f) {
      EXPECT_GT(now.relief, 1.1f * share * usual.relief);
    }
    // Both sides share the work of closing the opening. Pull-in should
    // increase with disparity but only take a fraction of the full gap.
    const float disparity_cells = 0.01f * card_width * now.depth;
    EXPECT_GT(now.pulled_in, last.pulled_in);
    EXPECT_GT(now.pulled_in, 0.1f * disparity_cells);
    EXPECT_LT(now.pulled_in, 0.25f * disparity_cells);
    last = now;
  }
}

TEST_F(DepthFieldGpuTest, RoundSpotStaysRoundFromTheMiddleOfASceneToBeyondItsNearEnd) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  const auto draw = [&](const float distance, const float lift) {
    const auto [depth, picture] = spot_on_a_card(0, distance, lift);
    chain.reset(context_.Get());
    EXPECT_TRUE(record(chain, depth, picture, 0.0, 5.0f, 0.0f));
    return read(chain.outputs().eyes);
  };
  float last = 0.0f;
  for (const float distance : {0.5f, 1.0f, 1.4f, 3.0f}) {
    SCOPED_TRACE(distance);
    const float card = apart(draw(distance, 0.0f), card_middle);
    // Beyond the near end a surface comes closer more slowly, but it never stops.
    EXPECT_GT(card, last + 0.6f);
    last = card;
    // Once the card overtakes the reference strip, it sets the camera range.
    // Hold the spot's input height at 0.04 in camera coordinates throughout.
    const float camera_lift = 0.04f * state(chain).scale / 6.0f;
    // Also keep the original, fixed model-space bump. If the camera range
    // grows, its relative input height shrinks. Check both shapes in full.
    for (const float lift : {camera_lift, 0.04f}) {
      SCOPED_TRACE(lift);
      const auto eyes = draw(distance, lift);
      const float fraction = lift / camera_lift;
      EXPECT_NEAR(6.0f * lift / state(chain).scale, 0.04f * fraction, 0.001f);
      const float peak = apart(eyes, card_middle) - card;
      EXPECT_GT(peak, (distance < 1.0f ? 0.6f : 0.4f) * std::min(1.0f, fraction));
      // Half the height is reached at the same distance both ways, without a trench around the spot.
      std::array<int, 2> half {};
      for (std::size_t way = 0; way < 2u; ++way) {
        for (int cell = 1; cell <= 100; ++cell) {
          const float rise = apart(eyes, card_middle + cell * (way == 0u ? 1u : std::size_t {card_width})) - card;
          half[way] = half[way] == 0 && rise < 0.5f * peak ? cell : half[way];
          EXPECT_GT(rise, -0.2f * peak) << "way " << way << ", cell " << cell;
        }
      }
      EXPECT_GT(half[0], 15);
      EXPECT_LT(half[0], 40);
      EXPECT_NEAR(half[0], half[1], 3);
    }
  }
}

TEST_F(DepthFieldGpuTest, AShallowCrownStaysInFrontOfItsSteeperSides) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  // A broad convex surface with a shallow crown. Measuring only near the rim misses a
  // hollow in the middle when the steeper sides gain more relief than the crown.
  constexpr int radius = 192;
  values_t depth(card_cells, 1.0f);
  for (int y = -radius; y <= radius; ++y) {
    for (int x = -radius; x <= radius; ++x) {
      const float r2 = static_cast<float>(x * x + y * y) / (radius * radius);
      if (r2 <= 1.0f) {
        depth[card_middle + y * static_cast<std::ptrdiff_t>(card_width) + x] = 8.0f - r2 * (0.06f + 0.6f * r2);
      }
    }
  }
  const auto picture = colours(card_width, card_height, 1u);
  for (const float in_front : {5.0f, 12.0f}) {
    SCOPED_TRACE(in_front);
    chain.reset(context_.Get());
    ASSERT_TRUE(record(chain, depth, picture, 0.0, in_front, 0.0f));
    const auto eyes = read(chain.outputs().eyes);
    ASSERT_EQ(eyes.size(), 2u * card_cells);
    for (const auto stride : {1u, card_width}) {
      SCOPED_TRACE(stride);
      const auto rise = [&](const std::size_t offset) {
        return apart(eyes, card_middle) - 0.5f * (apart(eyes, card_middle - stride * offset) + apart(eyes, card_middle + stride * offset));
      };
      EXPECT_GT(rise(radius * 7 / 16), 0.0f);
      EXPECT_GT(rise(radius * 3 / 4), 0.02f * in_front);
    }
  }
}

TEST_F(DepthFieldGpuTest, SmoothingKeepsFineRidgesInFrontOfTheGrooves) {
  constexpr int side = 512;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(side, side)));
  const auto picture = colours(side, side, 1u);
  // Five and six places on the half-resolution shape grid. Skipping taps can
  // reverse these waves even while the shape of a broad object improves.
  for (const int period : {10, 12}) {
    SCOPED_TRACE(period);
    values_t depth(side * side, 1.0f);
    for (int y = 64; y < side - 64; ++y) {
      for (int x = 64; x < side - 64; ++x) {
        depth[y * side + x] = 8.0f + 0.005f * std::cos(6.2831853f * (x - side / 2) / period);
      }
    }
    chain.reset(context_.Get());
    ASSERT_TRUE(record(chain, depth, picture, 0.0, 5.0f, 0.0f));
    const auto eyes = read(chain.outputs().eyes);
    ASSERT_EQ(eyes.size(), 2u * side * side);
    float rise = 0.0f;
    for (int x = side / 2 - 60; x < side / 2 + 60; x += period) {
      const auto ridge = side / 2 * side + x;
      rise += apart(eyes, ridge) - apart(eyes, ridge + period / 2);
    }
    EXPECT_GT(rise, 0.0f);
  }
}

TEST_F(DepthFieldGpuTest, FloorAsksForNoShapeAndLeavesWhatStandsOnItAlone) {
  constexpr UINT width = 640u, height = 360u;
  const auto strongest_shape = [&](const auto &depth_at) {
    values_t depth(static_cast<std::size_t>(width) * height);
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        depth[static_cast<std::size_t>(y) * width + x] = depth_at(static_cast<float>(x) - 320.0f, static_cast<float>(y));
      }
    }
    field::chain_t chain;
    EXPECT_TRUE(create(chain));
    EXPECT_TRUE(chain.configure(context_.Get(), whole(width, height)));
    EXPECT_TRUE(record(chain, depth, colours(width, height, 1u), 0.0));
    const auto shapes = read(chain.find("shapes"));
    return std::max(largest(shapes), -smallest(shapes));
  };
  // A wall that turns into a floor half way down, a crate and a ball lying on that floor.
  const auto floor = [](float, const float y) {
    return 2.0f + 6.0f * std::max(y - 180.0f, 0.0f) / 180.0f;
  };
  const auto crate = [&](const float x, const float y) {
    return std::abs(x) < 60.0f && y > 120.0f && y < 280.0f ? floor(x, 280.0f) : floor(x, y);
  };
  const auto ball = [&](const float x, const float y) {
    const float rest = std::max(1.0f - (x * x + (y - 270.0f) * (y - 270.0f)) / 1600.0f, 0.0f);
    return floor(x, y) + 0.25f * rest * rest;
  };
  EXPECT_LT(strongest_shape(floor), 0.001f);
  EXPECT_LT(strongest_shape(crate), 0.015f);
  EXPECT_GT(strongest_shape(ball), 0.02f);
}

TEST_F(DepthFieldGpuTest, PictureDecidedOnTheGpuEqualsAKnownOneAndAKeptOneChangesNothing) {
  constexpr UINT width = 160u, height = 90u;
  field::chain_t known, decided, direct;
  ASSERT_TRUE(create(known));
  ASSERT_TRUE(create(decided));
  ASSERT_TRUE(create(direct));
  ASSERT_TRUE(known.configure(context_.Get(), whole(width, height)));
  ASSERT_TRUE(decided.configure(context_.Get(), whole(width, height)));
  ASSERT_TRUE(direct.configure(context_.Get(), whole(width, height)));
  const auto yes = decision(true), no = decision(false);
  const auto picture = colours(width, height, 1u);
  const field::decision_t new_depth {.infer = yes.uav.Get(), .remap = no.uav.Get()};
  for (int index = 0; index < 3; ++index) {
    const auto depth = scene(width, height, 0.45f + 0.02f * static_cast<float>(index));
    ASSERT_TRUE(record(known, depth, picture, index / 60.0));
    ASSERT_TRUE(record(decided, depth, picture, index / 60.0, 5.0f, 2.0f, &new_depth));
    ASSERT_TRUE(record(direct, depth, picture, index / 60.0, 2.5f, 0.0f));
    EXPECT_TRUE(result(known) == result(decided)) << "picture " << index;
  }

  // Another picture arrives, but the GPU keeps the last depth: not one word may change.
  const auto before = result(decided);
  const auto other = scene(width, height, 0.8f);
  const field::decision_t kept {.infer = no.uav.Get(), .remap = yes.uav.Get()};
  ASSERT_TRUE(record(decided, other, picture, 3 / 60.0, 5.0f, 2.0f, &kept));
  EXPECT_TRUE(result(decided) == before);

  // The setting has changed: the kept depth is laid out again, and stays the depth of its picture.
  const field::decision_t kept_with_new_setting {.infer = no.uav.Get(), .remap = yes.uav.Get(), .new_setting = true};
  ASSERT_TRUE(record(decided, other, picture, 4 / 60.0, 2.5f, 0.0f, &kept_with_new_setting));
  const auto after = result(decided);
  EXPECT_TRUE(after.kept == before.kept);
  EXPECT_EQ(after.state.clock_low, before.state.clock_low);
  EXPECT_EQ(after.state.pictures, before.state.pictures);
  EXPECT_EQ(after.state.far_end, before.state.far_end);
  EXPECT_EQ(after.state.scale, before.state.scale);
  EXPECT_EQ(after.state.in_front, 2.5f);
  EXPECT_EQ(after.state.behind, 0.0f);
  // Changing both ends changes the scene span, relief rate and zero plane.
  // Remapping must match a stream already at this setting on every cell.
  const auto at_new_setting = result(direct);
  EXPECT_TRUE(after.base == at_new_setting.base);
  EXPECT_TRUE(after.rows == at_new_setting.rows);
  EXPECT_TRUE(after.eyes == at_new_setting.eyes);
  EXPECT_GT(smallest(after.base), -0.001f);

  // A margin change needs a new placement even when both strength values stay unchanged.
  constexpr std::array inset {0.07f, 0.05f, 0.02f, 0.08f};
  ASSERT_TRUE(record(decided, other, picture, 4.5 / 60.0, 2.5f, 0.0f, &kept_with_new_setting, inset));
  const auto moved = result(decided);
  EXPECT_EQ(moved.state.clock_low, after.state.clock_low);
  EXPECT_EQ(moved.state.pictures, after.state.pictures);
  EXPECT_TRUE(moved.kept == after.kept);
  EXPECT_TRUE(moved.base == after.base);
  EXPECT_TRUE(moved.eyes != after.eyes || moved.rows != after.rows);
  ASSERT_TRUE(record(decided, other, picture, 4.75 / 60.0, 2.5f, 0.0f, &kept_with_new_setting));
  EXPECT_TRUE(result(decided) == after);

  // The next new picture goes on as if nothing had happened in between.
  const auto next = scene(width, height, 0.51f);
  ASSERT_TRUE(record(known, next, picture, 5 / 60.0));
  ASSERT_TRUE(record(decided, next, picture, 5 / 60.0, 5.0f, 2.0f, &new_depth));
  const auto expected = result(known), actual = result(decided);
  EXPECT_TRUE(actual.kept == expected.kept);
  EXPECT_EQ(actual.state.far_end, expected.state.far_end);
  EXPECT_EQ(actual.state.scale, expected.state.scale);
  // The two histories differ only in the last placement. All coordinates must
  // agree when the depth, range and setting agree again.
  ASSERT_TRUE(actual.base == expected.base);
  EXPECT_TRUE(read(known.outputs().pull) == read(decided.outputs().pull));
  EXPECT_TRUE(read(known.outputs().growth) == read(decided.outputs().growth));
  EXPECT_TRUE(actual.rows == expected.rows);
  EXPECT_TRUE(actual.eyes == expected.eyes);
}

TEST_F(DepthFieldGpuTest, CutTakesTheNewSceneAtOnceAndEverythingElseIsFollowedCalmly) {
  constexpr UINT width = 160u, height = 90u;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  const auto first = scene(width, height, 0.4f);
  const auto first_colours = colours(width, height, 1u);
  for (int index = 0; index < 8; ++index) {
    ASSERT_TRUE(record(chain, first, first_colours, index / 30.0));
    EXPECT_EQ(state(chain).fresh != 0u, index == 0) << "picture " << index;
  }
  const auto settled = state(chain);

  // The same picture, all of it deeper: no cut, and only a part of the way within one picture.
  auto deeper = first;
  for (auto &value : deeper) {
    value += 6.0f;
  }
  ASSERT_TRUE(record(chain, deeper, first_colours, 8 / 30.0));
  const auto following = state(chain);
  EXPECT_EQ(following.fresh, 0u);
  EXPECT_GT(following.far_end, settled.far_end);
  EXPECT_LT(following.far_end - settled.far_end, 0.2f * 6.0f);

  // Another picture with another depth: taken as it is.
  const auto second = scene(width, height, 0.75f);
  ASSERT_TRUE(record(chain, second, colours(width, height, 2u), 9 / 30.0));
  const auto cut = result(chain);
  EXPECT_NE(cut.state.fresh, 0u);
  EXPECT_EQ(cut.state.cuts, settled.cuts + 1u);
  EXPECT_NEAR(cut.state.far_end, std::max(cut.state.far_tail, 0.0f), 1.0e-4f);
  for (std::size_t index = 0; index < second.size(); index += 97u) {
    EXPECT_NEAR(cut.kept[index], second[index], 1.0e-4f);
  }
}

TEST_F(DepthFieldGpuTest, CutDoesNotUseInvalidDepthOrRangeFromThePreviousScene) {
  constexpr UINT width = 160u, height = 90u;
  const auto first = scene(width, height, 0.4f);
  const auto first_colours = colours(width, height, 1u);
  for (const bool black : {false, true}) {
    SCOPED_TRACE(black);
    field::chain_t chain, alone;
    ASSERT_TRUE(create(chain) && create(alone));
    ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
    ASSERT_TRUE(alone.configure(context_.Get(), whole(width, height)));
    ASSERT_TRUE(record(chain, first, first_colours, 0.0));
    auto next = scene(width, height, 0.75f);
    auto picture = colours(width, height, 2u);
    if (black) {
      for (std::size_t i = 0; i < picture.size(); ++i) {
        picture[i] = seen_grey(0.0f, i / next.size());
      }
    }
    next[0] = std::numeric_limits<float>::quiet_NaN();
    next[width + 1u] = std::numeric_limits<float>::infinity();
    ASSERT_TRUE(record(chain, next, picture, 1 / 30.0));
    ASSERT_TRUE(record(alone, next, picture, 1 / 30.0));
    const auto cut = result(chain), independent = result(alone);
    ASSERT_NE(cut.state.fresh, 0u);
    ASSERT_TRUE(authorised(cut.state));
    EXPECT_EQ(cut.kept[0], independent.kept[0]);
    EXPECT_EQ(cut.kept[width + 1u], independent.kept[width + 1u]);
    EXPECT_EQ(cut.state.far_end, independent.state.far_end);
    EXPECT_EQ(cut.state.scale, independent.state.scale);
    EXPECT_EQ(cut.state.page, independent.state.page);
    EXPECT_TRUE(cut.base == independent.base);
    EXPECT_TRUE(cut.eyes == independent.eyes);
    EXPECT_TRUE(cut.rows == independent.rows);

    // The first observation seeds the next one. A stale signed change must
    // not turn into evidence of continuing motion one frame after the cut.
    next[0] = 1.0f;
    next[width + 1u] = 2.0f;
    for (auto &value : next) {
      value += 0.16f;
    }
    ASSERT_TRUE(record(chain, next, picture, 2 / 30.0));
    ASSERT_TRUE(record(alone, next, picture, 2 / 30.0));
    const auto following = result(chain), clean = result(alone);
    ASSERT_EQ(following.state.fresh, 0u);
    ASSERT_EQ(clean.state.fresh, 0u);
    EXPECT_TRUE(following.kept == clean.kept);
    EXPECT_TRUE(following.eyes == clean.eyes);
    EXPECT_TRUE(following.rows == clean.rows);
  }
}

TEST_F(DepthFieldGpuTest, TrembleOfTheNetworkIsCalmed) {
  constexpr UINT width = 320u, height = 180u;
  const auto steady = scene(width, height);
  const auto random = [](const std::size_t cell, const std::uint32_t index) {
    const auto noise = (static_cast<std::uint32_t>(cell) * 2'654'435'761u ^ index * 97'531u) * 1'274'126'177u;
    return static_cast<float>(noise >> 24u) / 127.5f - 1.0f;
  };
  // Which share of the network's tremble is left while nothing in the picture moves.
  const auto tremble_left = [&](const values_t &still, const float grain, const float other_light, const UINT size_of_grain = 1u) {
    field::chain_t chain;
    EXPECT_TRUE(create(chain));
    EXPECT_TRUE(chain.configure(context_.Get(), whole(width, height)));
    values_t last_input, last_kept;
    double input_change = 0.0, kept_change = 0.0;
    for (std::uint32_t index = 0; index < 12u; ++index) {
      auto depth = steady;
      auto picture = still;
      for (std::size_t cell = 0; cell < depth.size(); ++cell) {
        depth[cell] += 0.15f * random(cell, index);
      }
      for (std::size_t value = 0; value < picture.size(); ++value) {
        const auto cell = value % depth.size();
        const auto place = cell / width / size_of_grain * width + cell % width / size_of_grain;
        const float level = 0.225f * picture[value] + 0.45f + grain / 255.0f * random(place, index + 100u);
        picture[value] = (level * (index % 2u ? other_light : 1.0f) - 0.45f) / 0.225f;
      }
      EXPECT_TRUE(record(chain, depth, picture, index / 60.0));
      const auto kept = read(chain.find("kept"));
      for (std::size_t cell = 0; index > 3u && cell < depth.size(); ++cell) {
        input_change += std::abs(depth[cell] - last_input[cell]);
        kept_change += std::abs(kept[cell] - last_kept[cell]);
      }
      last_input = depth;
      last_kept = kept;
    }
    return kept_change / input_change;
  };
  const auto textured = colours(width, height, 1u);
  const values_t flat(textured.size(), 0.0f);
  EXPECT_LT(tremble_left(textured, 0.0f, 1.0f), 0.08);
  // Neither the grain of a film nor a light that flickers is a picture that moves.
  EXPECT_LT(tremble_left(textured, 10.0f, 1.0f), 0.08);
  EXPECT_LT(tremble_left(flat, 10.0f, 1.0f), 0.08);
  EXPECT_LT(tremble_left(flat, 10.0f, 1.0f, 2u), 0.12) << "Coarse grain is still there in means over 4 x 4 cells.";
  EXPECT_LT(tremble_left(textured, 0.0f, 0.5f), 0.08);
  // Nor is a weak pattern that changes from each of those means to the next.
  values_t checked(textured.size());
  for (std::size_t value = 0; value < checked.size(); ++value) {
    const auto cell = value % steady.size();
    checked[value] = seen_grey((cell / width / 4u + cell % width / 4u) % 2u ? 103.0f : 97.0f, value / steady.size());
  }
  EXPECT_LT(tremble_left(checked, 0.0f, 1.0f), 0.08);
}

TEST_F(DepthFieldGpuTest, RemotePictureMotionDoesNotChangeHowALocalSurfaceFollows) {
  // The same convex surface approaches at the right. Moving a distant
  // chequerboard changes the cut score, but must not change the local filter.
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  constexpr int frames = 6;
  std::array<values_t, frames> reference;
  std::array<float, 2> peak {};
  for (const bool moving : {false, true}) {
    chain.reset(context_.Get());
    for (int frame = 0; frame < frames; ++frame) {
      SCOPED_TRACE(frame);
      const int shift = moving ? frame : 0;
      auto depth = anchored_card_depth();
      values_t picture(3u * card_cells);
      for (int y = 0; y < static_cast<int>(card_height); ++y) {
        for (int x = 0; x < static_cast<int>(card_width); ++x) {
          const auto j = y * card_width + x;
          float grey = 67.0f;
          if (x < 620) {
            grey = 47.0f + 155.0f * (((x + 18 * shift) / 57 + (y + 8 * shift) / 49) % 2);
          }
          const float u = (x - static_cast<int>(card_width / 2) - 70) / 140.0f;
          const float v = (y - static_cast<int>(card_height / 2)) / 140.0f;
          const float r2 = u * u + v * v;
          if (r2 < 1.0f) {
            grey = 145.0f + 42.0f * u - 15.0f * v;
            depth[j] = 7.0f - 0.8f * r2 + 0.066f * frame;
          }
          for (std::size_t plane = 0; plane < 3u; ++plane) {
            picture[plane * card_cells + j] = seen_grey(grey, plane);
          }
        }
      }
      ASSERT_TRUE(record(chain, depth, picture, frame / 30.0, 12.0f, 0.0f));
      const auto camera = state(chain);
      ASSERT_EQ(camera.fresh != 0u, frame == 0);
      peak[moving] = std::max(peak[moving], camera.no_match);
      const auto kept = read(chain.find("kept"));
      ASSERT_EQ(kept.size(), card_cells);
      const auto centre = card_middle + 70;
      values_t profile(kept.begin() + centre - 80, kept.begin() + centre + 81);
      if (moving) {
        ASSERT_EQ(reference[frame].size(), profile.size());
        float error = 0.0f;
        for (std::size_t j = 0; j < profile.size(); ++j) {
          error = std::max(error, std::abs(profile[j] - reference[frame][j]));
        }
        EXPECT_LT(error, 0.0001f);
      } else {
        reference[frame] = std::move(profile);
      }
    }
  }
  EXPECT_GT(peak[1] - peak[0], 0.08f);
}

TEST_F(DepthFieldGpuTest, ATranslatingSurfaceCanApproachAndRecedeWithoutOvershoot) {
  constexpr int width = 480, height = 272, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // Both sides of the coherent-change scale. A broad first step may look
  // like model noise, but a sustained approach must catch up in either direction.
  for (const float speed : {-0.30f, -0.12f, 0.12f, 0.30f}) {
    SCOPED_TRACE(speed);
    chain.reset(context_.Get());
    values_t last;
    for (int frame = 0; frame <= 10; ++frame) {
      SCOPED_TRACE(frame);
      const int step = std::min(frame, 8);
      const int centre = 210 + 3 * step;
      const float distance = 5.4f + speed * step;
      values_t depth(count, 2.0f), picture(3 * count);
      for (int i = 0; i < count; ++i) {
        const int col = i % width;
        const int x = col - centre, y = i / width - height / 2;
        float grey = 70.0f;
        if (col > 425) {
          depth[i] = 8.0f;
        } else if (std::abs(x) < 100 && std::abs(y) < 95) {
          depth[i] = distance;
          grey = 132.0f + 12.0f * std::cos(0.115f * x) * std::sin(0.12f * y) + 0.07f * x;
        }
        for (int plane = 0; plane < 3; ++plane) {
          picture[plane * count + i] = seen_grey(grey, plane);
        }
      }
      ASSERT_TRUE(record(chain, depth, picture, frame / 30.0, 12.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, frame == 0);
      auto kept = read(chain.find("kept"));
      ASSERT_EQ(kept.size(), count);
      double error = 0.0;
      int samples = 0;
      for (int y = -60; y <= 60; y += 4) {
        for (int x = -60; x <= 60; x += 4) {
          const auto i = (height / 2 + y) * width + centre + x;
          if (frame) {
            ASSERT_GE(kept[i], std::min(last[i], distance) - 1e-5f);
            ASSERT_LE(kept[i], std::max(last[i], distance) + 1e-5f);
          }
          error += std::abs(kept[i] - distance);
          ++samples;
        }
      }
      // Once established, even the faster motion must meet the small-step bound.
      if (frame >= 3) {
        EXPECT_LT(error / samples, 0.06);
      }
      last = std::move(kept);
    }
  }
}

TEST_F(DepthFieldGpuTest, ARevealedSlopeDoesNotKeepItsOldCover) {
  constexpr int width = 448, height = 320, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  for (const int direction : {-1, 1}) {
    SCOPED_TRACE(direction);
    chain.reset(context_.Get());
    const auto column = [=](int x) { return direction > 0 ? x : width - 1 - x; };
    // A shallow edge. A whole strip changes by the same small amount, but
    // its picture changes too. It must reveal the wall in this observation.
    constexpr float lift = 0.09f;
    values_t depth(count), picture(count * 3);
    for (int frame = 0; frame < 2; ++frame) {
      for (int i = 0; i < count; ++i) {
        const int x = column(i % width), y = i / width;
        const bool covered = x < 250 - frame * 68;
        depth[i] = 2.5f + 0.001f * x + 0.0005f * y + (covered ? lift : 0.0f);
        const float grey = covered ? 130.0f + 30.0f * std::sin(0.17f * (x + 68 * frame)) : 85.0f + 8.0f * std::sin(0.13f * y);
        for (int plane = 0; plane < 3; ++plane) {
          picture[plane * count + i] = seen_grey(grey, plane);
        }
      }
      ASSERT_TRUE(record(chain, depth, picture, frame / 30.0));
      ASSERT_EQ(state(chain).fresh != 0u, frame == 0);
    }
    const auto kept = read(chain.find("kept"));
    ASSERT_EQ(kept.size(), count);
    float worst = 0.0f;
    for (int y = 12; y < height - 12; ++y) {
      for (int x = 185; x < 247; ++x) {
        const int cell = y * width + column(x);
        worst = std::max(worst, std::abs(kept[cell] - depth[cell]));
      }
    }
    EXPECT_LT(worst, 0.1f * lift);
  }
}

TEST_F(DepthFieldGpuTest, ASmallMovingObjectDoesNotCreaseTheSurroundingWall) {
  constexpr int width = 512, height = 320, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  for (const bool alternating : {false, true}) {
    SCOPED_TRACE(alternating);
    chain.reset(context_.Get());
    float worst = 0.0f;
    for (int frame = 0; frame < 9; ++frame) {
      const int left = 156 + frame * 8;
      const float drift = 0.03f * 5.0f * (alternating ? frame % 2 : frame);
      values_t depth(count), picture(3 * count);
      for (int i = 0; i < count; ++i) {
        const int x = i % width, y = i / width;
        const bool object = x >= left && x < left + 24 && y >= 147 && y < 171;
        depth[i] = object ? 6.0f : 3.0f + drift + 0.001f * x;
        // Keep each end of the range represented by at least 5% of the scene.
        if (x < 30 || x > 480) {
          depth[i] = x < 30 ? 0.65f : 6.90f;
        }
        for (int plane = 0; plane < 3; ++plane) {
          picture[plane * count + i] = seen_grey(object ? 226.0f : 79.0f, plane);
        }
      }
      ASSERT_TRUE(record(chain, depth, picture, frame / 30.0, 12.0f, 0.0f));
      const auto camera = state(chain);
      ASSERT_EQ(camera.fresh != 0u, frame == 0);
      ASSERT_GT(camera.page, 0.95f);
      ASSERT_NEAR(camera.scale, 5.0f, 0.01f);
      const auto eyes = read(chain.outputs().eyes);
      ASSERT_EQ(eyes.size(), count * 2);
      for (int y = 51; y < 267; ++y) {
        for (int x = left - 96; x < left + 120; ++x) {
          const int gap = std::max({left - x, x - left - 23, 147 - y, y - 170});
          if (gap < 32 || gap > 96) {
            continue;
          }
          const int i = y * width + x;
          for (const int step : {1, width}) {
            const float bend = apart(eyes, i - step) + apart(eyes, i + step) - 2.0f * apart(eyes, i);
            worst = std::max(worst, std::abs(bend));
          }
        }
      }
    }
    EXPECT_LT(worst, 0.05f) << "second difference of binocular disparity, in percent of one eye's width";
  }
}

TEST_F(DepthFieldGpuTest, AClosedOutlineKeepsItsSurfaceSlopeOffTheWall) {
  constexpr int width = 768, height = 432, count = width * height;
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(width, height)));
  // A shallow tilted oval, with far and near swatches fixing the scene range.
  // Only the model depth on the oval changes. Broader slope filters can carry
  // its gradient across the outline even while the wall's kept depth is exact.
  values_t picture(3 * count), depth(count), previous, velocity, acceleration;
  for (int frame = 0; frame < 12; ++frame) {
    SCOPED_TRACE(frame);
    for (int i = 0; i < count; ++i) {
      const int x = i % width, y = i / width;
      const float u = (x - 402) / 103.0f;
      const float v = (y - 210) / 136.0f;
      const float rise = 1.0f - u * u - v * v;
      float grey = 68.0f + 12.0f * std::cos(x * 0.08f) * std::sin(y * 0.15f);
      depth[i] = x < 46 ? 0.65f : x >= width - 46 ? 6.9f : 2.4f;
      if (rise > 0.0f) {
        depth[i] = 6.3f + 0.003f * (x - 402) + 0.08f * rise * rise + (frame % 2) * 0.13f;
        grey = 117.0f + 45.0f * u + 38.0f * v + 20.0f * std::sin((x - 402) * 0.11f) * std::cos((y - 210) * 0.07f);
      }
      for (std::size_t plane = 0; plane < 3u; ++plane) {
        picture[plane * count + i] = seen_grey(grey, plane);
      }
    }
    ASSERT_TRUE(record(chain, depth, picture, frame / 90.0, 12.0f, 0.0f));
    ASSERT_EQ(state(chain).fresh != 0u, frame == 0);
    const auto eyes = read(chain.outputs().eyes);
    ASSERT_EQ(eyes.size(), 2u * count);
    values_t now;
    for (int y = 130; y < 310; y += 4) {
      for (int dx = 189; dx < 277; dx += 4) {
        for (const int x : {402 - dx, 402 + dx}) {
          now.push_back(0.01f * width * apart(eyes, y * width + x));
        }
      }
    }
    if (frame == 0) {
      velocity.resize(now.size());
    } else {
      for (std::size_t i = 0; i < now.size(); ++i) {
        const float step = now[i] - previous[i];
        if (frame > 1) {
          acceleration.push_back(std::abs(step - velocity[i]));
        }
        velocity[i] = step;
      }
    }
    previous = std::move(now);
  }
  auto p95 = acceleration.begin() + static_cast<std::ptrdiff_t>(acceleration.size() * 95u / 100u);
  std::nth_element(acceleration.begin(), p95, acceleration.end());
  EXPECT_LT(*p95, 0.05f);  // One twentieth of a field cell on a stationary wall.
}

TEST_F(DepthFieldGpuTest, ASlopingCardAtFullStrengthTracksWithoutShakingTheWall) {
  field::chain_t chain, reference;
  ASSERT_TRUE(create(chain) && create(reference));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  ASSERT_TRUE(reference.configure(context_.Get(), whole(card_width, card_height)));
  // Sample the wall at least 26 cells beyond the entire sweep of the card.
  // The three components are horizontal pull, vertical growth and disparity.
  using samples_t = std::array<values_t, 3>;
  const auto wall = [&](const field::chain_t &seen) {
    const auto pull = read(seen.outputs().pull);
    const auto growth = read(seen.outputs().growth);
    const auto eyes = read(seen.outputs().eyes);
    samples_t points;
    if (pull.size() != card_cells || growth.size() != card_cells / 16u || eyes.size() != 2u * card_cells) {
      ADD_FAILURE() << "missing eye or placement field";
      return points;
    }
    for (std::size_t y = card_height / 2u - 200u; y < card_height / 2u + 200u; y += 4u) {
      for (std::size_t dx = 232u; dx < 400u; dx += 4u) {
        for (const auto x : {card_width / 2u - dx, card_width / 2u + dx}) {
          points[0].push_back(pull[y * card_width + x]);
          points[1].push_back(growth[y / 4u * (card_width / 4u) + x / 4u]);
          points[2].push_back(0.01f * card_width * apart(eyes, y * card_width + x));
        }
      }
    }
    return points;
  };

  // The old depth in a newly covered strip is background. Exercise
  // both signs of the foreground fluctuation against that positive jump.
  for (const float shifted : {0.84f, 0.76f}) {
    SCOPED_TRACE(shifted);
    chain.reset(context_.Get());
    samples_t previous, velocity, acceleration;
    values_t disparity_steps;
    std::array<double, 3> error {};
    for (int frame = 0; frame <= 10; ++frame) {
      SCOPED_TRACE(frame);
      const auto card = [&](float distance) { return spot_on_a_card(-3 * frame, distance, 0.04f, 1.0f, 0.002f); };
      const auto [depth, picture] = card(frame % 2 ? shifted : 0.8f);
      ASSERT_TRUE(record(chain, depth, picture, frame / 60.0, 12.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, frame == 0);
      auto now = wall(chain);
      reference.reset(context_.Get());
      const auto [clean_depth, clean_picture] = card(0.8f);
      ASSERT_TRUE(record(reference, clean_depth, clean_picture, 0.0, 12.0f, 0.0f));
      const auto clean = wall(reference);
      for (std::size_t k = 0; k < now.size(); ++k) {
        ASSERT_FALSE(now[k].empty());
        ASSERT_EQ(clean[k].size(), now[k].size());
        if (!frame) {
          velocity[k].resize(now[k].size());
          continue;
        }
        ASSERT_EQ(previous[k].size(), now[k].size());
        for (std::size_t j = 0; j < now[k].size(); ++j) {
          error[k] += std::abs(now[k][j] - clean[k][j]);
          const float step = now[k][j] - previous[k][j];
          if (k == 2u) {
            disparity_steps.push_back(std::abs(step));
          }
          if (frame > 1) {
            acceleration[k].push_back(std::abs(step - velocity[k][j]));
          }
          velocity[k][j] = step;
        }
      }
      previous = std::move(now);
    }
    const auto p95 = [](values_t &v) {
      auto at = v.begin() + static_cast<std::ptrdiff_t>(v.size() * 95u / 100u);
      std::nth_element(v.begin(), at, v.end());
      return *at;
    };
    // These are absolute second differences in field cells. The clean moving
    // geometry itself gives about 0.31 / 0.12 / 0.38 on this trajectory.
    constexpr std::array limits {0.60f, 0.25f, 0.80f};
    for (std::size_t k = 0; k < limits.size(); ++k) {
      SCOPED_TRACE(k);
      EXPECT_LT(p95(acceleration[k]), limits[k]);
      EXPECT_LT(error[k] / (10.0 * previous[k].size()), 0.06);
    }
    EXPECT_LT(p95(disparity_steps), 4.0f);
  }
}

TEST_F(DepthFieldGpuTest, SurroundingsDoNotSwayWithTheTrembleOfWhatStandsBeforeThem) {
  field::chain_t chain, alone;
  ASSERT_TRUE(create(chain) && create(alone));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(card_width, card_height)));
  ASSERT_TRUE(alone.configure(context_.Get(), whole(card_width, card_height)));
  // The place that both eyes share in the wall beside the card, sideways and up and down.
  // The full-strength test above also checks absolute changes and binocular disparity.
  const auto difference = [](const values_t &place, const values_t &other) {
    const std::size_t hop = place.size() == card_cells ? 1u : 4u;
    double sum = 0.0;
    int count = 0;
    for (std::size_t y = card_height / 2u - 200u; y < card_height / 2u + 200u; y += 4u) {
      for (std::size_t across = 210u; across < 400u; across += 4u) {
        for (const std::size_t x : {card_width / 2u - across, card_width / 2u + across}) {
          const auto here = y / hop * (card_width / hop) + x / hop;
          sum += std::abs(place[here] - other[here]);
          ++count;
        }
      }
    }
    return sum / count;
  };
  const auto places = [&](const field::chain_t &seen) {
    return std::array {read(seen.outputs().pull), read(seen.outputs().growth)};
  };
  const auto places_alone = [&](const std::pair<values_t, values_t> &shown, const float in_front) {
    alone.reset(context_.Get());
    EXPECT_TRUE(record(alone, shown.first, shown.second, 0.0, in_front, 0.0f));
    return places(alone);
  };

  // Even a noiseless moving card changes the wall's pull-in. Compare with
  // that exact pose rendered independently, so lag cannot pass as stability.
  // With no motion this is the absolute change of the wall as before.
  std::array<values_t, 2> last;
  for (const int step : {0, -3, 2}) {
    SCOPED_TRACE(step);
    chain.reset(context_.Get());
    std::array<values_t, 2> previous_error, previous_alone;
    std::array<double, 2> sway {}, sway_alone {}, drift {};
    for (int index = 0; index < 10; ++index) {
      const int x = step * index;
      const auto shown = spot_on_a_card(x, index % 2 ? 0.84f : 0.8f, 0.04f);
      ASSERT_TRUE(record(chain, shown.first, shown.second, index / 60.0, 5.0f, 0.0f));
      ASSERT_EQ(state(chain).fresh != 0u, index == 0);
      auto now = places(chain), now_alone = places_alone(shown, 5.0f);
      const auto clean = index % 2 ? places_alone(spot_on_a_card(x, 0.8f, 0.04f), 5.0f) : now_alone;
      if (index == 9) {
        last = now;
      }
      for (std::size_t way = 0; way < 2u; ++way) {
        SCOPED_TRACE(way);
        ASSERT_EQ(now[way].size(), way ? card_cells / 16u : card_cells);
        ASSERT_EQ(now_alone[way].size(), now[way].size());
        ASSERT_EQ(clean[way].size(), now[way].size());
        if (index) {
          drift[way] += difference(now[way], clean[way]) / 9.0;
        }
        for (std::size_t i = 0; i < now[way].size(); ++i) {
          now[way][i] -= clean[way][i];
          now_alone[way][i] -= clean[way][i];
        }
        if (index) {
          sway[way] += difference(now[way], previous_error[way]) / 9.0;
          sway_alone[way] += difference(now_alone[way], previous_alone[way]) / 9.0;
        }
      }
      previous_error = std::move(now);
      previous_alone = std::move(now_alone);
    }
    // A stable reference may itself barely move. Bound actual wall motion
    // in cells and also require attenuation relative to the noisy input.
    for (std::size_t way = 0; way < 2u; ++way) {
      SCOPED_TRACE(way);
      const double limit = std::min(0.05, 0.3 * sway_alone[way]);
      EXPECT_LE(sway[way], limit);
      EXPECT_LE(drift[way], limit);
    }
  }

  // Where much has moved the place is followed at once, and another setting is simply taken.
  const auto shown = spot_on_a_card(140, 0.8f, 0.04f);
  ASSERT_TRUE(record(chain, shown.first, shown.second, 10 / 60.0, 5.0f, 0.0f));
  ASSERT_EQ(state(chain).fresh, 0u);
  const auto moved = places_alone(shown, 5.0f), weaker = places_alone(shown, 3.0f);
  EXPECT_LT(difference(moved[0], read(chain.outputs().pull)), 0.1 * difference(moved[0], last[0]));
  ASSERT_TRUE(record(chain, shown.first, shown.second, 11 / 60.0, 3.0f, 0.0f));
  const auto taken = places(chain);
  EXPECT_LT(difference(weaker[0], taken[0]), 0.02);
  EXPECT_LT(difference(weaker[1], taken[1]), 0.02);
}

TEST_F(DepthFieldGpuTest, PictureInsideTheFieldGetsWhatAWholeOneOfItsSizeGets) {
  constexpr UINT width = 128u, height = 72u, left = 11u, top = 17u;
  constexpr field::area_t area {
    .field_width = width + 24u,
    .field_height = height + 40u,
    .left = left,
    .top = top,
    .right = left + width,
    .bottom = top + height,
  };
  const auto place = [&](const values_t &values, const UINT planes) {
    values_t padded(static_cast<std::size_t>(area.field_width) * area.field_height * planes);
    for (UINT plane = 0; plane < planes; ++plane) {
      for (UINT y = 0; y < area.field_height; ++y) {
        for (UINT x = 0; x < area.field_width; ++x) {
          const UINT from_x = std::clamp(x, left, left + width - 1u) - left;
          const UINT from_y = std::clamp(y, top, top + height - 1u) - top;
          padded[(static_cast<std::size_t>(plane) * area.field_height + y) * area.field_width + x] =
            values[(static_cast<std::size_t>(plane) * height + from_y) * width + from_x];
        }
      }
    }
    return padded;
  };
  const auto depth = scene(width, height), picture = colours(width, height, 1u);
  field::chain_t alone, inside;
  ASSERT_TRUE(create(alone));
  ASSERT_TRUE(create(inside));
  ASSERT_TRUE(alone.configure(context_.Get(), whole(width, height)));
  ASSERT_TRUE(inside.configure(context_.Get(), area));
  for (int index = 0; index < 2; ++index) {
    ASSERT_TRUE(record(alone, depth, picture, index / 60.0));
    ASSERT_TRUE(record(inside, place(depth, 1u), place(picture, 3u), index / 60.0));
  }
  const auto expected = result(alone), actual = result(inside);
  EXPECT_EQ(std::memcmp(&expected.state, &actual.state, sizeof(expected.state)), 0);
  for (UINT eye = 0; eye < 2u; ++eye) {
    for (UINT y = 0; y < height; ++y) {
      for (UINT x = 0; x < width; ++x) {
        const auto here = static_cast<std::size_t>(eye * height + y) * width + x;
        const auto there = static_cast<std::size_t>(eye * area.field_height + top + y) * area.field_width + left + x;
        ASSERT_NEAR(actual.eyes[there], expected.eyes[here], 1.0e-6f) << "eye " << eye << " at " << x << ", " << y;
      }
    }
  }
}

TEST_F(DepthFieldGpuTest, LayingOutHappensOnlyForAnotherAreaAndRefusesUnusableOnes) {
  field::chain_t chain;
  ASSERT_TRUE(create(chain));
  EXPECT_FALSE(chain.configure(context_.Get(), whole(31u, 90u)));
  EXPECT_FALSE(chain.configure(context_.Get(), whole(2'100u, 90u)));
  EXPECT_FALSE(chain.configure(
    context_.Get(),
    {.field_width = 160u, .field_height = 90u, .left = 100u, .top = 0u, .right = 170u, .bottom = 90u}
  ));
  ASSERT_TRUE(chain.configure(context_.Get(), whole(160u, 90u)));
  const auto base = chain.outputs().base;
  const auto passes = chain.pass_count();
  EXPECT_LE(passes, field::pass_limit);
  EXPECT_TRUE(chain.configure(context_.Get(), whole(160u, 90u)));
  EXPECT_EQ(chain.outputs().base, base);
  EXPECT_EQ(chain.pass_count(), passes);

  // Without its inputs a picture is refused, and the last one stays.
  ASSERT_TRUE(record(chain, scene(160u, 90u), colours(160u, 90u, 1u), 0.0));
  const auto before = result(chain);
  EXPECT_FALSE(chain.record(context_.Get(), {}));
  EXPECT_TRUE(result(chain) == before);
}
