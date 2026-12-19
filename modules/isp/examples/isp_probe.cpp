#include "isp/isp_controller.h"

#include <iostream>
#include <string>
#include <string_view>

int main(int argc, char** argv)
{
    isp::IspOptions options;
    const bool probe_only = argc == 2 && std::string_view(argv[1]) == "--probe-only";
    if (argc != 1 && !probe_only) {
        std::cerr << "Usage: " << argv[0] << " [--probe-only]\n";
        return 2;
    }
    isp::IspTopology topology;
    std::string error;
    if (!isp::ProbeIsp(options, topology, error)) {
        std::cerr << "ISP probe failed: " << error << '\n';
        return 1;
    }
    std::cout << "Camera: " << topology.sensor_entity << "\nSensor: "
              << topology.sensor_device << "\nIQ directory: " << topology.iq_file << std::endl;
    if (!probe_only) {
        isp::IspController controller;
        if (!controller.Prepare(options, error)) {
            std::cerr << "ISP prepare failed: " << error << '\n';
            return 1;
        }
        std::cout << "ISP prepared\n";
        controller.Reset();
        std::cout << "ISP released\n";
    }
    return 0;
}
