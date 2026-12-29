#include "FastTeamPage.h"

#include "Core/PatternScanner.h"
#include "Core/HookManager.h"
#include "Core/SymbolResolver.h"
#include "Games/Genshin/GenshinPatterns.h"
#include <cmath>
#include <cstddef>
#include <cstring>
#include <stdexcept>

namespace SSMT::Tweaks::Genshin::FastTeamPage
{
    namespace
    {
        using CheckCanEnterFn = bool (*)();
        using OpenTeamPageFn = void (*)(bool);
        using OpenTeamFn = void (*)();
        using TeamMoveNextFn = bool (*)(void *, const void *);

        CheckCanEnterFn g_checkCanEnter = nullptr;
        OpenTeamPageFn g_openTeamPage = nullptr;
        OpenTeamFn g_originalOpenTeam = nullptr;
        TeamMoveNextFn g_originalTeamMoveNext = nullptr;

        bool TeamMoveNext(void *iterator, const void *method)
        {
            AdvanceTeamCountdown(iterator);
            return g_originalTeamMoveNext(iterator, method);
        }

        bool ValidateTeamCountdown(const PatternScanner &scanner, std::uintptr_t address)
        {
            // 继续帧读取两个计时字段，比较后决定结束或累加，写回进度并再次挂起。
            constexpr std::uint8_t compare[] = {
                0xF3,0x0F,0x10,0x87,0x70,0x06,0,0, 0xF3,0x0F,0x10,0xB7,0x68,0x07,0,0,
                0x0F,0x2E,0xC6,0x76,0x5F,0xE8};
            constexpr std::uint8_t accumulate[] = {
                0xF3,0x0F,0x58,0xF0, 0xF3,0x0F,0x11,0xB7,0x68,0x07,0,0};
            constexpr std::uint8_t yield[] = {0xC7,0x46,0x20,1,0,0,0};
            constexpr std::uint8_t entryCall[] = {0xE8};
            constexpr std::uint8_t checkResult[] = {0x84,0xC0,0x74,0x5F};
            return scanner.MatchBytes(address + 0x105, compare, sizeof(compare)) &&
                scanner.MatchBytes(address + 0x11F, accumulate, sizeof(accumulate)) &&
                scanner.MatchBytes(address + 0x160, yield, sizeof(yield)) &&
                scanner.MatchBytes(address + 0x195, entryCall, sizeof(entryCall)) &&
                scanner.MatchBytes(address + 0x19A, checkResult, sizeof(checkResult));
        }
    }

    ResolvedSymbol ResolveTeamCountdown(const PatternScanner &scanner, std::uintptr_t checkCanEnter)
    {
        auto countdown = ResolveSymbol(scanner, Patterns::TeamCountdownDec2026,
            ResolverKind::Direct, ValidateTeamCountdown);
        if (countdown && (!checkCanEnter ||
            scanner.ResolveRelativeBranch(countdown.address + 0x195) != checkCanEnter))
        {
            countdown.address = 0;
            countdown.validatedCandidates = 0;
            countdown.validation = "countdown does not call the verified team entry check";
        }
        return countdown;
    }

    void AdvanceTeamCountdown(void *iterator) noexcept
    {
        // 仅处理已挂起且仍在计时的帧。首帧、取消、清理和页面选择都由原协程完成。
        if (!iterator) return;
        const auto *state = static_cast<const std::byte *>(iterator);
        std::int32_t phase;
        std::memcpy(&phase, state + 0x20, sizeof(phase));
        if (phase != 1) return;
        std::byte *view;
        std::memcpy(&view, state + 0x10, sizeof(view));
        if (!view) return;
        float duration, elapsed;
        std::memcpy(&duration, view + 0x670, sizeof(duration));
        std::memcpy(&elapsed, view + 0x768, sizeof(elapsed));
        if (std::isfinite(duration) && elapsed >= 0 && elapsed < duration)
            std::memcpy(view + 0x768, &duration, sizeof(duration));
    }

    void Initialize(PatternScanner &patternScanner, std::ostream &log)
    {
        auto checkCanEnter = ResolveSymbol(patternScanner,
            Patterns::CheckCanEnter, ResolverKind::Direct);
        // Do not guess between the two generic legacy-pattern matches.
        // The extended new signature must independently resolve uniquely.
        if (!checkCanEnter)
        {
            auto nov2026 = ResolveSymbol(patternScanner,
                Patterns::CheckCanEnterNov2026, ResolverKind::Direct);
            auto alternative = nov2026;
            if (!alternative && alternative.candidates == 0)
            {
                alternative = ResolveSymbol(patternScanner,
                    Patterns::CheckCanEnterDec2026, ResolverKind::Direct);
                if (alternative)
                {
                    const auto countdown = ResolveTeamCountdown(patternScanner, alternative.address);
                    log << "FastTeamPage countdown: raw=" << countdown.candidates
                        << ", validated=" << countdown.validatedCandidates
                        << ", result=" << countdown.validation << '\n';
                    if (!countdown)
                        throw std::runtime_error("unverified team countdown; keeping original timing");
                    HookManager::Create(countdown.address,
                        reinterpret_cast<void *>(&TeamMoveNext),
                        reinterpret_cast<void **>(&g_originalTeamMoveNext));
                    log << "FastTeamPage enabled: native countdown, original page selection.\n";
                    return;
                }
            }
            log << "FastTeamPage CheckCanEnter: legacy raw=" << checkCanEnter.candidates
                << ", nov2026 raw=" << nov2026.candidates
                << ", selected raw=" << alternative.candidates
                << ", validated=" << alternative.validatedCandidates
                << ", result=" << alternative.validation << '\n';
            checkCanEnter = alternative;
        }
        auto openTeamPage = ResolveSymbol(patternScanner,
            Patterns::OpenTeamPage, ResolverKind::Direct);
        auto openTeam = ResolveSymbol(patternScanner,
            Patterns::OpenTeam, ResolverKind::Direct);
        // Old short conditional jump changed to a near conditional jump.
        if (!openTeam && openTeam.candidates == 0)
        {
            auto alternative = ResolveSymbol(patternScanner,
                Patterns::OpenTeamNov2026, ResolverKind::Direct);
            log << "FastTeamPage OpenTeam: legacy candidates=" << openTeam.candidates
                << ", fallback candidates=" << alternative.candidates
                << ", result=" << alternative.validation << '\n';
            openTeam = alternative;
        }
        log << "FastTeamPage OpenTeamPage: candidates=" << openTeamPage.candidates
            << ", result=" << openTeamPage.validation << '\n';
        if (!checkCanEnter || !openTeamPage || !openTeam)
            throw std::runtime_error("FastTeamPage symbol unavailable: " +
                checkCanEnter.validation + ", " + openTeamPage.validation + ", " + openTeam.validation);

        g_checkCanEnter = reinterpret_cast<CheckCanEnterFn>(checkCanEnter.address);
        g_openTeamPage = reinterpret_cast<OpenTeamPageFn>(openTeamPage.address);
        HookManager::Create(openTeam.address,
            reinterpret_cast<void *>(&HookedOpenTeam),
            reinterpret_cast<void **>(&g_originalOpenTeam));
        log << "FastTeamPage enabled.\n";
    }

    void HookedOpenTeam()
    {
        if (
            g_checkCanEnter != nullptr &&
            g_openTeamPage != nullptr &&
            g_checkCanEnter())
        {
            g_openTeamPage(false);
            return;
        }

        if (g_originalOpenTeam != nullptr)
            g_originalOpenTeam();
    }
} // namespace SSMT::Tweaks::Genshin::FastTeamPage
