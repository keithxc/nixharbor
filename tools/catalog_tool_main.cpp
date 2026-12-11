#include "catalog_tool.h"
#include <iostream>

int main(int argc, char** argv) {
    return nh::catalog_tool::run({argv + 1, argv + argc}, std::cout, std::cerr);
}
