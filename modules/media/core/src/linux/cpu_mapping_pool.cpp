#include "media/linux/cpu_mapping_pool.h"
#include <cerrno>
#include <sys/mman.h>
#include <stdexcept>

CpuMappingPool::~CpuMappingPool() noexcept {
    for (const auto& slot : pool_) {
        for (const auto& plane : slot)
            ::munmap(const_cast<uint8_t*>(plane.data), plane.size);
    }
    if (release_) release_();
}

int CpuMappingPool::MapV4L2Buffer(int fd, unsigned index, PlaneGeometry geometry,
    std::size_t length, std::uint32_t offset) {
    if (!length) return EINVAL;
    if (index >= pool_.size()) pool_.resize(std::size_t(index) + 1);
    auto& slot = pool_[index];
    slot.reserve(slot.size() + 1);
    void* address = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset);
    if (address == MAP_FAILED) return errno;
    slot.emplace_back(static_cast<const uint8_t*>(address), length, geometry);
    return 0;
}

const std::vector<MediaPlaneView>& CpuMappingPool::At(unsigned index) const {
    if (index >= pool_.size()) throw std::out_of_range("index out of range");
    return pool_[index];
}
