/**
 * @file src/host_sbs/depth_field.h
 * @brief The passes that turn the network's depth into both eyes' picture places.
 *
 * One picture goes through these stages (each shader file says what its passes do):
 *
 *   scene    has it been cut? The depth without its tremble; far end, scale and page
 *   shape    one shift per cell: the depth curve with weak shapes inside surfaces made stronger
 *   limit    a near thing's shift reaches a little beyond its outline, narrow gaps between rows close
 *   place    sideways: near things wider, the background pulled in at outlines ("pull");
 *            up and down: near things taller ("height")
 *   eyes     one field per eye that the renderer looks up
 *
 * The passes are laid out once for a picture area and then only replayed. Within a stage those that
 * do not need each other stand side by side, and the card then works on them at the same time.
 *
 * Shapes, pull and height are solved from nothing on every picture. What lives on is the kept depth
 * with a small copy of the picture it belongs to, the pull and the height that were used last on
 * every fourth cell, one state record and the picture before on 48 x 27 points.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

#include "src/generated/depth_coordinate_v2_contract.h"

namespace models::host_sbs_depth_field {
  using Microsoft::WRL::ComPtr;

  enum program_e : std::size_t {
    cut_picture,
    cut_match,
    cut_decide,
    range_picture,
    range_structure,
    range_change,
    range_calm,
    range_tails,
    range_state,
    shape_slopes,
    shape_blur,
    shape_rims,
    shape_spread,
    shape_wish,
    shape_depth,
    limit,
    pull_gaps,
    pull_sides,
    pull_equation,
    pull_coarser,
    pull_system,
    pull_wide,
    pull_steady,
    height_pool,
    height_links,
    height_rows,
    solve_coarsen,
    solve_down,
    solve_up,
    solve_pair,
    eyes,
    plan_dispatch,
    plan_done,
    program_count
  };

  struct program_t {
    std::string_view file;
    std::string_view entry;
  };

  inline constexpr std::array<program_t, program_count> programs {{
    {"depth_field_cut_cs.hlsl", "picture_main"},
    {"depth_field_cut_cs.hlsl", "match_main"},
    {"depth_field_cut_cs.hlsl", "decide_main"},
    {"depth_field_range_cs.hlsl", "picture_main"},
    {"depth_field_range_cs.hlsl", "structure_main"},
    {"depth_field_range_cs.hlsl", "change_main"},
    {"depth_field_range_cs.hlsl", "calm_main"},
    {"depth_field_range_cs.hlsl", "tails_main"},
    {"depth_field_range_cs.hlsl", "state_main"},
    {"depth_field_shape_cs.hlsl", "slopes_main"},
    {"depth_field_shape_cs.hlsl", "blur_main"},
    {"depth_field_shape_cs.hlsl", "rims_main"},
    {"depth_field_shape_cs.hlsl", "spread_main"},
    {"depth_field_shape_cs.hlsl", "wish_main"},
    {"depth_field_shape_cs.hlsl", "depth_main"},
    {"depth_field_limit_cs.hlsl", "main"},
    {"depth_field_pull_cs.hlsl", "gaps_main"},
    {"depth_field_pull_cs.hlsl", "sides_main"},
    {"depth_field_pull_cs.hlsl", "equation_main"},
    {"depth_field_pull_cs.hlsl", "coarser_main"},
    {"depth_field_pull_cs.hlsl", "system_main"},
    {"depth_field_pull_cs.hlsl", "wide_main"},
    {"depth_field_pull_cs.hlsl", "steady_main"},
    {"depth_field_height_cs.hlsl", "pool_main"},
    {"depth_field_height_cs.hlsl", "links_main"},
    {"depth_field_height_cs.hlsl", "rows_main"},
    {"depth_field_solve_cs.hlsl", "coarsen_main"},
    {"depth_field_solve_cs.hlsl", "down_main"},
    {"depth_field_solve_cs.hlsl", "up_main"},
    {"depth_field_solve_cs.hlsl", "pair_main"},
    {"depth_field_eyes_cs.hlsl", "main"},
    {"depth_field_plan_cs.hlsl", "dispatch_main"},
    {"depth_field_plan_cs.hlsl", "done_main"},
  }};

  enum stage_e : std::size_t {
    stage_scene,
    stage_shape,
    stage_limit,
    stage_place,
    stage_eyes,
    stage_count
  };

  /** The field and the picture inside it, in cells. */
  struct area_t {
    UINT field_width = 0, field_height = 0;
    UINT left = 0, top = 0, right = 0, bottom = 0;

    constexpr UINT width() const noexcept {
      return right > left ? right - left : 0u;
    }

    constexpr UINT height() const noexcept {
      return bottom > top ? bottom - top : 0u;
    }

    constexpr bool valid() const noexcept {
      return width() >= 32u && height() >= 32u && right <= field_width && bottom <= field_height &&
             field_width <= 2080u && field_height <= 2080u;
    }

    constexpr bool operator==(const area_t &) const = default;
  };

  /** The GPU's record as the contract lays it out (depth_coordinate_v2::state_words_t). */
  struct state_t {
    std::uint32_t tag, authorised, pictures, cuts;
    std::uint32_t clock_low, clock_high, fresh, reserved_word;
    float far_end, scale, page, elapsed;
    float far_tail, near_tail, finite_share, reserved;
    float no_match, colour_change, picture_change, no_match_held;
    float colour_change_held, in_front, behind, window;
  };
  static_assert(sizeof(state_t) == sizeof(depth_coordinate_v2::state_words_t));
  inline constexpr UINT pass_limit = 1024u;

  struct picture_t {
    ID3D11ShaderResourceView *raw_depth = nullptr;  ///< the network's answer, one number per field cell
    ID3D11ShaderResourceView *model_input = nullptr;  ///< three colour planes of the field's size
    std::uint64_t timestamp_us = 0;
    float in_front = 5.0f;  ///< % of the picture's width, both eyes together
    float behind = 0.0f;
    float window = 1.0f;  ///< depth of a picture in a window, times this
  };

  /** A picture whose fate only the GPU knows. Both views are of buffers with the near-identical layout. */
  struct decision_t {
    ID3D11UnorderedAccessView *infer = nullptr;
    ID3D11UnorderedAccessView *remap = nullptr;
    bool new_setting = false;  ///< the setting has changed: redo the depth even if the last one goes on
  };

  /** Borrowed until the next configure(). */
  struct outputs_t {
    ID3D11ShaderResourceView *state = nullptr;
    ID3D11ShaderResourceView *base = nullptr;  ///< shift per cell, R32F, field size
    ID3D11ShaderResourceView *eyes = nullptr;  ///< both eyes' fields one above the other, R32F
    ID3D11ShaderResourceView *rows = nullptr;  ///< which row is shown, minus the row itself, shares of the height
    ID3D11ShaderResourceView *pull = nullptr;  ///< sideways place of both eyes, cells of the picture
    ID3D11ShaderResourceView *growth = nullptr;  ///< place up and down, rows, every fourth cell
  };

  class chain_t {
  public:
    using program_loader_t = std::function<ComPtr<ID3D11ComputeShader>(const program_t &)>;

    /** Loads the programs once. */
    bool create(ID3D11Device *device, const program_loader_t &load);

    /** Lays the passes out for an area. Nothing happens if it is the same as before. */
    bool configure(ID3D11DeviceContext *context, const area_t &area);

    /** Forgets everything earlier pictures have left. */
    void reset(ID3D11DeviceContext *context);

    /**
     * Records all passes of one picture.
     * @param marks one timestamp query per stage and one for the end, each may be null.
     */
    bool record(ID3D11DeviceContext *context, const picture_t &picture, const decision_t *decision = nullptr,
                std::span<ID3D11Query *const> marks = {});

    const outputs_t &outputs() const noexcept {
      return outputs_;
    }

    const area_t &area() const noexcept {
      return area_;
    }

    ID3D11Buffer *state_buffer() const noexcept {
      return state_.buffer.Get();
    }

    std::size_t pass_count() const noexcept {
      return passes_.size();
    }

    /** For tests: a stage's own picture by name, or null. */
    ID3D11ShaderResourceView *find(std::string_view name) const noexcept;

  private:
    struct image_t {
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
      UINT width = 0, height = 0;
    };

    struct data_t {
      ComPtr<ID3D11Buffer> buffer;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
    };

    struct level_t {
      UINT width, height;
    };

    static constexpr std::size_t input_slots = 8u;
    static constexpr std::size_t output_slots = 5u;

    /** When a pass runs on a picture whose fate only the GPU knows. */
    enum class runs_e : UINT {
      new_depth,
      also_new_setting,  ///< again when only the setting has changed
    };

    struct pass_t {
      program_e program;
      stage_e stage;
      runs_e runs;
      ID3D11Buffer *grid;
      std::array<ID3D11ShaderResourceView *, input_slots> inputs;
      std::array<ID3D11UnorderedAccessView *, output_slots> outputs;
      UINT input_count, output_count;
      int raw_slot, colour_slot;  ///< where the picture's own two inputs go, -1 none
      UINT x, y;
      UINT step = 0u;  ///< right after the last pass it needs
    };

    /** Mirrors cbuffer DepthFieldGrid. */
    struct grid_constants_t {
      UINT size[2];
      UINT coarse[2];
      UINT mode;
      UINT turns;
      UINT last_turns;
      float soft;
      float stride;
      float reserved[3];

      bool operator==(const grid_constants_t &) const = default;
    };
    static_assert(sizeof(grid_constants_t) == 48u);

    struct grid_buffer_t {
      grid_constants_t values;
      ComPtr<ID3D11Buffer> buffer;
    };

    ID3D11Buffer *grid(const grid_constants_t &values);
    image_t image(UINT width, UINT height, DXGI_FORMAT format, std::string_view name = {});
    data_t data(UINT count, UINT stride, const void *initial = nullptr);

    /** Puts passes that do not need each other side by side, each stage for itself. */
    void order();

    ComPtr<ID3D11Device> device_;
    std::array<ComPtr<ID3D11ComputeShader>, program_count> shaders_;
    ComPtr<ID3D11SamplerState> linear_;
    ComPtr<ID3D11Buffer> picture_constants_;
    area_t area_ {};
    bool failed_ = false;
    std::vector<image_t> images_;
    std::vector<std::pair<std::string_view, ID3D11ShaderResourceView *>> names_;
    std::vector<grid_buffer_t> grids_;
    std::vector<pass_t> passes_;
    data_t state_, now_, before_, colours_, rest_, tails_, picture_kept_, nearest_, sizes_;
    ComPtr<ID3D11UnorderedAccessView> kept_;
    ComPtr<ID3D11Buffer> dispatches_;
    ComPtr<ID3D11UnorderedAccessView> dispatches_uav_;
    outputs_t outputs_ {};
  };
}  // namespace models::host_sbs_depth_field
