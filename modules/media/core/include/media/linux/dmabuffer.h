#pragma once

#include "media/media_frame.h"
#include "media/media_buffer.h"
#include <string>
#include <vector>
#include <atomic>

/// @brief DMA-BUF 句柄的 RAII 封装，自动关闭 fd
class DmaBufFd final {
public:
    /// @brief 复制一个 fd，返回拥有独立生命周期的 DmaBufFd
    /// @warning 不会验证 fd 是否为 DMA-BUF 句柄，需要调用者自己验证
    static std::shared_ptr<const DmaBufFd> Duplicate(int borrowed_fd);

    /// @brief 转移一个 fd，返回拥有独立生命周期的 DmaBufFd
    static std::shared_ptr<const DmaBufFd> Adopt(int owned_fd);
    ~DmaBufFd();
    DmaBufFd(const DmaBufFd&) = delete;
    DmaBufFd& operator=(const DmaBufFd&) = delete;
    int Get() const noexcept { return fd_; }
private:
    explicit DmaBufFd(int fd) : fd_(fd) {}
    int fd_;
};

inline constexpr uint64_t kDmaBufModifierLinear = 0;
inline constexpr uint64_t kDmaBufModifierInvalid = 0x00ffffffffffffffULL;
/// @brief 构造一个 DRM 四字符编码，用于描述视频或音频格式
constexpr uint32_t DmaBufFourcc(char a, char b, char c, char d) noexcept {
    return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) |
        (uint32_t(uint8_t(c)) << 16) | (uint32_t(uint8_t(d)) << 24);
}
inline constexpr uint32_t kDmaBufFormatNV12 = DmaBufFourcc('N', 'V', '1', '2');
inline constexpr uint32_t kDmaBufFormatNV21 = DmaBufFourcc('N', 'V', '2', '1');

/// @brief DMA-BUF 对象的描述，包含 fd、大小和修改符
/// @note 一个内存块,和 DmaBufPlaneView 分开是为了描述多个平面共享一块内存的情况
struct DmaBufObject {
    std::shared_ptr<const DmaBufFd> fd; ///< DMA-BUF 句柄，指向对象的物理内存
    uint64_t size{0};   ///< 内存块对象的总大小，单位字节
    uint64_t modifier{kDmaBufModifierInvalid}; ///< DMA-BUF 内存布局，用于描述对象的布局
};

/// @brief DMA-BUF 平面的描述，包含对象索引、偏移量、大小、行间距和分配行数
struct DmaBufPlaneView {
    uint32_t object_index{0}; ///< DMA-BUF 对象的索引（对应 vector<DmaBufObject> 中的索引值）
    uint64_t offset{0}; ///< 平面在对象中的偏移量，单位字节（多个平面共享一块内存时，相对所引用 DMA-BUF 对象起点的字节偏移，允许平面间存在间隔）
    uint64_t size{0}; ///< 平面的总大小，单位字节（该平面在内存中占用的大小，包括 padding）
    uint32_t pitch{0}; ///< 平面的行间距，单位字节（通常需要对齐）
    uint32_t allocated_rows{0}; ///< 平面的分配行数（也可能有对齐）
};

/// @brief 图像平面布局
struct DmaBufImagePlaneLayout {
    uint32_t memory_plane_index{0}; ///< 内存平面索引；通过映射表转换为对象索引，未传映射表时按一一对应处理
    uint64_t offset_in_payload{0}; ///< 平面在 payload 中的偏移量
    uint64_t size{0};             // 平面大小，包含 padding
    PlaneGeometry geometry;      // 行数，行字节数，行步长等平面几何信息
    uint32_t allocated_rows{0}; ///< 分配的行数
};

/// @brief 每帧数据布局
struct DmaBufPayload {
    uint64_t data_offset{0}; ///< 对应 V4L2 data_offset
    uint64_t bytes_used{0};       // 对应 V4L2 bytesused，包含 padding
};


/// @brief DMA-BUF 映射策略
enum class DmaBufCpuAccess { None, ReadOnly, ReadWrite };

/// @brief DMA-BUF 帧的存储，包含 DMA-BUF 对象的描述、平面的描述和生产者 lease
class DmaBufferView final {
public:
    /// @brief 创建一个 DMA-BUF 帧存储对象
    /// @details 生产者 lease 用于保证 DMA-BUF 对象在帧
    /// @param drm_fourcc DRM 四字符编码，用于描述视频或音频格式
    /// @param objects DMA-BUF 对象的描述
    /// @param planes DMA-BUF 平面的描述
    /// @param producer_lease 生产者 lease
    /// @return DMA-BUF 帧存储对象的智能指针
    static std::shared_ptr<const DmaBufferView> Create(
        uint32_t drm_fourcc, std::vector<DmaBufObject> objects,
        std::vector<DmaBufPlaneView> planes, std::shared_ptr<const void> producer_lease, std::string& error);

