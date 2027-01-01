#pragma once

#include "cuda_driver_api.h"
#include "tensorrt_engine_pool.h"
#include "video_depth_estimator.h"

#include <fstream>
#include "crypto.h"

namespace models {
  // Per-estimator, per-stream state. All work is gated by the DAV2 admission fence.
  class focus_rvm_t {
    template<class T> using ptr = Microsoft::WRL::ComPtr<T>;
    static constexpr UINT side = 640;
    static constexpr UINT pixels = side * side;
    static constexpr UINT thumb_bytes = 3 * 16 * 16 * sizeof(float);
    static constexpr UINT state_bytes = (4 + 2 + 1) * pixels * 4 + pixels * 2;
    static constexpr UINT bank_bytes = state_bytes + thumb_bytes;
    tensorrt_engine_pool::TrtUniquePtr<nvinfer1::IRuntime> runtime;
    tensorrt_engine_pool::TrtUniquePtr<nvinfer1::ICudaEngine> engine;
    tensorrt_engine_pool::TrtUniquePtr<nvinfer1::IExecutionContext> execution;
    ptr<ID3D11ComputeShader> preprocess;
    ptr<ID3D11Buffer> input, output, published, constants;
    ptr<ID3D11UnorderedAccessView> input_view;
    ptr<ID3D11ShaderResourceView> published_view;
    CUdeviceptr history = 0;
    depth_input_domain_tracker_t domain;
    depth_input_region_t prepared_region {};
    UINT bank = 0, width = 0, height = 0;
    bool reset = true, valid = false, ready = false;
    bool published_current = false;
    using clear_fn = CUresult(__stdcall *)(CUdeviceptr, unsigned char, size_t, CUstream);
    clear_fn clear = nullptr;

    // One private branch per estimator. The parent still owns mapping,
    // unmapping, and the only admission/completion fence for the frame.
    using wait_fn = CUresult(__stdcall *)(CUstream, CUevent, unsigned);
    wait_fn wait_event = nullptr;
    CUstream worker = nullptr;
    CUevent inputs_ready = nullptr, inference_done = nullptr;
    bool joined = true;

  public:
    CUgraphicsResource in_res = nullptr, out_res = nullptr;

    bool available() const { return ready; }

    bool can_retain(const depth_input_region_t &roi, input_color_space color) const {
      // same_analysis_domain alone permits a translated crop.
      return ready && valid && published_current && joined && !reset && prepared_region == roi &&
             domain.matches_analysis_domain(roi, color);
    }

    // The estimator build worker owns the new model exclusively. Deserializing
    // an engine can take hundreds of milliseconds. No D3D interop on this path.
    bool prepare_model(const std::filesystem::path &assets) {
      if (runtime || engine || execution) return false;
      std::ifstream file(assets / "focus_rvm_v2.engine", std::ios::binary | std::ios::ate);
      if (!file || file.tellg() <= 0 || file.tellg() > 256 * 1024 * 1024) return false;
      std::vector<char> bytes(static_cast<size_t>(file.tellg()));
      if (!file.seekg(0).read(bytes.data(), bytes.size())) return false;
      std::ifstream manifest(assets / "focus_rvm_v2.sha256", std::ios::binary);
      crypto::sha256_t expected {};
      if (!manifest.read(reinterpret_cast<char *>(expected.data()), expected.size()) ||
          expected != crypto::hash(std::string_view(bytes.data(), bytes.size()))) return false;
      runtime.reset(nvinfer1::createInferRuntime(tensorrt_engine_pool::gLogger));
      if (!runtime) return false;
      engine.reset(runtime->deserializeCudaEngine(bytes.data(), bytes.size()));
      if (!engine || engine->getNbIOTensors() != 12) return false;
      using mode = nvinfer1::TensorIOMode;
      for (const char *name : {"src", "r1i", "r2i", "r3i", "r4i", "previous",
                               "ab", "r1o", "r2o", "r3o", "r4o", "current"}) {
        const bool input_tensor = name[0] == 's' || name[0] == 'p' || (name[0] == 'r' && name[2] == 'i');
        if (engine->getTensorIOMode(name) != (input_tensor ? mode::kINPUT : mode::kOUTPUT) ||
            engine->getTensorLocation(name) != nvinfer1::TensorLocation::kDEVICE ||
            engine->getTensorDataType(name) != nvinfer1::DataType::kFLOAT ||
            engine->getTensorFormat(name) != nvinfer1::TensorFormat::kLINEAR) return false;
      }
      execution.reset(engine->createExecutionContext());
      return execution != nullptr;
    }

