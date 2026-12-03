// Injected dylib entry point.
#include <unistd.h>

#include <cstdlib>
#include <string>

#include "core/Logger.hpp"
#include "core/Paths.hpp"
#include "hooks/Interpose.hpp"

__attribute__((constructor)) static void AgpProxyInitialize() {
    if (std::getenv("AGP_DISABLE") != nullptr) return;
    agp::hooks::Initialize();
}

__attribute__((destructor)) static void AgpProxyFinalize() {
    if (std::getenv("AGP_DISABLE") != nullptr) return;
    agp::Logger::Info("Antigravity-Proxy dylib unloaded, pid=" + std::to_string(getpid()));
}
