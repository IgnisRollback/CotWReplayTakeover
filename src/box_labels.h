// Where the names in the hitboxes go: each inside its box, at the top left. A name that would cover another moves down a
// line at a time; the same name over itself (a fighter's hurtboxes overlap) is written once. From Ignis (KOF XV).
// Pure: no Windows, no game memory (tests/menu_tests.cpp).
#pragma once
#include <algorithm>
#include <vector>

namespace boxlabels
{
    struct Label
    {
        double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // its box on the screen
        double width = 0;                      // of its text
        int text = 0;                          // which text: equal = the same words
        int rank = 0;                          // lower is placed first (attacks before hurtboxes)
        // Out:
        double x = 0, y = 0;
        bool shown = false;
    };

    // Places the names in a width x height picture, `line` tall each.
    inline void place(std::vector<Label>& labels, double line, double width, double height, double pad = 3)
    {
        const double gap = line / 2; // between two names side by side
        std::vector<Label*> order;
        for (Label& l : labels) order.push_back(&l);
        std::stable_sort(order.begin(), order.end(), [](const Label* a, const Label* b) { return a->rank < b->rank; });
        std::vector<const Label*> placed;
        for (Label* l : order)
        {
            l->shown = false;
            if (l->x1 <= 0 || l->y1 <= 0 || l->x0 >= width || l->y0 >= height) continue; // the box is off the picture
            l->x = (std::max)(0.0, (std::min)(l->x0 + pad, width - l->width));
            l->y = (std::max)(0.0, l->y0 + 1);
            // Down past what is there; at most one line under its own box, so a name stays with its box.
            const double last = (std::max)(l->y, (std::min)(l->y1, height - line));
            bool free = false, said = false;
            for (int guard = 0; guard < 64 && !free && !said && l->y <= last; ++guard)
            {
                free = true;
                for (const Label* p : placed)
                {
                    if (l->x >= p->x + p->width + gap || p->x >= l->x + l->width + gap || l->y >= p->y + line || p->y >= l->y + line) continue;
                    said = p->text == l->text;
                    l->y = p->y + line;
                    free = false;
                    break;
                }
            }
            if (!free) continue;
            l->shown = true;
            placed.push_back(l);
        }
    }
}
