/**
 * @file src/host_sbs/eye_field.h
 * @brief The two fields the renderer looks a picture up through, carried by their Base field.
 *
 * The producer attaches them to the Base field's shader resource view as private data, so every
 * holder of the Base view (live, queued and harness routes) reaches the same companions without a
 * second publication path. A Base view without both companions renders flat.
 */
#pragma once

// platform includes
#include <d3d11.h>
#include <wrl/client.h>

namespace models::host_sbs_eye_field {

  /** Private-data keys of the companion views on the Base view. */
  inline constexpr GUID eyes_private_data {
    0x6f4d2a51,
    0x93c7,
    0x4e0b,
    {0xa1, 0x5e, 0x2b, 0x7c, 0x44, 0x9d, 0x30, 0xe8}
  };
  inline constexpr GUID rows_private_data {
    0x2be1c0f4,
    0x5a36,
    0x4d92,
    {0x8f, 0x07, 0xd1, 0x63, 0x9c, 0x5e, 0xb8, 0x14}
  };

  /** Shader slots of `ShownRows` and `EyeShifts` in include/sbs_reprojection_v2_common.hlsl. */
  inline constexpr UINT rows_pixel_slot = 14u;
  inline constexpr UINT eyes_pixel_slot = 15u;

  struct companions_t {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> eyes;  ///< both eyes' fields, the left one above the right one
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> rows;  ///< which row of the picture is shown, minus the row itself

    explicit operator bool() const noexcept {
      return eyes && rows;
    }
  };

  /** Attach both companions, or detach them with nulls. The Base view keeps one reference to each. */
  inline bool attach(ID3D11ShaderResourceView *base, ID3D11ShaderResourceView *eyes, ID3D11ShaderResourceView *rows) noexcept {
    return base && !eyes == !rows &&
           SUCCEEDED(base->SetPrivateDataInterface(eyes_private_data, eyes)) &&
           SUCCEEDED(base->SetPrivateDataInterface(rows_private_data, rows));
  }

  /** The companions of this Base view; both are null where one is missing. */
  inline companions_t companions(ID3D11ShaderResourceView *base) noexcept {
    const auto read = [base](const GUID &key) {
      Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
      IUnknown *raw = nullptr;
      UINT size = sizeof(raw);
      if (base && SUCCEEDED(base->GetPrivateData(key, &size, &raw)) && raw) {
        // GetPrivateData returns an interface with one added reference.
        Microsoft::WRL::ComPtr<IUnknown> owned;
        owned.Attach(raw);
        owned.As(&view);
      }
      return view;
    };
    companions_t result {read(eyes_private_data), read(rows_private_data)};
    return result ? result : companions_t {};
  }

}  // namespace models::host_sbs_eye_field
