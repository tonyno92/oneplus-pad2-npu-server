#include <iostream>
#include "GenieCommon.h"

int main() {
    std::cout << "Genie C API Version: "
              << Genie_getApiMajorVersion() << "."
              << Genie_getApiMinorVersion() << "."
              << Genie_getApiPatchVersion() << std::endl;
    return 0;
}
