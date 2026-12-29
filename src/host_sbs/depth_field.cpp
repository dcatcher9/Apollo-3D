/**
 * @file src/host_sbs/depth_field.cpp
 * @brief Lays out and replays the passes of the depth field.
 */
#include "depth_field.h"

#include <algorithm>
#include <cmath>
#include <cstring>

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
      float window;
      float reserved[3];
    };
    static_assert(sizeof(picture_constants_t) == 64u);

    constexpr UINT cut_points = 1296u;  // 48 x 27 for a 16:9 picture
    constexpr UINT cut_point_limit = 1365u;
    constexpr UINT colour_boxes = 216u;
    constexpr UINT tail_boxes = 2048u;
    constexpr UINT coarsest_cells = 512u;
    constexpr UINT pull_rounds = 3u;  // on every fourth cell; before each it is decided which outline links hold
    constexpr UINT pull_smoothings = 2u;
    constexpr std::array<UINT, 2> pull_sweeps {4u, 6u};  // on the full grid, on every second cell
    constexpr UINT extra_height_rounds = 2u;

    constexpr UINT groups(UINT cells, UINT size = 8u) {
      return (cells + size - 1u) / size;
    }

    constexpr UINT half(UINT cells) {
      return (cells + 1u) / 2u;
    }

    /// Small picture of the cut test: as many points for every aspect ratio.
    std::array<UINT, 2> cut_size(UINT width, UINT height) {
      const double aspect = static_cast<double>(width) / height;
      const auto w = std::max(8u, static_cast<UINT>(std::lround(std::sqrt(cut_points * aspect))));
      return {w, std::clamp(static_cast<UINT>(std::lround(static_cast<double>(cut_points) / w)), 6u, cut_point_limit / w)};
    }

    /// One direction of a grid whose links are all alike except the last one.
    struct plain_links_t {
      double inside, last;
    };

    struct plain_shares_t {
      double inside, last;
    };

    /// Two cells become one: half of the inner link, the link between, half of the other inner link.
    plain_links_t coarser(plain_links_t links, UINT cells) {
      const auto at = [&](UINT link) {
        return link + 2u == cells ? links.last : links.inside;
      };
      const auto way = [&](UINT link) {
        const UINT first = 2u * link;
        const double other = first + 3u < cells ? 0.5 / at(first + 2u) : 0.0;
        return 1.0 / (0.5 / at(first) + 1.0 / at(first + 1u) + other);
      };
      const UINT next = half(cells);
      return {next > 2u ? way(0u) : 0.0, next > 1u ? way(next - 2u) : 0.0};
    }

    /// Links of two rows side by side add up.
    plain_shares_t coarser_share(plain_shares_t share, UINT cells) {
      return {2.0 * share.inside, cells % 2u == 0u ? share.inside + share.last : share.last};
    }
  }  // namespace

  bool chain_t::create(ID3D11Device *device, const program_loader_t &load) {
    device_ = device;
    for (std::size_t index = 0; index < programs.size(); ++index) {
      shaders_[index] = load(programs[index]);
      if (!shaders_[index]) {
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
    return SUCCEEDED(device->CreateSamplerState(&sampler, linear_.ReleaseAndGetAddressOf())) &&
           SUCCEEDED(device->CreateBuffer(&constants, nullptr, picture_constants_.ReleaseAndGetAddressOf()));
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
    failed_ = failed_ || FAILED(device_->CreateBuffer(&desc, &initial, &buffer));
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
      return result;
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
    if (!state_.uav) {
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
    if (area == area_ && !passes_.empty()) {
      return true;
    }
    if (!device_ || !area.valid()) {
      return false;
    }
    area_ = {};
    failed_ = false;
    images_.clear();
    names_.clear();
    grids_.clear();
    passes_.clear();
    outputs_ = {};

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
    picture_kept_ = data(quarter_w * quarter_h, 4u);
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

    stage_e stage = stage_cut;
    auto runs = runs_e::new_depth;
    using srvs_t = std::vector<ID3D11ShaderResourceView *>;
    using uavs_t = std::vector<ID3D11UnorderedAccessView *>;
    const auto add = [&](program_e program, ID3D11Buffer *constants, const srvs_t &inputs, const uavs_t &outputs, UINT x, UINT y,
                         int raw_slot = -1, int colour_slot = -1) {
      pass_t pass {program, stage, runs, constants, {}, {}, static_cast<UINT>(inputs.size()), static_cast<UINT>(outputs.size()), raw_slot, colour_slot, x, y};
      std::ranges::copy(inputs, pass.inputs.begin());
      std::ranges::copy(outputs, pass.outputs.begin());
      passes_.push_back(pass);
    };
    const auto constants = [&](level_t size, level_t coarse = {}, UINT parity = 0u, UINT mode = 0u) {
      grid_constants_t values {};
      values.size[0] = size.width;
      values.size[1] = size.height;
      values.coarse[0] = coarse.width;
      values.coarse[1] = coarse.height;
      values.parity = parity;
      values.mode = mode;
      return values;
    };
    const auto levels_from = [](UINT width, UINT height) {
      std::vector<level_t> levels {{width, height}};
      while (levels.back().width * levels.back().height > coarsest_cells) {
        levels.push_back({half(levels.back().width), half(levels.back().height)});
      }
      return levels;
    };
    const level_t full {w, h}, quarter {quarter_w, quarter_h};
    auto *const plain = grid(constants(full));

    // --- cut ---
    add(cut_picture, plain, {nullptr}, {nullptr, now_.uav.Get(), colours_.uav.Get()}, groups(2u * cut[0]), groups(2u * cut[1]), -1, 0);
    add(cut_match, plain, {nullptr, now_.srv.Get(), before_.srv.Get()}, {nullptr, nullptr, nullptr, rest_.uav.Get()}, 11u, 11u);
    add(cut_decide, plain, {nullptr, now_.srv.Get()}, {state_.uav.Get(), nullptr, colours_.uav.Get(), rest_.uav.Get(), before_.uav.Get()}, 1u, 1u);

    // --- range ---
    stage = stage_range;
    const auto small_picture = image(quarter_w, quarter_h, four_halves);
    const auto structure = image(groups(w, 32u), groups(h, 32u), four_halves);
    const auto change = image(groups(w), groups(h), number, "change");
    const auto kept = image(w, h, number, "kept");
    kept_ = kept.uav;
    auto *const state = state_.srv.Get();
    add(range_picture, plain, {nullptr, nullptr, nullptr, kept.srv.Get(), nullptr, nullptr, nullptr, picture_kept_.srv.Get()},
        {nullptr, nullptr, nullptr, small_picture.uav.Get()}, groups(quarter_w), groups(quarter_h), 0, 1);
    add(range_structure, plain, {nullptr, nullptr, nullptr, nullptr, nullptr, small_picture.srv.Get()},
        {nullptr, nullptr, nullptr, structure.uav.Get()}, groups(structure.width), groups(structure.height));
    add(range_change, plain, {nullptr, nullptr, state, nullptr, nullptr, small_picture.srv.Get(), structure.srv.Get()},
        {nullptr, nullptr, nullptr, change.uav.Get()}, groups(change.width), groups(change.height));
    add(range_calm, plain, {nullptr, nullptr, state, nullptr, change.srv.Get(), small_picture.srv.Get()},
        {kept.uav.Get(), nullptr, nullptr, nullptr, picture_kept_.uav.Get()}, groups(w), groups(h), 0);
    add(range_tails, plain, {nullptr, nullptr, nullptr, kept.srv.Get()}, {nullptr, tails_.uav.Get()}, groups((w + 2u) / 3u), groups((h + 2u) / 3u), 0, 1);
    add(range_state, plain, {}, {nullptr, tails_.uav.Get(), state_.uav.Get()}, 1u, 1u);

    // --- shape ---
    stage = stage_shape;
    const auto slopes = image(w, h, four_halves, "slopes");
    const auto blurred = image(w, h, four_halves);
    const auto smooth = image(w, h, four_halves, "smooth");
    std::array<image_t, 2> rims {image(quarter_w, quarter_h, four_halves, "rims"), image(quarter_w, quarter_h, four_halves)};
    add(shape_slopes, plain, {kept.srv.Get(), state}, {slopes.uav.Get()}, groups(w), groups(h));
    add(shape_blur, grid(constants(full, {}, 0u, 0u)), {nullptr, nullptr, slopes.srv.Get()}, {blurred.uav.Get()}, groups(w), groups(h));
    add(shape_blur, grid(constants(full, {}, 0u, 1u)), {nullptr, nullptr, blurred.srv.Get()}, {smooth.uav.Get()}, groups(w), groups(h));
    add(shape_rims, grid(constants(quarter)), {nullptr, nullptr, slopes.srv.Get()}, {rims[0].uav.Get()}, groups(quarter_w), groups(quarter_h));
    for (UINT mode = 0u; mode < 4u; ++mode) {
      add(shape_spread, grid(constants(quarter, {}, 0u, mode)), {nullptr, nullptr, nullptr, nullptr, rims[mode & 1u].srv.Get()},
          {rims[(mode + 1u) & 1u].uav.Get()}, groups(quarter_w), groups(quarter_h));
    }

    // Solves an equation from nothing: coarsest grid first, then finer and finer, then `extra` rounds.
    struct solver_t {
      program_e relax, residual, restrict_, restrict_wish, small, pair;
      std::vector<level_t> levels;
      std::vector<ID3D11ShaderResourceView *> links;
      std::vector<image_t> wish, start, x, left;
      std::vector<grid_constants_t> sizes;
    };
    const auto solve = [&](const solver_t &solver, UINT extra = 0u) {
      const auto last = solver.levels.size() - 1u;
      const auto buffer = [&](std::size_t level, UINT parity, UINT mode) {
        auto values = solver.sizes[level];
        values.parity = parity;
        values.mode = mode;
        return grid(values);
      };
      const auto relax = [&](std::size_t level, ID3D11ShaderResourceView *wish, UINT parity, UINT mode) {
        const auto size = solver.levels[level];
        add(solver.relax, buffer(level, parity, mode), {solver.links[level], wish, mode >= 2u ? solver.x[level + 1u].srv.Get() : nullptr},
            {solver.x[level].uav.Get()}, groups(half(size.width)), groups(size.height));
      };
      const auto small = [&](ID3D11ShaderResourceView *wish) {
        add(solver.small, buffer(last, 0u, 0u), {solver.links[last], wish}, {solver.x[last].uav.Get()}, 1u, 1u);
      };
      const auto round = [&](std::size_t from, ID3D11ShaderResourceView *wish, UINT start) {
        std::vector<ID3D11ShaderResourceView *> wishes(solver.levels.size(), nullptr);
        for (std::size_t level = from; level + 1u < last; ++level) {
          wishes[level] = wish;
          const auto size = solver.levels[level], next = solver.levels[level + 1u];
          relax(level, wish, 0u, level == from ? start : 1u);
          relax(level, wish, 1u, 0u);
          add(solver.residual, buffer(level, 0u, 0u), {solver.links[level], wish}, {solver.x[level].uav.Get(), solver.left[level].uav.Get()},
              groups(half(size.width)), groups(size.height));
          add(solver.restrict_, buffer(level, 0u, 0u), {nullptr, nullptr, nullptr, solver.left[level].srv.Get()},
              {nullptr, solver.wish[level + 1u].uav.Get()}, groups(next.width), groups(next.height));
          wish = solver.wish[level + 1u].srv.Get();
        }
        const auto pair = last - 1u;
        add(solver.pair, buffer(pair, 0u, pair == from ? start : 1u),
            {solver.links[pair], wish, pair == from && start >= 2u ? solver.x[last].srv.Get() : nullptr, nullptr, solver.links[last]}, {solver.x[pair].uav.Get()}, 1u, 1u);
        for (std::size_t level = pair; level-- > from;) {
          relax(level, wishes[level], 1u, 2u);
          relax(level, wishes[level], 0u, 0u);
        }
      };
      auto *const wish = solver.wish[0].srv.Get();
      if (last == 0u) {
        small(wish);
        return;
      }
      for (std::size_t level = 0u; level < last; ++level) {
        const auto next = solver.levels[level + 1u];
        add(solver.restrict_wish, buffer(level, 0u, 0u), {nullptr, level ? solver.start[level].srv.Get() : wish},
            {nullptr, solver.start[level + 1u].uav.Get()}, groups(next.width), groups(next.height));
      }
      small(solver.start[last].srv.Get());
      for (std::size_t level = last; level-- > 0u;) {
        round(level, level ? solver.start[level].srv.Get() : wish, 3u);
      }
      for (UINT turn = 0u; turn < extra; ++turn) {
        round(0u, wish, 0u);
      }
    };
    const auto prepare = [&](solver_t &solver, std::string_view answer, std::string_view wish) {
      for (std::size_t level = 0u; level < solver.levels.size(); ++level) {
        const auto size = solver.levels[level];
        solver.wish.push_back(image(size.width, size.height, number, level ? std::string_view {} : wish));
        solver.start.push_back(level ? image(size.width, size.height, number) : image_t {});
        solver.x.push_back(image(size.width, size.height, number, level ? std::string_view {} : answer));
        solver.left.push_back(level + 1u < solver.levels.size() ? image(half(size.width), size.height, number) : image_t {});
        solver.sizes.push_back(constants(size, level + 1u < solver.levels.size() ? solver.levels[level + 1u] : level_t {}));
      }
    };

    solver_t shapes {shape_relax, shape_residual, shape_restrict, shape_restrict_wish, shape_small, shape_pair, levels_from(w, h)};
    prepare(shapes, "shapes", "shape_wish");
    {
      plain_links_t across {1.0, 1.0}, down {1.0, 1.0};
      plain_shares_t rows {1.0, 1.0}, columns {1.0, 1.0};
      std::vector<image_t> ties;
      for (std::size_t level = 0u; level < shapes.levels.size(); ++level) {
        const auto size = shapes.levels[level];
        auto &values = shapes.sizes[level];
        values.across[0] = static_cast<float>(across.inside);
        values.across[1] = static_cast<float>(across.last);
        values.across[2] = static_cast<float>(rows.inside);
        values.across[3] = static_cast<float>(rows.last);
        values.down[0] = static_cast<float>(down.inside);
        values.down[1] = static_cast<float>(down.last);
        values.down[2] = static_cast<float>(columns.inside);
        values.down[3] = static_cast<float>(columns.last);
        across = coarser(across, size.width);
        down = coarser(down, size.height);
        rows = coarser_share(rows, size.height);
        columns = coarser_share(columns, size.width);
        if (level) {
          std::ranges::copy(values.across, shapes.sizes[level - 1u].coarse_across);
          std::ranges::copy(values.down, shapes.sizes[level - 1u].coarse_down);
        }
        ties.push_back(image(size.width, size.height, number, level ? std::string_view {} : std::string_view {"shape_hold"}));
        shapes.links.push_back(ties.back().srv.Get());
      }
      add(shape_wish, grid(constants(quarter)), {nullptr, nullptr, slopes.srv.Get(), smooth.srv.Get(), rims[0].srv.Get()},
          {nullptr, shapes.wish[0].uav.Get(), ties[0].uav.Get()}, groups(w), groups(h));
      for (std::size_t level = 0u; level + 1u < shapes.levels.size(); ++level) {
        const auto next = shapes.levels[level + 1u];
        add(shape_coarsen, grid(shapes.sizes[level]), {ties[level].srv.Get()}, {nullptr, ties[level + 1u].uav.Get()}, groups(next.width), groups(next.height));
      }
    }
    solve(shapes);

    // From here on the strength counts: these passes also run when only the setting has changed.
    runs = runs_e::also_new_setting;
    const auto shift = image(w, h, number, "shift");
    add(shape_depth, plain, {kept.srv.Get(), state, nullptr, nullptr, nullptr, shapes.x[0].srv.Get()}, {nullptr, shift.uav.Get()}, groups(w), groups(h));

    // --- limit ---
    stage = stage_limit;
    const auto base = image(area.field_width, area.field_height, number, "base");
    add(limit, plain, {shift.srv.Get(), state}, {base.uav.Get(), nearest_.uav.Get()}, area.field_width, 1u);

    // --- pull ---
    stage = stage_pull;
    const auto gaps = image(w, h, number, "gaps");
    const level_t second {half(w), half(h)}, third {half(half(w)), half(half(h))};
    const std::array<image_t, 3> sides {image(2u, h, number, "sides"), image(2u, second.height, number), image(2u, third.height, number)};
    const std::array<image_t, 3> equation {image(w, h, four_numbers, "equation"), image(second.width, second.height, four_numbers),
                                           image(third.width, third.height, four_numbers, "equation4")};
    auto *const base_srv = base.srv.Get();
    auto *const nearest = nearest_.srv.Get();
    add(pull_gaps, plain, {base_srv, state, nearest}, {nullptr, nullptr, gaps.uav.Get()}, h, 1u);
    add(pull_sides, plain, {base_srv, state, nearest}, {nullptr, nullptr, sides[0].uav.Get()}, 2u, 1u);
    add(pull_equation, plain, {base_srv, state, nearest, gaps.srv.Get()}, {nullptr, equation[0].uav.Get()}, groups(w), groups(h));
    add(pull_coarser, grid(constants(full, second)), {nullptr, nullptr, nullptr, nullptr, sides[0].srv.Get(), equation[0].srv.Get()},
        {nullptr, equation[1].uav.Get(), sides[1].uav.Get()}, groups(second.width), groups(second.height));
    add(pull_coarser, grid(constants(second, third)), {nullptr, nullptr, nullptr, nullptr, sides[1].srv.Get(), equation[1].srv.Get()},
        {nullptr, equation[2].uav.Get(), sides[2].uav.Get()}, groups(third.width), groups(third.height));

    const auto levels = levels_from(third.width, third.height);
    const auto last = levels.size() - 1u;
    std::vector<image_t> links, wishes, answers;
    for (std::size_t level = 0u; level < levels.size(); ++level) {
      links.push_back(image(levels[level].width, levels[level].height, four_numbers));
      wishes.push_back(image(levels[level].width, levels[level].height, number));
      answers.push_back(image(levels[level].width, levels[level].height, number, level ? std::string_view {} : std::string_view {"pull4"}));
    }
    const auto pull_grid = [&](std::size_t level, UINT parity = 0u, UINT mode = 0u) {
      return grid(constants(levels[level], level < last ? levels[level + 1u] : level_t {}, parity, mode));
    };
    const auto relax = [&](std::size_t level, UINT parity, UINT mode) {
      add(pull_relax, pull_grid(level, parity, mode),
          {nullptr, nullptr, nullptr, nullptr, nullptr, links[level].srv.Get(), nullptr, wishes[level].srv.Get(), mode == 2u ? answers[level + 1u].srv.Get() : nullptr},
          {answers[level].uav.Get()}, groups(half(levels[level].width)), groups(levels[level].height));
    };
    const auto join = [&](std::size_t from) {
      for (std::size_t level = from; level < last; ++level) {
        add(pull_add, pull_grid(level), {nullptr, nullptr, nullptr, nullptr, nullptr, links[level].srv.Get()}, {nullptr, links[level + 1u].uav.Get()},
            groups(levels[level + 1u].width), groups(levels[level + 1u].height));
      }
    };
    const auto small = [&] {
      add(pull_small, pull_grid(last), {nullptr, nullptr, nullptr, nullptr, nullptr, links[last].srv.Get(), nullptr, wishes[last].srv.Get()},
          {answers[last].uav.Get()}, 1u, 1u);
    };
    const auto round = [&](std::size_t from) {
      if (last == 0u) {
        small();
        return;
      }
      for (std::size_t level = from; level + 1u < last; ++level) {
        for (UINT smoothing = 0u; smoothing < pull_smoothings; ++smoothing) {
          relax(level, 0u, level > from && !smoothing ? 1u : 0u);
          relax(level, 1u, 0u);
        }
        add(pull_rest, pull_grid(level), {nullptr, nullptr, nullptr, nullptr, nullptr, links[level].srv.Get(), nullptr, wishes[level].srv.Get()},
            {answers[level].uav.Get(), nullptr, wishes[level + 1u].uav.Get()}, groups(levels[level + 1u].width), groups(levels[level + 1u].height));
      }
      const auto pair = last - 1u;
      add(pull_pair, pull_grid(pair, 0u, pair > from ? 1u : 0u),
          {nullptr, nullptr, nullptr, nullptr, nullptr, links[pair].srv.Get(), links[last].srv.Get(), wishes[pair].srv.Get()}, {answers[pair].uav.Get()}, 1u, 1u);
      for (std::size_t level = pair; level-- > from;) {
        for (UINT smoothing = 0u; smoothing < pull_smoothings; ++smoothing) {
          relax(level, 1u, smoothing ? 0u : 2u);
          relax(level, 0u, 0u);
        }
      }
    };

    // The coarsest grid is solved to the end, then finer and finer ones. The first link of each grid
    // is the grid's own, so nothing leaks across an outline on the way.
    std::vector<image_t> equations {equation[2]}, edges {sides[2]};
    for (std::size_t level = 0u; level < last; ++level) {
      const auto next = levels[level + 1u];
      equations.push_back(image(next.width, next.height, four_numbers));
      edges.push_back(image(2u, next.height, number));
      add(pull_coarser, pull_grid(level), {nullptr, nullptr, nullptr, nullptr, edges[level].srv.Get(), equations[level].srv.Get()},
          {nullptr, equations[level + 1u].uav.Get(), edges[level + 1u].uav.Get()}, groups(next.width), groups(next.height));
    }
    // An answer decides which outline links hold on a grid: the coarser grid's, which this grid then
    // starts from, or this grid's own. Without one all of them hold.
    const auto decide = [&](std::size_t level, const image_t *answer) {
      const bool own = answer == &answers[level];
      add(pull_system, pull_grid(level, 0u, !answer ? 1u : own ? 2u : 0u),
          {nullptr, nullptr, nullptr, nullptr, edges[level].srv.Get(), equations[level].srv.Get(), nullptr, nullptr, answer ? answer->srv.Get() : nullptr},
          {answer && !own ? answers[level].uav.Get() : nullptr, links[level].uav.Get(), wishes[level].uav.Get()},
          groups(levels[level].width), groups(levels[level].height));
      join(level);
    };
    decide(last, nullptr);
    small();
    for (std::size_t level = last; level-- > 0u;) {
      decide(level, &answers[level + 1u]);
      round(level);
    }
    for (UINT turn = 1u; turn < pull_rounds; ++turn) {
      decide(0u, &answers[0]);
      round(0u);
    }
    // What is used of an answer on this grid: it follows the answer without its tremble.
    const auto steadied = [&](const image_t &answer) {
      const auto wide = image(groups(quarter.width), groups(quarter.height), number);
      const auto steady = image(quarter.width, quarter.height, number);
      add(pull_wide, grid(constants(quarter)), {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, steady.srv.Get(), answer.srv.Get()},
          {nullptr, nullptr, wide.uav.Get()}, groups(wide.width), groups(wide.height));
      add(pull_steady, grid(constants(quarter)), {nullptr, state, nullptr, nullptr, nullptr, nullptr, nullptr, wide.srv.Get(), answer.srv.Get()},
          {steady.uav.Get()}, groups(quarter.width), groups(quarter.height));
      return steady;
    };
    // The finer grids start from it.
    const auto steady = steadied(answers[0]);
    const std::array<image_t, 2> system {image(w, h, four_numbers), image(second.width, second.height, four_numbers)};
    const std::array<image_t, 2> finer {image(w, h, number, "pull"), image(second.width, second.height, number, "pull2")};
    for (std::size_t level = finer.size(); level-- > 0u;) {
      const auto size = level ? second : full;
      const auto &coarser = level ? steady : finer[1];
      add(pull_finish, grid(constants(size)),
          {nullptr, nullptr, nullptr, nullptr, sides[level].srv.Get(), equation[level].srv.Get(), nullptr, nullptr, coarser.srv.Get()},
          {finer[level].uav.Get(), system[level].uav.Get()}, groups(size.width), groups(size.height));
      for (UINT sweep = 1u; sweep <= pull_sweeps[level]; ++sweep) {
        for (const UINT parity : {1u, 0u}) {
          add(pull_sweep, grid(constants(size, {}, parity, sweep == pull_sweeps[level] ? 1u : 0u)),
              {nullptr, nullptr, nullptr, nullptr, nullptr, system[level].srv.Get()}, {finer[level].uav.Get()}, groups(half(size.width)), groups(size.height));
        }
      }
    }
    const auto &pull = finer[0];

    // --- height ---
    stage = stage_height;
    const auto pooled = image(quarter_w, quarter_h, two_numbers);
    solver_t growth {height_relax, height_residual, height_restrict, height_restrict_wish, height_small, height_pair, levels_from(quarter_w, quarter_h)};
    prepare(growth, "growth", "height_wish");
    {
      std::vector<image_t> raw, ready;
      for (std::size_t level = 0u; level < growth.levels.size(); ++level) {
        const auto size = growth.levels[level];
        raw.push_back(level ? image(size.width, size.height, four_numbers) : image_t {});
        ready.push_back(image(size.width, size.height, four_numbers));
        growth.links.push_back(ready.back().srv.Get());
      }
      add(height_pool, grid(constants(quarter)), {base_srv, state, nearest}, {pooled.uav.Get()}, groups(quarter_w), groups(quarter_h));
      add(height_links, grid(constants(quarter)), {nullptr, nullptr, nullptr, pooled.srv.Get()}, {nullptr, ready[0].uav.Get(), growth.wish[0].uav.Get()},
          groups(quarter_w), groups(quarter_h));
      for (std::size_t level = 0u; level + 1u < growth.levels.size(); ++level) {
        const auto next = growth.levels[level + 1u];
        add(height_coarsen, grid(growth.sizes[level]), {(level ? raw[level] : ready[0]).srv.Get()}, {nullptr, nullptr, raw[level + 1u].uav.Get()},
            groups(next.width), groups(next.height));
        add(height_inverse, grid(growth.sizes[level + 1u]), {raw[level + 1u].srv.Get()}, {nullptr, nullptr, ready[level + 1u].uav.Get()},
            groups(next.width), groups(next.height));
      }
    }
    solve(growth, extra_height_rounds);
    const auto steady_growth = steadied(growth.x[0]);
    const auto rows = image(quarter_w, quarter_h, number, "rows");
    add(height_rows, grid(constants(quarter)), {nullptr, nullptr, nullptr, nullptr, steady_growth.srv.Get()}, {nullptr, nullptr, rows.uav.Get()},
        groups(quarter_w), groups(quarter_h));

    // --- eyes ---
    stage = stage_eyes;
    const auto both = image(area.field_width, 2u * area.field_height, number, "eyes");
    add(eyes, plain, {base_srv, pull.srv.Get(), rows.srv.Get()}, {both.uav.Get()}, area.field_height, 1u);
    add(plan_done, plain, {}, {nullptr, nullptr, nullptr, state_.uav.Get(), nearest_.uav.Get()}, 1u, 1u);

    // Sizes for the passes that the GPU decides on. An empty entry is never dispatched.
    if (failed_ || points > cut_point_limit || passes_.size() > pass_limit) {
      passes_.clear();
      return false;
    }
    std::vector<std::array<UINT, 4>> sizes(pass_limit);
    for (std::size_t index = 0u; index < passes_.size(); ++index) {
      sizes[index] = {passes_[index].x, passes_[index].y, static_cast<UINT>(passes_[index].runs), 0u};
    }
    context->UpdateSubresource(sizes_.buffer.Get(), 0u, nullptr, sizes.data(), 0u, 0u);

    outputs_ = {state, base_srv, both.srv.Get(), rows.srv.Get(), pull.srv.Get(), steady_growth.srv.Get()};
    area_ = area;
    reset(context);
    return true;
  }

  bool chain_t::record(ID3D11DeviceContext *context, const picture_t &picture, const decision_t *decision, std::span<ID3D11Query *const> marks) {
    if (passes_.empty() || !picture.raw_depth || !picture.model_input || (decision && (!decision->infer || !decision->remap))) {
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
      picture.window,
      {},
    };
    context->UpdateSubresource(picture_constants_.Get(), 0u, nullptr, &constants, 0u, 0u);
    context->CSSetConstantBuffers(0u, 1u, picture_constants_.GetAddressOf());
    context->CSSetSamplers(0u, 1u, linear_.GetAddressOf());

    // Binding a texture for writing takes it off the reading slots by itself. So the outputs are
    // always bound first, and nothing has to be cleared between the passes.
    if (decision) {
      auto *const mode = grid(grid_constants_t {.mode = decision->new_setting ? 1u : 0u});
      ID3D11UnorderedAccessView *const outputs[] {dispatches_uav_.Get(), decision->infer, decision->remap, nullptr, nullptr};
      ID3D11ShaderResourceView *const inputs[] {sizes_.srv.Get()};
      context->CSSetUnorderedAccessViews(0u, output_slots, outputs, nullptr);
      context->CSSetShaderResources(0u, 1u, inputs);
      context->CSSetConstantBuffers(1u, 1u, &mode);
      context->CSSetShader(shaders_[plan_dispatch].Get(), nullptr, 0u);
      context->Dispatch(groups(pass_limit, 64u), 1u, 1u);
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
