#pragma once

#include <cstddef>
#include <cstdint>

/// 只引用一段连续字节，调用方负责保持原缓冲区有效。
template <class Byte>
class BasicByteView {
public:
    constexpr BasicByteView() noexcept = default;
    constexpr BasicByteView(Byte* data, std::size_t size) noexcept : data_(data), size_(size) {}

    constexpr Byte* data() const noexcept { return data_; }
    constexpr std::size_t size() const noexcept { return size_; }
    constexpr bool empty() const noexcept { return size_ == 0; }
    constexpr Byte& operator[](std::size_t index) const noexcept { return data_[index]; }
    constexpr Byte* begin() const noexcept { return data_; }
    constexpr Byte* end() const noexcept { return empty() ? data_ : data_ + size_; }

private:
    Byte* data_{nullptr};
    std::size_t size_{0};
};

using ByteView = BasicByteView<std::uint8_t>;
using ConstByteView = BasicByteView<const std::uint8_t>;
