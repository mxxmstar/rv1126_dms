#pragma once

#include "media/media_frame.h"
#include "media/vpss/vpss_config.h"

#include <memory>
#include <string>

/// @brief 同步视频处理接口，调用方须串行调用。
class IVpss {
public:
    virtual ~IVpss() = default;

    /// @brief 打开处理会话并应用输出配置。
    virtual bool Open(const VpssConfig& config, std::string& error) = 0;

    /// @brief 按配置处理图像，无变换时直接返回输入帧，失败时返回空指针。
    /// @note 缩放接受单对象、线性且未映射的 NV12 DMA-BUF，输出保留输入时间戳。
    virtual std::shared_ptr<MediaFrame> Process(std::shared_ptr<MediaFrame> source, std::string& error) = 0;

    /// @brief 关闭会话，已返回的输出帧仍然有效。
    virtual void Close() = 0;
};

std::unique_ptr<IVpss> CreateVpss();
