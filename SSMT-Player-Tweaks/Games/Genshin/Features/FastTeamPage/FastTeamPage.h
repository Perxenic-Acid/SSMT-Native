#pragma once

#include <cstdint>
#include <ostream>

namespace SSMT::Tweaks
{
    class PatternScanner;
    struct ResolvedSymbol;
} // namespace SSMT::Tweaks::Genshin

namespace SSMT::Tweaks::Genshin::FastTeamPage
{

    void Initialize(
        PatternScanner &patternScanner,
        std::ostream &log
    );

    void HookedOpenTeam();
    ResolvedSymbol ResolveTeamCountdown(const PatternScanner &scanner, std::uintptr_t checkCanEnter);
    void AdvanceTeamCountdown(void *iterator) noexcept;
} // namespace SSMT::tweaks::Genshin::FastTeamPage
