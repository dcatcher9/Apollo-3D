// SPDX-License-Identifier: GPL-3.0-only
// The effect the GPU tests boot ReShade with (README, GPU tests). A fixture waits until ReShade has
// compiled and run this technique, which it finds by its file's and technique's name; most then
// remove the effect, because native Game 3D needs none. It leaves the game's picture alone.
//
// The external SunshineGame3D.fx of the same name is another file: only the parity render, which
// compares the native renderer with it, needs that one (SUNSHINE_GAME3D_FROZEN_SHADERS).

// The add-on's DEPTH binding, the product feature that lets other effects read the selected depth:
// reshade_depth_selection_runtime_test's --depth-binding-only reads these two and LinearDepthTex.
uniform bool Sunshine_DepthReady < source = "bufready_depth"; >;
texture DepthBufferTex : DEPTH;
sampler DepthBuffer { Texture = DepthBufferTex; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

// The bound depth, linearized for reversed Z with near/far .125/40, as that fixture's
// projected_pattern projects the depth it drew.
texture LinearDepthTex { Width = BUFFER_WIDTH; Height = BUFFER_HEIGHT; Format = R32F; };

void FullscreenVS(uint id : SV_VertexID, out float4 position : SV_Position, out float2 uv : TEXCOORD)
{
  uv = float2((id << 1) & 2, id & 2);
  position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

float LinearDepthPS(float4 position : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
  return 1.0 / (1.0 + 319.0 * tex2Dlod(DepthBuffer, float4(uv, 0, 0)).x);
}

technique SunshineGame3D
{
  pass
  {
    VertexShader = FullscreenVS;
    PixelShader = LinearDepthPS;
    RenderTarget = LinearDepthTex;
  }
}
