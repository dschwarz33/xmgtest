#include "gaming_guard_wire.hpp"

#include <cstdlib>

int main(int argc,char **argv) {
    namespace guard=ktc::gaming::guard;
    uid_t uid{};
    if (argc!=2 || !guard::parseUid(argv[1],uid)) return EXIT_FAILURE;
    // Silence, failures and incompatible responses leave normal policy intact.
    if (guard::active(uid))
        return std::fputs(guard::held,stdout)<0 ? EXIT_FAILURE : EXIT_SUCCESS;
    return EXIT_SUCCESS;
}
