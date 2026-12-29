// A made-up battle object read through the hitbox reader.
// g++ -std=c++17 -Wall -Wextra tests/hitboxes_tests.cpp -o hitboxes_tests && ./hitboxes_tests
#include "../src/hitboxes.h"
#include <cstdio>
#include <vector>

using namespace hitbox;
static int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; std::printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

template <class T> static void put(std::vector<uint8_t>& v, size_t at, T x) { std::memcpy(v.data() + at, &x, sizeof(T)); }
static std::vector<uint8_t> boxAt(int frame, int id, int type, int flags, int rectAt, float x, float y, float w, float h)
{
    std::vector<uint8_t> b(kBoxSize);
    put(b, 0, frame); put(b, 4, id);
    if (rectAt != 0xC) { put(b, 8, type); put(b, 0xC, flags); }
    const float r[4] = {x, y, w, h};
    for (int i = 0; i < 4; ++i) put(b, rectAt + i * 4, r[i]);
    return b;
}

int main()
{
    std::vector<uint8_t> obj(0x200), acts(0x28), attacks(0x28), entries(3 * kActionSize), records(4 * kAttackSize), cols(4 * 0x10);
    std::vector<uint8_t> push = boxAt(7, 0, 0, 0, 0x1C, -2, 10, 4, 10), hurt, attack;
    auto add = [](std::vector<uint8_t>& to, std::vector<uint8_t> b) { to.insert(to.end(), b.begin(), b.end()); };
    add(hurt, boxAt(6, 1, 1, 0, 0x1C, 0, 1, 1, 1));       // another frame
    add(hurt, boxAt(7, 1, 1, 0, 0x1C, -3, 16, 5, 6));
    add(hurt, boxAt(7, 0, 1, 0, 0x1C, 0, 1, 1, 1));       // empty entry
    add(hurt, boxAt(7, 1, 2, 0x80000, 0x1C, 0, 5, 2, 5)); // without the offset
    add(attack, boxAt(7, 1, 0, 0, 0xC, 3, 12, 6, 2));
    add(attack, boxAt(7, 2, 0, 0, 0xC, 3, 12, 6, 2));     // only makes the other side guard
    add(attack, boxAt(7, 9, 0, 0, 0xC, 3, 12, 6, 2));     // no such record
    add(attack, boxAt(7, 1, 0, 0, 0xC, -100, 200, 200, 200)); // a throw's scripted hit
    put(records, 2 * kAttackSize, 5);
    const std::vector<uint8_t>* lists[3] = {&push, &hurt, &attack};
    for (int i = 0; i < 3; ++i)
    {
        put(cols, i * 0x10, static_cast<int>(lists[i]->size() / kBoxSize));
        put(cols, i * 0x10 + 4, kPushBoxes + i);
        put(cols, i * 0x10 + 8, lists[i]->data());
    }
    put(cols, 3 * 0x10, 5); put(cols, 3 * 0x10 + 4, 10); put(cols, 3 * 0x10 + 8, hurt.data()); // a collection of another type
    put(entries, 2 * kActionSize + 0x24, 4); put(entries, 2 * kActionSize + 0x28, cols.data());
    put(acts, kTableCount, 3); put(acts, kTableData, entries.data());
    put(attacks, kTableCount, 4); put(attacks, kTableData, records.data());
    put(obj, kActions, acts.data()); put(obj, kAttacks, attacks.data());
    put(obj, kAction, 2); put(obj, kFrame, 7);
    put(obj, kPos, 100.f); put(obj, kPos + 4, 20.f); put(obj, kPosOffset, 1.f);

    List l;
    read(obj.data(), l);
    CHECK(l.count == 4);
    CHECK(l.box[0].kind == Kind::Push && l.box[0].x0 == 99 && l.box[0].x1 == 103 && l.box[0].y0 == 20 && l.box[0].y1 == 30);
    CHECK(l.box[1].kind == Kind::Hurt && l.box[1].x0 == 98 && l.box[1].x1 == 103 && l.box[1].y0 == 30 && l.box[1].y1 == 36);
    CHECK(l.box[2].kind == Kind::Throwable && l.box[2].x0 == 100 && l.box[2].x1 == 102);
    CHECK(l.box[3].kind == Kind::Attack && l.box[3].x0 == 104 && l.box[3].x1 == 110 && l.box[3].y0 == 30 && l.box[3].y1 == 32);

    put(obj, kFacing, 1); // mirrored: the offset stays as it is
    l = {};
    read(obj.data(), l);
    CHECK(l.count == 4 && l.box[3].x0 == 92 && l.box[3].x1 == 98);

    put(obj, kAction, 3); // outside the table
    l = {};
    read(obj.data(), l);
    CHECK(l.count == 0);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
