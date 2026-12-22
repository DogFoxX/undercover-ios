#pragma once
#include <string>
#include <vector>

#include "threads.h"

namespace rt {

struct LoadedModule {
  uint32_t entry = 0;
  uint32_t stackSize = 0;
  TlsInfo tls;
};

// Loads the disc's default.xex, or `xex` when given (the executable with a
// title update applied), and makes the matching recompiled build active.
bool LoadExecutable(const std::string& isoPath, const std::vector<uint8_t>* xex, LoadedModule* out,
                    std::string* err);
uint32_t KernelVariable(const char* name);  // guest address of a provided kernel variable

}  // namespace rt
