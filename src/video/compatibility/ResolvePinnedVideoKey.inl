#include "PinnedVideoCompatibility.h"

extern "C" std::uint8_t* __cdecl WrgResolvePinnedVideoKey(
    std::uint8_t* output, const void* gamePath, const void* dictionary) {
    return wrg::video::PinnedVideoCompatibility::ResolveVideoKey(output, gamePath, dictionary);
}