    // The render owner alone can register D3D resources. Never fall back to
    // loading the engine here, even if preparation failed or was skipped.
    bool initialize(ID3D11Device *device, ID3D11ComputeShader *shader, cuda_driver_api &cuda) {
      if (!shader || !execution || preprocess) return false;
      clear = reinterpret_cast<clear_fn>(GetProcAddress(GetModuleHandleW(L"nvcuda.dll"), "cuMemsetD8Async"));
      if (!clear) return false;
      preprocess = shader;
      D3D11_BUFFER_DESC desc {};
      desc.ByteWidth = 32;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &constants))) return false;
      desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      desc.StructureByteStride = sizeof(float);
      desc.ByteWidth = 3 * pixels * sizeof(float);
      desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
      if (FAILED(device->CreateBuffer(&desc, nullptr, &input)) ||
          FAILED(device->CreateUnorderedAccessView(input.Get(), nullptr, &input_view))) return false;
      desc.ByteWidth = 8 * pixels * sizeof(float);
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      ready = SUCCEEDED(device->CreateBuffer(&desc, nullptr, &output)) &&
              SUCCEEDED(device->CreateBuffer(&desc, nullptr, &published)) &&
              SUCCEEDED(device->CreateShaderResourceView(published.Get(), nullptr, &published_view)) &&
              cuda.cuMemAlloc(&history, bank_bytes * 2) == CUDA_SUCCESS &&
              cuda.cuGraphicsD3D11RegisterResource(&in_res, input.Get(), 0) == CUDA_SUCCESS &&
              cuda.cuGraphicsD3D11RegisterResource(&out_res, output.Get(), 0) == CUDA_SUCCESS;
      if (ready && cuda.cuEventCreate && cuda.cuEventRecord && cuda.cuEventDestroy) {
        wait_event = reinterpret_cast<wait_fn>(GetProcAddress(cuda.hMod, "cuStreamWaitEvent"));
        // If this driver lacks the optional entry point, stay serial.
        if (wait_event) {
          constexpr unsigned disable_timing = 2u; // CU_EVENT_DISABLE_TIMING
          ready = cuda.cuStreamCreate(&worker, CU_STREAM_NON_BLOCKING) == CUDA_SUCCESS &&
                  cuda.cuEventCreate(&inputs_ready, disable_timing) == CUDA_SUCCESS &&
                  cuda.cuEventCreate(&inference_done, disable_timing) == CUDA_SUCCESS;
        }
      }
      return ready;
    }

    CUresult mark_inputs_ready(cuda_driver_api &cuda, CUstream parent) {
      return worker ? cuda.cuEventRecord(inputs_ready, parent) : CUDA_SUCCESS;
    }

    CUresult begin_inference(CUstream parent, CUstream &stream) {
      stream = worker ? worker : parent;
      if (!worker) return CUDA_SUCCESS;
      joined = false;
      return wait_event(worker, inputs_ready, 0);
    }

    // Even a failed TensorRT enqueue may have submitted work. No mapped
    // operand can return to D3D until the parent has joined that work.
    CUresult join_inference(cuda_driver_api &cuda, CUstream parent) {
      if (!worker) return CUDA_SUCCESS;
      auto result = cuda.cuEventRecord(inference_done, worker);
      if (result == CUDA_SUCCESS) result = wait_event(parent, inference_done, 0);
      joined = result == CUDA_SUCCESS;
      return result;
    }

    bool joined_to_parent() const { return joined; }

    bool release(cuda_driver_api &cuda) {
      if (!joined) return false;
      if (worker && cuda.cuStreamDestroy(worker) != CUDA_SUCCESS) return false;
      worker = nullptr;
      if (inputs_ready && cuda.cuEventDestroy(inputs_ready) != CUDA_SUCCESS) return false;
      inputs_ready = nullptr;
      if (inference_done && cuda.cuEventDestroy(inference_done) != CUDA_SUCCESS) return false;
      inference_done = nullptr;
      if (in_res && cuda.cuGraphicsUnregisterResource(in_res) != CUDA_SUCCESS) return false;
      in_res = nullptr;
      if (out_res && cuda.cuGraphicsUnregisterResource(out_res) != CUDA_SUCCESS) return false;
      out_res = nullptr;
      if (history && cuda.cuMemFree(history) != CUDA_SUCCESS) return false;
      history = 0;
      execution.reset();
      engine.reset();
      runtime.reset();
      return true;
    }

    void quarantine() {
      (void) input.Detach();
      (void) output.Detach();
      (void) execution.release();
      (void) engine.release();
      (void) runtime.release();
    }

    bool prepare(bool enabled, ID3D11DeviceContext *ctx, ID3D11ShaderResourceView *source,
                 const depth_input_region_t &roi, input_color_space color) {
      valid = false;
      published_current = false;
      if (!enabled || !ready) {
        reset = true;
        return false;
      }
      reset |= domain.update(roi, color);
      prepared_region = roi;
      const UINT longest = std::max(roi.width(), roi.height());
      const auto fit = [longest](UINT extent) {
        return (extent * side + longest / 2) / longest;
      };
      width = std::max(1u, fit(roi.width()));
      height = std::max(1u, fit(roi.height()));
      // Extremely narrow rectangles use edge replication up to the engine minimum.
      const UINT params[] {roi.left, roi.top, roi.width(), roi.height(),
                           width, height, static_cast<UINT>(color), 0};
      ctx->UpdateSubresource(constants.Get(), 0, nullptr, params, 0, 0);
      ctx->CSSetShader(preprocess.Get(), nullptr, 0);
      ctx->CSSetShaderResources(0, 1, &source);
      ctx->CSSetConstantBuffers(0, 1, constants.GetAddressOf());
      ctx->CSSetUnorderedAccessViews(0, 1, input_view.GetAddressOf(), nullptr);
      ctx->Dispatch((std::max(160u, width) + 15) / 16, (std::max(160u, height) + 15) / 16, 1);
      ID3D11UnorderedAccessView *empty = nullptr;
      ctx->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
      source = nullptr;
      ctx->CSSetShaderResources(0, 1, &source);
      ID3D11Buffer *none = nullptr;
      ctx->CSSetConstantBuffers(0, 1, &none);
      return true;
    }

    bool enqueue(cuda_driver_api &cuda, CUstream stream) {
      ready = false;
      CUdeviceptr src, ab;
      size_t src_bytes, ab_bytes;
      int h = std::max(height, 160u), w = std::max(width, 160u);
      if (cuda.cuGraphicsResourceGetMappedPointer(&src, &src_bytes, in_res) != CUDA_SUCCESS ||
          cuda.cuGraphicsResourceGetMappedPointer(&ab, &ab_bytes, out_res) != CUDA_SUCCESS ||
          src_bytes < 3 * h * w * sizeof(float) || ab_bytes < 8 * h * w * sizeof(float)) return false;
      if (reset && clear(history + bank * bank_bytes, 0, bank_bytes, stream) != CUDA_SUCCESS) return false;
      auto bind = [&](const char *name, CUdeviceptr address) {
        return execution->setTensorAddress(name, reinterpret_cast<void *>(address));
      };
      auto shape = [&](const char *name, int channels) {
        auto dims = tensorrt_engine_pool::make_input_dims(h, w);
        dims.d[1] = channels;
        return execution->setInputShape(name, dims);
      };
      if ((reset && !shape("src", 3)) || !bind("src", src) || !bind("ab", ab)) return false;
      if (reset && !execution->setInputShape("previous", tensorrt_engine_pool::make_input_dims(16, 16))) return false;
      if (!bind("previous", history + bank * bank_bytes + state_bytes) ||
          !bind("current", history + (1 - bank) * bank_bytes + state_bytes)) return false;
      UINT lengths[4] {};
      UINT offset = 0;
      for (int i = 0; i < 4; ++i) {
        h = (h + 1) / 2;
        w = (w + 1) / 2;
        const int c = 16 << i;
        const UINT bytes = c * h * w * sizeof(float);
        char name[] = {'r', static_cast<char>('1' + i), 'i', 0};
        if (reset && !shape(name, c)) return false;
        lengths[i] = bytes;
        if (offset + bytes > state_bytes || !bind(name, history + bank * bank_bytes + offset)) return false;
        name[2] = 'o';
        if (!bind(name, history + (1 - bank) * bank_bytes + offset)) return false;
        offset += (bytes + 255u) & ~255u;
      }
      // Check plan requirements after all dynamic inputs are specified. Do
      // not query TensorRT Dims by value across the MinGW/MSVC ABI boundary.
      if (reset) {
        auto fits = [&](const char *name, size_t expected) {
          const auto bytes = execution->getMaxOutputSize(name);
          return bytes > 0 && static_cast<size_t>(bytes) == expected;
        };
        if (!fits("ab", 8u * std::max(height, 160u) * std::max(width, 160u) * sizeof(float)) ||
            !fits("current", thumb_bytes)) return false;
        for (int i = 0; i < 4; ++i) {
          const char name[] = {'r', static_cast<char>('1' + i), 'o', 0};
          if (!fits(name, lengths[i])) return false;
        }
      }
      if (!execution->enqueueV3(stream)) return false;
      reset = false;
      bank = 1 - bank;
      ready = valid = true;
      return true;
    }

    // Never sample CUDA's writable output from the draw of a previous completion.
    template<typename View>
    void publish(ID3D11DeviceContext *ctx, View &view) {
      if (!valid) return;
      // The buffers reserve a square, but all eight planes are contiguous at
      // the fitted (and, for very thin crops, padded) dimensions.
      const UINT bytes = 8u * std::max(width, 160u) * std::max(height, 160u) * sizeof(float);
      const D3D11_BOX range {0, 0, 0, bytes, 1, 1};
      if (!published_current) {
        ctx->CopySubresourceRegion(published.Get(), 0, 0, 0, 0, output.Get(), 0, &range);
        published_current = true;
      }
      view.focus_coefficients = published_view;
      view.focus_width = width;
      view.focus_height = height;
    }
  };
}
