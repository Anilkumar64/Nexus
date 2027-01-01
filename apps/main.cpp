#include <nexus/version.hpp>

#include <cstdio>

int main() {
    std::printf("nexus-core %s\n", nexus::version());
    return 0;
}
