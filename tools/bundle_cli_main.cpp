#include "bundle_cli.h"
#include <iostream>

int main(int argc, char** argv) {
    return nh::bundle_cli::run({argv + 1, argv + argc}, std::cout, std::cerr);
}
