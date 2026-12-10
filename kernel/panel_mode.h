#pragma once
#include <cstdint>
#include <cstddef>
#include <string_view>

namespace idroid {

// Change the guest's render resolution without changing the panel's shape or physical size.
struct PanelMode {
  static constexpr uint32_t kWidth = 1170, kHeight = 2532, kPpi = 460;
  uint32_t width = kWidth, height = kHeight;

  uint32_t ppi() const { return (width * kPpi + kWidth / 2) / kWidth; }

  bool set_size(std::string_view text) {
    const std::size_t split = text.find('x');
    if (split == text.npos) return false;
    const auto dimension = [](std::string_view digits, uint32_t max) -> uint32_t {
      uint32_t n = 0;
      for (char c : digits) {
        if (c < '0' || c > '9') return 0;
        n = n * 10 + static_cast<uint32_t>(c - '0');
        if (n > max) return 0;
      }
      return n;
    };
    const uint32_t w = dimension(text.substr(0, split), kWidth);
    const uint32_t h = dimension(text.substr(split + 1), kHeight);
    if (w < kWidth / 2 || h < kHeight / 2 || w * kHeight != h * kWidth) return false;
    width = w;
    height = h;
    return true;
  }
};

}  // namespace idroid
