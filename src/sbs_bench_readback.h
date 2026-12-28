/**
 * @file src/sbs_bench_readback.h
 * @brief Device-local staging caches for CPU inspection of SBS diagnostics.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include <d3d11.h>
#include <wrl/client.h>

namespace sbs_bench::readback {
  using Microsoft::WRL::ComPtr;

  template<class Resource>
  ComPtr<Resource> source_of(ID3D11ShaderResourceView *view) {
    ComPtr<ID3D11Resource> source;
    ComPtr<Resource> result;
    if (view) {
      view->GetResource(&source);
      if (source) {
        source.As(&result);
      }
    }
    return result;
  }

  inline bool compatible(const D3D11_TEXTURE2D_DESC &a, const D3D11_TEXTURE2D_DESC &b) {
    return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format &&
           a.MipLevels == b.MipLevels && a.ArraySize == b.ArraySize &&
           a.SampleDesc.Count == b.SampleDesc.Count && a.SampleDesc.Quality == b.SampleDesc.Quality;
  }

  inline bool compatible(const D3D11_BUFFER_DESC &a, const D3D11_BUFFER_DESC &b) {
    return a.ByteWidth == b.ByteWidth;
  }

  inline HRESULT create(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &desc, ID3D11Texture2D **texture) {
    return device->CreateTexture2D(&desc, nullptr, texture);
  }

  inline HRESULT create(ID3D11Device *device, D3D11_BUFFER_DESC desc, ID3D11Buffer **buffer) {
    desc.StructureByteStride = 0;
    return device->CreateBuffer(&desc, nullptr, buffer);
  }

  // Each cache belongs to one device. CopyResource returns void, so reject
  // incompatible destinations before issuing a copy that could silently fail.
  template<class Resource, class Desc>
  bool queue_copy(ID3D11Device *device, ID3D11DeviceContext *context,
                  Resource *source, Desc desc, ComPtr<Resource> &cache) {
    if (!device || !context || !source) {
      return false;
    }
    Desc previous {};
    if (cache) {
      cache->GetDesc(&previous);
    }
    if (!cache || !compatible(previous, desc)) {
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags = 0;
      ComPtr<Resource> replacement;
      if (FAILED(create(device, desc, replacement.GetAddressOf()))) {
        return false;
      }
      cache.Swap(replacement);
    }
    context->CopyResource(cache.Get(), source);
    return true;
  }

  // Release a successful map even on allocation or file I/O exceptions.
  class mapped_read_t: public D3D11_MAPPED_SUBRESOURCE {
  public:
    mapped_read_t(ID3D11DeviceContext *context, ID3D11Resource *resource, std::size_t row_bytes = 0):
        D3D11_MAPPED_SUBRESOURCE {},
        context_ {context} {
      if (context && resource && SUCCEEDED(context->Map(resource, 0, D3D11_MAP_READ, 0, this))) {
        resource_ = resource;
        if (!pData || RowPitch < row_bytes) {
          unmap();
        }
      }
    }

    mapped_read_t(const mapped_read_t &) = delete;
    mapped_read_t &operator=(const mapped_read_t &) = delete;

    ~mapped_read_t() {
      unmap();
    }

    explicit operator bool() const {
      return resource_ != nullptr;
    }

    void unmap() {
      if (resource_) {
        context_->Unmap(resource_, 0);
        resource_ = nullptr;
        pData = nullptr;
      }
    }

  private:
    ID3D11DeviceContext *context_;
    ID3D11Resource *resource_ = nullptr;
  };

  /** Bytes of one texel in the formats the harness reads, 0 for any other. */
  constexpr std::size_t texel_bytes(const DXGI_FORMAT format) {
    switch (format) {
      case DXGI_FORMAT_R8_UNORM:
        return 1u;
      case DXGI_FORMAT_R32_FLOAT:
      case DXGI_FORMAT_R32_UINT:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM:
        return 4u;
      case DXGI_FORMAT_R32G32_FLOAT:
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return 8u;
      default:
        return 0u;
    }
  }

  /** A single-level texture of this format as it is, its rows packed and its channels side by side
   * although a staging row may be padded. Empty when it cannot be read. */
  template<class Value>
  std::vector<Value> texels(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *source,
                            const DXGI_FORMAT format, ComPtr<ID3D11Texture2D> &cache) {
    D3D11_TEXTURE2D_DESC desc {};
    if (source) {
      source->GetDesc(&desc);
    }
    const std::size_t row_bytes = desc.Width * texel_bytes(format);
    if (!row_bytes || row_bytes % sizeof(Value) || desc.Format != format || desc.MipLevels != 1u ||
        desc.ArraySize != 1u || desc.SampleDesc.Count != 1u ||
        !queue_copy(device, context, source, desc, cache)) {
      return {};
    }
    const mapped_read_t mapped {context, cache.Get(), row_bytes};
    if (!mapped) {
      return {};
    }
    std::vector<Value> values(row_bytes / sizeof(Value) * desc.Height);
    for (std::size_t y = 0u; y < desc.Height; ++y) {
      std::memcpy(reinterpret_cast<std::uint8_t *>(values.data()) + y * row_bytes,
                  static_cast<const std::uint8_t *>(mapped.pData) + y * mapped.RowPitch, row_bytes);
    }
    return values;
  }

  template<class Value>
  std::vector<Value> texels(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11ShaderResourceView *view,
                            const DXGI_FORMAT format, ComPtr<ID3D11Texture2D> &cache) {
    return texels<Value>(device, context, source_of<ID3D11Texture2D>(view).Get(), format, cache);
  }

  /** Everything a buffer holds. Empty when it cannot be read. */
  template<class Value>
  std::vector<Value> contents(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Buffer *source,
                              ComPtr<ID3D11Buffer> &cache) {
    D3D11_BUFFER_DESC desc {};
    if (source) {
      source->GetDesc(&desc);
    }
    if (!desc.ByteWidth || desc.ByteWidth % sizeof(Value) || !queue_copy(device, context, source, desc, cache)) {
      return {};
    }
    const mapped_read_t mapped {context, cache.Get()};
    if (!mapped) {
      return {};
    }
    std::vector<Value> values(desc.ByteWidth / sizeof(Value));
    std::memcpy(values.data(), mapped.pData, desc.ByteWidth);
    return values;
  }

  /** The words of a buffer that holds exactly these. */
  template<std::size_t N>
  bool read_words(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Buffer *source,
                  ComPtr<ID3D11Buffer> &cache, std::array<std::uint32_t, N> &words) {
    const auto values = contents<std::uint32_t>(device, context, source, cache);
    if (values.size() != N) {
      return false;
    }
    std::copy_n(values.begin(), N, words.begin());
    return true;
  }
}  // namespace sbs_bench::readback
