#include "Core/HookManager.h"
#include "Core/PatternScanner.h"
#include "Core/SymbolResolver.h"
#include "Games/Genshin/Features/CameraTweaks/CameraZoom.h"
#include "Games/Genshin/Features/CameraTweaks/CharacterVisibility.h"
#include "Games/Genshin/GenshinCameraBridge.h"
#include "Games/Genshin/GenshinPatterns.h"

#include <Windows.h>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace SSMT::Tweaks;
using namespace SSMT::Tweaks::Genshin;
using namespace SSMT::Tweaks::Genshin::CameraTweaks;

namespace
{
    void Check(bool condition, const char *message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    struct VirtualImage
    {
        std::uint8_t *base = nullptr;
        explicit VirtualImage(std::size_t size)
            : base(static_cast<std::uint8_t *>(VirtualAlloc(
                  nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)))
        {
            Check(base != nullptr, "VirtualAlloc failed");
        }
        ~VirtualImage()
        {
            if (base) VirtualFree(base, 0, MEM_RELEASE);
        }
        VirtualImage(const VirtualImage &) = delete;
        VirtualImage &operator=(const VirtualImage &) = delete;
    };

    void TestDumpSectionsUsesVirtualSize()
    {
        VirtualImage image(0x3000);
        auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(image.base);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;
        auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(image.base + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.NumberOfSections = 1;
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt->OptionalHeader.SizeOfImage = 0x3000;
        auto *section = IMAGE_FIRST_SECTION(nt);
        std::memcpy(section->Name, ".text", 5);
        section->VirtualAddress = 0x1000;
        section->Misc.VirtualSize = 0x1234;
        section->SizeOfRawData = 0x1400;
        section->Characteristics = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE;

        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));
        std::ostringstream out;
        scanner.DumpSections(out);
        const auto text = out.str();
        Check(text.find("VirtualSize=0x1234") != std::string::npos,
            "DumpSections must print section.Misc.VirtualSize");
        Check(text.find("RawSize=0x1400") != std::string::npos,
            "DumpSections must still print section.SizeOfRawData");
    }

    void TestSceneFadeDec2026DetourExecution()
    {
        // Synthetic setter: float setter(void* obj, float value) { *(float*)obj = value; return value; }
        static float g_written = 0.0f;
        static void *g_obj = nullptr;
        auto fakeSetter = +[](void *obj, float value) -> float {
            g_obj = obj;
            g_written = value;
            return value;
        };

        VirtualImage exec(0x2000);
        const auto detourBytes = MakeSceneCameraFadeDetourDec2026(reinterpret_cast<std::uintptr_t>(fakeSetter));
        std::memcpy(exec.base, detourBytes.data(), detourBytes.size());
        FlushInstructionCache(GetCurrentProcess(), exec.base, detourBytes.size());

        using SetterFn = float (*)(void *, float);
        const auto detourFn = reinterpret_cast<SetterFn>(exec.base);
        int dummy = 42;
        const float res = detourFn(&dummy, 0.25f);
        Check(res == 1.0f && g_written == 1.0f && g_obj == &dummy,
            "Dec2026 SceneCameraFade detour must force xmm1=1.0f while preserving rcx");
    }

    void TestZoomDec2026DetourEncoding()
    {
        // Verify REX-prefixed movsd xmm8, xmm1 (InputRatio) and movsd xmm8, xmm7 (AdjustedRadius)
        const auto &inputRatio = ZoomClampSitesDec2026[1];
        const auto stub1 = MakeZoomClampDetour(inputRatio, 0x123456789ABCDEF0ULL);
        Check(stub1[0] == 0xF2 && stub1[1] == 0x44 && stub1[2] == 0x0F && stub1[3] == 0x10 && stub1[4] == 0xC1,
            "InputRatio detour must encode movsd xmm8, xmm1");
        Check(stub1[5] == 0xFF && stub1[6] == 0x25, "InputRatio detour must jump to continuation");

        const auto &adjusted = ZoomClampSitesDec2026[3];
        const auto stub2 = MakeZoomClampDetour(adjusted, 0x123456789ABCDEF0ULL);
        Check(stub2[0] == 0xF2 && stub2[1] == 0x44 && stub2[2] == 0x0F && stub2[3] == 0x10 && stub2[4] == 0xC7,
            "AdjustedRadius detour must encode movsd xmm8, xmm7");

        const auto &preserve = ZoomClampSitesDec2026[11];
        const auto stub3 = MakeZoomClampDetour(preserve, 0x123456789ABCDEF0ULL);
        Check(stub3[0] == 0xFF && stub3[1] == 0x25,
            "PreserveManualRatio detour must skip store and jump directly to continuation");
    }

