#pragma once

// How player_camera_transform picks the local player (docs/loot-menu.md 9.9). Pure, so
// tests/loot_core_test.cpp checks it against the exe copy.
//
// LocalPlayerData is a world resource: every record of that system points at the same one. The
// game loops over all networked players and keeps the one whose entity id equals
// LocalPlayerData+4. The entity ids come from the job frame, whose layout changes between builds
// (0x7E0 on client 1076226, 0x830 on build 26430625), so the offset is decoded from the code.
// A wrong offset silently falls back to the first player of the list, which may be a guest.
//
// Build 26430625:
//   2B7912/2B7925  mov r8d,50h; lea rdx,[rsp+60h]           the iterator's record buffer
//   2B79E0  mov rbx,[rsp+78h]                               record+18h: LocalPlayerData
//   2B79E5  lea rdx,[rbp+168h]; mov rcx,rdi; call 9BF9E0    entity id of the current record
//   2B79F4  mov rdx,rbx; mov ecx,[rax]; call 3BB740         LocalPlayerData+4 == id?
//   2B79FE  test al,al; je next

#include "rework/exe_image.h"

#include <cstdint>

namespace LocalPlayerLayout
{
    struct Layout
    {
        std::uint32_t entityList = 0;     // job frame -> array of 16-byte entries, entity id first
        std::uint64_t entityIdHelper = 0; // RVA; the magnet gets its player id from the same helper
    };

    // LocalPlayerData offsets are fixed by the compare helper's body (39 4A 04) and by the record
    // slot (+18h), both checked below.
    constexpr std::uint32_t kLocalIdOffset = 4;

    // Call it before anything hooks the camera system.
    inline bool Decode(const MinimapImage::ImageView& image, std::uint64_t cameraRva, Layout& out)
    {
        out = Layout{};
        if (cameraRva == 0)
            return false;
        std::uint64_t filter[2] = {};
        if (MinimapImage::FindPatternRvas(image, cameraRva, 0x200,
                "48 8B 5C 24 ?? 48 8D 95 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? 48 8B D3 8B 08 E8 ?? ?? ?? ?? 84 C0 0F 84",
                filter, 2) != 1)
            return false;
        std::uint64_t record[3] = {};
        if (MinimapImage::FindPatternRvas(image, cameraRva, 0x40, "41 B8 50 00 00 00 48 8D 54 24 ??", record, 3) != 2)
            return false;
        const std::uint8_t* data = image.At(filter[0] + 4, 1);
        const std::uint8_t* first = image.At(record[0] + 10, 1);
        const std::uint8_t* second = image.At(record[1] + 10, 1);
        if (data == nullptr || first == nullptr || second == nullptr || first[0] != second[0] || data[0] != first[0] + 0x18)
            return false;

        std::uint64_t idHelper = 0, sameHelper = 0;
        if (!MinimapImage::DecodeRel32Call(image, filter[0] + 0x0F, idHelper) ||
            !MinimapImage::DecodeRel32Call(image, filter[0] + 0x19, sameHelper))
            return false;
        MinimapImage::BytePattern idBody, sameBody;
        // index = [ctx+8]; 0 -> id 0; else [[*ctx + list] + (index - 1) * 16]
        MinimapImage::ParsePattern("8B 41 08 4C 8B C2 85 C0 75 06 89 02 48 8B C2 C3 8D 50 FF 48 8B 01 48 03 D2 48 8B 88 "
            "?? ?? ?? ?? 8B 04 D1 41 89 00 49 8B C0 C3", idBody);
        MinimapImage::ParsePattern("39 4A 04 0F 94 C0 C3", sameBody); // cmp [rdx+4],ecx; sete al; ret
        std::uint32_t list = 0;
        if (!MinimapImage::MatchPatternAt(image, idHelper, idBody) || !MinimapImage::MatchPatternAt(image, sameHelper, sameBody) ||
            !image.ReadRva(idHelper + 28, list) || list == 0 || list > 0x4000 || (list & 7) != 0)
            return false;
        out.entityList = list;
        out.entityIdHelper = idHelper;
        return true;
    }
}
