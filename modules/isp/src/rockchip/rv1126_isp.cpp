#include "isp_backend.h"

#include <rk_aiq_user_api_sysctl.h>

#include <cstdlib>
#include <cstdio>

namespace isp {
namespace {
rk_aiq_working_mode_t ToRkAiWorkingMode(IspWorkingMode mode)
{
    switch (mode) {
    case IspWorkingMode::Normal:
        return RK_AIQ_WORKING_MODE_NORMAL;
    case IspWorkingMode::Hdr2:
        return RK_AIQ_WORKING_MODE_ISP_HDR2;
    case IspWorkingMode::Hdr3:
        return RK_AIQ_WORKING_MODE_ISP_HDR3;
    }
    return RK_AIQ_WORKING_MODE_NORMAL;
}

class Rv1126Isp final : public IspBackend {
public:
    ~Rv1126Isp() override { Reset(); }

    /// @brief 准备 ISP 运行时，探测 ISP 拓扑信息并初始化 ISP 后端
    /// @param options ISP 运行时参数
    /// @param topology ISP 拓扑信息
    /// @param error 错误信息
    /// @return 是否成功
    bool Prepare(const IspOptions& options, IspTopology& topology, std::string& error) override
    {
        if (!ProbeIsp(options, topology, error)) {
            return false;
        }

        working_mode_ = ToRkAiWorkingMode(options.working_mode);
        char hdr_mode[16];
        const int count = std::snprintf(hdr_mode, sizeof(hdr_mode), "%d", static_cast<int>(working_mode_));
        if (count < 0 || static_cast<std::size_t>(count) >= sizeof(hdr_mode) || ::setenv("HDR_MODE", hdr_mode, 1) != 0) {
            error = "Cannot set RKAIQ HDR_MODE";
            return false;
        }

        context_ = rk_aiq_uapi_sysctl_init(topology.sensor_entity.c_str(), options.iq_directory.c_str(), nullptr, nullptr);
        if (!context_) {
            error = "rk_aiq_uapi_sysctl_init failed for sensor " + topology.sensor_entity;
            return false;
        }
        return true;
    }

    bool Start(std::string& error) override
    {
        XCamReturn status = rk_aiq_uapi_sysctl_prepare(context_, 0, 0, working_mode_);
        if (status != XCAM_RETURN_NO_ERROR) {
            error = "rk_aiq_uapi_sysctl_prepare failed: " + std::to_string(status);
            return false;
        }
        status = rk_aiq_uapi_sysctl_start(context_);
        if (status != XCAM_RETURN_NO_ERROR) {
            error = "rk_aiq_uapi_sysctl_start failed: " + std::to_string(status);
            return false;
        }
        started_ = true;
        return true;
    }

    bool Stop(std::string& error) override
    {
        if (!context_ || !started_) {
            return true;
        }
        const XCamReturn status = rk_aiq_uapi_sysctl_stop(context_, false);
        if (status != XCAM_RETURN_NO_ERROR) {
            error = "rk_aiq_uapi_sysctl_stop failed: " + std::to_string(status);
            return false;
        }
        started_ = false;
        return true;
    }

    void Reset() noexcept override
    {
        if (context_) {
            if (started_) {
                rk_aiq_uapi_sysctl_stop(context_, false);
            }
            rk_aiq_uapi_sysctl_deinit(context_);
            context_ = nullptr;
        }
        started_ = false;
    }

private:
    rk_aiq_sys_ctx_t* context_{nullptr};
    rk_aiq_working_mode_t working_mode_{RK_AIQ_WORKING_MODE_NORMAL};    ///< RKAIQ 工作模式
    bool started_{false};
};
} // namespace

std::unique_ptr<IspBackend> CreateIspBackend()
{
    return std::make_unique<Rv1126Isp>();
}
} // namespace isp