    void TestRealExecutable(const std::filesystem::path &exePath)
    {
        std::ifstream input(exePath, std::ios::binary | std::ios::ate);
        Check(static_cast<bool>(input) && input.tellg() > 0, "Cannot open YuanShen.exe");
        const auto fileSize = static_cast<std::size_t>(input.tellg());
        std::vector<std::uint8_t> raw(fileSize);
        input.seekg(0);
        Check(static_cast<bool>(input.read(reinterpret_cast<char *>(raw.data()), fileSize)),
            "Incomplete read of YuanShen.exe");

        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(raw.data());
        Check(dos->e_magic == IMAGE_DOS_SIGNATURE, "Invalid DOS header");
        const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(raw.data() + dos->e_lfanew);
        Check(nt->Signature == IMAGE_NT_SIGNATURE &&
                  nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC,
            "Invalid PE64 header");

        VirtualImage image(nt->OptionalHeader.SizeOfImage);
        std::memcpy(image.base, raw.data(), nt->OptionalHeader.SizeOfHeaders);
        const auto *sections = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        {
            const auto &s = sections[i];
            if (s.SizeOfRawData == 0) continue;
            const auto copySize = (std::min)(
                static_cast<std::size_t>(s.SizeOfRawData),
                static_cast<std::size_t>(nt->OptionalHeader.SizeOfImage - s.VirtualAddress));
            std::memcpy(image.base + s.VirtualAddress, raw.data() + s.PointerToRawData, copySize);
        }

        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));
        const auto base = scanner.BaseAddress();

        // 1. CameraBridge (all features enabled)
        CameraPolicyConfig cfg{};
        cfg.cameraZoom = true;
        cfg.customFov = true;
        cfg.preserveCutsceneFov = true;
        cfg.disableInputSmoothing = true;
        cfg.disableTransitionBlend = true;
        cfg.disableCharacterFade = true;
        cfg.disableEventCameraMovement = true;

        std::ostringstream log;
        const auto bridge = ResolveCameraBridge(scanner, cfg, log);
        std::cout << log.str();

        // FOV + Cutscene
        Check(bridge.setFov && bridge.setFov.address - base == 0x01514310, "ChangeFov RVA mismatch");
        Check(bridge.findGameObject && bridge.findGameObject.address - base == 0x004CA590, "FindGameObject RVA mismatch");
        Check(bridge.findString && bridge.findString.address - base == 0x0003CDB0, "FindStringDec2026 RVA mismatch");
        Check(bridge.getActive && bridge.getActive.address - base == 0x004D5A60, "GetActiveDec2026 RVA mismatch");
        Check(bridge.SupportsCutsceneState(), "Cutscene state must be supported");

        // InputSmoothing & TransitionBlend
        Check(bridge.updateView && bridge.updateView.address - base == 0x06C6A880, "CameraUpdateView RVA mismatch");
        Check(bridge.blenderTick && bridge.blenderTick.address - base == 0x06C12230, "CameraStateBlenderTickDec2026 RVA mismatch");
        Check(bridge.blenderElapsedIndex == 119 && bridge.blenderDurationIndex == 120,
            "Blender timer indices must match Dec2026 layout (+0x1DC/+0x1E0)");

        // CharacterVisibility
        Check(bridge.playerPerspective && bridge.playerPerspective.address - base == 0x09BC2BF0,
            "PlayerPerspectiveDec2026 target RVA mismatch");
        Check(bridge.sceneCameraFade && bridge.sceneCameraFade.address - base == 0x0AFD7120,
            "SceneCameraFadeDec2026 RVA mismatch");

        // EventCamera MUST fail closed
        Check(!bridge.eventCamera, "EventCamera must remain fail-closed (TBD)");

        // CameraZoom (all 8 functions + call relationship)
        Check(bridge.inputZoomTick && bridge.inputZoomTick.address - base == 0x0EA8DBB0, "InputZoomTickDec2026 RVA mismatch");
        Check(bridge.inputZoomAdjust && bridge.inputZoomAdjust.address - base == 0x0EA90440, "InputZoomAdjustDec2026 RVA mismatch");
        Check(bridge.updateManualLocateRatio && bridge.updateManualLocateRatio.address - base == 0x0AE6EA90, "UpdateManualLocateRatioDec2026 RVA mismatch");
        Check(bridge.scriptedManualLocateRatio && bridge.scriptedManualLocateRatio.address - base == 0x0AE6B290, "ScriptedManualLocateRatioDec2026 RVA mismatch");
        Check(bridge.zoomDistanceLimit && bridge.zoomDistanceLimit.address - base == 0x0A448490, "ZoomDistanceLimitDec2026 RVA mismatch");
        Check(bridge.zoomRadiusUpdate && bridge.zoomRadiusUpdate.address - base == 0x0A447E90, "ZoomRadiusUpdateDec2026 RVA mismatch");
        Check(bridge.zoomRadiusSmoothDamp && bridge.zoomRadiusSmoothDamp.address - base == 0x06F68680, "ZoomRadiusSmoothDampDec2026 RVA mismatch");
        Check(bridge.zoomCollectAvatarState && bridge.zoomCollectAvatarState.address - base == 0x0C0A6780, "ZoomCollectAvatarStateDec2026 RVA mismatch");
        Check(scanner.ResolveRelativeBranch(bridge.zoomRadiusUpdate.address + 0x194) == bridge.zoomRadiusSmoothDamp.address,
            "ZoomRadiusUpdate -> ZoomRadiusSmoothDamp call relationship mismatch");

        // 2. FpsUnlock (all 3 symbols)
        auto getFps = ResolveSymbol(scanner, Patterns::GetFrameCount, ResolverKind::RelativeBranch);
        if (!getFps && getFps.candidates == 0)
            getFps = ResolveSymbol(scanner, Patterns::GetFrameCountDec2026, ResolverKind::RelativeBranch);
        auto setFps = ResolveSymbol(scanner, Patterns::SetFrameCount, ResolverKind::RelativeBranch);
        if (!setFps && setFps.candidates == 0)
            setFps = ResolveSymbol(scanner, Patterns::SetFrameCountDec2026, ResolverKind::RelativeBranch);
        auto setSync = ResolveSymbol(scanner, Patterns::SetSyncCount, ResolverKind::RelativeBranch);
        if (!setSync && setSync.candidates == 0)
            setSync = ResolveSymbol(scanner, Patterns::SetSyncCountDec2026, ResolverKind::RelativeBranch);
        Check(getFps && getFps.address - base == 0x004D24D0, "GetFrameCountDec2026 target RVA mismatch");
        Check(setFps && setFps.address - base == 0x004EBD70, "SetFrameCountDec2026 target RVA mismatch");
        Check(setSync && setSync.address - base == 0x15100AF0, "SetSyncCountDec2026 target RVA mismatch");

        // 3. FastTeamPage (OpenTeamPage + OpenTeam E3 verified; CheckCanEnter MUST fail closed)
        const auto checkCanEnterLegacy = ResolveSymbol(scanner, Patterns::CheckCanEnter, ResolverKind::Direct);
        const auto checkCanEnterNov = ResolveSymbol(scanner, Patterns::CheckCanEnterNov2026, ResolverKind::Direct);
        Check(!checkCanEnterLegacy && !checkCanEnterNov, "CheckCanEnter must remain fail-closed (TBD)");
        const auto openTeamPage = ResolveSymbol(scanner, Patterns::OpenTeamPageDec2026, ResolverKind::Direct);
        const auto openTeam = ResolveSymbol(scanner, Patterns::OpenTeamDec2026, ResolverKind::Direct);
        Check(openTeamPage && openTeamPage.address - base == 0x0E041510, "OpenTeamPageDec2026 RVA mismatch");
        Check(openTeam && openTeam.address - base == 0x0F7E31C0, "OpenTeamDec2026 RVA mismatch");

        std::cout << "REAL_EXE_AUDIT: ALL 21 E3 SYMBOLS VERIFIED, 2 TBD SYMBOLS FAIL-CLOSED!\n";
    }
}

int main(int argc, char **argv)
{
    try
    {
        TestDumpSectionsUsesVirtualSize();
        TestSceneFadeDec2026DetourExecution();
        TestZoomDec2026DetourEncoding();
        std::cout << "SYNTHETIC_TESTS: PASS\n";
        if (argc >= 2)
        {
            TestRealExecutable(argv[1]);
        }
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "TEST FAILURE: " << error.what() << '\n';
        return 1;
    }
}
