/**
 * @file tools/audio.cpp
 * @brief Handles collecting audio device information from Windows.
 */
#define INITGUID
#include "src/platform/windows/audio_devices.h"
#include "src/platform/windows/audio_endpoint_match.h"
#include "utils.h"

// platform includes
#include <cctype>
#include <iostream>
#include <locale>


DEFINE_PROPERTYKEY(PKEY_Device_DeviceDesc, 0xa45c254e, 0xdf1c, 0x4efd, 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0, 2);  // DEVPROP_TYPE_STRING
DEFINE_PROPERTYKEY(PKEY_Device_FriendlyName, 0xa45c254e, 0xdf1c, 0x4efd, 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0, 14);  // DEVPROP_TYPE_STRING
DEFINE_PROPERTYKEY(PKEY_DeviceInterface_FriendlyName, 0x026e516e, 0xb814, 0x414b, 0x83, 0xcd, 0x85, 0x6d, 0x6f, 0xef, 0x48, 0x22, 2);

using namespace std::literals;

int device_state_filter = DEVICE_STATE_ACTIVE;

namespace audio {
  using namespace platf::audio;

  constexpr struct format_t {
    std::string_view name;
    WORD channels;
    DWORD channel_mask;
  } formats[] {
    {"Mono"sv,
     1,
     SPEAKER_FRONT_CENTER},
    {"Stereo"sv,
     2,
     SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT},
    {"Quadraphonic"sv,
     4,
     SPEAKER_FRONT_LEFT |
       SPEAKER_FRONT_RIGHT |
       SPEAKER_BACK_LEFT |
       SPEAKER_BACK_RIGHT},
    {"Surround 5.1 (Side)"sv,
     6,
     SPEAKER_FRONT_LEFT |
       SPEAKER_FRONT_RIGHT |
       SPEAKER_FRONT_CENTER |
       SPEAKER_LOW_FREQUENCY |
       SPEAKER_SIDE_LEFT |
       SPEAKER_SIDE_RIGHT},
    {"Surround 5.1 (Back)"sv,
     6,
     SPEAKER_FRONT_LEFT |
       SPEAKER_FRONT_RIGHT |
       SPEAKER_FRONT_CENTER |
       SPEAKER_LOW_FREQUENCY |
       SPEAKER_BACK_LEFT |
       SPEAKER_BACK_RIGHT},
    {"Surround 7.1"sv,
     8,
     SPEAKER_FRONT_LEFT |
       SPEAKER_FRONT_RIGHT |
       SPEAKER_FRONT_CENTER |
       SPEAKER_LOW_FREQUENCY |
       SPEAKER_BACK_LEFT |
       SPEAKER_BACK_RIGHT |
       SPEAKER_SIDE_LEFT |
       SPEAKER_SIDE_RIGHT}
  };

