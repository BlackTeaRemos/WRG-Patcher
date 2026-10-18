#include "EntrypointBootstrap.h"
#include "StartupFailure.h"
#include <exception>

extern "C" void __cdecl WrgInitializeAfterLoader() {
    if (!EntrypointBootstrap::Restore()) {
        StartupFailure::Stop("The game entry point changed before patcher initialization");
    }
    try {
        WrgInitializeCore();
    }
    catch (const std::exception& error) {
        StartupFailure::Stop(error.what());
    }
    catch (...) {
        StartupFailure::Stop("The patcher could not safely initialize the modded game");
    }
}
