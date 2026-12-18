/**
 * @file src/platform/windows/audio_devices.h
 * @brief Shared WASAPI ownership and mix-format inspection for the host and audio-info.
 */
#pragma once

#include "src/utility.h"

#include <audioclient.h>
#include <mmdeviceapi.h>

namespace platf::audio {
  template<class T>
  void Release(T *p) {
    p->Release();
  }

  template<class T>
  void co_task_free(T *p) {
    CoTaskMemFree(p);
  }

  using device_enum_t = util::safe_ptr<IMMDeviceEnumerator, Release<IMMDeviceEnumerator>>;
  using device_t = util::safe_ptr<IMMDevice, Release<IMMDevice>>;
  using collection_t = util::safe_ptr<IMMDeviceCollection, Release<IMMDeviceCollection>>;
  using audio_client_t = util::safe_ptr<IAudioClient, Release<IAudioClient>>;
  using wave_format_t = util::safe_ptr<WAVEFORMATEX, co_task_free<WAVEFORMATEX>>;
  using wstring_t = util::safe_ptr<WCHAR, co_task_free<WCHAR>>;
  using prop_t = util::safe_ptr<IPropertyStore, Release<IPropertyStore>>;

  class prop_var_t {
  public:
    prop_var_t() {
      PropVariantInit(&prop);
    }

    prop_var_t(const prop_var_t &) = delete;
    prop_var_t &operator=(const prop_var_t &) = delete;

    ~prop_var_t() {
      PropVariantClear(&prop);
    }

    PROPVARIANT prop;
  };

  inline DWORD channel_mask(const WAVEFORMATEX &format) {
    if (format.wFormatTag != WAVE_FORMAT_EXTENSIBLE ||
        format.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
      return 0;
    }
    return reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(&format)->dwChannelMask;
  }

  class com_apartment_t {
  public:
    com_apartment_t() = default;
    com_apartment_t(const com_apartment_t &) = delete;
    com_apartment_t &operator=(const com_apartment_t &) = delete;

    ~com_apartment_t() {
      if (SUCCEEDED(status)) {
        CoUninitialize();
      }
    }

    // An existing STA is usable, but the caller owns its initialization.
    const HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_SPEED_OVER_MEMORY);
  };
}  // namespace platf::audio
