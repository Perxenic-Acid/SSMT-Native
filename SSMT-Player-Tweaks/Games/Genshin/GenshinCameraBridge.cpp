#include "GenshinCameraBridge.h"

#include "GenshinPatterns.h"
#include "Features/CameraTweaks/CameraZoom.h"
#include "Features/CameraTweaks/CharacterVisibility.h"

#include <cstring>

namespace SSMT::Tweaks::Genshin
{
    namespace
    {
        using CameraTweaks::ZoomFunction;
        bool ValidateInputTick(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::InputTick); }
        bool ValidateInputAdjust(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::InputAdjust); }
        bool ValidateManualRatio(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::UpdateManualRatio); }
        bool ValidateScriptedRatio(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::ScriptedManualRatio); }
        bool ValidateDistanceLimit(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::DistanceLimit); }
        bool ValidateRadiusUpdate(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::RadiusUpdate); }
        bool ValidateRadiusSmoothDamp(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::RadiusSmoothDamp); }
        bool ValidateCollectAvatarState(const PatternScanner &scanner, std::uintptr_t address)
        { return CameraTweaks::ValidateZoomFunction(scanner, address, ZoomFunction::CollectAvatarState); }

        bool ValidateUpdateView(const PatternScanner &scanner, std::uintptr_t address)
        {
            // 同一 AOB 还会命中内联 Update；输入专用函数拥有这个独立的尾部。
            static constexpr std::uint8_t legacyTail[] = {
                0xF3, 0x0F, 0x11, 0x4E, 0x28, 0x0F, 0x28, 0x74, 0x24, 0x20,
                0x0F, 0x28, 0x7C, 0x24, 0x30, 0x48, 0x83, 0xC4, 0x40, 0x5E, 0xC3,
            };
            static constexpr std::uint8_t dec2026Tail[] = {
                0xF3, 0x0F, 0x11, 0x46, 0x28, 0x0F, 0x28, 0x74, 0x24, 0x20,
                0x0F, 0x28, 0x7C, 0x24, 0x30, 0x48, 0x83, 0xC4, 0x40, 0x5E, 0xC3,
            };
            return scanner.MatchBytes(address + 0xC6, legacyTail, sizeof(legacyTail)) ||
                scanner.MatchBytes(address + 0xBF, dec2026Tail, sizeof(dec2026Tail));
        }

        bool ValidateBlender(const PatternScanner &scanner, std::uintptr_t address)
        {
            // 时长和已用时间必须仍在 +0x60/+0x64；布局变化时停止此能力。
            static constexpr std::uint8_t timers[] = {
                0xF3, 0x0F, 0x10, 0x46, 0x60, 0xF3, 0x0F, 0x10, 0x76, 0x64,
                0x0F, 0x28, 0xCE, 0xF3, 0x41, 0x0F, 0x58, 0xC8,
                0xF3, 0x0F, 0x11, 0x4E, 0x64,
            };
            return scanner.MatchBytes(address + 0x4F, timers, sizeof(timers));
        }

        bool ValidateBlenderDec2026(const PatternScanner &scanner, std::uintptr_t address)
        {
            // Dec2026: elapsed=+0x1DC (values[119]), duration=+0x1E0 (values[120]),
            // followed by elapsed += deltaTime and clamp to 1.0f at +0x7D.
            static constexpr std::uint8_t timers[] = {
                0xF3, 0x0F, 0x10, 0xBE, 0xDC, 0x01, 0x00, 0x00,
                0xF3, 0x44, 0x0F, 0x10, 0x8E, 0xE0, 0x01, 0x00, 0x00,
                0x0F, 0x28, 0xC7,
                0xF3, 0x0F, 0x58, 0xC1,
                0xF3, 0x0F, 0x11, 0x86, 0xDC, 0x01, 0x00, 0x00,
            };
            static constexpr std::uint8_t loadOnePrefix[] = {0xF3, 0x44, 0x0F, 0x10, 0x05};
            if (!scanner.MatchBytes(address + 0x4B, timers, sizeof(timers)) ||
                !scanner.MatchBytes(address + 0x7D, loadOnePrefix, sizeof(loadOnePrefix)) ||
                !scanner.IsReadableAddress(address + 0x7D, 9))
                return false;
            std::int32_t disp = 0;
            std::memcpy(&disp, reinterpret_cast<const void *>(address + 0x7D + 5), sizeof(disp));
            const auto constant = static_cast<std::uintptr_t>(
                static_cast<std::intptr_t>(address + 0x7D + 9) + disp);
            std::uint32_t bits = 0;
            if (!scanner.IsReadableAddress(constant, sizeof(bits))) return false;
            std::memcpy(&bits, reinterpret_cast<const void *>(constant), sizeof(bits));
            return bits == 0x3F800000U;
        }

        bool ValidateGetActiveDec2026(const PatternScanner &scanner, std::uintptr_t address)
        {
            // UnityEngine.GameObject::get_activeInHierarchy wrapper -> GameObject::IsActive
            const auto target = scanner.ResolveRelativeBranch(address + 0x20);
            if (!target) return false;
            static constexpr std::uint8_t isActivePrologue[] = {
                0x40, 0x53, 0x48, 0x83, 0xEC, 0x20,
                0x0F, 0xB6, 0x81, 0xF8, 0x01, 0x00, 0x00,
                0x48, 0x8B, 0xD9, 0x3C, 0xFF, 0x75,
            };
            return scanner.MatchBytes(target, isActivePrologue, sizeof(isActivePrologue));
        }

        bool ValidateEventCameraDec2026(const PatternScanner &scanner, std::uintptr_t address)
        {
            // Verify downstream execution call site (+0x196..+0x1B5) and AL=1 return epilogue:
            // mov rcx, rsi; mov rdx, rax; mov r8d, 5; call Execute; mov al, 1; add rsp, 0x38; pops; ret
            static constexpr std::uint8_t preCall[] = {
                0x48, 0x89, 0xF1, 0x48, 0x89, 0xC2, 0x41, 0xB8, 0x05, 0x00, 0x00, 0x00,
            };
            static constexpr std::uint8_t postCall[] = {
                0xB0, 0x01, 0x48, 0x83, 0xC4, 0x38, 0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5E, 0x41, 0x5F, 0xC3,
            };
            if (!scanner.MatchBytes(address + 0x196, preCall, sizeof(preCall)) ||
                !scanner.MatchBytes(address + 0x1A7, postCall, sizeof(postCall)))
                return false;

            const auto execTarget = scanner.ResolveRelativeBranch(address + 0x1A2);
            if (!execTarget) return false;
            static constexpr std::uint8_t execPrologue[] = {
                0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                0x56, 0x57, 0x55, 0x53, 0xB8, 0xA8, 0x1B, 0x00, 0x00, 0xE8,
            };
            static constexpr std::uint8_t execSubRsp[] = {0x48, 0x29, 0xC4};
            return scanner.MatchBytes(execTarget, execPrologue, sizeof(execPrologue)) &&
                scanner.MatchBytes(execTarget + 0x16, execSubRsp, sizeof(execSubRsp));
        }

        bool IsSetFovDec2026VoidAbi(const PatternScanner &scanner, std::uintptr_t address)
        {
            // Dec2026 Camera::SetFov tail: writes [rbx+0xA58] and [rbx+0xEC0]=0x0101, returns void.
            static constexpr std::uint8_t dec2026Tail[] = {
                0xF3, 0x0F, 0x11, 0x83, 0x58, 0x0A, 0x00, 0x00,
                0x66, 0xC7, 0x83, 0xC0, 0x0E, 0x00, 0x00, 0x01, 0x01,
                0x48, 0x83, 0xC4, 0x60, 0x5B, 0xC3,
            };
            return scanner.MatchBytes(address + 0xC3, dec2026Tail, sizeof(dec2026Tail));
        }

        ResolvedSymbol ResolveWithFallback(
            const PatternScanner &scanner,
            std::string_view primary,
            std::string_view fallback,
            ResolverKind kind,
            SymbolValidator validator = nullptr)
        {
            auto symbol = ResolveSymbol(scanner, primary, kind, validator);
            if (!symbol && symbol.candidates == 0)
                symbol = ResolveSymbol(scanner, fallback, kind, validator);
            return symbol;
        }

        void LogSymbol(std::ostream &log, const char *name,
            const ResolvedSymbol &symbol, const PatternScanner &scanner)
        {
            log << "Camera." << name << " raw=" << symbol.candidates
                << " validated=" << symbol.validatedCandidates
                << " validation=" << symbol.validation;
            if (symbol) log << " RVA=0x" << std::hex
                << symbol.address - scanner.BaseAddress() << std::dec;
            log << '\n';
        }
    }

    bool GenshinCameraBridge::SupportsCutsceneState() const
    {
        return findString && findGameObject && getActive;
    }

    std::optional<bool> GenshinCameraBridge::IsCutsceneActive() const
    {
        if (!SupportsCutsceneState()) return std::nullopt;
        using FindStringFn = void *(*)(const char *);
        using FindObjectFn = void *(*)(void *);
        using GetActiveFn = bool (*)(void *);
        const auto makeString = reinterpret_cast<FindStringFn>(findString.address);
        const auto findObject = reinterpret_cast<FindObjectFn>(findGameObject.address);
        const auto isActive = reinterpret_cast<GetActiveFn>(getActive.address);

        static constexpr const char *pages[] = {
            "TalkDialog", "TalkDialogV1", "InLevelCutScenePage",
        };
        __try
        {
            for (const char *name : pages)
            {
                void *text = makeString(name);
                void *object = text ? findObject(text) : nullptr;
                if (object && isActive(object)) return true;
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return std::nullopt;
        }
        return false;
    }

    GenshinCameraBridge ResolveCameraBridge(
        const PatternScanner &scanner,
        const CameraPolicyConfig &config,
        std::ostream &log)
    {
        GenshinCameraBridge bridge{};
        if (config.cameraZoom)
        {
            bridge.inputZoomTick = ResolveWithFallback(scanner,
                Patterns::InputZoomTick, Patterns::InputZoomTickDec2026,
                ResolverKind::Direct, ValidateInputTick);
            bridge.inputZoomAdjust = ResolveWithFallback(scanner,
                Patterns::InputZoomAdjust, Patterns::InputZoomAdjustDec2026,
                ResolverKind::Direct, ValidateInputAdjust);
            bridge.updateManualLocateRatio = ResolveWithFallback(scanner,
                Patterns::UpdateManualLocateRatio, Patterns::UpdateManualLocateRatioDec2026,
                ResolverKind::Direct, ValidateManualRatio);
            bridge.scriptedManualLocateRatio = ResolveWithFallback(scanner,
                Patterns::ScriptedManualLocateRatio, Patterns::ScriptedManualLocateRatioDec2026,
                ResolverKind::Direct, ValidateScriptedRatio);
            bridge.zoomDistanceLimit = ResolveSymbol(scanner, Patterns::ZoomDistanceLimit,
                ResolverKind::Direct, ValidateDistanceLimit);
            if (bridge.zoomDistanceLimit.candidates == 0)
            {
                bridge.zoomDistanceLimit = ResolveSymbol(scanner, Patterns::ZoomDistanceLimitDec2026,
                    ResolverKind::Direct, ValidateDistanceLimit);
                if (bridge.zoomDistanceLimit)
                {
                    bridge.zoomDistanceTick = ResolveSymbol(scanner, Patterns::ZoomDistanceTickDec2026,
                        ResolverKind::Direct, [](const PatternScanner &s, std::uintptr_t address) {
                            return CameraTweaks::ValidateZoomFunction(s, address, ZoomFunction::DistanceTick);
                        });
                    LogSymbol(log, "ZoomDistanceTick", bridge.zoomDistanceTick, scanner);
                }
            }
            bridge.zoomRadiusUpdate = ResolveWithFallback(scanner,
                Patterns::ZoomRadiusUpdate, Patterns::ZoomRadiusUpdateDec2026,
                ResolverKind::Direct, ValidateRadiusUpdate);
            bridge.zoomRadiusSmoothDamp = ResolveWithFallback(scanner,
                Patterns::ZoomRadiusSmoothDamp, Patterns::ZoomRadiusSmoothDampDec2026,
                ResolverKind::Direct, ValidateRadiusSmoothDamp);
            bridge.zoomCollectAvatarState = ResolveSymbol(scanner, Patterns::ZoomCollectAvatarState,
                ResolverKind::Direct, ValidateCollectAvatarState);
            // Only fall back when the old AOB has zero matches; each alternative
            // has its own full semantic validator and uniqueness requirement.
            if (!bridge.zoomCollectAvatarState && bridge.zoomCollectAvatarState.candidates == 0)
                bridge.zoomCollectAvatarState = ResolveSymbol(scanner, Patterns::ZoomCollectAvatarStateNov2026,
                    ResolverKind::Direct, ValidateCollectAvatarState);
            if (!bridge.zoomCollectAvatarState && bridge.zoomCollectAvatarState.candidates == 0)
                bridge.zoomCollectAvatarState = ResolveSymbol(scanner, Patterns::ZoomCollectAvatarStateDec2026,
                    ResolverKind::Direct, ValidateCollectAvatarState);
            LogSymbol(log, "InputZoomTick", bridge.inputZoomTick, scanner);
            LogSymbol(log, "InputZoomAdjust", bridge.inputZoomAdjust, scanner);
            LogSymbol(log, "UpdateManualLocateRatio", bridge.updateManualLocateRatio, scanner);
            LogSymbol(log, "ScriptedManualLocateRatio", bridge.scriptedManualLocateRatio, scanner);
            LogSymbol(log, "ZoomDistanceLimit", bridge.zoomDistanceLimit, scanner);
            LogSymbol(log, "ZoomRadiusUpdate", bridge.zoomRadiusUpdate, scanner);
            LogSymbol(log, "ZoomRadiusSmoothDamp", bridge.zoomRadiusSmoothDamp, scanner);
            LogSymbol(log, "ZoomCollectAvatarState", bridge.zoomCollectAvatarState, scanner);
        }
        if (config.customFov)
        {
            bridge.setFov = ResolveSymbol(scanner, Patterns::ChangeFov, ResolverKind::Direct);
            if (bridge.setFov && IsSetFovDec2026VoidAbi(scanner, bridge.setFov.address))
                bridge.setFovVoidAbi = true;
            LogSymbol(log, "SetFov", bridge.setFov, scanner);
            if (config.preserveCutsceneFov)
            {
                bridge.findString = ResolveWithFallback(scanner,
                    Patterns::FindString, Patterns::FindStringDec2026, ResolverKind::Direct);
                bridge.findGameObject = ResolveSymbol(scanner, Patterns::FindGameObject, ResolverKind::Direct);
                bridge.getActive = ResolveSymbol(scanner, Patterns::GetActive, ResolverKind::RelativeBranch);
                if (!bridge.getActive && bridge.getActive.candidates == 0)
                    bridge.getActive = ResolveSymbol(scanner, Patterns::GetActiveDec2026,
                        ResolverKind::Direct, ValidateGetActiveDec2026);
                LogSymbol(log, "FindString", bridge.findString, scanner);
                LogSymbol(log, "FindGameObject", bridge.findGameObject, scanner);
                LogSymbol(log, "GetActive", bridge.getActive, scanner);
            }
        }
        if (config.disableInputSmoothing)
        {
            bridge.updateView = ResolveSymbol(scanner, Patterns::CameraUpdateView,
                ResolverKind::Direct, ValidateUpdateView);
            LogSymbol(log, "UpdateView", bridge.updateView, scanner);
        }
        if (config.disableTransitionBlend)
        {
            bridge.blenderTick = ResolveSymbol(scanner, Patterns::CameraStateBlenderTick,
                ResolverKind::Direct, ValidateBlender);
            if (!bridge.blenderTick && bridge.blenderTick.candidates == 0)
            {
                bridge.blenderTick = ResolveSymbol(scanner, Patterns::CameraStateBlenderTickDec2026,
                    ResolverKind::Direct, ValidateBlenderDec2026);
                if (bridge.blenderTick)
                {
                    bridge.blenderElapsedIndex = 119;  // +0x1DC
                    bridge.blenderDurationIndex = 120; // +0x1E0
                }
            }
            LogSymbol(log, "BlenderTick", bridge.blenderTick, scanner);
        }
        if (config.disableCharacterFade)
        {
            bridge.playerPerspective = ResolveSymbol(scanner,
                Patterns::PlayerPerspective, ResolverKind::RelativeBranch);
            if (!bridge.playerPerspective && bridge.playerPerspective.candidates == 0)
            {
                bridge.playerPerspective = ResolveSymbol(scanner,
                    Patterns::PlayerPerspectiveDec2026, ResolverKind::RelativeBranch);
                if (bridge.playerPerspective)
                    bridge.playerPerspectiveVoidAbi = true;
            }
            LogSymbol(log, "PlayerPerspective", bridge.playerPerspective, scanner);
            bridge.sceneCameraFade = ResolveWithFallback(scanner,
                Patterns::SceneCameraFade, Patterns::SceneCameraFadeDec2026,
                ResolverKind::Direct, CameraTweaks::ValidateSceneCameraFade);
            LogSymbol(log, "SceneCameraFade", bridge.sceneCameraFade, scanner);
        }
        if (config.disableEventCameraMovement)
        {
            bridge.eventCamera = ResolveSymbol(scanner, Patterns::EventCamera, ResolverKind::Direct);
            if (!bridge.eventCamera && bridge.eventCamera.candidates == 0)
            {
                bridge.eventCamera = ResolveSymbol(scanner, Patterns::EventCameraDec2026,
                    ResolverKind::Direct, ValidateEventCameraDec2026);
            }
            LogSymbol(log, "EventCamera", bridge.eventCamera, scanner);
        }
        return bridge;
    }
}
