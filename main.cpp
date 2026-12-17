#include <iostream>

#ifndef RV1126_SDK_NAME
#define RV1126_SDK_NAME "RV1126 SDK (without toolchain and C library information)"
#endif

#ifndef RV1126_SDK_TOOLCHAIN
#define RV1126_SDK_TOOLCHAIN __VERSION__
#endif

#ifndef RV1126_SDK_C_LIBRARY
#define RV1126_SDK_C_LIBRARY "unknown"
#endif

int main()
{
    std::cout << "platform: " << RV1126_SDK_NAME << '\n'
              << "target architecture: ARMv7-A / Cortex-A7 / hard-float" << '\n'
              << "cross compiler: " << RV1126_SDK_TOOLCHAIN << '\n'
              << "target C library: " << RV1126_SDK_C_LIBRARY << std::endl;
    return 0;
}
