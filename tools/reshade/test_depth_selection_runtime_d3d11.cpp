// SPDX-License-Identifier: GPL-3.0-only
// Generic depth's own selection on Direct3D 11, from the game's draws to the
// depth native Game 3D renders with: one scene drawn on the immediate context
// and one drawn by a deferred command list, through the official runtime.
// DEPTH is never injected.
#include "test_depth3d_runtime.cpp"
#include "game3d_test_render.h"
#include <d3dcompiler.h>

namespace {
  struct selection_fixture_t : fixture_t {
    com_ptr<ID3D11DeviceContext> deferred;
    com_ptr<ID3D11VertexShader> vertex_shader;
    com_ptr<ID3D11PixelShader> depth_shader;
    com_ptr<ID3D11Buffer> depth_constants;
    com_ptr<ID3D11DepthStencilState> depth_state;
    com_ptr<ID3D11RasterizerState> raster_state;
    // The game's scene depth, and the context its frame is drawn on.
    com_ptr<ID3D11Texture2D> scene;
    com_ptr<ID3D11DepthStencilView> scene_view;
    ID3D11DeviceContext *drawn_on = nullptr;
    // Every frame draws its own depth, so a copy of an earlier frame differs.
    unsigned presents = 0;
    float base = 0;
    // What the latest Present selected, and what native Game 3D rendered with
    // (SunshineDepthTestGenericSelection and SunshineGame3DTestLastRender,
    // game3d_test_render.h).
    BOOL (*query_selection)(api::effect_runtime *, sunshine_game3d::test::generic_selection *) = nullptr;
    BOOL (*query_render)(api::effect_runtime *, sunshine_game3d::test::last_render *) = nullptr;
    sunshine_game3d::test::generic_selection selection {};
    sunshine_game3d::test::last_render render {};

