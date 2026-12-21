#include "ring_recon.h"
#include "RingSampleWindow.h"
#include <climits>
#include <iostream>

int main() {
    using ringrecon::relativeDbrZeroRows;
    for (int depth : {-1, 0, 1, 512, INT_MAX})
        for (int delay : {INT_MIN, 0, 1, 340, 353, 390, 403, INT_MAX})
            for (int length : {-1, 0, 20, 512, INT_MAX}) {
                const auto end = (delay > 1 ? std::int64_t(delay) - 1 : 0) + length;
                const auto expected = depth <= 0 || length < 0 ? 0 : end > depth ? depth : end;
                if (relativeDbrZeroRows(depth, delay, length) != expected) return 1;
            }
    int delays[8][2]{}, enabled[8]{};
    enabled[3] = 1;
    delays[3][0] = 1;
    for (int d : {0, 1, 511, 512, 513}) {
        delays[3][1] = d;
        for (bool cut : {false, true}) for (bool remove : {false, true}) {
            const bool valid = cut ? d >= 1 && d < 512 : !remove || (d >= 1 && d <= 512);
            if (ring_sample_window::validate(512, cut, delays, enabled, nullptr, remove) != valid)
                return 2;
        }
    }
    std::cout << "PASS relative DBR endpoints and delay validation\n";
}
