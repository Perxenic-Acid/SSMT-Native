#include "Core/HookManager.h"
#include "Core/PatternScanner.h"
#include "Core/SymbolResolver.h"
#include "Games/Genshin/Features/CameraTweaks/CameraZoom.h"
#include "Games/Genshin/Features/CameraTweaks/CharacterVisibility.h"
#include "Games/Genshin/Features/FastTeamPage/FastTeamPage.h"
#include "Games/Genshin/GenshinCameraBridge.h"
#include "Games/Genshin/GenshinPatterns.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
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
        std::size_t size = 0;
        explicit VirtualImage(std::size_t imageSize)
            : base(static_cast<std::uint8_t *>(VirtualAlloc(
                  nullptr, imageSize, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))),
              size(imageSize)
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

    void InitSyntheticPe(VirtualImage &image, std::uint32_t textRva, std::uint32_t textSize)
    {
        auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(image.base);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;
        auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(image.base + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->FileHeader.NumberOfSections = 1;
        nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(image.size);
        auto *section = IMAGE_FIRST_SECTION(nt);
        std::memcpy(section->Name, ".text", 5);
        section->VirtualAddress = textRva;
        section->Misc.VirtualSize = textSize;
        section->SizeOfRawData = textSize;
        section->Characteristics = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE;
    }

    void WriteRel32(std::uint8_t *instr, std::size_t dispOffset, std::size_t instrLen, const void *target)
    {
        const auto delta = reinterpret_cast<std::intptr_t>(target) -
            reinterpret_cast<std::intptr_t>(instr + instrLen);
        const auto rel = static_cast<std::int32_t>(delta);
        std::memcpy(instr + dispOffset, &rel, sizeof(rel));
    }

    std::string ComputeSha256Hex(const std::uint8_t *data, std::size_t len)
    {
        static constexpr std::uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
        };
        auto rotr = [](std::uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); };
        std::uint32_t h[8] = {
            0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
            0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
        };
        auto processBlock = [&](const std::uint8_t *blk)
        {
            std::uint32_t w[64]{};
            for (int i = 0; i < 16; ++i)
                w[i] = (static_cast<std::uint32_t>(blk[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(blk[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(blk[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(blk[i * 4 + 3]);
            for (int i = 16; i < 64; ++i)
            {
                const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
            for (int i = 0; i < 64; ++i)
            {
                const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                const std::uint32_t ch = (e & f) ^ ((~e) & g);
                const std::uint32_t t1 = hh + S1 + ch + K[i] + w[i];
                const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                const std::uint32_t t2 = S0 + maj;
                hh = g; g = f; f = e; e = d + t1;
                d = c; c = b; b = a; a = t1 + t2;
            }
            h[0] += a; h[1] += b; h[2] += c; h[3] += d;
            h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        };
        std::size_t pos = 0;
        for (; pos + 64 <= len; pos += 64) processBlock(data + pos);
        std::uint8_t tail[128]{};
        const std::size_t rem = len - pos;
        if (rem) std::memcpy(tail, data + pos, rem);
        tail[rem] = 0x80;
        const std::size_t padLen = (rem + 1 + 8 <= 64) ? 64 : 128;
        const std::uint64_t bitLen = static_cast<std::uint64_t>(len) * 8ULL;
        for (int i = 0; i < 8; ++i)
            tail[padLen - 1 - i] = static_cast<std::uint8_t>((bitLen >> (i * 8)) & 0xFFU);
        processBlock(tail);
        if (padLen == 128) processBlock(tail + 64);

        std::ostringstream oss;
        oss << std::hex << std::setfill('0');
        for (std::uint32_t v : h) oss << std::setw(8) << v;
        return oss.str();
    }

    void TestDumpSectionsUsesVirtualSize()
    {
        VirtualImage image(0x3000);
        InitSyntheticPe(image, 0x1000, 0x1234);
        auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(image.base + 0x80);
        IMAGE_FIRST_SECTION(nt)->SizeOfRawData = 0x1400;

        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));
        std::ostringstream out;
        const auto flags = out.flags();
        scanner.DumpSections(out);
        Check(out.flags() == flags, "DumpSections must preserve the caller's number format");
        const auto text = out.str();
        Check(text.find("VirtualSize=0x1234") != std::string::npos,
            "DumpSections must print section.Misc.VirtualSize");
        Check(text.find("RawSize=0x1400") != std::string::npos,
            "DumpSections must still print section.SizeOfRawData");
    }

    void TestSymbolResolverFilteringAndNegatives()
    {
        VirtualImage image(0x4000);
        InitSyntheticPe(image, 0x1000, 0x2000);
        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));

        // 1. Empty match -> fail-closed
        const auto empty = ResolveSymbol(scanner, "DE AD BE EF CA FE", ResolverKind::Direct);
        Check(!empty && empty.candidates == 0 && empty.validatedCandidates == 0,
            "Empty match must fail closed with raw=0, validated=0");

        // 2. Two identical raw matches; without validator -> ambiguous fail-closed
        static constexpr std::uint8_t marker[] = {0x90, 0x48, 0x89, 0xE5, 0xDE, 0xAD, 0xBE, 0xEF};
        std::memcpy(image.base + 0x1100, marker, sizeof(marker));
        std::memcpy(image.base + 0x1200, marker, sizeof(marker));
        image.base[0x1100 + sizeof(marker)] = 0x11;
        image.base[0x1200 + sizeof(marker)] = 0x22;

        const auto amb = ResolveSymbol(scanner, "90 48 89 E5 DE AD BE EF", ResolverKind::Direct);
        Check(!amb && amb.candidates == 2 && amb.validatedCandidates == 2,
            "Ambiguous validated matches must fail closed with raw=2, validated=2");

        // 3. Validator filters 2 raw matches down to 1 validated match -> must succeed
        auto pickSecond = [](const PatternScanner &sc, std::uintptr_t addr) -> bool {
            static constexpr std::uint8_t tag[] = {0x22};
            return sc.MatchBytes(addr + sizeof(marker), tag, sizeof(tag));
        };
        const auto filtered = ResolveSymbol(scanner, "90 48 89 E5 DE AD BE EF",
            ResolverKind::Direct, pickSecond);
        Check(filtered && filtered.candidates == 2 && filtered.validatedCandidates == 1 &&
              filtered.address == scanner.BaseAddress() + 0x1200,
            "Validator must filter raw candidates before uniqueness check");

        // 4. RelativeBranch pointing outside executable section -> fail-closed
        image.base[0x1300] = 0xE8;
        WriteRel32(image.base + 0x1300, 1, 5, image.base + 0x3500); // outside .text
        image.base[0x1305] = 0xAA;
        image.base[0x1306] = 0xBB;
        image.base[0x1307] = 0xCC;
        const auto badBranch = ResolveSymbol(scanner, "E8 ?? ?? ?? ?? AA BB CC",
            ResolverKind::RelativeBranch);
        Check(!badBranch && badBranch.candidates == 1 && badBranch.validatedCandidates == 0,
            "RelativeBranch targeting non-executable page must fail closed");
    }

    void TestEventCameraDec2026Negatives()
    {
        VirtualImage image(0x6000);
        InitSyntheticPe(image, 0x1000, 0x4000);

        auto writeEventCamera = [&](std::size_t fnOff, std::size_t execOff)
        {
            static constexpr std::uint8_t entry[] = {
                0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0xD7, 0x48,
                0x89, 0xCE, 0x80, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x80,
                0x3D, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x96, 0xE0,
                0x04, 0x00, 0x00, 0x48, 0x85, 0xD2, 0x74, 0x17, 0x80, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0F,
                0x84, 0x00, 0x00, 0x00, 0x00, 0x80, 0x7A, 0x68, 0x01, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x48,
                0x8B, 0x96, 0x48, 0x0B, 0x00, 0x00, 0x48, 0x85, 0xD2, 0x74, 0x17,
            };
            static constexpr std::uint8_t preCall[] = {
                0x48, 0x89, 0xF1, 0x48, 0x89, 0xC2, 0x41, 0xB8, 0x05, 0x00, 0x00, 0x00,
            };
            static constexpr std::uint8_t postCall[] = {
                0xB0, 0x01, 0x48, 0x83, 0xC4, 0x38, 0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5E, 0x41, 0x5F, 0xC3,
            };
            static constexpr std::uint8_t execPrologue[] = {
                0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
                0xB8, 0xA8, 0x1B, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x48, 0x29, 0xC4,
            };
            std::memcpy(image.base + fnOff, entry, sizeof(entry));
            std::memcpy(image.base + fnOff + 0x196, preCall, sizeof(preCall));
            image.base[fnOff + 0x1A2] = 0xE8;
            WriteRel32(image.base + fnOff + 0x1A2, 1, 5, image.base + execOff);
            std::memcpy(image.base + fnOff + 0x1A7, postCall, sizeof(postCall));
            std::memcpy(image.base + execOff, execPrologue, sizeof(execPrologue));
        };

        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));
        CameraPolicyConfig cfg{};
        cfg.disableCharacterFade = false;
        cfg.disableEventCameraMovement = true;
        std::ostringstream log;

        // Missing -> fail-closed
        Check(!ResolveCameraBridge(scanner, cfg, log).eventCamera,
            "Missing EventCamera must fail closed");

        // Valid single copy -> resolves
        writeEventCamera(0x1000, 0x3000);
        const auto ok = ResolveCameraBridge(scanner, cfg, log).eventCamera;
        Check(ok && ok.address == scanner.BaseAddress() + 0x1000 &&
              ok.candidates == 1 && ok.validatedCandidates == 1,
            "Valid synthetic EventCameraDec2026 must resolve uniquely");

        // Disabled config -> performs no discovery
        cfg.disableEventCameraMovement = false;
        const auto disabled = ResolveCameraBridge(scanner, cfg, log).eventCamera;
        Check(!disabled && disabled.candidates == 0,
            "Disabled EventCamera config must not resolve");
        cfg.disableEventCameraMovement = true;

        // Corrupted Execute prologue -> fail-closed
        image.base[0x3000 + 13] ^= 1;
        Check(!ResolveCameraBridge(scanner, cfg, log).eventCamera,
            "EventCamera with wrong Execute target prologue must fail closed");
        image.base[0x3000 + 13] ^= 1;

        // Corrupted mov al, 1 -> fail-closed
        image.base[0x1000 + 0x1A8] ^= 1;
        Check(!ResolveCameraBridge(scanner, cfg, log).eventCamera,
            "EventCamera with wrong AL=1 return byte must fail closed");
        image.base[0x1000 + 0x1A8] ^= 1;

        // Ambiguous (two valid copies) -> fail-closed
        writeEventCamera(0x2000, 0x3000);
        const auto dup = ResolveCameraBridge(scanner, cfg, log).eventCamera;
        Check(!dup && dup.candidates == 2 && dup.validatedCandidates == 2,
            "Ambiguous EventCameraDec2026 must fail closed");
    }

    void TestBlenderDec2026LayoutAndNegatives()
    {
        VirtualImage image(0x5000);
        InitSyntheticPe(image, 0x1000, 0x2000);

        static constexpr std::uint8_t prologue[] = {
            0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
            0xB8, 0xE8, 0x19, 0x00, 0x00, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x48, 0x29, 0xC4,
            0x44, 0x0F, 0x29, 0x8C, 0x24, 0xD0, 0x19, 0x00, 0x00,
        };
        static constexpr std::uint8_t timers[] = {
            0xF3, 0x0F, 0x10, 0xBE, 0xDC, 0x01, 0x00, 0x00,
            0xF3, 0x44, 0x0F, 0x10, 0x8E, 0xE0, 0x01, 0x00, 0x00,
            0x0F, 0x28, 0xC7,
            0xF3, 0x0F, 0x58, 0xC1,
            0xF3, 0x0F, 0x11, 0x86, 0xDC, 0x01, 0x00, 0x00,
        };
        static constexpr std::uint8_t loadOnePrefix[] = {0xF3, 0x44, 0x0F, 0x10, 0x05};

        std::memcpy(image.base + 0x1000, prologue, sizeof(prologue));
        std::memcpy(image.base + 0x1000 + 0x4B, timers, sizeof(timers));
        std::memcpy(image.base + 0x1000 + 0x7D, loadOnePrefix, sizeof(loadOnePrefix));
        const float one = 1.0f;
        std::memcpy(image.base + 0x4000, &one, sizeof(one));
        WriteRel32(image.base + 0x1000 + 0x7D, 5, 9, image.base + 0x4000);

        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));
        CameraPolicyConfig cfg{};
        cfg.disableCharacterFade = false;
        cfg.disableTransitionBlend = true;
        std::ostringstream log;

        const auto bridge = ResolveCameraBridge(scanner, cfg, log);
        Check(bridge.blenderTick && bridge.blenderElapsedIndex == 119 && bridge.blenderDurationIndex == 120,
            "Dec2026 blender must dispatch to indices 119/120");

        // Verify Dec2026 field update does not touch legacy +0x60/+0x64 (indices 24/25)
        std::array<float, 128> state{};
        state[24] = 12.5f;
        state[25] = 3.25f;
        state[119] = 0.1f;
        state[120] = 2.5f;
        const float duration = state[bridge.blenderDurationIndex];
        if (std::isfinite(duration) && duration > 0.0f)
            state[bridge.blenderElapsedIndex] = duration;
        Check(state[119] == 2.5f && state[24] == 12.5f && state[25] == 3.25f,
            "Dec2026 blender update must preserve unrelated legacy +0x60/+0x64 fields");

        // Corrupted 1.0f constant -> fail-closed
        const float two = 2.0f;
        std::memcpy(image.base + 0x4000, &two, sizeof(two));
        Check(!ResolveCameraBridge(scanner, cfg, log).blenderTick,
            "Dec2026 blender with non-1.0f constant must fail closed");
    }

    void TestZoomMixedProfileFailClosed()
    {
        VirtualImage image(0x3000);
        InitSyntheticPe(image, 0x1000, 0x1000);
        PatternScanner scanner(reinterpret_cast<HMODULE>(image.base));
        GenshinCameraBridge partialBridge{};
        partialBridge.inputZoomTick.address = scanner.BaseAddress() + 0x1000;
        partialBridge.inputZoomTick.candidates = 1;
        partialBridge.inputZoomTick.validatedCandidates = 1;
        // Remaining 7 symbols intentionally missing -> must refuse partial installation
        std::ostringstream log;
        Check(!InstallCameraZoomHooks(scanner, partialBridge, log),
            "Incomplete/mixed Zoom profile must fail closed without partial hooks");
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

    void TestTeamCountdown()
    {
        std::array<std::byte, 0x28> iterator{};
        std::array<std::byte, 0x770> view{};
        auto *owner = view.data();
        FastTeamPage::AdvanceTeamCountdown(nullptr);
        auto run = [&](std::int32_t phase, float duration, float elapsed, bool advance) {
            std::memcpy(iterator.data() + 0x20, &phase, sizeof(phase));
            std::memcpy(view.data() + 0x670, &duration, sizeof(duration));
            std::memcpy(view.data() + 0x768, &elapsed, sizeof(elapsed));
            auto expected = view;
            if (advance) std::memcpy(expected.data() + 0x768, &duration, sizeof(duration));
            const auto original = iterator;
            FastTeamPage::AdvanceTeamCountdown(iterator.data());
            Check(iterator == original && view == expected, "Unexpected team countdown state change");
        };
        run(1, 2, 0.25f, false);
        std::memcpy(iterator.data() + 0x10, &owner, sizeof(owner));
        run(0, 2, 0.25f, false);
        run(-1, 2, 0.25f, false);
        run(1, 2, 0.25f, true);
        run(1, 2, 0, true);
        run(1, 2, 2.5f, false);
        run(1, 2, -1, false);
        run(1, std::numeric_limits<float>::infinity(), 0, false);
        run(1, 2, std::numeric_limits<float>::quiet_NaN(), false);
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

        const auto &tick = ZoomClampSitesDec2026.back();
        const auto &moving = ZoomClampSitesDec2026[8];
        Check(tick.function == ZoomFunction::DistanceTick && tick.pattern == moving.pattern &&
              MakeZoomClampDetour(tick, 1234) == MakeZoomClampDetour(moving, 1234),
            "Tick final distance must pass through the same radius as the moving update");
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

        const std::string sha256 = ComputeSha256Hex(raw.data(), raw.size());
        std::cout << "REAL_EXE_SHA256=" << sha256 << '\n';
        Check(sha256 == "b77b586ddc5d69ec7f1f70db3c44dcf18fe2a59842f7277427215a4c99f7645e",
            "YuanShen.exe SHA-256 mismatch with Dec2026 reference sample");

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

        std::size_t verified = 0;
        auto assertSymbol = [&](const char *name, const ResolvedSymbol &sym,
            std::uintptr_t expectedRva, ResolverKind expectedKind)
        {
            std::cout << "  [" << name << "] kind="
                      << (sym.kind == ResolverKind::Direct ? "Direct" : "RelativeBranch")
                      << " raw=" << sym.candidates
                      << " validated=" << sym.validatedCandidates
                      << " rva=0x" << std::hex << (sym ? sym.address - base : 0) << std::dec
                      << " status=" << sym.validation << '\n';
            Check(static_cast<bool>(sym), name);
            Check(sym.kind == expectedKind, name);
            Check(sym.validatedCandidates == 1, name);
            Check(sym.address - base == expectedRva, name);
            ++verified;
        };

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

        // FOV + Cutscene
        assertSymbol("ChangeFov", bridge.setFov, 0x01514310, ResolverKind::Direct);
        Check(bridge.setFovVoidAbi, "Dec2026 SetFov must select void ABI profile");
        assertSymbol("FindString", bridge.findString, 0x0003CDB0, ResolverKind::Direct);
        assertSymbol("FindGameObject", bridge.findGameObject, 0x004CA590, ResolverKind::Direct);
        assertSymbol("GetActive", bridge.getActive, 0x004D5A60, ResolverKind::Direct);
        Check(bridge.getActive.candidates == 120 && bridge.getActive.validatedCandidates == 1,
            "GetActiveDec2026 must filter 120 raw matches down to 1 validated match");
        Check(bridge.SupportsCutsceneState(), "Cutscene state must be supported");

        // InputSmoothing & TransitionBlend
        assertSymbol("CameraUpdateView", bridge.updateView, 0x06C6A880, ResolverKind::Direct);
        assertSymbol("CameraStateBlenderTick", bridge.blenderTick, 0x06C12230, ResolverKind::Direct);
        Check(bridge.blenderElapsedIndex == 119 && bridge.blenderDurationIndex == 120,
            "Blender timer indices must match Dec2026 layout (+0x1DC/+0x1E0)");

        // CharacterVisibility
        assertSymbol("PlayerPerspective", bridge.playerPerspective, 0x09BC2BF0, ResolverKind::RelativeBranch);
        Check(bridge.playerPerspectiveVoidAbi, "Dec2026 PlayerPerspective must select void ABI profile");
        assertSymbol("SceneCameraFade", bridge.sceneCameraFade, 0x0AFD7120, ResolverKind::Direct);

        // EventCamera (now uniquely verified on Dec2026)
        assertSymbol("EventCamera", bridge.eventCamera, 0x0CD8EA80, ResolverKind::Direct);
        Check(scanner.ResolveRelativeBranch(bridge.eventCamera.address + 0x1A2) == base + 0x0CD98520,
            "EventCamera downstream Execute call target mismatch");

        // CameraZoom (all 8 functions + call relationship)
        assertSymbol("InputZoomTick", bridge.inputZoomTick, 0x0EA8DBB0, ResolverKind::Direct);
        assertSymbol("InputZoomAdjust", bridge.inputZoomAdjust, 0x0EA90440, ResolverKind::Direct);
        assertSymbol("UpdateManualLocateRatio", bridge.updateManualLocateRatio, 0x0AE6EA90, ResolverKind::Direct);
        assertSymbol("ScriptedManualLocateRatio", bridge.scriptedManualLocateRatio, 0x0AE6B290, ResolverKind::Direct);
        assertSymbol("ZoomDistanceLimit", bridge.zoomDistanceLimit, 0x0A448490, ResolverKind::Direct);
        assertSymbol("ZoomDistanceTick", bridge.zoomDistanceTick, 0x0A4467D0, ResolverKind::Direct);
        const auto tick = bridge.zoomDistanceTick.address;
        Check(scanner.ResolveRelativeBranch(tick + 0x33D) == bridge.zoomRadiusUpdate.address &&
              scanner.ResolveRelativeBranch(tick + 0x401) == scanner.ResolveRelativeBranch(bridge.zoomDistanceLimit.address + 0x84),
            "Distance Tick must call the same radius update and minimum getter");
        auto &writeback = image.base[tick - base + 0x42D];
        writeback ^= 1;
        Check(!ValidateZoomFunction(scanner, tick, ZoomFunction::DistanceTick),
            "A different final distance store must reject the profile");
        writeback ^= 1;
        auto &call = image.base[tick - base + 0x33E];
        call ^= 1;
        std::ostringstream rejected;
        Check(!InstallCameraZoomHooks(scanner, bridge, rejected) &&
              rejected.str().find("unverified final distance update") != std::string::npos,
            "An unrelated radius update must reject the whole zoom installation");
        call ^= 1;
        assertSymbol("ZoomRadiusUpdate", bridge.zoomRadiusUpdate, 0x0A447E90, ResolverKind::Direct);
        assertSymbol("ZoomRadiusSmoothDamp", bridge.zoomRadiusSmoothDamp, 0x06F68680, ResolverKind::Direct);
        assertSymbol("ZoomCollectAvatarState", bridge.zoomCollectAvatarState, 0x0C0A6780, ResolverKind::Direct);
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
        assertSymbol("GetFrameCount", getFps, 0x004D24D0, ResolverKind::RelativeBranch);
        assertSymbol("SetFrameCount", setFps, 0x004EBD70, ResolverKind::RelativeBranch);
        assertSymbol("SetSyncCount", setSync, 0x15100AF0, ResolverKind::RelativeBranch);

        // 旧版误识别的活动页面不再作为配队成功依据。
        const auto checkCanEnterLegacy = ResolveSymbol(scanner, Patterns::CheckCanEnter, ResolverKind::Direct);
        const auto checkCanEnterNov = ResolveSymbol(scanner, Patterns::CheckCanEnterNov2026, ResolverKind::Direct);
        Check(!checkCanEnterLegacy && checkCanEnterLegacy.candidates == 0 &&
              !checkCanEnterNov && checkCanEnterNov.candidates == 0,
            "Legacy/Nov2026 CheckCanEnter must not falsely match Dec2026");
        const auto checkCanEnter = ResolveSymbol(scanner, Patterns::CheckCanEnterDec2026, ResolverKind::Direct);
        const auto countdown = FastTeamPage::ResolveTeamCountdown(scanner, checkCanEnter.address);
        const auto openTeam = ResolveSymbol(scanner, Patterns::OpenTeamDec2026, ResolverKind::Direct);
        assertSymbol("CheckCanEnter", checkCanEnter, 0x100B16D0, ResolverKind::Direct);
        assertSymbol("TeamCountdown", countdown, 0x1010CD10, ResolverKind::Direct);
        assertSymbol("OpenTeam", openTeam, 0x0F7E31C0, ResolverKind::Direct);
        Check(!FastTeamPage::ResolveTeamCountdown(scanner, openTeam.address),
            "A countdown unrelated to the team entry condition must be rejected");
        auto &entryCall = image.base[countdown.address - base + 0x195];
        entryCall = 0xE9;
        Check(!FastTeamPage::ResolveTeamCountdown(scanner, checkCanEnter.address),
            "An unconditional jump must not be mistaken for the team condition call");
        entryCall = 0xE8;
        auto &timerStore = image.base[countdown.address - base + 0x127];
        timerStore ^= 1;
        Check(!FastTeamPage::ResolveTeamCountdown(scanner, checkCanEnter.address),
            "A changed timer store must reject the countdown");
        timerStore ^= 1;

        std::cout << "REAL_EXE_AUDIT: " << verified << " symbol and layout checks passed (offline).\n";
    }
}

int main(int argc, char **argv)
{
    try
    {
        // 离线扫描不应依赖用户目录，也不能向实机日志追加合成样本。
        Check(SetEnvironmentVariableW(L"LOCALAPPDATA", L"") != FALSE,
            "Failed to isolate the offline test process");
        TestDumpSectionsUsesVirtualSize();
        TestSymbolResolverFilteringAndNegatives();
        TestEventCameraDec2026Negatives();
        TestBlenderDec2026LayoutAndNegatives();
        TestZoomMixedProfileFailClosed();
        TestSceneFadeDec2026DetourExecution();
        TestTeamCountdown();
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
