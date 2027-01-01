/**
 * @file tests/unit/test_host_sbs_letters_gpu.cpp
 * @brief Runs the production passes for the letters on D3D11 WARP: where every text stands over
 *        time, and what the draw is given of it.
 *
 * The texts are rows of plain bars over a made-up scene, so that everything expected here is a
 * short calculation.
 */
#include <tests/tests_common.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <limits>
#include <optional>
#include <set>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include <src/depth_coordinate_v2.h>
#include <src/host_sbs/eye_field.h>
#include <src/host_sbs/shader_cache.h>
#include <src/host_sbs/subtitle_render.h>
#include <src/host_sbs/text_groups.h>
#include <src/host_sbs/v2_geometry.h>
#include <src/video_depth_estimator.h>
#include <tests/fixtures/host_sbs_depth_state.h>

namespace {
  using Microsoft::WRL::ComPtr;
  namespace cache = models::host_sbs_shader_cache;
  namespace v2 = models::depth_coordinate_v2;

  using pixel_t = std::array<float, 4>;

  /** Pixels of the analysed picture, right and bottom not included. */
  struct bar_t {
    int left, top, right, bottom;
  };

  struct text_t {
    std::vector<bar_t> bars;
    pixel_t colour {1.0f, 1.0f, 1.0f, 1.0f};
  };

  /** A row of upright bars, 4 pixels wide and 8 apart. */
  text_t line(const int left, const int top, const int letters, const int height = 24) {
    text_t text;
    for (int letter = 0; letter < letters; ++letter) {
      text.bars.push_back({left + 8 * letter, top, left + 8 * letter + 4, top + height});
    }
    return text;
  }

  text_t moved(text_t text, const int across, const int down) {
    for (auto &bar : text.bars) {
      bar = {bar.left + across, bar.top + down, bar.right + across, bar.bottom + down};
    }
    return text;
  }

  text_t joined(text_t text, const text_t &other) {
    text.bars.insert(text.bars.end(), other.bars.begin(), other.bars.end());
    return text;
  }

  /** The depth of the scene at a place of the picture, 0..1, in percent of its width between both eyes. */
  using depth_t = std::function<double(double, double)>;

  depth_t even(const double percent) {
    return [=](double, double) {
      return percent;
    };
  }

  struct scene_t {
    int width = 960, height = 540;  ///< the analysed picture
    models::depth_tensor_shape_t field {770, 434};
    models::depth_tensor_content_rect_t content {0u, 0u, 770u, 434u};
    int page_width = 0, page_height = 0, left = 0, top = 0;  ///< the page around a video, and where the video is
    std::optional<bar_t> video_picture;  ///< visible bounds within the analysed picture
    std::vector<text_t> texts;  ///< in reading order, which is also how they are numbered
    std::vector<bar_t> repainted;  ///< where the picture no longer is the one the mask was made from
    pixel_t paint {0.1f, 0.6f, 0.1f, 1.0f};  ///< and what is there instead
    std::optional<pixel_t> background;  ///< one colour everywhere instead of a pattern
    int first_row = 0, rows = 0;  ///< the rows that the mask covers; all if there are 0
    depth_t depth = even(2.0);
    double across = 0.0, down = 0.0;  ///< the scene's own move, shares of the width and of the height
    std::uint64_t clock_us = 1'000'000u;
    std::uint32_t cuts = 0u, pictures = 1u;
    stereo_depth::setting_t setting {5.0f, 0.0f};
    float page = 1.0f;  ///< how far the scene is no flat page
    bool authorised = true;
    models::input_color_space colours = models::input_color_space::srgb;
  };

  /** What the draw is given. */
  struct letters_t {
    int width = 0, height = 0;
    std::vector<std::uint32_t> map;
    std::vector<std::uint8_t> ink;
    std::vector<std::array<std::uint8_t, 4>> behind;
    std::vector<std::array<float, 4>> ways;  ///< pixels: the left eye across and down, the right eye across and down

    /** Percent of the width between both eyes. */
    [[nodiscard]] double depth(const std::size_t text = 0u) const {
      return 100.0 * (ways[text][0] - ways[text][2]) / width;
    }

    /** How far both eyes' letters have moved alike, shares of the width and of the height. */
    [[nodiscard]] std::pair<double, double> move(const std::size_t text = 0u) const {
      return {(ways[text][0] + ways[text][2]) / 2.0 / width, double(ways[text][1]) / height};
    }

    /** The numbers of the texts that some eye sees somewhere. */
    [[nodiscard]] std::set<std::uint32_t> seen() const {
      std::set<std::uint32_t> numbers;
      for (const auto texel : map) {
        if (texel != 0u) {
          numbers.insert(texel & 0xffffu);
        }
      }
      return numbers;
    }

    [[nodiscard]] bool empty() const {
      const auto nothing = [](const auto value) {
        return value == 0u;
      };
      return std::ranges::all_of(map, nothing) && std::ranges::all_of(ink, nothing) &&
             std::ranges::all_of(behind, [](const auto &pixel) {
               return pixel == std::array<std::uint8_t, 4> {};
             });
    }
  };

  class HostSbsLettersGpuTest: public ::testing::Test {
  protected:
    static void SetUpTestSuite() {
      const auto sources = cache::snapshot_sources(SUNSHINE_SHADERS_DIR, cache::text_group_planes_specs);
      ASSERT_TRUE(sources);
      // The programs are compiled once, several at a time.
      std::vector<std::future<cache::bytecode_t>> jobs;
      for (const auto &spec : cache::text_group_planes_specs) {
        jobs.push_back(std::async(std::launch::async, [&sources, &spec] {
          return cache::get(sources, spec);
        }));
      }
      for (auto &job : jobs) {
        code_.push_back(job.get());
        EXPECT_TRUE(code_.back());
      }
    }

    static void TearDownTestSuite() {
      code_.clear();
    }

