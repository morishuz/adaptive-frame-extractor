#pragma once

#include <lcms2.h>

#include <memory>
#include <stdexcept>
#include <vector>

namespace frame_extractor::detail {

using IccProfile = std::unique_ptr<void, decltype(&cmsCloseProfile)>;

inline std::vector<unsigned char> serializeProfile(cmsHPROFILE profile) {
  cmsUInt32Number length{};
  if (!cmsSaveProfileToMem(profile, nullptr, &length) || length == 0) {
    throw std::runtime_error("Cannot determine ICC profile size");
  }
  std::vector<unsigned char> bytes(length);
  if (!cmsSaveProfileToMem(profile, bytes.data(), &length)) {
    throw std::runtime_error("Cannot serialize ICC profile");
  }
  return bytes;
}

inline const std::vector<unsigned char>& srgbProfile() {
  static const auto bytes = [] {
    IccProfile profile{cmsCreate_sRGBProfile(), cmsCloseProfile};
    if (!profile) throw std::runtime_error("Cannot create sRGB profile");
    return serializeProfile(profile.get());
  }();
  return bytes;
}

}  // namespace frame_extractor::detail