    bool CpuMappingActive() const noexcept { return cpu_mapping_active_.load(); }
    uint32_t Fourcc() const noexcept { return fourcc_; }
    const std::vector<DmaBufObject>& Objects() const noexcept { return objects_; }
    const std::vector<DmaBufPlaneView>& Planes() const noexcept { return planes_; }

    /// @brief 创建一个 DMA-BUF 媒体帧对象
    /// @param meta 视频帧元数据，包含像素格式、宽度、高度等信息
    /// @param storage DMA-BUF 帧存储对象的智能指针
    /// @param error 错误信息，用于存储创建失败的原因
    /// @return DMA-BUF 媒体帧对象的智能指针
    static std::shared_ptr<MediaFrame> CreateMediaFrame(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, std::string& error);


    /// @brief 将 DMA-BUF 帧存储对象映射为只读 CPU 视图
    /// @param meta 视频帧元数据，用于校验格式与可见尺寸
    /// @param storage DMA-BUF 帧存储对象的智能指针
    /// @param error 错误信息，用于存储映射失败的原因
    /// @return 只读 CPU 视图，失败时返回 std::nullopt
    static std::optional<MediaBufferView> MapStorageReadOnly(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, std::string& error);

    /// @brief 将 DMA-BUF 帧存储对象映射为读写 CPU 视图
    /// @param meta 视频帧元数据，用于校验格式与可见尺寸
    /// @param storage DMA-BUF 帧存储对象的智能指针
    /// @param error 错误信息，用于存储映射失败的原因
    /// @return 读写 CPU 视图，失败时返回 std::nullopt
    static std::optional<MediaBufferView> MapStorageReadWrite(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, std::string& error);

    int PlaneCount() const noexcept { return planes_.size(); }
private:
    friend class MediaFrame;
    friend class DmaBufPool;
    friend class DmaHeapPool;

    /// @brief 创建一个 DMA-BUF 视图
    /// @param fourcc 四字符 DRM 格式
    /// @param objects 已导出的 DMA-BUF 对象的内存描述
    /// @param memory_plane_to_object 内存平面到对象的映射表
    /// @param layouts 图像平面布局（静态，在 v4l2 协商时确定）
    /// @param payloads 每帧的数据布局，包含 data_offset 和 bytes_used
    /// @param lease 生产者租约
    /// @param error 错误信息
    /// @return DMA-BUF 视图
    /// @note 使用布局和载荷来计算图像平面视图的偏移量和大小
    static std::shared_ptr<const DmaBufferView> createView(uint32_t fourcc, std::vector<DmaBufObject> objects,
        const std::vector<uint32_t>& memory_plane_to_object, const std::vector<DmaBufImagePlaneLayout>& layouts,
        const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error);

    // /// @brief 创建一个 DMA-BUF 帧
    // /// @param meta 帧元数据，包含像素格式、宽度、高度等信息
    // /// @param objects DMA-BUF 对象的内存描述
    // /// @param memory_plane_to_object 内存平面到对象的映射表
    // /// @param layouts 图像平面布局
    // /// @param payloads 数据布局，包含 data_offset 和 bytes_used
    // /// @param lease 生产者租约
    // /// @param error 错误信息
    // /// @return DMA-BUF 帧
    // static std::shared_ptr<MediaFrame> createFrame(VideoFrameMeta meta, std::vector<DmaBufObject> objects, const std::vector<uint32_t>& memory_plane_to_object,
    // const std::vector<DmaBufImagePlaneLayout>& layouts, const std::vector<DmaBufPayload>& payloads, std::shared_ptr<const void> lease, std::string& error);

    /// @brief 将 DMA-BUF 帧存储对象映射为 CPU 视图
    /// @param meta 视频帧元数据，用于校验格式与可见尺寸
    /// @param storage DMA-BUF 帧存储对象的智能指针
    /// @param access 映射策略
    /// @param error 错误信息，用于存储映射失败的原因
    /// @return CPU 视图，失败时返回 std::nullopt
    static std::optional<MediaBufferView> mapStorage(VideoFrameMeta meta, std::shared_ptr<const DmaBufferView> storage, DmaBufCpuAccess access, std::string& error);

    DmaBufferView() = default;
    mutable std::atomic<bool> cpu_mapping_active_{false};   ///< 是否有 CPU 映射正在使用
    /// @brief 生产者 lease，用于保证 DMA-BUF 对象在帧存活期间不被释放
    std::shared_ptr<const void> lease_;
    uint32_t fourcc_{}; ///< DRM 四字符编码，用于描述视频或音频格式
    std::vector<DmaBufObject> objects_; ///< DMA-BUF 内存块的描述
    std::vector<DmaBufPlaneView> planes_; ///< DMA-BUF 平面的描述
};
