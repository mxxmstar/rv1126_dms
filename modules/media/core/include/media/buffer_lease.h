#pragma once
#include <functional>
#include <memory>

/// @brief 借用一次资源，确保在资源所有者存活时调用释放回调
/// 一般用于在队列中借用资源，BufferLease 析构时仅触发归还通知，确保在队列中使用时不会被释放，队列析构时才释放资源
class BufferLease final {
public:
    using ReturnCallback  = std::function<void()>;
    /// @brief 构造 BufferLease 实例
    /// @param resource_owner 资源所有者
    /// @param return_cb 通知归还，而不是立即释放资源
    BufferLease(std::shared_ptr<const void> resource_owner, ReturnCallback return_cb);
    ~BufferLease() noexcept;
    BufferLease(const BufferLease&) = delete;
    BufferLease& operator=(const BufferLease&) = delete;
    BufferLease(BufferLease&&) = delete;
    BufferLease& operator=(BufferLease&&) = delete;
private:
    std::shared_ptr<const void> resource_owner_;
    ReturnCallback  return_cb_;
};
