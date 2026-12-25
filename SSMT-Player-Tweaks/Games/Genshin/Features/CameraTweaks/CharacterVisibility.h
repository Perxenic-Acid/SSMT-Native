#pragma once

#include "Core/PatternScanner.h"
#include "Core/SymbolResolver.h"
#include <array>
#include <ostream>

namespace SSMT::Tweaks::Genshin::CameraTweaks
{
    inline constexpr std::size_t SceneCameraFadeWriteOffset = 0x35E;
    inline constexpr std::size_t SceneCameraFadeWriteOffsetNov2026 = 0x361;
    inline constexpr std::size_t SceneCameraFadeCallOffsetDec2026 = 0x364;

    bool ValidateSceneCameraFade(const PatternScanner &scanner, std::uintptr_t address);
    std::array<std::uint8_t, 26> MakeSceneCameraFadeDetour(std::uintptr_t original);
    std::array<std::uint8_t, 26> MakeSceneCameraFadeDetourDec2026(std::uintptr_t original);
    bool InstallSceneCameraFadeHook(const PatternScanner &scanner,
        const ResolvedSymbol &symbol, std::ostream &log);
}
