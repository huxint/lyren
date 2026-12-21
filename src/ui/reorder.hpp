#pragma once
#include <algorithm>
#include <cmath>

namespace lyren::ui {

    // Shared slot permutation and Gaussian neighbor-ripple helpers for spring-animated drag-reordering lists.
    struct ReorderMath {
        static int visual_slot(int index, int from, int to) {
            if (from < 0 || to < 0) {
                return index;
            }
            if (index == from) {
                return to;
            }
            if (from < to && index > from && index <= to) {
                return index - 1;
            }
            if (to < from && index >= to && index < from) {
                return index + 1;
            }
            return index;
        }

        static int source_index(int slot, int from, int to) {
            if (from < 0 || to < 0) {
                return slot;
            }
            if (slot == to) {
                return from;
            }
            if (from < to && slot >= from && slot < to) {
                return slot + 1;
            }
            if (to < from && slot > to && slot <= from) {
                return slot - 1;
            }
            return slot;
        }

        static float neighbor_bell(float row_dist) {
            return std::exp(-0.22f * row_dist * row_dist);
        }

        static float neighbor_response_s(float row_dist, float min_s = 0.17f, float max_s = 0.28f) {
            return std::clamp(min_s + 0.022f * std::abs(row_dist), min_s, max_s);
        }
    };

} // namespace lyren::ui
