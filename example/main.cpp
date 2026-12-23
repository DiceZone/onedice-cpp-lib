// Smoke test / usage example for onedice-cpp-lib.
#include "onedice/onedice.h"
#include <iostream>

int main() {
    const char* exprs[] = {
        "1d100", "2d6+3", "(1d8+2d100)*1d10", "4d6kh3", "2d20kl1",
        "4df", "f", "1b1", "1p2", "7a5k4", "3c8", "10max7", "3<5", "2d6&1",
        "3d6?1:2", "[3d6,2d6,1]sp1", "$t1=1d6",
    };
    for (const char* e : exprs) {
        onedice::RD d(e);
        if (d.roll() == 0)
            std::cout << e << "  =>  " << d.resInt() << "   |  " << d.detail() << "\n";
        else
            std::cout << e << "  =>  ERROR: " << d.resError() << "\n";
    }
    return 0;
}