  std::wstring mix_layout(device_t &device) {
    audio_client_t client;
    wave_format_t wave;
    if (FAILED(device->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr, (void **) &client)) ||
        !client || FAILED(client->GetMixFormat(&wave)) || !wave) {
      return L"Unknown";
    }
    const auto mask = channel_mask(*wave.get());
    for (const auto &format : formats) {
      if (format.channels == wave->nChannels &&
          (format.channel_mask == mask || (!mask && wave->nChannels <= 2))) {
        return from_utf8(format.name);
      }
    }
    return std::to_wstring(wave->nChannels) + L" channels";
  }

  std::wstring property_name(prop_t &store, const PROPERTYKEY &key) {
    prop_var_t value;
    if (store) {
      const auto status = store->GetValue(key, &value.prop);
      if (auto text = detail::endpoint_property_string(status, value.prop)) {
        return std::wstring(*text);
      }
    }
    return L"Unknown";
  }

  void print_device(device_t &device) {
    DWORD device_state {};
    if (FAILED(device->GetState(&device_state)) || !(device_state & device_state_filter)) {
      return;
    }
    wstring_t id;
    const auto id_status = device->GetId(&id);
    prop_t prop;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &prop))) {
      prop.reset();
    }

    std::wstring device_state_string = L"Unknown"s;
    switch (device_state) {
      case DEVICE_STATE_ACTIVE:
        device_state_string = L"Active"s;
        break;
      case DEVICE_STATE_DISABLED:
        device_state_string = L"Disabled"s;
        break;
      case DEVICE_STATE_UNPLUGGED:
        device_state_string = L"Unplugged"s;
        break;
      case DEVICE_STATE_NOTPRESENT:
        device_state_string = L"Not present"s;
        break;
    }

    const auto current_format = mix_layout(device);

    wprintf(
      L"===== Device =====\n"
      L"Device ID          : %ls\n"
      L"Device name        : %ls\n"
      L"Adapter name       : %ls\n"
      L"Device description : %ls\n"
      L"Device state       : %ls\n"
      L"Current format     : %ls\n\n",
      SUCCEEDED(id_status) && id ? id.get() : L"Unknown",
      property_name(prop, PKEY_Device_FriendlyName).c_str(),
      property_name(prop, PKEY_DeviceInterface_FriendlyName).c_str(),
      property_name(prop, PKEY_Device_DeviceDesc).c_str(),
      device_state_string.c_str(),
      current_format.c_str()
    );

  }
}  // namespace audio

void print_help() {
  std::cout
    << "==== Help ===="sv << std::endl
    << "Usage:"sv << std::endl
    << "    audio-info [Active|Disabled|Unplugged|Not-Present]" << std::endl;
}

int main(int argc, char *argv[]) {
  const audio::com_apartment_t apartment;
  if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE) {
    std::cerr << "Could not initialize COM.\n";
    return 1;
  }

  if (argc > 1) {
    device_state_filter = 0;
  }

  // Set the locale to support wide characters
  std::setlocale(LC_ALL, "");

  for (auto x = 1; x < argc; ++x) {
    for (auto p = argv[x]; *p != '\0'; ++p) {
      if (*p == ' ') {
        *p = '-';

        continue;
      }

      *p = static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
    }

    if (argv[x] == "active"sv) {
      device_state_filter |= DEVICE_STATE_ACTIVE;
    } else if (argv[x] == "disabled"sv) {
      device_state_filter |= DEVICE_STATE_DISABLED;
    } else if (argv[x] == "unplugged"sv) {
      device_state_filter |= DEVICE_STATE_UNPLUGGED;
    } else if (argv[x] == "not-present"sv) {
      device_state_filter |= DEVICE_STATE_NOTPRESENT;
    } else {
      print_help();
      return 2;
    }
  }

  HRESULT status;

  audio::device_enum_t device_enum;
  status = CoCreateInstance(
    CLSID_MMDeviceEnumerator,
    nullptr,
    CLSCTX_ALL,
    IID_IMMDeviceEnumerator,
    (void **) &device_enum
  );

  if (FAILED(status)) {
    std::cout << "Couldn't create Device Enumerator: [0x"sv << util::hex(status).to_string_view() << ']' << std::endl;

    return -1;
  }

  audio::collection_t collection;
  status = device_enum->EnumAudioEndpoints(eRender, device_state_filter, &collection);

  if (FAILED(status)) {
    std::cout << "Couldn't enumerate: [0x"sv << util::hex(status).to_string_view() << ']' << std::endl;

    return -1;
  }

  UINT count {};
  if (FAILED(collection->GetCount(&count))) {
    std::cerr << "Could not count audio endpoints.\n";
    return 1;
  }

  std::cout << "====== Found "sv << count << " audio devices ======"sv << std::endl;
  for (UINT x = 0; x < count; ++x) {
    audio::device_t device;
    if (SUCCEEDED(collection->Item(x, &device)) && device) {
      audio::print_device(device);
    }
  }

  system("pause");

  return 0;
}
