// Reads the live hitboxes of a battle object (a fighter or a shot) from the game's memory.
//
// The idea and the first map of these structures come from 473671866's KOF XV hitbox viewer (MIT,
// https://github.com/473671866/hitbox, notice in docs/licenses/473671866-hitbox.txt). City of the Wolves keeps them
// almost the same way; the offsets here were read from its own code (build of 2026-12-17, see NOTES.md).
#pragma once
#include <cstdint>
#include <cstring>

namespace hitbox
{
    // Drawn in this order, so what hits lies on top.
    enum class Kind : uint8_t { Push, Guard, Throwable, Hurt, Special, Shot, Throw, Attack, Count };

    struct Box
    {
        float x0, y0, x1, y1; // battle units, x0 < x1 and y0 < y1, y up
        Kind kind;
        uint8_t type;         // the game's own type: hurtbox type, or attack record type
        int flags;
        int8_t who = -1;      // the player it belongs to, -1 = a shot
    };

    constexpr int kMaxBoxes = 48;
    struct List { Box box[kMaxBoxes]; int count = 0; };

    // Battle object
    constexpr int kActions = 0x38, kAttacks = 0x68, kPos = 0xA0, kPosOffset = 0xDC, kFacing = 0x154, kAction = 0x170, kFrame = 0x180;
    // Tables: +0x1C count, +0x20 entries
    constexpr int kTableCount = 0x1C, kTableData = 0x20, kActionSize = 0x30, kAttackSize = 0x2AE, kBoxSize = 0x34;
    constexpr int kPushBoxes = 3, kHurtBoxes = 4, kAttackBoxes = 5; // collection types

    // A box this big in both directions covers the whole stage: the hits of a throw or a super that has already caught
    // the other side. It says nothing about reach.
    constexpr float kScripted = 60;

    template <class T> T get(const uint8_t* p, int at)
    {
        T v;
        std::memcpy(&v, p + at, sizeof(T));
        return v;
    }

    // false = not a box that is worth showing.
    inline bool attackKind(int type, Kind& kind)
    {
        if (type == 5) return false; // only makes the other side guard, hits nothing
        kind = type == 1 ? Kind::Shot : type == 2 ? Kind::Throw : Kind::Attack;
        return true;
    }

    inline Kind hurtKind(int type)
    {
        switch (type)
        {
        case 1: case 4: case 11: case 12: case 13: return Kind::Hurt; // 4 = lying down; the game tests the others for any hit
        case 2: return Kind::Throwable;
        case 3: return Kind::Guard;
        default: return Kind::Special; // shot cancel / reflect, guard point, counter, evasion, armor
        }
    }

    // What is written in the box.
    inline const char* nameOf(const Box& b)
    {
        switch (b.kind)
        {
        case Kind::Push:      return "Push";
        case Kind::Guard:     return "Guard";
        case Kind::Throwable: return "Throw hurt";
        case Kind::Hurt:      return b.type == 4 ? "On the ground" : "Hurt";
        case Kind::Shot:      return "Projectile";
        case Kind::Throw:     return "Throw";
        case Kind::Special:
            switch (b.type)
            {
            case 5: return "Stops projectiles";
            case 6: return "Reflector";
            case 7: return "Guard point";
            case 8: return "Counter";
            default: return "Special";
            }
        default:              return "Attack";
        }
    }

    // Adds the boxes of the object's current action and frame. The caller guards against bad pointers.
    inline void read(const uint8_t* obj, List& out)
    {
        const auto table = get<const uint8_t*>(obj, kActions);
        const int action = get<int>(obj, kAction), frame = get<int>(obj, kFrame);
        if (!table || action < 0 || action >= get<int>(table, kTableCount)) return;
        const auto entries = get<const uint8_t*>(table, kTableData);
        if (!entries) return;
        const uint8_t* entry = entries + static_cast<size_t>(action) * kActionSize;
        const int collections = get<int>(entry, 0x24);
        const auto first = get<const uint8_t*>(entry, 0x28);
        if (!first || collections <= 0 || collections > 256) return;
        const auto attacks = get<const uint8_t*>(obj, kAttacks);
        const bool mirrored = get<int>(obj, kFacing) != 0;
        const float x = get<float>(obj, kPos), y = get<float>(obj, kPos + 4);

        for (int c = 0; c < collections; ++c)
        {
            const uint8_t* col = first + c * 0x10;
            const int count = get<int>(col, 0), type = get<int>(col, 4);
            const auto boxes = get<const uint8_t*>(col, 8);
            if (type < kPushBoxes || type > kAttackBoxes || !boxes || count <= 0 || count > 4096) continue;
            for (int i = 0; i < count && out.count < kMaxBoxes; ++i)
            {
                const uint8_t* b = boxes + i * kBoxSize;
                if (get<int>(b, 0) != frame) continue;
                const int id = get<int>(b, 4);
                Box box{};
                box.flags = get<int>(b, 0xC);
                if (type == kPushBoxes) box.kind = Kind::Push;
                else if (id <= 0) continue; // an empty entry: the box ends here
                else if (type == kHurtBoxes)
                {
                    box.type = static_cast<uint8_t>(get<int>(b, 8));
                    box.kind = hurtKind(box.type);
                }
                else
                {
                    if (!attacks || id >= get<int>(attacks, kTableCount)) continue;
                    const auto records = get<const uint8_t*>(attacks, kTableData);
                    if (!records) continue;
                    box.type = static_cast<uint8_t>(get<int>(records + static_cast<size_t>(id) * kAttackSize, 0));
                    box.flags = 0; // the rectangle starts here in an attack box
                    if (!attackKind(box.type, box.kind)) continue;
                }
                float r[4]; // x, y of the top, width, height; seen from an object that isn't mirrored
                std::memcpy(r, b + (type == kAttackBoxes ? 0xC : 0x1C), sizeof(r));
                if (r[2] == 0 || r[3] == 0) continue;
                if (r[2] >= kScripted && r[3] >= kScripted) continue;
                float left = mirrored ? -r[0] - r[2] : r[0], top = r[1];
                left += x;
                top += y;
                if (!(box.flags & 0x80000)) // fixed to the object's own position
                {
                    left += get<float>(obj, kPosOffset);
                    top += get<float>(obj, kPosOffset + 4);
                }
                const float right = left + r[2], bottom = top - r[3];
                box.x0 = left < right ? left : right;
                box.x1 = left < right ? right : left;
                box.y0 = bottom < top ? bottom : top;
                box.y1 = bottom < top ? top : bottom;
                out.box[out.count++] = box;
            }
        }
    }
}
