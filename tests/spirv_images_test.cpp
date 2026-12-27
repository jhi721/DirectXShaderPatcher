// SPIR-V recipes: reading, writing and sampling images.

#include <iostream>

#include "tests/helper/SpirvRecipeHelper.hpp"

using namespace spirv_test;

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: spirv_images_test <folder of the test modules>\n";
    return 1;
  }
  Check(!ReadText(std::filesystem::path(argv[1]) / "dxc_1.spvasm").empty(), "the folder has the test modules");
  for (const spv_target_env version : kVersions) CheckValid(Assemble(Module(Color("OpStore %out %color\n")), version), "the module that tests change");
  if (failures == 0) std::cout << "spirv_images_test passed\n";
  return failures == 0 ? 0 : 1;
}
