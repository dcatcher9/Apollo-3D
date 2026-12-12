/**
 * @file src/sbs_bench_readback.h
 * @brief Device-local staging caches for CPU inspection of SBS diagnostics.
 */
#pragma once

#include <cstddef>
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
}  // namespace sbs_bench::readback