    void SetUp() override {
      constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
      ASSERT_TRUE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0u, &level, 1u, D3D11_SDK_VERSION, &device_, nullptr, &context_)));
      D3D11_SAMPLER_DESC desc {};
      desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
      desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      desc.MaxLOD = D3D11_FLOAT32_MAX;
      ASSERT_TRUE(SUCCEEDED(device_->CreateSamplerState(&desc, &sampler_)));
      std::size_t next = 0u;
      ASSERT_TRUE(pass_.create(device_.Get(), [&](const cache::shader_spec &) {
        ComPtr<ID3D11ComputeShader> shader;
        if (const auto &code = code_[next++]) {
          device_->CreateComputeShader(code->data(), code->size(), nullptr, &shader);
        }
        return shader;
      }));
    }

    /** The picture as it is now or, without what was repainted, as it was when the mask was made. */
    static std::vector<pixel_t> paint(const scene_t &scene, const bool now) {
      const int width = scene.page_width ? scene.page_width : scene.width;
      const int height = scene.page_height ? scene.page_height : scene.height;
      std::vector<pixel_t> picture(std::size_t(width) * height);
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          const pixel_t pattern {0.6f * x / width, 0.6f * y / height, ((x / 16 + y / 16) & 1) ? 0.4f : 0.1f, 1.0f};
          picture[std::size_t(y) * width + x] = scene.background.value_or(pattern);
        }
      }
      const auto fill = [&](const bar_t &bar, const pixel_t &colour) {
        for (int y = std::max(bar.top, 0); y < std::min(bar.bottom, scene.height); ++y) {
          for (int x = std::max(bar.left, 0); x < std::min(bar.right, scene.width); ++x) {
            picture[std::size_t(y + scene.top) * width + x + scene.left] = colour;
          }
        }
      };
      for (const auto &text : scene.texts) {
        for (const auto &bar : text.bars) {
          fill(bar, text.colour);
        }
      }
      if (now) {
        for (const auto &bar : scene.repainted) {
          fill(bar, scene.paint);
        }
      }
      return picture;
    }

    /** Which letter pixels the mask has and the picture still shows: the text's number, else 0. */
    static std::vector<int> letters_of(const scene_t &scene) {
      std::vector<int> letters(std::size_t(scene.width) * scene.height);
      const auto fill = [&](const bar_t &bar, const int number) {
        for (int y = std::max(bar.top, 0); y < std::min(bar.bottom, scene.height); ++y) {
          for (int x = std::max(bar.left, 0); x < std::min(bar.right, scene.width); ++x) {
            letters[std::size_t(y) * scene.width + x] = number;
          }
        }
      };
      for (std::size_t text = 0u; text < scene.texts.size(); ++text) {
        for (const auto &bar : scene.texts[text].bars) {
          fill(bar, int(text) + 1);
        }
      }
      for (const auto &bar : scene.repainted) {
        fill(bar, 0);
      }
      return letters;
    }

    template<class Texel>
    ComPtr<ID3D11ShaderResourceView> texture(const DXGI_FORMAT format, const int width, const int height, const std::vector<Texel> &texels) {
      const D3D11_TEXTURE2D_DESC desc {UINT(width), UINT(height), 1u, 1u, format, {1u, 0u}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0u, 0u};
      const D3D11_SUBRESOURCE_DATA data {texels.data(), UINT(width * sizeof(Texel)), 0u};
      ComPtr<ID3D11Texture2D> resource;
      ComPtr<ID3D11ShaderResourceView> view;
      EXPECT_EQ(texels.size(), std::size_t(width) * height);
      EXPECT_TRUE(SUCCEEDED(device_->CreateTexture2D(&desc, &data, &resource)));
      EXPECT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(resource.Get(), nullptr, &view)));
      return view;
    }

    template<class Value>
    ComPtr<ID3D11Buffer> buffer(const Value &value, const UINT bind, const UINT stride = 0u) {
      const D3D11_BUFFER_DESC desc {sizeof(value), D3D11_USAGE_IMMUTABLE, bind, 0u, stride ? UINT(D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) : 0u, stride};
      const D3D11_SUBRESOURCE_DATA data {&value, 0u, 0u};
      ComPtr<ID3D11Buffer> result;
      EXPECT_TRUE(SUCCEEDED(device_->CreateBuffer(&desc, &data, &result)));
      return result;
    }

    template<class Value>
    ComPtr<ID3D11ShaderResourceView> structured(const Value &value, const UINT stride) {
      ComPtr<ID3D11ShaderResourceView> view;
      EXPECT_TRUE(SUCCEEDED(device_->CreateShaderResourceView(buffer(value, D3D11_BIND_SHADER_RESOURCE, stride).Get(), nullptr, &view)));
      return view;
    }

    template<class Texel>
    std::vector<Texel> read(ID3D11ShaderResourceView *view) {
      std::vector<Texel> texels;
      ComPtr<ID3D11Resource> source, copy;
      view->GetResource(&source);
      std::size_t width = 0u, height = 1u;
      ComPtr<ID3D11Texture2D> image, image_copy;
      ComPtr<ID3D11Buffer> words, words_copy;
      if (SUCCEEDED(source.As(&image))) {
        D3D11_TEXTURE2D_DESC desc {};
        image->GetDesc(&desc);
        width = desc.Width;
        height = desc.Height;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0u;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        EXPECT_TRUE(SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &image_copy)));
        copy = image_copy;
      } else if (SUCCEEDED(source.As(&words))) {
        D3D11_BUFFER_DESC desc {};
        words->GetDesc(&desc);
        width = desc.ByteWidth / sizeof(Texel);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0u;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        EXPECT_TRUE(SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &words_copy)));
        copy = words_copy;
      }
      D3D11_MAPPED_SUBRESOURCE mapped {};
      context_->CopyResource(copy.Get(), source.Get());
      if (SUCCEEDED(context_->Map(copy.Get(), 0u, D3D11_MAP_READ, 0u, &mapped))) {
        texels.resize(width * height);
        for (std::size_t row = 0u; row < height; ++row) {
          std::memcpy(texels.data() + row * width, static_cast<const std::uint8_t *>(mapped.pData) + row * mapped.RowPitch, width * sizeof(Texel));
        }
        context_->Unmap(copy.Get(), 0u);
      }
      return texels;
    }

    /** Gives one picture to the passes. */
    models::host_sbs_text_groups::view_t dispatch(const scene_t &scene) {
      const bool page = scene.page_width != 0;
      const int rows = scene.rows ? scene.rows : scene.height;
      const auto whole = [&](const auto &plane) {
        const auto first = plane.begin() + std::ptrdiff_t(scene.first_row) * scene.width;
        return std::vector(first, first + std::ptrdiff_t(rows) * scene.width);
      };
      // The mask is that of the picture it was made from, and so are the colours beside it.
      auto then = scene;
      then.repainted.clear();
      const auto marks = letters_of(then);
      const auto old = paint(scene, false);
      std::vector<std::uint32_t> matte(marks.size());
      std::vector<pixel_t> band(marks.size());
      const int page_width = page ? scene.page_width : scene.width;
      const int page_height = page ? scene.page_height : scene.height;
      for (int y = 0; y < scene.height; ++y) {
        for (int x = 0; x < scene.width; ++x) {
          const auto i = std::size_t(y) * scene.width + x;
          matte[i] = marks[i] != 0;
          band[i] = old[std::size_t(y + scene.top) * page_width + x + scene.left];
        }
      }

      const int columns = scene.field.width, lines = scene.field.height;
      const int across = int(scene.content.width()), down = int(scene.content.height());
      std::vector<float> base(std::size_t(columns) * lines), eyes(2u * base.size());
      for (int y = 0; y < lines; ++y) {
        for (int x = 0; x < columns; ++x) {
          const double u = (std::clamp(x - int(scene.content.left), 0, across - 1) + 0.5) / across;
          const double v = (std::clamp(y - int(scene.content.top), 0, down - 1) + 0.5) / down;
          const auto i = std::size_t(y) * columns + x;
          const double shift = scene.depth(u, v) / 200.0;
          base[i] = float(shift);
          eyes[i] = float(shift + scene.across);
          eyes[base.size() + i] = float(shift - scene.across);
        }
      }
      // The row that is shown, minus the row where it is shown.
      const std::vector<float> shown(std::size_t((across + 3) / 4) * ((down + 3) / 4), float(-scene.down));

      const auto source_view = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, page_width, page_height, paint(scene, true));
      const auto base_view = texture(DXGI_FORMAT_R32_FLOAT, columns, lines, base);
      const auto eyes_view = texture(DXGI_FORMAT_R32_FLOAT, columns, 2 * lines, eyes);
      const auto rows_view = texture(DXGI_FORMAT_R32_FLOAT, (across + 3) / 4, (down + 3) / 4, shown);
      const auto matte_view = texture(DXGI_FORMAT_R32_UINT, scene.width, rows, whole(matte));
      const auto band_view = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, scene.width, rows, whole(band));
      EXPECT_TRUE(models::host_sbs_eye_field::attach(base_view.Get(), eyes_view.Get(), rows_view.Get()));

      auto state = host_sbs_test::depth_state(scene.setting, scene.clock_us, scene.page);
      state[v2::state_cuts] = scene.cuts;
      state[v2::state_pictures] = scene.pictures;
      if (!scene.authorised) {
        state[v2::state_authorised] = 0u;
      }
      const auto state_view = structured(state, sizeof(state));

      constexpr std::uint32_t generation = 7u;
      std::array<std::uint32_t, v2::text_identity_word_count> id {};
      id[0] = v2::text_identity_schema;
      id[1] = v2::text_identity_tag;
      id[2] = id[23] = id[26] = 1u;
      id[4] = 17u;
      id[6] = generation;
      id[8] = std::uint32_t(scene.width);
      id[9] = std::uint32_t(scene.height);
      id[10] = std::uint32_t(scene.first_row);
      id[11] = std::uint32_t(rows);
      id[12] = std::uint32_t(columns);
      id[13] = std::uint32_t(lines);
      id[16] = scene.content.left;
      id[17] = scene.content.top;
      id[18] = scene.content.right;
      id[19] = scene.content.bottom;
      id[20] = id[24] = std::uint32_t(scene.clock_us);
      id[21] = id[25] = std::uint32_t(scene.clock_us >> 32u);
      id[22] = v2::text_identity_recipe;
      const auto identity_view = structured(id, sizeof(std::uint32_t));

      models::host_sbs_v2_geometry_t geometry;
      if (page) {
        geometry.video_roi_active = 1.0f;
        geometry.video_roi_left = float(scene.left) / page_width;
        geometry.video_roi_top = float(scene.top) / page_height;
        geometry.video_roi_right = float(scene.left + scene.width) / page_width;
        geometry.video_roi_bottom = float(scene.top + scene.height) / page_height;
        geometry.tensor_content_left = scene.content.left;
        geometry.tensor_content_top = scene.content.top;
        geometry.tensor_content_right = scene.content.right;
        geometry.tensor_content_bottom = scene.content.bottom;
      }
      if (scene.video_picture) {
        const auto &box = *scene.video_picture;
        geometry.picture_left = float(scene.left + box.left) / page_width;
        geometry.picture_top = float(scene.top + box.top) / page_height;
        geometry.picture_right = float(scene.left + box.right) / page_width;
        geometry.picture_bottom = float(scene.top + box.bottom) / page_height;
      }
      const auto geometry_buffer = buffer(geometry, D3D11_BIND_CONSTANT_BUFFER);
      const auto subtitle_buffer = buffer(
        models::host_sbs_subtitle_render_constants_t {
          .enabled = 1u,
          .color_mode = std::uint32_t(scene.colours),
          .analysis_generation_low = generation,
          .source_left = std::uint32_t(scene.left),
          .source_top = std::uint32_t(scene.top),
          .source_width = std::uint32_t(scene.width),
          .source_height = std::uint32_t(scene.height),
        },
        D3D11_BIND_CONSTANT_BUFFER
      );
      const models::host_sbs_text_groups::draw_t draw {
        .inputs = {source_view.Get(), base_view.Get(), state_view.Get(), matte_view.Get(), band_view.Get(), identity_view.Get()},
        .geometry = geometry_buffer.Get(),
        .subtitle = subtitle_buffer.Get(),
        .sampler = sampler_.Get(),
        .clock_us = scene.clock_us,
        .colour_mode = std::uint32_t(scene.colours),
      };
      return pass_.dispatch(context_.Get(), matte_view.Get(), UINT(scene.width), UINT(scene.height), scene.field, scene.content, &draw);
    }

    /** Gives one picture to the passes and reads what they made of it. */
    letters_t show(const scene_t &scene) {
      EXPECT_TRUE(dispatch(scene).groups);
      const auto [map, ink, behind, ways] = pass_.letters();
      letters_t letters {scene.width, scene.height};
      letters.map = read<std::uint32_t>(map);
      letters.ink = read<std::uint8_t>(ink);
      letters.ways = read<std::array<float, 4>>(ways);
      if (scene.colours == models::input_color_space::srgb) {
        letters.behind = read<std::array<std::uint8_t, 4>>(behind);
      }
      return letters;
    }

    /** The same for the picture that follows after `seconds`. */
    letters_t next(scene_t &scene, const double seconds = 0.04) {
      scene.clock_us += std::uint64_t(std::llround(1e6 * seconds));
      ++scene.pictures;
      return show(scene);
    }

    /** Compares what the draw is given with plain loops over the pixels. */
    static void expect_calculated(const scene_t &scene, const letters_t &result) {
      const int width = scene.width, height = scene.height;
      const auto at = [=](const int x, const int y) {
        return std::size_t(y) * width + x;
      };
      const int edge = std::max(1, (height + 270) / 540), fine = std::max(1, (height + 540) / 1080), hole = edge + fine + 1;
      const auto letters = letters_of(scene);
      std::vector<int> owner(letters.size());  // the text of the nearest letter, if that is in reach
      std::vector<int> nearest(letters.size(), hole * hole + 1);
      std::vector<float> ink(letters.size());
      std::size_t wrong_ink = 0u, wrong_holes = 0u, wrong_colours = 0u, holes = 0u;
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          for (int j = std::max(-hole, -y); letters[at(x, y)] && j <= std::min(hole, height - 1 - y); ++j) {
            for (int i = std::max(-hole, -x); i <= std::min(hole, width - 1 - x); ++i) {
              if (i * i + j * j < nearest[at(x + i, y + j)]) {
                nearest[at(x + i, y + j)] = i * i + j * j;
                owner[at(x + i, y + j)] = letters[at(x, y)];
              }
            }
          }
        }
      }
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          if (owner[at(x, y)]) {
            ++holes;
            ink[at(x, y)] = std::clamp((edge + 1.5f - std::sqrt(float(nearest[at(x, y)]))) / 2.0f, 0.0f, 1.0f);
          }
          wrong_ink += std::abs(result.ink[at(x, y)] - 255.0f * ink[at(x, y)]) > 1.0f;
          wrong_holes += result.behind[at(x, y)][3] != (owner[at(x, y)] ? 255u : 0u);
        }
      }
      EXPECT_GT(holes, 0u);
      EXPECT_EQ(wrong_ink, 0u);
      EXPECT_EQ(wrong_holes, 0u);

      // Behind the letters is the mean of what is seen in eight directions, the nearer the more.
      const auto picture = paint(scene, true);
      const int page_width = scene.page_width ? scene.page_width : width;
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          if (!owner[at(x, y)]) {
            continue;
          }
          std::array<double, 4> sum {};
          for (int way = 0; way < 9; ++way) {
            const int i = way % 3 - 1, j = way / 3 - 1;
            for (int step = 1; (i || j) && step <= 40 * fine; ++step) {
              const int u = x + step * i, v = y + step * j;
              if (u < 0 || v < 0 || u >= width || v >= height) {
                break;
              }
              if (!owner[at(u, v)]) {
                const double weight = 1.0 / (step * step * (i * i + j * j));
                const auto &colour = picture[std::size_t(v + scene.top) * page_width + u + scene.left];
                for (int channel = 0; channel < 4; ++channel) {
                  sum[channel] += weight * colour[channel];
                }
                break;
              }
            }
          }
          for (int channel = 0; channel < 3; ++channel) {
            wrong_colours += std::abs(result.behind[at(x, y)][channel] - 255.0 * sum[channel] / sum[3]) > 1.0;
          }
        }
      }
      EXPECT_EQ(wrong_colours, 0u);

      // At every place of each eye the map has to name the nearest text that has ink there. It has
      // one texel for 2 x 2 pixels, so a text may hide a further one up to 2 pixels beside its ink.
      std::vector<int> near_first(scene.texts.size());
      for (std::size_t text = 0u; text < near_first.size(); ++text) {
        near_first[text] = int(text) + 1;
      }
      std::ranges::stable_sort(near_first, [&](const int a, const int b) {
        return result.depth(a - 1) > result.depth(b - 1);
      });
      const auto ink_at = [&](const int text, const double x, const double y) {
        double value = 0.0;
        const int left = int(std::floor(x - 0.5)), top = int(std::floor(y - 0.5));
        for (int corner = 0; corner < 4; ++corner) {
          const int i = left + corner % 2, j = top + corner / 2;
          if (i >= 0 && j >= 0 && i < width && j < height && owner[at(i, j)] == text) {
            value += (1.0 - std::abs(x - 0.5 - i)) * (1.0 - std::abs(y - 0.5 - j)) * ink[at(i, j)];
          }
        }
        return value;
      };
      const auto close_by = [&](const int text, const double x, const double y) {
        for (int step = 0; step < 25; ++step) {
          if (ink_at(text, x + step % 5 - 2, y + step / 5 - 2) > 0.0) {
            return true;
          }
        }
        return false;
      };
      const int half_width = (width + 1) / 2, half_height = (height + 1) / 2;
      ASSERT_EQ(result.map.size(), std::size_t(2) * half_width * half_height);
      std::size_t missing = 0u, places = 0u;
      for (int eye = 0; eye < 2; ++eye) {
        for (int y = 0; y < height; ++y) {
          for (int x = 0; x < width; ++x) {
            const int named = int(result.map[std::size_t(y / 2 + eye * half_height) * half_width + x / 2] & 0xffffu);
            for (const int text : near_first) {
              const double u = x + 0.5 - result.ways[text - 1][2 * eye], v = y + 0.5 - result.ways[text - 1][2 * eye + 1];
              if (ink_at(text, u, v) > 1e-3) {
                ++places;
                missing += named != text;
                break;
              }
              if (named == text && close_by(text, u, v)) {
                break;
              }
            }
          }
        }
      }
      EXPECT_GT(places, 0u);
      EXPECT_EQ(missing, 0u);
    }

    inline static std::vector<cache::bytecode_t> code_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11SamplerState> sampler_;
    models::host_sbs_text_groups::pass_t pass_;
  };

  /** What is left of a way after `seconds`, if a share of 1 - 1/e is done in `reach`. */
  double left_after(const double seconds, const double reach) {
    return std::exp(-seconds / reach);
  }

  TEST_F(HostSbsLettersGpuTest, RowsBelongTogetherWhenTheyStandALettersHeightApart) {
    scene_t scene;
    scene.texts = {joined(line(300, 100, 20, 48), line(300, 208, 20, 48))};
    EXPECT_EQ(show(scene).seen(), std::set<std::uint32_t> {1u});
    scene.texts = {line(300, 100, 20, 48), line(300, 258, 20, 48)};
    EXPECT_EQ(next(scene).seen(), (std::set<std::uint32_t> {1u, 2u}));
  }

  TEST_F(HostSbsLettersGpuTest, ATextStandsAtTheNearEndOfTheSceneUnderIt) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    scene.depth = [](const double u, double) {
      return 8.0 * u - 2.0;
    };
    std::vector<double> under;  // 95 % of the letters' pixels are not in front of it
    for (const auto &bar : scene.texts[0].bars) {
      for (int x = bar.left; x < bar.right; ++x) {
        under.insert(under.end(), std::size_t(bar.bottom - bar.top), scene.depth((x + 0.5) / scene.width, 0.0));
      }
    }
    std::ranges::sort(under);
    const double depth = under[(19u * under.size() - 1u) / 20u];
    const auto letters = show(scene);
    EXPECT_EQ(letters.seen(), std::set<std::uint32_t> {1u});
    EXPECT_NEAR(letters.depth(), depth, 1e-3);
    // What is near is further to the right for the left eye and to the left for the right one.
    EXPECT_NEAR(letters.ways[0][0], depth / 200.0 * scene.width, 0.01);
    EXPECT_NEAR(letters.ways[0][2], -depth / 200.0 * scene.width, 0.01);
    EXPECT_EQ(letters.ways[0][1], 0.0f);
    EXPECT_EQ(letters.ways[0][3], 0.0f);
  }

  TEST_F(HostSbsLettersGpuTest, LettersGoAlongWithTheSceneOnlyWhereItIsEven) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    scene.across = 0.003;
    scene.down = -0.01;
    const auto flat = show(scene);
    EXPECT_NEAR(flat.depth(), 2.0, 1e-3);
    EXPECT_NEAR(flat.ways[0][0], (0.01 + 0.003) * scene.width, 0.01);
    EXPECT_NEAR(flat.ways[0][2], (0.003 - 0.01) * scene.width, 0.01);
    EXPECT_NEAR(flat.ways[0][1], -0.01 * scene.height, 0.01);
    EXPECT_EQ(flat.ways[0][3], flat.ways[0][1]);

    // Between two depths a text is one flat piece of its own. 1920 is the width of the picture in
    // which the difference of 1 % is as much as 9.6 pixels for each eye.
    ++scene.cuts;
    scene.depth = [](const double u, double) {
      return u < 0.45 ? 1.0 : 2.0;
    };
    const auto deep = next(scene);
    const double left = 1.0 / (1.0 + std::pow(1920.0 * 0.005, 2.0));
    EXPECT_NEAR(deep.depth(), 2.0, 1e-3);
    EXPECT_NEAR(deep.ways[0][0] + deep.ways[0][2], 2.0 * 0.003 * left * scene.width, 0.01);
    EXPECT_NEAR(deep.ways[0][1], -0.01 * left * scene.height, 0.01);
  }

  TEST_F(HostSbsLettersGpuTest, ATextAtASideMovesInwardsSoThatBothEyesSeeAllOfIt) {
    scene_t scene;
    scene.texts = {line(2, 60, 20), line(796, 300, 20)};
    for (const double percent : {4.0, -4.0}) {
      ++scene.cuts;
      scene.depth = even(percent);
      const auto letters = next(scene);
      ASSERT_EQ(letters.seen(), (std::set<std::uint32_t> {1u, 2u}));
      EXPECT_NEAR(letters.depth(0), percent, 1e-3);
      EXPECT_NEAR(letters.depth(1), percent, 1e-3);
      EXPECT_NEAR(2 + std::min(letters.ways[0][0], letters.ways[0][2]), 0.004 * scene.width, 0.01);
      EXPECT_NEAR(952 + std::max(letters.ways[1][0], letters.ways[1][2]), 0.996 * scene.width, 0.01);
      expect_calculated(scene, letters);
    }
  }

  TEST_F(HostSbsLettersGpuTest, InsetVideoKeepsBothEyesLettersInsideItsVisibleEdges) {
    scene_t scene;
    scene.page_width = 1280;
    scene.page_height = 720;
    scene.left = 131;
    scene.top = 77;
    scene.texts = {line(182, 82, 20), line(400, 230, 20), line(622, 434, 20)};
    scene.across = .003;
    for (const double percent : {4.0, -4.0}) {
      ++scene.cuts;
      scene.depth = even(percent);
      scene.down = percent > 0.0 ? -.01 : .01;
      const auto whole = next(scene);
      ASSERT_EQ(whole.seen(), (std::set<std::uint32_t> {1u, 2u, 3u}));
      // The outer lines are two pixels from the visible edges. The ordinary shift
      // moves them 19.2 pixels sideways in each eye, well inside the analysis.
      ASSERT_LT(182 + std::min(whole.ways[0][0], whole.ways[0][2]), 180);
      ASSERT_GT(778 + std::max(whole.ways[2][0], whole.ways[2][2]), 780);
      scene.video_picture = bar_t {180, 80, 780, 460};
      const auto inset = show(scene);
      ASSERT_EQ(inset.seen(), (std::set<std::uint32_t> {1u, 2u, 3u}));
      EXPECT_NEAR(inset.depth(0), percent, 1e-3);
      EXPECT_NEAR(inset.depth(2), percent, 1e-3);
      EXPECT_NEAR(182 + std::min(inset.ways[0][0], inset.ways[0][2]), 180 + .004 * 600, .01);
      EXPECT_NEAR(778 + std::max(inset.ways[2][0], inset.ways[2][2]), 780 - .004 * 600, .01);
      for (const auto y : {1, 3}) {
        EXPECT_NEAR(inset.ways[0][y], std::max(-2.f, whole.ways[0][y]), .01);
        EXPECT_NEAR(inset.ways[2][y], std::min(2.f, whole.ways[2][y]), .01);
      }
      EXPECT_EQ(inset.ways[1], whole.ways[1]);
      scene.video_picture.reset();
      const auto restored = show(scene);
      for (std::size_t text = 0; text < scene.texts.size(); ++text) {
        EXPECT_EQ(restored.ways[text], whole.ways[text]) << "A change of fit must not change the held movement.";
      }
    }
  }

  TEST_F(HostSbsLettersGpuTest, ALineTooWideForInsetVideoKeepsItsDepthAndSharesTheOverflow) {
    scene_t scene;
    scene.video_picture = bar_t {300, 0, 460, scene.height};
    scene.texts = {line(302, 400, 20)};
    scene.across = .003;
    const auto inset = show(scene);
    ASSERT_EQ(inset.seen(), std::set<std::uint32_t> {1u});
    EXPECT_NEAR(inset.depth(), 2.0, 1e-3);
    EXPECT_NEAR(inset.move().first, 0., 1e-6);
  }

  TEST_F(HostSbsLettersGpuTest, ATextHoldsStillWhileItsDepthFits) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    const auto first = show(scene);
    EXPECT_NEAR(first.depth(), 2.0, 1e-3);
    for (const double percent : {2.1, 1.6, 2.14, 1.51}) {
      scene.depth = even(percent);
      scene.across = percent / 500.0;
      scene.down = percent / 100.0;
      EXPECT_EQ(next(scene).ways[0], first.ways[0]) << percent;
    }
    scene.depth = even(2.17);
    EXPECT_NEAR(next(scene).depth(), 2.17 - 0.17 * left_after(0.04, 0.2), 2e-3) << "A little more, and it follows.";
  }

  TEST_F(HostSbsLettersGpuTest, ATextComesForwardSoonAndGoesBackSlowlyToTheEdgeOfWhatFits) {
    scene_t scene;
    scene.clock_us = (std::uint64_t {3u} << 32u) - 200'000u;  // its low 32 bits start again on the way
    scene.texts = {line(300, 400, 40)};
    double depth = show(scene).depth();
    scene.depth = even(3.0);
    scene.across = 0.004;
    scene.down = 0.02;
    for (int picture = 0; picture < 12; ++picture) {
      depth = 3.0 + (depth - 3.0) * left_after(0.04, 0.2);
      const auto letters = next(scene);
      EXPECT_NEAR(letters.depth(), depth, 2e-3) << picture;
      EXPECT_NEAR(letters.move().first, 0.0, 1e-6) << "On its way forward it stays in its place.";
      EXPECT_NEAR(letters.move().second, 0.0, 1e-6);
    }
    scene.depth = even(1.0);
    for (int picture = 0; picture < 12; ++picture) {
      depth = 1.5 + (depth - 1.5) * left_after(0.1, 1.0);
      const double done = 1.0 - left_after(0.1 * (picture + 1), 1.0);
      const auto letters = next(scene, 0.1);
      EXPECT_NEAR(letters.depth(), depth, 2e-3) << picture;
      EXPECT_NEAR(letters.move().first, 0.004 * done, 2e-5) << picture;
      EXPECT_NEAR(letters.move().second, 0.02 * done, 2e-5) << picture;
    }
  }

  TEST_F(HostSbsLettersGpuTest, AddedLettersStandInFrontAtOnce) {
    const auto one = line(300, 380, 40), two = joined(one, line(340, 420, 30));
    scene_t scene;
    scene.texts = {one};
    show(scene);
    scene.texts = {two};
    scene.depth = even(3.0);
    auto letters = next(scene);
    EXPECT_EQ(letters.seen(), std::set<std::uint32_t> {1u}) << "Two lines close together are one text.";
    EXPECT_NEAR(letters.depth(), 3.0, 1e-3);
    // It had as many letters before, so this time nothing was added.
    scene.texts = {one};
    next(scene);
    scene.texts = {two};
    scene.depth = even(4.0);
    EXPECT_NEAR(next(scene).depth(), 4.0 - left_after(0.04, 0.2), 2e-3);
  }

  TEST_F(HostSbsLettersGpuTest, OtherLettersInTheSamePlaceAreAnotherText) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    show(scene);
    next(scene, 0.3);
    next(scene, 0.3);
    scene.depth = even(1.7);
    scene.texts[0].colour = {0.9f, 0.1f, 0.1f, 1.0f};
    EXPECT_NEAR(next(scene).depth(), 2.0, 1e-3) << "A new colour does not make another text.";
    scene.texts = {moved(scene.texts[0], 4, 0)};
    EXPECT_NEAR(next(scene).depth(), 1.7, 1e-3);
    // Two that are there for a moment only, one right after the other, are running text. They are
    // not if there is a picture without them in between.
    ++scene.cuts;
    EXPECT_NEAR(next(scene).depth(), 1.7, 1e-3);
    const auto later = moved(scene.texts[0], 4, 0);
    scene.texts.clear();
    next(scene);
    scene.depth = even(1.4);
    scene.texts = {later};
    EXPECT_NEAR(next(scene).depth(), 1.4, 1e-3);
  }

  TEST_F(HostSbsLettersGpuTest, AMovingTextGlidesAfterTheDepthUnderIt) {
    // Six pixels up leave most of every letter on itself, so that also a text that has stood for
    // long is known again. Three pixels to the side put most of a bar beside its old place: that is
    // running text, known by its place as long as it has not stood still.
    struct motion_t {
      int across, down;
      double stands;
    };
    for (const auto &[across, down, stands] : {motion_t {0, -6, 0.5}, {-3, 0, 0.0}}) {
      SCOPED_TRACE(down);
      scene_t scene;
      scene.texts = {line(300, 400, 40)};
      scene.clock_us += down ? 0u : 10'000'000u;
      scene.cuts = down ? 0u : 1u;
      show(scene);
      double depth = next(scene, stands).depth();
      scene.across = 0.004;
      scene.down = 0.02;
      int pictures = 0;
      for (const auto &[percent, reach] : {std::pair {3.0, 0.2}, {1.0, 1.0}}) {
        scene.depth = even(percent);
        for (int picture = 0; picture < 6; ++picture) {
          scene.texts[0] = moved(scene.texts[0], across, down);
          depth = percent + (depth - percent) * left_after(0.04, reach);
          const double done = 1.0 - left_after(0.04 * ++pictures, 1.0);
          const auto letters = next(scene);
          EXPECT_NEAR(letters.depth(), depth, 2e-3) << percent << ' ' << picture;
          EXPECT_NEAR(letters.move().first, 0.004 * done, 2e-5) << percent << ' ' << picture;
          EXPECT_NEAR(letters.move().second, 0.02 * done, 2e-5) << percent << ' ' << picture;
        }
      }
      scene.texts[0] = moved(scene.texts[0], 0, -200);
      scene.depth = even(2.5);
      EXPECT_NEAR(next(scene).depth(), 2.5, 1e-3) << "A text elsewhere is another one.";
    }
  }

  TEST_F(HostSbsLettersGpuTest, ATextKeepsItsDepthWhenAnotherOneTakesItsNumber) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    show(scene);
    scene.texts.insert(scene.texts.begin(), line(100, 60, 20));
    scene.depth = even(1.7);
    const auto letters = next(scene);
    EXPECT_NEAR(letters.depth(0), 1.7, 1e-3);
    EXPECT_NEAR(letters.depth(1), 2.0, 1e-3);
  }

  TEST_F(HostSbsLettersGpuTest, ATextThatFallsApartKeepsItsDepthInEveryPart) {
    // Without the row between them the outer two stand too far apart for one text.
    const auto upper = line(300, 200, 40, 40), between = line(300, 270, 40, 40), lower = line(300, 340, 40, 40);
    const auto all = joined(joined(upper, between), lower);
    scene_t scene;
    scene.texts = {all};
    EXPECT_NEAR(show(scene).depth(), 2.0, 1e-3);
    scene.depth = even(1.7);
    scene.texts = {upper, lower};
    auto letters = next(scene);
    ASSERT_EQ(letters.seen(), (std::set<std::uint32_t> {1u, 2u}));
    EXPECT_NEAR(letters.depth(0), 2.0, 1e-3);
    EXPECT_NEAR(letters.depth(1), 2.0, 1e-3);
    scene.texts = {all};
    letters = next(scene);
    EXPECT_EQ(letters.seen(), std::set<std::uint32_t> {1u});
    EXPECT_NEAR(letters.depth(), 2.0, 1e-3);

    // Two texts that become one stand where the nearer one stood. Apart again, the other goes back.
    const auto slope = [](const double near_part) {
      return [=](double, const double v) {
        return v < 0.55 ? near_part : 1.0;
      };
    };
    ++scene.cuts;
    scene.depth = slope(3.0);
    scene.texts = {upper, lower};
    letters = next(scene);
    EXPECT_NEAR(letters.depth(0), 3.0, 1e-3);
    EXPECT_NEAR(letters.depth(1), 1.0, 1e-3);
    scene.depth = slope(2.9);
    scene.texts = {all};
    EXPECT_NEAR(next(scene).depth(), 3.0, 1e-3);
    scene.texts = {upper, lower};
    letters = next(scene);
    EXPECT_NEAR(letters.depth(0), 3.0, 1e-3);
    EXPECT_NEAR(letters.depth(1), 1.5 + 1.5 * left_after(0.04, 1.0), 2e-3);
  }

  TEST_F(HostSbsLettersGpuTest, ATextHoldsStillWhileAnotherOneRunsThroughIt) {
    const auto standing = line(300, 400, 60);
    scene_t scene;
    scene.texts = {standing};
    show(scene);
    next(scene, 0.3);
    scene.depth = even(1.7);
    std::set<std::size_t> counts;
    for (int left = 900; left > 100; left -= 100) {
      const auto running = line(left, 412, 5);
      // The standing text is above the running one, or to the left of it, or both are one text.
      scene.texts = {standing, running};
      const auto letters = next(scene);
      counts.insert(letters.seen().size());
      EXPECT_NEAR(letters.depth(0), 2.0, 1e-3) << left;
      if (letters.seen().size() == 2u) {
        EXPECT_NEAR(letters.depth(1), 1.7, 1e-3) << left;
      }
    }
    EXPECT_EQ(counts, (std::set<std::size_t> {1u, 2u}));
  }

  TEST_F(HostSbsLettersGpuTest, ATextIsKnownAgainForFourTenthsOfASecond) {
    // It may be gone because the picture has no text, or because its depth is not sound.
    const auto text = line(300, 400, 40);
    for (const bool authorised : {true, false}) {
      for (const auto &[pictures, depth] : {std::pair {6, 2.0}, {7, 1.7}}) {
        SCOPED_TRACE(testing::Message() << pictures << ' ' << authorised);
        scene_t scene;
        scene.texts = {text};
        scene.clock_us += (authorised ? 10'000'000u : 100'000'000u) * pictures;
        ++scene.cuts;
        EXPECT_NEAR(show(scene).depth(), 2.0, 1e-3);
        scene.authorised = authorised;
        if (authorised) {
          scene.texts.clear();
        }
        for (int picture = 0; picture < pictures; ++picture) {
          EXPECT_TRUE(next(scene, 0.06).empty());
        }
        scene.texts = {text};
        scene.authorised = true;
        scene.depth = even(1.7);
        EXPECT_NEAR(next(scene).depth(), depth, 1e-3);
      }
    }
  }

  TEST_F(HostSbsLettersGpuTest, AnAbsenceCanExpireOnThePictureWhereTheTextReturns) {
    const auto text = line(300, 400, 40);
    for (const bool absent : {false, true}) {
      SCOPED_TRACE(absent);
      scene_t scene;
      scene.cuts += absent ? 2u : 1u;
      scene.texts = {text};
      EXPECT_NEAR(show(scene).depth(), 2.0, 1e-3);
      if (absent) {
        scene.texts.clear();
        ASSERT_TRUE(next(scene, 0.06).empty());
        scene.texts = {text};
      }
      scene.depth = even(1.7);
      EXPECT_NEAR(next(scene, 2.0).depth(), absent ? 1.7 : 2.0, 1e-3);
    }
  }

  TEST_F(HostSbsLettersGpuTest, AfterACutOrAnotherStartATextStandsRightAtOnce) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    show(scene);
    const auto expect_right_after = [&](const char *what, const auto &change) {
      scene.depth = even(2.0);
      ++scene.cuts;
      EXPECT_NEAR(next(scene).depth(), 2.0, 1e-3) << what;
      scene.depth = even(1.7);
      EXPECT_NEAR(next(scene).depth(), 2.0, 1e-3) << what;
      change();
      EXPECT_NEAR(show(scene).depth(), 1.7, 1e-3) << what;
    };
    expect_right_after("a cut", [&] {
      scene.clock_us += 40'000u;
      ++scene.cuts;
    });
    expect_right_after("a depth that starts anew", [&] {
      scene.clock_us += 40'000u;
      scene.pictures = 1u;
    });
    expect_right_after("a clock that runs backwards", [&] {
      scene.clock_us -= 500'000u;
    });
    expect_right_after("another size", [&] {
      scene.clock_us += 40'000u;
      scene.width = 1024;
      scene.height = 576;
    });
  }

  TEST_F(HostSbsLettersGpuTest, TheSamePictureDrawnAgainChangesNothing) {
    scene_t scene;
    scene.texts = {line(300, 380, 40)};
    const auto drawn_three_times = [&](const char *what, const double depth) {
      const auto once = next(scene);
      EXPECT_NEAR(once.depth(), depth, 2e-3) << what;
      for (int again = 0; again < 2; ++again) {
        const auto letters = show(scene);
        EXPECT_EQ(letters.ways[0], once.ways[0]) << what;
        EXPECT_EQ(letters.map, once.map) << what;
        EXPECT_EQ(letters.ink, once.ink) << what;
        EXPECT_EQ(letters.behind, once.behind) << what;
      }
    };
    drawn_three_times("a new text", 2.0);
    scene.depth = even(3.0);
    double depth = 3.0 - left_after(0.04, 0.2);
    drawn_three_times("on its way forward", depth);
    scene.texts[0] = joined(scene.texts[0], line(340, 420, 30));
    drawn_three_times("letters added", 3.0);
    scene.depth = even(1.0);
    depth = 1.5 + 1.5 * left_after(0.04, 1.0);
    drawn_three_times("on its way back", depth);
    scene.texts[0] = moved(scene.texts[0], 0, -6);
    depth = 1.0 + (depth - 1.0) * left_after(0.04, 1.0);
    drawn_three_times("moved", depth);
  }

  TEST_F(HostSbsLettersGpuTest, ATextIsScaledTogetherWithTheScene) {
    // A page of text lies on the screen whatever the numbers are, and half a page half way there.
    for (const float page : {0.0f, 0.5f, 1.0f}) {
      const auto at = [page](const double place, const stereo_depth::setting_t setting) {
        return (place * host_sbs_test::scene_depth(setting.front + setting.behind) - setting.behind) * page;
      };
      scene_t scene;
      scene.page = page;
      scene.cuts = std::uint32_t(10.0f * page);
      scene.texts = {line(300, 400, 40)};
      scene.depth = even(at(0.4, scene.setting));
      EXPECT_NEAR(show(scene).depth(), at(0.4, scene.setting), 1e-3) << page;
      // The scene has gone back a little since, but not so much that the text would follow.
      for (const auto setting : {stereo_depth::setting_t {4.0f, 0.0f}, {4.0f, 1.0f}, {2.0f, 2.0f}, {8.0f, 3.0f}, {5.0f, 0.0f}}) {
        scene.setting = setting;
        scene.depth = even(at(0.38, setting));
        EXPECT_NEAR(next(scene).depth(), at(0.4, setting), 1e-3) << setting.front << ' ' << setting.behind << ' ' << page;
      }
    }
  }

  TEST_F(HostSbsLettersGpuTest, WithoutDepthTheLettersStayInThePicture) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    EXPECT_FALSE(show(scene).empty());
    // Both numbers at zero show the picture as it is: nothing is cut out and nothing is laid over it.
    scene.setting = {0.0f, 0.0f};
    scene.depth = even(0.0);
    EXPECT_TRUE(next(scene).empty());
    // Out of a flat scene nothing can be scaled up again.
    scene.setting = {5.0f, 0.0f};
    scene.depth = even(1.0);
    EXPECT_NEAR(next(scene).depth(), 1.0, 1e-3);
  }

  TEST_F(HostSbsLettersGpuTest, MoreTextsThanCanBeRememberedAreAllDrawn) {
    scene_t scene;
    scene.width = 1920;
    scene.height = 1080;
    scene.field = {1540, 868};
    scene.content = {0u, 0u, 1540u, 868u};
    // Low marks, just far enough apart not to belong together.
    std::set<std::uint32_t> numbers;
    for (int text = 0; text < 300; ++text) {
      const int left = 8 + 96 * (text % 20), top = 12 + 71 * (text / 20);
      scene.texts.push_back({{{left, top, left + 30, top + 8}}});
      numbers.insert(std::uint32_t(text) + 1u);
    }
    EXPECT_EQ(show(scene).seen(), numbers);
    scene.depth = even(1.7);
    const auto letters = next(scene);
    EXPECT_EQ(letters.seen(), numbers);
    for (std::size_t text = 0u; text < scene.texts.size(); ++text) {
      EXPECT_NEAR(letters.depth(text), text < 255u ? 2.0 : 1.7, 1e-3) << text;
    }

    // One text out of eight, of which the nearest was the 65th.
    ++scene.cuts;
    scene.depth = [](const double u, const double v) {
      return u > 0.2 && u < 0.23 && v > 0.2 && v < 0.23 ? 3.0 : 2.8;
    };
    EXPECT_NEAR(next(scene).depth(64), 3.0, 1e-3);
    scene.depth = even(2.8);
    scene.texts[0].bars.push_back({8, 12, 14, 233});
    scene.texts[0].bars.push_back({8, 227, 400, 233});
    EXPECT_NEAR(next(scene).depth(), 3.0, 1e-3);
  }

  TEST_F(HostSbsLettersGpuTest, TheDrawIsGivenTheLettersTheirHolesAndWhatLiesBehind) {
    // In the right eye the near text comes to lie over a part of the far one.
    const depth_t depth = [](const double u, double) {
      return u < 0.33 ? -8.0 : 18.0;
    };
    scene_t scene;
    scene.texts = {line(100, 200, 20), line(370, 200, 20), line(700, 400, 25, 40)};
    scene.depth = depth;
    auto letters = show(scene);
    EXPECT_NEAR(letters.depth(0), -8.0, 1e-3);
    EXPECT_NEAR(letters.depth(1), 18.0, 1e-3);
    EXPECT_LT(370 + letters.ways[1][2], 256 + letters.ways[0][2]);
    expect_calculated(scene, letters);

    scene.width = 1920;
    scene.height = 1080;
    scene.field = {1540, 868};
    scene.content = {0u, 0u, 1540u, 868u};
    scene.texts = {line(230, 400, 40, 48), line(770, 400, 40, 48), line(1300, 900, 60, 50)};
    letters = next(scene);
    EXPECT_LT(770 + letters.ways[1][2], 546 + letters.ways[0][2]);
    expect_calculated(scene, letters);

    // And once more with other letters in part of the same tiles: nothing of the old ones is left.
    scene.texts = {line(250, 420, 30, 30), line(1310, 860, 50, 44)};
    expect_calculated(scene, next(scene));

    // Every size here follows the height; a picture may also end inside a tile and inside a texel.
    for (const auto &[width, height] : {std::pair {3840, 2160}, {1537, 867}}) {
      SCOPED_TRACE(width);
      scene.width = width;
      scene.height = height;
      const int large = height / 10;
      scene.texts = {line(width / 8, height / 3, 24, large), line(width - 190, height - large - 3, 24, large)};
      letters = next(scene);
      ASSERT_EQ(letters.seen(), (std::set<std::uint32_t> {1u, 2u}));
      expect_calculated(scene, letters);
    }
  }

  TEST_F(HostSbsLettersGpuTest, AVideoInAPageIsReadFromItsPlace) {
    scene_t scene;
    scene.page_width = 1280;
    scene.page_height = 720;
    scene.left = 131;
    scene.top = 77;
    scene.content = {2u, 3u, 766u, 431u};
    scene.texts = {line(120, 60, 20), line(300, 440, 40)};
    scene.down = 0.01;
    const auto letters = show(scene);
    ASSERT_EQ(letters.seen(), (std::set<std::uint32_t> {1u, 2u}));
    EXPECT_NEAR(letters.depth(1), 2.0, 1e-3);
    EXPECT_NEAR(letters.ways[1][1], 0.01 * scene.height, 0.01);
    expect_calculated(scene, letters);
  }

  TEST_F(HostSbsLettersGpuTest, AMaskOfSomeRowsCountsFromItsFirstRow) {
    scene_t scene;
    scene.texts = {line(300, 60, 40), line(300, 400, 40)};
    scene.first_row = 370;
    scene.rows = 120;
    scene.depth = [](double, const double v) {
      return v < 0.5 ? 1.0 : 3.0;
    };
    const auto letters = show(scene);
    EXPECT_EQ(letters.seen(), std::set<std::uint32_t> {1u});
    EXPECT_NEAR(letters.depth(), 3.0, 1e-3);
    scene.texts.erase(scene.texts.begin());
    expect_calculated(scene, letters);
  }

  TEST_F(HostSbsLettersGpuTest, OnlyLettersThatThePictureStillShowsAreDrawn) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    show(scene);
    scene.repainted = {{380, 390, 470, 415}};
    const auto letters = next(scene);
    EXPECT_NEAR(letters.depth(), 2.0, 1e-3);
    expect_calculated(scene, letters);
    scene.repainted = {{0, 0, scene.width, scene.height}};
    EXPECT_TRUE(next(scene).empty());
  }

  TEST_F(HostSbsLettersGpuTest, WhatIsNoTextLeavesNothingToDraw) {
    const auto text = line(300, 400, 40);
    scene_t scene;
    const auto expect_nothing = [&](const char *what, const auto &change) {
      const auto sound = scene;
      scene.texts = {text};
      EXPECT_EQ(next(scene).seen(), std::set<std::uint32_t> {1u}) << what;
      change();
      EXPECT_TRUE(next(scene).empty()) << what;
      const auto clock = scene.clock_us;
      scene = sound;
      scene.clock_us = clock;
      ++scene.cuts;
    };
    EXPECT_TRUE(show(scene).empty());
    expect_nothing("a picture without text", [&] {
      scene.texts.clear();
    });
    expect_nothing("a mark smaller than a text", [&] {
      scene.texts = {line(300, 400, 3, 9)};
    });
    expect_nothing("a depth that is not sound", [&] {
      scene.authorised = false;
    });
    expect_nothing("a scene that is no number there", [&] {
      scene.depth = [](const double u, const double v) {
        return u > 0.4 && u < 0.45 && v > 0.7 ? std::numeric_limits<double>::quiet_NaN() : 2.0;
      };
    });
    expect_nothing("a scene beyond its limit", [&] {
      scene.depth = even(37.0);
    });
    expect_nothing("a scene whose move is no number", [&] {
      scene.across = std::numeric_limits<double>::quiet_NaN();
    });
  }

  TEST_F(HostSbsLettersGpuTest, LinearLightKeepsItsRangeBehindTheLetters) {
    // Brighter than white, and outside of the display's colours. What is no number beside the
    // letters does not count for what lies behind them.
    scene_t scene;
    scene.colours = models::input_color_space::linear_sdr;
    scene.background = {2.0f, 0.25f, -0.125f, 1.0f};
    scene.texts = {line(300, 400, 40)};
    scene.repainted = {{280, 380, 298, 440}, {400, 425, 420, 440}};
    scene.paint = {std::numeric_limits<float>::quiet_NaN(), 0.0f, std::numeric_limits<float>::infinity(), 1.0f};
    const auto letters = show(scene);
    EXPECT_NEAR(letters.depth(), 2.0, 1e-3);
    using half_t = std::array<std::uint16_t, 4>;
    const auto behind = read<half_t>(pass_.letters()[2]);
    ASSERT_EQ(behind.size(), letters.ink.size());
    const half_t colour {0x4000u, 0x3400u, 0xb000u, 0x3c00u};
    std::size_t holes = 0u, wrong = 0u;
    for (std::size_t pixel = 0u; pixel < behind.size(); ++pixel) {
      holes += letters.ink[pixel] != 0u;
      wrong += behind[pixel] != colour && (letters.ink[pixel] != 0u || behind[pixel] != half_t {});
    }
    EXPECT_GT(holes, 0u);
    EXPECT_EQ(wrong, 0u);
  }

  TEST_F(HostSbsLettersGpuTest, TheComputeStageIsLeftAsItWas) {
    scene_t scene;
    scene.texts = {line(300, 400, 40)};
    const auto constants = buffer(models::host_sbs_v2_geometry_t {}, D3D11_BIND_CONSTANT_BUFFER);
    const auto view = texture(DXGI_FORMAT_R32_UINT, 1, 1, std::vector<std::uint32_t> {1u});
    D3D11_SAMPLER_DESC desc {};
    sampler_->GetDesc(&desc);
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    ComPtr<ID3D11SamplerState> sampler;
    ASSERT_TRUE(SUCCEEDED(device_->CreateSamplerState(&desc, &sampler)));
    for (const UINT slot : {0u, 2u, 3u}) {
      context_->CSSetConstantBuffers(slot, 1u, constants.GetAddressOf());
    }
    for (const UINT slot : {0u, 5u, 11u, 15u}) {
      context_->CSSetShaderResources(slot, 1u, view.GetAddressOf());
    }
    context_->CSSetSamplers(0u, 1u, sampler.GetAddressOf());
    ASSERT_TRUE(dispatch(scene).groups);
    for (const UINT slot : {0u, 2u, 3u}) {
      ComPtr<ID3D11Buffer> bound;
      context_->CSGetConstantBuffers(slot, 1u, &bound);
      EXPECT_EQ(bound, constants) << slot;
    }
    for (const UINT slot : {0u, 5u, 11u, 15u}) {
      ComPtr<ID3D11ShaderResourceView> bound;
      context_->CSGetShaderResources(slot, 1u, &bound);
      EXPECT_EQ(bound, view) << slot;
    }
    ComPtr<ID3D11SamplerState> bound_sampler;
    context_->CSGetSamplers(0u, 1u, &bound_sampler);
    EXPECT_EQ(bound_sampler, sampler);
    for (UINT slot = 0u; slot < 8u; ++slot) {
      ComPtr<ID3D11UnorderedAccessView> bound;
      context_->CSGetUnorderedAccessViews(slot, 1u, &bound);
      EXPECT_FALSE(bound) << slot;
    }
  }
}  // namespace
