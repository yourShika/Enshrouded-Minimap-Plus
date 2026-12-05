#pragma once

// The ECS iterator functions, from the two calls at the start of player_camera_transform. The
// hooks call them directly, so a wrong target would run unrelated game code: the whole call
// sequence must match once, not just any E8 byte. Pure, tested by tests/rework_markers_test.cpp.
//
//   mov r8d,50h; lea rdx,[rsp+d8]; mov rdi,rcx; call iter_init    (record of 50h bytes)
//   mov r8d,50h; lea rdx,[rsp+d8]; mov rcx,rdi; call iter_next    (the same record)
//   test al,al; je end

#include "rework/exe_image.h"

#include <cstdint>

namespace CameraIterators
{
    constexpr std::size_t kScanBytes = 0x60;

    struct Targets
    {
        std::uint64_t init = 0;           // RVAs
        std::uint64_t next = 0;
    };

    inline bool Decode(const MinimapImage::ImageView& image, std::uint64_t cameraRva, Targets& out)
    {
        out = Targets{};
        std::uint64_t site = 0;
        if (!MinimapImage::IsFunctionStartRva(image, cameraRva) ||
            MinimapImage::FindPatternRvas(image, cameraRva, kScanBytes,
                "41 B8 50 00 00 00 48 8D 54 24 ?? 48 8B F9 E8 ?? ?? ?? ?? "
                "41 B8 50 00 00 00 48 8D 54 24 ?? 48 8B CF E8 ?? ?? ?? ?? 84 C0 0F 84", &site, 1) != 1)
            return false;
        std::uint8_t initRecord = 0, nextRecord = 0;
        Targets found;
        if (!image.ReadRva(site + 0x0A, initRecord) || !image.ReadRva(site + 0x1D, nextRecord) || initRecord != nextRecord ||
            !MinimapImage::DecodeRel32Call(image, site + 0x0E, found.init) ||
            !MinimapImage::DecodeRel32Call(image, site + 0x21, found.next) || found.init == found.next ||
            !MinimapImage::IsFunctionStartRva(image, found.init) || !MinimapImage::IsFunctionStartRva(image, found.next))
            return false;
        out = found;
        return true;
    }
}
