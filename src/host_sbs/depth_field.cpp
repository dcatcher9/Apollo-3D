/**
 * @file src/host_sbs/depth_field.cpp
 * @brief Lays out and replays the passes of the depth field.
 */
#include "depth_field.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace models::host_sbs_depth_field {
  namespace {
    /// Mirrors cbuffer DepthFieldPicture.
    struct picture_constants_t {
      UINT cells[2];
      UINT field_cells[2];
      UINT field_origin[2];
      UINT cut_cells[2];
      UINT clock[2];
      float in_front;
      float behind;
      std::array<float, 4> picture_inset;
    };
    static_assert(sizeof(picture_constants_t) == 64u);

    constexpr UINT cut_points = 1296u;  // 48 x 27 for a 16:9 picture
    constexpr UINT cut_point_limit = 1365u;
    constexpr UINT colour_boxes = 216u;
    constexpr UINT tail_boxes = 2048u;
    constexpr UINT coarsest_cells = 512u;
    constexpr UINT solver_block = 16u;  // a group of the solver writes so many cells each way
    constexpr UINT joint_rounds = 3u;  // initial guess and two coupled corrections
    constexpr UINT plan_threads = 64u;  // dispatch_main reads a full group, including padded entries
    static_assert(pass_limit % plan_threads == 0u);

    constexpr UINT groups(UINT cells, UINT size = 8u) {
      return (cells + size - 1u) / size;
    }

    constexpr UINT half(UINT cells) {
      return (cells + 1u) / 2u;
    }

    /// Small picture of the cut test: as many points for every aspect ratio.
    std::array<UINT, 2> cut_size(UINT width, UINT height) {
      constexpr UINT min_rows = 6u;
      const double aspect = static_cast<double>(width) / height;
      // Reserve the minimum row count before clamping the height. Otherwise a
      // very wide ROI can reverse the clamp bounds and exceed the shader buffer.
      const auto wanted = static_cast<UINT>(std::lround(std::sqrt(cut_points * aspect)));
      const auto w = std::clamp(wanted, 8u, cut_point_limit / min_rows);
      const auto h = static_cast<UINT>(std::lround(static_cast<double>(cut_points) / w));
      return {w, std::clamp(h, min_rows, cut_point_limit / w)};
    }
  }  // namespace

  bool chain_t::create(ID3D11Device *device, const program_loader_t &load) {
    // Passes borrow raw pointers. Never let a recreated device inherit a cached plan.
    *this = chain_t {};
    if (!device || !load) {
      return false;
    }
    decltype(shaders_) shaders;
    for (std::size_t index = 0; index < programs.size(); ++index) {
      shaders[index] = load(programs[index]);
      if (!shaders[index]) {
        return false;
      }
    }
    D3D11_SAMPLER_DESC sampler {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_BUFFER_DESC constants {};
    constants.ByteWidth = sizeof(picture_constants_t);
    constants.Usage = D3D11_USAGE_DEFAULT;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11SamplerState> linear;
    if (FAILED(device->CreateSamplerState(&sampler, &linear)) ||
        FAILED(device->CreateBuffer(&constants, nullptr, &picture_constants_))) {
      return false;
    }
    shaders_ = std::move(shaders);
    linear_ = std::move(linear);
    device_ = device;
    return true;
  }

  ID3D11Buffer *chain_t::grid(const grid_constants_t &values) {
    for (const auto &known : grids_) {
      if (known.values == values) {
        return known.buffer.Get();
      }
    }
    D3D11_BUFFER_DESC desc {};
    desc.ByteWidth = sizeof(values);
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    const D3D11_SUBRESOURCE_DATA initial {&values, 0u, 0u};
    ComPtr<ID3D11Buffer> buffer;
    if (failed_ || FAILED(device_->CreateBuffer(&desc, &initial, &buffer))) {
      failed_ = true;
      return nullptr;
    }
    grids_.push_back({values, buffer});
    return buffer.Get();
  }

  chain_t::image_t chain_t::image(UINT width, UINT height, DXGI_FORMAT format, std::string_view name) {
    image_t result;
    result.width = width;
    result.height = height;
    D3D11_TEXTURE2D_DESC desc {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    if (failed_ || FAILED(device_->CreateTexture2D(&desc, nullptr, &result.texture)) ||
        FAILED(device_->CreateShaderResourceView(result.texture.Get(), nullptr, &result.srv)) ||
        FAILED(device_->CreateUnorderedAccessView(result.texture.Get(), nullptr, &result.uav))) {
      failed_ = true;
      return {};  // without views: nothing would keep them for the passes
    }
    images_.push_back(result);
    if (!name.empty()) {
      names_.emplace_back(name, result.srv.Get());
    }
    return result;
  }

  chain_t::data_t chain_t::data(UINT count, UINT stride, const void *initial) {
    data_t result;
    D3D11_BUFFER_DESC desc {};
    desc.ByteWidth = count * stride;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = stride;
    const D3D11_SUBRESOURCE_DATA contents {initial, 0u, 0u};
    failed_ = failed_ || FAILED(device_->CreateBuffer(&desc, initial ? &contents : nullptr, &result.buffer)) ||
              FAILED(device_->CreateShaderResourceView(result.buffer.Get(), nullptr, &result.srv)) ||
              FAILED(device_->CreateUnorderedAccessView(result.buffer.Get(), nullptr, &result.uav));
    return result;
  }

  ID3D11ShaderResourceView *chain_t::find(std::string_view name) const noexcept {
    for (const auto &[known, view] : names_) {
      if (known == name) {
        return view;
      }
    }
    return nullptr;
  }

  void chain_t::reset(ID3D11DeviceContext *context) {
    // A failed configuration may have allocated only some of the history views.
    if (passes_.empty() || !state_.uav) {
      return;
    }
    constexpr UINT zero[4] {};
    constexpr UINT no_rest[4] {0x7f7fffffu, 0x7f7fffffu, 0x7f7fffffu, 0x7f7fffffu};
    constexpr float nothing[4] {};
    // Without its tag the record begins a scene: nothing else of an earlier picture is looked at.
    for (auto *uav : {state_.uav.Get(), colours_.uav.Get(), tails_.uav.Get(), nearest_.uav.Get()}) {
      context->ClearUnorderedAccessViewUint(uav, zero);
    }
    context->ClearUnorderedAccessViewUint(rest_.uav.Get(), no_rest);
    context->ClearUnorderedAccessViewFloat(kept_.Get(), nothing);
  }

  bool chain_t::configure(ID3D11DeviceContext *context, const area_t &area) {
    if (!context || !device_ || !area.valid()) {
      return false;
    }
    if (area == area_ && !passes_.empty()) {
      return true;
    }
    // Drop all area-dependent owners as well as their borrowed views. A late
    // allocation failure must leave memory available to the fallback pipeline.
    const auto clear_configuration = [this] {
      area_ = {};
      failed_ = false;
      outputs_ = {};
      passes_.clear();
      decision_modes_ = {};
      names_.clear();
      images_.clear();
      grids_.clear();
      for (auto *entry : {&state_, &now_, &before_, &colours_, &rest_, &tails_, &picture_kept_, &nearest_, &sizes_}) {
        *entry = {};
      }
      kept_.Reset();
      dispatches_uav_.Reset();
      dispatches_.Reset();
    };
    clear_configuration();

    constexpr auto number = DXGI_FORMAT_R32_FLOAT;
    constexpr auto two_numbers = DXGI_FORMAT_R32G32_FLOAT;
    constexpr auto four_numbers = DXGI_FORMAT_R32G32B32A32_FLOAT;
    constexpr auto four_halves = DXGI_FORMAT_R16G16B16A16_FLOAT;
    const UINT w = area.width(), h = area.height();
    const UINT quarter_w = (w + 3u) / 4u, quarter_h = (h + 3u) / 4u;
    const auto cut = cut_size(w, h);
    const UINT points = cut[0] * cut[1];

    const state_t empty_state {};
    const std::vector<UINT> zeros(2u * tail_boxes + 2u, 0u);
    const std::vector<UINT> no_rest(cut_point_limit, 0x7f7fffffu);
    const std::vector<float> no_points(4u * cut_point_limit, 0.0f);
    state_ = data(1u, sizeof(state_t), &empty_state);
    now_ = data(cut_point_limit, 16u, no_points.data());
    before_ = data(cut_point_limit, 16u, no_points.data());
    colours_ = data(2u * colour_boxes, 4u, zeros.data());
    rest_ = data(cut_point_limit, 4u, no_rest.data());
    tails_ = data(2u * tail_boxes + 2u, 4u, zeros.data());
    nearest_ = data(1u, 4u, zeros.data());
    // One grey and one signed depth residual per 4 x 4 tile. Both reset with kept.
    picture_kept_ = data(quarter_w * quarter_h, 2u * sizeof(float));
    sizes_ = data(pass_limit, 16u);
    {
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = 12u * pass_limit;
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
      D3D11_UNORDERED_ACCESS_VIEW_DESC view {};
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
      view.Buffer.NumElements = desc.ByteWidth / 4u;
      view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
      failed_ = failed_ || FAILED(device_->CreateBuffer(&desc, nullptr, dispatches_.ReleaseAndGetAddressOf())) ||
                FAILED(device_->CreateUnorderedAccessView(dispatches_.Get(), &view, dispatches_uav_.ReleaseAndGetAddressOf()));
    }

    stage_e stage = stage_scene;
    auto runs = runs_e::new_depth;
    using srvs_t = std::vector<ID3D11ShaderResourceView *>;
    using uavs_t = std::vector<ID3D11UnorderedAccessView *>;
    const auto add = [&](program_e program, ID3D11Buffer *constants, const srvs_t &inputs, const uavs_t &outputs, UINT x, UINT y,
                         int raw_slot = -1, int colour_slot = -1) {
      pass_t pass {program, stage, runs, constants, {}, {}, static_cast<UINT>(inputs.size()), raw_slot, colour_slot, x, y};
      std::ranges::copy(inputs, pass.inputs.begin());
      std::ranges::copy(outputs, pass.outputs.begin());
      passes_.push_back(pass);
    };
    const auto constants = [&](level_t size, level_t coarse = {}, UINT mode = 0u) {
      grid_constants_t values {};
      values.size[0] = size.width;
      values.size[1] = size.height;
      values.coarse[0] = coarse.width;
      values.coarse[1] = coarse.height;
      values.mode = mode;
      values.stride = 1.0f;
      return values;
    };
    const auto halved = [](level_t size) {
      return level_t {half(size.width), half(size.height)};
    };
    const level_t full {w, h}, second = halved(full), quarter = halved(second);

    // --- the solver of the three equations (depth_field_solve_cs.hlsl) ---
    // What the turns on a grid begin with, added up. For pull_system: whose answer decides which
    // links hold; on a finer grid than the solver's every outline link does.
    enum start_e : UINT {
      from_nothing = 0u,
      from_values = 1u,
      from_coarser = 2u,
      on_finer = 4u,
    };
    struct solver_t {
      UINT turns;  // on every grid, before and after the coarser ones
      float soft;  // how values go between two grids: 0.25 linear, 0 four cells move as one
      std::vector<level_t> levels;
      std::vector<image_t> links, wish;
      std::vector<std::array<image_t, 2>> x;  // read from one, written to the other
      std::vector<UINT> now;

      std::size_t pair() const {
        return levels.size() - 2u;
      }

      ID3D11ShaderResourceView *values(std::size_t level) const {
        return x[level][now[level]].srv.Get();
      }

      ID3D11UnorderedAccessView *next(std::size_t level) {
        now[level] ^= 1u;
        return x[level][now[level]].uav.Get();
      }
    };
    const auto solver = [&](level_t finest, UINT turns, float soft) {
      solver_t result {turns, soft, {finest}};
      do {
        result.levels.push_back(halved(result.levels.back()));
      } while (result.levels.back().width * result.levels.back().height > coarsest_cells);
      for (std::size_t level = 0u; level < result.levels.size(); ++level) {
        const auto size = result.levels[level];
        result.links.push_back(image(size.width, size.height, four_numbers));
        // solve_pair handles the last two levels in one group. On the last
        // level only the links are external. Its right side and iterates are local.
        if (level + 1u == result.levels.size()) {
          break;
        }
        result.wish.push_back(image(size.width, size.height, number));
        result.x.push_back({image(size.width, size.height, number), image(size.width, size.height, number)});
        result.now.push_back(0u);
      }
      return result;
    };
    const auto solver_grid = [&](const solver_t &solver, std::size_t level, UINT start, UINT turns) {
      auto values = constants(solver.levels[level], level + 1u < solver.levels.size() ? solver.levels[level + 1u] : level_t {}, start);
      values.turns = turns;
      values.soft = solver.soft;
      return grid(values);
    };
    const auto coarsen = [&](const solver_t &solver, std::size_t from) {
      for (std::size_t level = from; level + 1u < solver.levels.size(); ++level) {
        const auto next = solver.levels[level + 1u];
        add(solve_coarsen, solver_grid(solver, level, from_nothing, 0u), {solver.links[level].srv.Get()},
            {nullptr, nullptr, solver.links[level + 1u].uav.Get()}, groups(next.width), groups(next.height));
      }
    };
    const auto down = [&](solver_t &solver, std::size_t level, UINT start, UINT turns) {
      const auto size = solver.levels[level];
      auto *const values = start & from_values ? solver.values(level) : nullptr;
      add(solve_down, solver_grid(solver, level, start, turns),
          {solver.links[level].srv.Get(), solver.wish[level].srv.Get(), values, start & from_coarser ? solver.values(level + 1u) : nullptr},
          {turns ? solver.next(level) : nullptr, solver.wish[level + 1u].uav.Get()}, groups(size.width, solver_block), groups(size.height, solver_block));
    };
    // Down to the coarsest grid and back.
    const auto visit = [&](solver_t &solver, std::size_t from, UINT start) {
      const auto pair = solver.pair();
      for (std::size_t level = from; level < pair; ++level) {
        down(solver, level, level == from ? start : from_nothing, solver.turns);
      }
      const UINT pair_start = from == pair ? start : from_nothing;
      auto *const pair_values = pair_start & from_values ? solver.values(pair) : nullptr;
      add(solve_pair, solver_grid(solver, pair, pair_start, solver.turns),
          {solver.links[pair].srv.Get(), solver.wish[pair].srv.Get(), pair_values, nullptr, solver.links[pair + 1u].srv.Get()}, {solver.next(pair)}, 1u, 1u);
      for (std::size_t level = pair; level-- > from;) {
        const auto size = solver.levels[level];
        auto *const values = solver.values(level);
        add(solve_up, solver_grid(solver, level, from_values | from_coarser, solver.turns),
            {solver.links[level].srv.Get(), solver.wish[level].srv.Get(), values, solver.values(level + 1u)}, {solver.next(level)},
            groups(size.width, solver_block), groups(size.height, solver_block));
      }
    };
    // From nothing: a coarse grid's answer is what the next finer one starts from.
    const auto solve = [&](solver_t &solver) {
      coarsen(solver, 0u);
      const auto pair = solver.pair();
      for (std::size_t level = 0u; level < pair; ++level) {
        down(solver, level, from_nothing, 0u);
      }
      visit(solver, pair, from_nothing);
      for (std::size_t level = pair; level-- > 0u;) {
        visit(solver, level, from_coarser);
      }
    };
    auto *const plain = grid(constants(full));

    // --- scene: has it been cut? ---
    add(cut_picture, plain, {nullptr}, {nullptr, now_.uav.Get(), colours_.uav.Get()}, groups(2u * cut[0]), groups(2u * cut[1]), -1, 0);
    add(cut_match, plain, {nullptr, now_.srv.Get(), before_.srv.Get()}, {nullptr, nullptr, nullptr, rest_.uav.Get()}, 11u, 11u);
    add(cut_decide, plain, {nullptr, now_.srv.Get()}, {state_.uav.Get(), nullptr, colours_.uav.Get(), rest_.uav.Get(), before_.uav.Get()}, 1u, 1u);

    // --- scene: the calmed depth and its range ---
    const auto small_picture = image(quarter_w, quarter_h, four_halves);
    const auto structure = image(groups(w, 32u), groups(h, 32u), four_halves);
    const auto change = image(groups(w), groups(h), four_numbers, "change");
    const auto kept = image(w, h, number, "kept");
    kept_ = kept.uav;
    auto *const state = state_.srv.Get();
    add(range_picture, plain, {nullptr, nullptr, state, kept.srv.Get(), nullptr, nullptr, nullptr, picture_kept_.srv.Get()},
        {nullptr, nullptr, nullptr, small_picture.uav.Get()}, groups(quarter_w), groups(quarter_h), 0, 1);
    add(range_structure, plain, {nullptr, nullptr, state, nullptr, nullptr, small_picture.srv.Get()},
        {nullptr, nullptr, nullptr, structure.uav.Get()}, groups(structure.width), groups(structure.height));
    add(range_change, plain, {nullptr, nullptr, state, kept.srv.Get(), nullptr, small_picture.srv.Get(), structure.srv.Get(), picture_kept_.srv.Get()},
        {nullptr, nullptr, nullptr, change.uav.Get()}, groups(change.width), groups(change.height));
    add(range_calm, plain, {nullptr, nullptr, state, nullptr, change.srv.Get(), small_picture.srv.Get()},
        {kept.uav.Get(), nullptr, nullptr, nullptr, picture_kept_.uav.Get()}, groups(w), groups(h), 0);
    add(range_tails, plain, {nullptr, nullptr, nullptr, kept.srv.Get()}, {nullptr, tails_.uav.Get()}, groups(quarter_w), groups(quarter_h), 0, 1);
    add(range_state, plain, {}, {nullptr, tails_.uav.Get(), state_.uav.Get()}, 1u, 1u);

    // --- shape ---
    stage = stage_shape;
    const auto slopes = image(second.width, second.height, four_halves, "slopes");
    const auto blurred = image(second.width, second.height, four_halves);
    const auto smooth = image(second.width, second.height, four_halves, "smooth");
    std::array<image_t, 2> rims {image(quarter_w, quarter_h, four_halves, "rims"), image(quarter_w, quarter_h, four_halves)};
    auto shapes = solver(second, 2u, 0.25f);
    const auto on_second = [&](program_e program, UINT mode, const srvs_t &inputs, const uavs_t &outputs) {
      add(program, grid(constants(second, quarter, mode)), inputs, outputs, groups(second.width), groups(second.height));
    };
    on_second(shape_slopes, 0u, {kept.srv.Get(), state}, {slopes.uav.Get()});
    on_second(shape_blur, 0u, {nullptr, nullptr, slopes.srv.Get()}, {blurred.uav.Get()});
    on_second(shape_blur, 1u, {nullptr, nullptr, blurred.srv.Get()}, {smooth.uav.Get()});
    add(shape_rims, grid(constants(second, quarter)), {nullptr, nullptr, slopes.srv.Get()}, {rims[0].uav.Get()}, groups(quarter_w), groups(quarter_h));
    for (UINT mode = 0u; mode < 4u; ++mode) {
      add(shape_spread, grid(constants(quarter, {}, mode)), {nullptr, nullptr, nullptr, nullptr, rims[mode & 1u].srv.Get()},
          {rims[(mode + 1u) & 1u].uav.Get()}, groups(quarter_w), groups(quarter_h));
    }
    on_second(shape_wish, 0u, {nullptr, nullptr, slopes.srv.Get(), smooth.srv.Get(), rims[0].srv.Get()}, {shapes.links[0].uav.Get(), shapes.wish[0].uav.Get()});
    solve(shapes);
    names_.emplace_back("shapes", shapes.values(0u));

    // Kept depth can be laid out with new strength or visible margins without updating history.
    runs = runs_e::also_new_setting;
    // The slope blur scratch is dead after the shape solve, including on strength-only replays.
    const std::array<image_t, 2> trend {blurred, image(second.width, second.height, four_halves)};
    const auto shift = image(w, h, number, "shift");
    add(shape_depth, grid(constants(second, {}, 0u)), {kept.srv.Get(), state, nullptr, nullptr, nullptr, shapes.values(0u)},
        {trend[0].uav.Get()}, second.height, 1u);
    add(shape_depth, grid(constants(second, {}, 1u)), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, trend[0].srv.Get()}, {trend[1].uav.Get()}, second.width, 1u);
    add(shape_depth, grid(constants(second, {}, 2u)), {kept.srv.Get(), state, nullptr, nullptr, nullptr, shapes.values(0u), trend[1].srv.Get()},
        {nullptr, shift.uav.Get()}, groups(w, 32u), groups(h));

    // --- limit ---
    stage = stage_limit;
    const auto base = image(area.field_width, area.field_height, number, "base");
    const auto spread = image(w, h, number, "spread");
    const auto gaps = image(w, h, number, "gaps");
    // ScaleY consumes room before SynthesizeY writes spread. SynthesizeY
    // consumes flux before the placement stage writes gaps. All four are R32F.
    const auto &flux = gaps;
    const auto &room = spread;
    const auto system = image(w, h, two_numbers, "scale_system");
    add(scale_x, plain, {shift.srv.Get(), state}, {flux.uav.Get(), room.uav.Get()}, groups(w, 256u), h);
    add(scale_y, plain, {nullptr, nullptr, nullptr, flux.srv.Get(), room.srv.Get()}, {nullptr, nullptr, system.uav.Get()}, groups(w, 16u), groups(h, 64u));
    add(synthesize_x, plain, {nullptr, nullptr, nullptr, nullptr, nullptr, system.srv.Get()}, {flux.uav.Get()}, 1u, h);
    add(synthesize_y, plain, {shift.srv.Get(), nullptr, nullptr, flux.srv.Get()}, {spread.uav.Get()}, groups(w, 16u), groups(h, 64u));
    add(limit, plain, {spread.srv.Get(), state}, {base.uav.Get(), nearest_.uav.Get()}, area.field_width, 1u);

    // --- placement in the current picture ---
    stage = stage_place;
    // The shape solve has at least two levels. Placement reuses its quarter-grid
    // links here and its half-grid workspace below. The shape solution stays live.
    const std::array<image_t, 3> equation {image(w, h, four_numbers, "equation"), image(second.width, second.height, four_numbers),
                                           shapes.links[1]};
    names_.emplace_back("equation4", equation[2].srv.Get());
    auto *const base_srv = base.srv.Get();
    auto *const nearest = nearest_.srv.Get();
    add(pull_gaps, plain, {base_srv, state, nearest}, {nullptr, nullptr, gaps.uav.Get()}, h, 1u);

    // The initial vertical right hand side vanishes. Seed the exact zero solution
    // in the pooling pass. Both corrections then use the same visits as before.
    const auto pooled = image(quarter_w, quarter_h, two_numbers);
    const auto targets = image(quarter_w, quarter_h, four_numbers);
    const auto rows = image(quarter_w, quarter_h, number, "rows");
    auto growth = solver(quarter, 2u, 0.25f);
    add(height_pool, grid(constants(quarter)), {base_srv, state, nearest}, {pooled.uav.Get(), nullptr, growth.next(0u), targets.uav.Get()},
        groups(quarter_w), groups(quarter_h));
    const auto vertical_system = [&] {
      add(height_links, grid(constants(quarter)), {nullptr, nullptr, nullptr, pooled.srv.Get(), nullptr, nullptr, targets.srv.Get()},
          {nullptr, growth.links[0].uav.Get(), growth.wish[0].uav.Get()}, groups(quarter_w), groups(quarter_h));
    };
    const auto horizontal_system = [&] {
      add(pull_equation, plain, {base_srv, state, nearest, gaps.srv.Get(), nullptr, nullptr, targets.srv.Get()},
          {nullptr, equation[0].uav.Get()}, groups(w), groups(h));
      add(pull_coarser, grid(constants(full, second)), {nullptr, nullptr, nullptr, nullptr, nullptr, equation[0].srv.Get()},
          {nullptr, equation[1].uav.Get()}, groups(second.width), groups(second.height));
      add(pull_coarser, grid(constants(second, quarter)), {nullptr, nullptr, nullptr, nullptr, nullptr, equation[1].srv.Get()},
          {nullptr, equation[2].uav.Get()}, groups(quarter.width), groups(quarter.height));
    };
    horizontal_system();

    // The equation itself on ever coarser grids: which outline links hold is decided on each of them.
    auto places = solver(quarter, 4u, 0.0f);
    std::vector<image_t> equations {equation[2]};
    for (std::size_t level = 0u; level < places.pair(); ++level) {
      const auto next = places.levels[level + 1u];
      equations.push_back(image(next.width, next.height, four_numbers));
      add(pull_coarser, grid(constants(places.levels[level], next)), {nullptr, nullptr, nullptr, nullptr, nullptr, equations[level].srv.Get()},
          {nullptr, equations[level + 1u].uav.Get()}, groups(next.width), groups(next.height));
    }
    // On the coarsest of them all links hold. Then the coarser grid's answer decides, and this grid
    // starts from it; at last the finest one's own.
    const auto decide = [&](std::size_t level, start_e start) {
      const auto size = places.levels[level];
      auto *const answer = start == from_nothing ? nullptr : places.values(start == from_values ? level : level + 1u);
      auto settings = constants(size, {}, start);
      settings.stride = level == 0u ? 4.0f : 0.0f;
      add(pull_system, grid(settings),
          {nullptr, nullptr, nullptr, nullptr, nullptr, equations[level].srv.Get(), level == 0u ? targets.srv.Get() : nullptr, answer},
          {start == from_coarser ? places.next(level) : nullptr, places.links[level].uav.Get(), places.wish[level].uav.Get()}, groups(size.width), groups(size.height));
      // A correction only changes the requested derivatives. Link weights
      // and placement ties are independent of the iterate on this picture.
      if (start != from_values) coarsen(places, level);
    };
    decide(places.pair(), from_nothing);
    visit(places, places.pair(), from_nothing);
    for (std::size_t level = places.pair(); level-- > 0u;) {
      decide(level, from_coarser);
      visit(places, level, from_values);
    }
    for (UINT round = 1u; round < joint_rounds; ++round) {
      // Project the current strain onto the nonconformal component. Both solves use its correction.
      add(height_rows, grid(constants(quarter, {}, 1u)),
          {nullptr, nullptr, nullptr, pooled.srv.Get(), growth.values(0u), places.values(0u)},
          {nullptr, nullptr, nullptr, targets.uav.Get()}, groups(quarter_w), groups(quarter_h));
      vertical_system();
      // With zero initial vertical movement both horizontal targets are
      // still zero on the first correction. Reuse the system, not the answer.
      if (round == 1u) {
        coarsen(growth, 0u);
      } else {
        horizontal_system();
        decide(0u, from_values);
      }
      visit(growth, 0u, from_values);
      visit(places, 0u, from_values);
    }
    auto *const vertical = growth.values(0u);
    add(height_rows, grid(constants(quarter)), {nullptr, nullptr, nullptr, nullptr, vertical},
        {nullptr, nullptr, rows.uav.Get()}, groups(quarter_w), groups(quarter_h));

    // The finer grids start from the joint solution. A small error there is seen as a step in the outline: every
    // outline link holds, and steps half as long again carry a correction over the rows around it.
    auto *finer = places.values(0u);
    for (std::size_t level = 2u; level-- > 0u;) {
      const auto size = level ? second : full;
      const image_t begin = image(size.width, size.height, number), done = image(size.width, size.height, number, level ? "pull2" : "pull");
      // Both finer-grid systems write every cell. The half-resolution shape
      // solve is finished, and a strength-only remap reads its solution alone.
      const auto links = level ? shapes.links.front() : image(size.width, size.height, four_numbers);
      const auto wish = level ? shapes.wish.front() : image(size.width, size.height, number);
      auto refine = constants(size, {}, on_finer);
      refine.stride = level ? 2.0f : 1.0f;
      add(pull_system, grid(refine), {nullptr, nullptr, nullptr, nullptr, nullptr, equation[level].srv.Get(), targets.srv.Get(), finer},
          {begin.uav.Get(), links.uav.Get(), wish.uav.Get()}, groups(size.width), groups(size.height));
      auto last = constants(size, {}, from_values);
      last.turns = 8u;
      last.stride = 1.5f;
      add(solve_up, grid(last), {links.srv.Get(), wish.srv.Get(), begin.srv.Get()}, {done.uav.Get()}, groups(size.width, solver_block), groups(size.height, solver_block));
      finer = done.srv.Get();
    }
    auto *const pull = finer;

    // --- eyes ---
    stage = stage_eyes;
    const auto both = image(area.field_width, 2u * area.field_height, number, "eyes");
    add(eyes, plain, {base_srv, pull, rows.srv.Get()}, {both.uav.Get()}, area.field_height, 1u);
    add(plan_done, plain, {}, {nullptr, nullptr, nullptr, state_.uav.Get(), nearest_.uav.Get()}, 1u, 1u);

    // Both reuse paths must be ready before this configuration can be published.
    decision_modes_ = {grid({}), grid(grid_constants_t {.mode = 1u})};
    if (failed_ || points > cut_point_limit || passes_.size() > pass_limit) {
      clear_configuration();
      return false;
    }
    order();

    // Sizes for the passes that the GPU decides on. An empty entry is never dispatched.
    std::vector<std::array<UINT, 4>> sizes(pass_limit);
    for (std::size_t index = 0u; index < passes_.size(); ++index) {
      sizes[index] = {passes_[index].x, passes_[index].y, static_cast<UINT>(passes_[index].runs), 0u};
    }
    context->UpdateSubresource(sizes_.buffer.Get(), 0u, nullptr, sizes.data(), 0u, 0u);

    outputs_ = {state, base_srv, both.srv.Get(), rows.srv.Get(), pull, vertical};
    area_ = area;
    reset(context);
    return true;
  }

  void chain_t::order() {
    // The steps in which something was last written and last read, counted from one.
    struct use_t {
      UINT written = 0u, read = 0u;
    };
    std::map<ID3D11Resource *, use_t> uses;
    const auto use = [&](ID3D11View *view) -> use_t & {
      ComPtr<ID3D11Resource> resource;
      view->GetResource(&resource);
      return uses[resource.Get()];
    };
    for (auto &pass : passes_) {
      pass.step = 0u;
      for (auto *const view : pass.inputs) {
        pass.step = std::max(pass.step, view ? use(view).written : 0u);
      }
      for (auto *const view : pass.outputs) {
        pass.step = std::max(pass.step, view ? std::max(use(view).written, use(view).read) : 0u);
      }
      ++pass.step;
      for (auto *const view : pass.inputs) {
        if (view) {
          use(view).read = std::max(use(view).read, pass.step);
        }
      }
      for (auto *const view : pass.outputs) {
        if (view) {
          use(view).written = pass.step;
        }
      }
    }
    std::ranges::stable_sort(passes_, {}, [](const pass_t &pass) {
      return std::pair {pass.stage, pass.step};
    });
  }

  bool chain_t::record(ID3D11DeviceContext *context, const picture_t &picture, const decision_t *decision, std::span<ID3D11Query *const> marks) {
    auto *const mode = decision ? decision_modes_[decision->new_setting ? 1u : 0u] : nullptr;
    if (passes_.empty() || !picture.raw_depth || !picture.model_input || (decision && (!mode || !decision->infer || !decision->remap))) {
      return false;
    }
    const auto cut = cut_size(area_.width(), area_.height());
    const picture_constants_t constants {
      {area_.width(), area_.height()},
      {area_.field_width, area_.field_height},
      {area_.left, area_.top},
      {cut[0], cut[1]},
      {static_cast<UINT>(picture.timestamp_us), static_cast<UINT>(picture.timestamp_us >> 32u)},
      picture.in_front,
      picture.behind,
      picture.picture_inset,
    };
    context->UpdateSubresource(picture_constants_.Get(), 0u, nullptr, &constants, 0u, 0u);
    context->CSSetConstantBuffers(0u, 1u, picture_constants_.GetAddressOf());
    context->CSSetSamplers(0u, 1u, linear_.GetAddressOf());

    // Binding a texture for writing takes it off the reading slots by itself. So the outputs are
    // always bound first, and nothing has to be cleared between the passes.
    if (decision) {
      ID3D11UnorderedAccessView *const outputs[] {dispatches_uav_.Get(), decision->infer, decision->remap, nullptr, nullptr};
      ID3D11ShaderResourceView *const inputs[] {sizes_.srv.Get()};
      context->CSSetUnorderedAccessViews(0u, output_slots, outputs, nullptr);
      context->CSSetShaderResources(0u, 1u, inputs);
      context->CSSetConstantBuffers(1u, 1u, &mode);
      context->CSSetShader(shaders_[plan_dispatch].Get(), nullptr, 0u);
      // Only entries consumed by the indirect calls below need a new decision.
      context->Dispatch(groups(static_cast<UINT>(passes_.size()), plan_threads), 1u, 1u);
      ID3D11UnorderedAccessView *const none[output_slots] {};
      context->CSSetUnorderedAccessViews(0u, output_slots, none, nullptr);
    }
    const auto mark = [&](std::size_t index) {
      if (index < marks.size() && marks[index]) {
        context->End(marks[index]);
      }
    };
    std::size_t stage = stage_count;
    std::size_t program = program_count;
    ID3D11Buffer *bound_grid = nullptr;
    for (std::size_t index = 0u; index < passes_.size(); ++index) {
      const auto &pass = passes_[index];
      if (pass.stage != stage) {
        stage = pass.stage;
        mark(stage);
      }
      context->CSSetUnorderedAccessViews(0u, output_slots, pass.outputs.data(), nullptr);
      if (pass.input_count) {
        auto inputs = pass.inputs;
        if (pass.raw_slot >= 0) {
          inputs[static_cast<std::size_t>(pass.raw_slot)] = picture.raw_depth;
        }
        if (pass.colour_slot >= 0) {
          inputs[static_cast<std::size_t>(pass.colour_slot)] = picture.model_input;
        }
        context->CSSetShaderResources(0u, pass.input_count, inputs.data());
      }
      if (pass.grid != bound_grid) {
        bound_grid = pass.grid;
        context->CSSetConstantBuffers(1u, 1u, &bound_grid);
      }
      if (pass.program != program) {
        program = pass.program;
        context->CSSetShader(shaders_[program].Get(), nullptr, 0u);
      }
      if (decision) {
        context->DispatchIndirect(dispatches_.Get(), static_cast<UINT>(12u * index));
      } else {
        context->Dispatch(pass.x, pass.y, 1u);
      }
    }
    mark(stage_count);

    ID3D11UnorderedAccessView *const no_outputs[output_slots] {};
    ID3D11ShaderResourceView *const no_inputs[input_slots] {};
    ID3D11Buffer *const no_constants[2] {};
    ID3D11SamplerState *const no_sampler = nullptr;
    context->CSSetUnorderedAccessViews(0u, output_slots, no_outputs, nullptr);
    context->CSSetShaderResources(0u, input_slots, no_inputs);
    context->CSSetConstantBuffers(0u, 2u, no_constants);
    context->CSSetSamplers(0u, 1u, &no_sampler);
    context->CSSetShader(nullptr, nullptr, 0u);
    return true;
  }
}  // namespace models::host_sbs_depth_field
