#include "media/buffer_lease.h"
#include <stdexcept>
#include <utility>

BufferLease::BufferLease(std::shared_ptr<const void> resource_owner, ReturnCallback  return_cb)
    : resource_owner_(std::move(resource_owner)), return_cb_(std::move(return_cb)) {
    if (resource_owner_.use_count() == 0 || !return_cb_)
        throw std::invalid_argument("BufferLease requires resource ownership and a return callback");
}
BufferLease::~BufferLease() noexcept {
    return_cb_();
}