    void create_pipeline() {
      const char *shader = R"(
cbuffer Frame : register(b0) { float base; };
void vs(uint id : SV_VertexID, out float4 position : SV_Position, out float2 uv : TEXCOORD) {
  uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float ps(float4 position : SV_Position, float2 uv : TEXCOORD) : SV_Depth {
  return base + 0.02 * uv.x + 0.015 * uv.y;
})";
      com_ptr<ID3DBlob> vs, ps, errors;
      checked(D3DCompile(shader, std::strlen(shader), nullptr, nullptr, nullptr, "vs", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, vs.put(), errors.put()), "Compile the game's vertex shader");
      checked(D3DCompile(shader, std::strlen(shader), nullptr, nullptr, nullptr, "ps", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ps.put(), errors.put()), "Compile the game's depth shader");
      checked(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, vertex_shader.put()), "Create the game's vertex shader");
      checked(device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, depth_shader.put()), "Create the game's depth shader");
      D3D11_BUFFER_DESC constants {};
      constants.ByteWidth = 16;
      constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      checked(device->CreateBuffer(&constants, nullptr, depth_constants.put()), "Create the game's depth constants");
      D3D11_DEPTH_STENCIL_DESC depth_test {};
      depth_test.DepthEnable = TRUE;
      depth_test.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
      depth_test.DepthFunc = D3D11_COMPARISON_GREATER; // Reversed Z, as its clear to 0.
      checked(device->CreateDepthStencilState(&depth_test, depth_state.put()), "Create the game's depth test");
      D3D11_RASTERIZER_DESC raster {};
      raster.FillMode = D3D11_FILL_SOLID;
      raster.CullMode = D3D11_CULL_NONE;
      raster.DepthClipEnable = TRUE;
      checked(device->CreateRasterizerState(&raster, raster_state.put()), "Create the game's rasterizer state");
      checked(device->CreateDeferredContext(0, deferred.put()), "Create the game's deferred context");
    }

    // The game (re)creates its scene depth and draws it on these commands from now on.
    void create_scene(ID3D11DeviceContext *commands, DXGI_FORMAT format, DXGI_FORMAT view_format) {
      D3D11_TEXTURE2D_DESC desc {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = format;
      // A typeless one is for a game whose shaders read its depth too.
      desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | (view_format != format ? D3D11_BIND_SHADER_RESOURCE : 0);
      checked(device->CreateTexture2D(&desc, nullptr, scene.put()), "Create the game's depth texture");
      D3D11_DEPTH_STENCIL_VIEW_DESC view {};
      view.Format = view_format;
      view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
      checked(device->CreateDepthStencilView(scene.p, &view, scene_view.put()), "Create the game's depth view");
      drawn_on = commands;
    }

    // One frame of the game: its scene's clear and one full-view draw, then
    // its picture and its Present.
    void step() {
      base = .01f + .0005f * (++presents % 8);
      const float constants[4] {base, 0, 0, 0};
      context->UpdateSubresource(depth_constants.p, 0, nullptr, constants, 0, 0);
      const D3D11_VIEWPORT viewport {0, 0, float(width), float(height), 0, 1};
      drawn_on->OMSetRenderTargets(0, nullptr, scene_view.p);
      drawn_on->ClearDepthStencilView(scene_view.p, D3D11_CLEAR_DEPTH, 0, 0);
      drawn_on->OMSetDepthStencilState(depth_state.p, 0);
      drawn_on->RSSetState(raster_state.p);
      drawn_on->RSSetViewports(1, &viewport);
      drawn_on->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      drawn_on->VSSetShader(vertex_shader.p, nullptr, 0);
      drawn_on->PSSetShader(depth_shader.p, nullptr, 0);
      drawn_on->PSSetConstantBuffers(0, 1, &depth_constants.p);
      drawn_on->Draw(3, 0);
      drawn_on->OMSetRenderTargets(0, nullptr, nullptr);
      if (drawn_on == deferred.p) {
        com_ptr<ID3D11CommandList> list;
        checked(deferred->FinishCommandList(FALSE, list.put()), "Finish the game's command list");
        context->ExecuteCommandList(list.p, FALSE);
      }
      fixture_t::step();
      if (query_selection) {
        require(query_selection(observed.runtime, &selection), "The test add-on's Generic selection query failed");
        require(query_render(observed.runtime, &render), "The test add-on's last-render query failed");
      }
    }

    // The selected copy holds the depth this frame drew.
    bool copied_this_frame() {
      auto *const copy = reinterpret_cast<ID3D11Texture2D *>(selection.backup);
      D3D11_TEXTURE2D_DESC desc {};
      copy->GetDesc(&desc);
      require(desc.Width == width && desc.Height == height, "The selected depth copy differs from its allocation");
      const bool stencil = desc.Format == DXGI_FORMAT_R24G8_TYPELESS;
      require(stencil || desc.Format == DXGI_FORMAT_R32_TYPELESS, "The selected depth copy has an unexpected format");
      const auto pixels = read(copy);
      for (unsigned y = height / 4; y < height; y += height / 4) for (unsigned x = width / 5; x < width; x += width / 5) {
        std::uint32_t texel = 0;
        std::memcpy(&texel, pixels.data() + (size_t(y) * width + x) * sizeof(texel), sizeof(texel));
        float depth = 0;
        if (stencil) depth = float((texel & 0xffffff) / double(0xffffff));
        else std::memcpy(&depth, &texel, sizeof(depth));
        const float expected = base + .02f * (x + .5f) / width + .015f * (y + .5f) / height;
        if (!(std::abs(depth - expected) < 1e-4f)) return false;
      }
      return true;
    }

    // This Present selected the scene, copied the depth it drew and rendered
    // native Game 3D with that copy.
    bool shows_scene() {
      return selection.ready && !selection.held && selection.source == reinterpret_cast<std::uint64_t>(scene.p) &&
        copied_this_frame() && render.rendered && render.depth.ready && render.depth.resource.handle == selection.backup &&
        render.depth.width == width && render.depth.height == height && render.depth.x == 0 && render.depth.y == 0 &&
        render.depth.active_width == width && render.depth.active_height == height;
    }

    // The game's only scene must become the depth of the picture within the
    // bound and then stay so on every Present.
    void check_scene(const char *label) {
      const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(14);
      unsigned waited = 0, settled = 0;
      while (settled < 10) {
        if (std::chrono::steady_clock::now() > until) {
          std::fprintf(stderr, "Selection timeout: %s: selected %ux%u ready=%u held=%u, rendered=%u with depth=%u\n", label,
            unsigned(selection.width), unsigned(selection.height), unsigned(selection.ready), unsigned(selection.held),
            unsigned(render.rendered), unsigned(render.depth.ready));
          throw std::runtime_error("The game's drawn depth never became the depth of the picture");
        }
        step();
        ++waited;
        settled = shows_scene() ? settled + 1 : 0;
      }
      for (unsigned present = 0; present != 60; ++present) {
        step();
        require(shows_scene(), "A settled scene lost its own depth on a Present");
      }
      std::printf("PASS %s: its depth is the picture's after %u Presents and on each of the next 60\n", label, waited - settled);
    }

    void run_selection() {
      create_pipeline();
      create_scene(context.p, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_D32_FLOAT);
      const auto load_limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while (!observed.runtime && std::chrono::steady_clock::now() < load_limit) step();
      const HMODULE addon = GetModuleHandleW(L"SunshineSBSTest.addon64");
      require(observed.runtime && addon, "The official runtime did not load the test add-on; inspect the isolated ReShade.log");
      query_selection = reinterpret_cast<decltype(query_selection)>(GetProcAddress(addon, "SunshineDepthTestGenericSelection"));
      query_render = reinterpret_cast<decltype(query_render)>(GetProcAddress(addon, "SunshineGame3DTestLastRender"));
      require(query_selection && query_render, "The test add-on lacks its selection and last-render queries");
      // The game stays 2D while the renderer compiles its shaders.
      while (!render.sequence && std::chrono::steady_clock::now() < load_limit) step();
      require(render.sequence != 0, "Native Game 3D never rendered; its shaders did not finish compiling");

      check_scene("D32 scene drawn on the immediate context");
      create_scene(deferred.p, DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT);
      check_scene("typeless D24S8 scene drawn by a deferred command list");
    }
  };
}

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc != 5) {
    std::fputs("usage: depth_selection_runtime_d3d11 <official-ReShade64.dll> <bootShaders> <SunshineSBSTest.addon64> <isolated-output>\n", stderr);
    return 2;
  }
  std::thread([] { Sleep(120000); std::fputs("FAIL D3D11 selection runtime watchdog\n", stderr); TerminateProcess(GetCurrentProcess(), 124); }).detach();
  try {
    require(_putenv_s("SUNSHINE_DEPTH3D_EFFECT", "SunshineGame3D") == 0, "Could not select the boot effect");
    selection_fixture_t fixture;
    fixture.initialize(fs::absolute(argv[1]), fs::absolute(argv[2]), fs::absolute(argv[4]), 1, 0, fs::absolute(argv[3]));
    fixture.run_selection();
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
