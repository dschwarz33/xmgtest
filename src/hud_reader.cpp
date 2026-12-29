#include "hud.hpp"
#include <cstdio>

int main() {
    return std::puts(ktc::hud::readStatus())<0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
