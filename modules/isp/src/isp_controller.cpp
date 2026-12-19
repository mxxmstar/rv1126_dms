#include "isp_backend.h"
#include <rk_aiq_user_api_sysctl.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <sys/stat.h>
namespace isp {

namespace {
bool Fail(std::string& error, const std::string& message)
{
    error = message;
    return false;
}
}

IspController::IspController() = default;
IspController::~IspController() { Reset(); }

bool IspController::Prepare(const IspOptions& options, std::string& error) {
    error.clear();
    if (state_ != State::Empty) {
        error = "ISP is already prepared; Reset before preparing another camera";
        return false;
    }
    auto backend = CreateIspBackend();
    IspTopology topology;
    if (!backend->Prepare(options, topology, error)) {
        backend->Reset();
        return false;
    }
    backend_ = std::move(backend);
    topology_ = std::move(topology);
    state_ = State::Prepared;
    return true;
}

bool IspController::Start(std::string& error) {
    error.clear();
    if (state_ == State::Running) return true;
    if (state_ != State::Prepared) {
        error = "Prepare ISP before Start";
        return false;
    }
    if (!backend_->Start(error)) {
        // 启动后端失败时释放已准备的 ISP 资源，避免残留状态
        Reset();
        return false;
    }
    state_ = State::Running;
    return true;
}

bool IspController::Stop(std::string& error) {
    error.clear();
    if (state_ != State::Running) return true;
    if (!backend_->Stop(error)) return false;
    state_ = State::Prepared;
    return true;
}

void IspController::Reset() noexcept {
    if (backend_) backend_->Reset();
    backend_.reset();
    topology_ = {};
    state_ = State::Empty;
}

bool ProbeIsp(const IspOptions& options, IspTopology& result, std::string& error)
{
    result = {};
    error.clear();
    if (options.camera_id < 0) {
        return Fail(error, "camera_id must be non-negative");
    }
    if (options.sensor_device.empty()) {
        return Fail(error, "sensor_device is empty");
    }
    if (options.iq_directory.empty()) {
        return Fail(error, "iq_directory is empty");
    }

    struct stat sensor_status {};
    if (::stat(options.sensor_device.c_str(), &sensor_status) < 0) {
        return Fail(error, "Cannot access sensor subdevice " + options.sensor_device + ": " + std::strerror(errno));
    }
    if (!S_ISCHR(sensor_status.st_mode)) {
        return Fail(error, "Sensor subdevice is not a character device: " + options.sensor_device);
    }

    struct stat iq_status {};
    if (::stat(options.iq_directory.c_str(), &iq_status) < 0 || !S_ISDIR(iq_status.st_mode) ||
        ::access(options.iq_directory.c_str(), R_OK | X_OK) < 0) {
        return Fail(error, "Cannot read RKAIQ IQ directory " + options.iq_directory + ": " + std::strerror(errno));
    }

    rk_aiq_static_info_t camera_info{};
    const auto status = rk_aiq_uapi_sysctl_enumStaticMetas(options.camera_id, &camera_info);
    if (status != XCAM_RETURN_NO_ERROR) {
        return Fail(error, "RKAIQ cannot enumerate camera " + std::to_string(options.camera_id) +
            ": " + std::to_string(status));
    }

    const auto* sensor_name = camera_info.sensor_info.sensor_name;
    const auto sensor_name_size = ::strnlen(sensor_name, sizeof(camera_info.sensor_info.sensor_name));
    if (!sensor_name_size || sensor_name_size == sizeof(camera_info.sensor_info.sensor_name)) {
        return Fail(error, "RKAIQ returned an invalid sensor entity name");
    }
    result.sensor_entity.assign(sensor_name, sensor_name_size);
    if (!options.expected_sensor.empty() && options.expected_sensor != result.sensor_entity) {
        return Fail(error, "Expected sensor '" + options.expected_sensor + "', found '" + result.sensor_entity + "'");
    }

    result.sensor_device = options.sensor_device;
    result.sensor_model = result.sensor_entity;
    result.iq_file = options.iq_directory;
    return true;
}

} // namespace isp
