#pragma once
// The DLC the app supports: Undercover's three packs. Others are neither listed, imported nor
// loaded. Known by the package's file name, which an import keeps, or by its own display name.
// The names are the packages' own (their headers). Header-only: the desktop host builds without
// the app's core files.
#include <cctype>
#include <cstring>
#include <string>

namespace ps {

struct SupportedDlc {
  const char* file;  // the package's file name (its content id)
  const char* name;
};

// In the order the launcher lists them.
inline const SupportedDlc kSupportedDlc[] = {
    {"A8A20621F9DCA3AFC6B5C08A0A09D40BCA8DAE8445", "Challenge Series Expansion"},
    {"1A54A52BEFE0B936F1DD7D8EA9D234ADE594E08945", "Boss Car Bundle"},
    {"6A02926D87B76B0F7CC986B13B8A106F4EEEDEF245", "Collector's Edition Upgrade"},
};

inline bool SameDlcFile(const std::string& path, const char* file) {
  const size_t slash = path.find_last_of("/\\");
  const char* name = path.c_str() + (slash == std::string::npos ? 0 : slash + 1);
  if (strlen(name) != strlen(file)) return false;
  for (size_t i = 0; file[i]; i++)
    if (toupper((unsigned char)name[i]) != file[i]) return false;
  return true;
}
// The supported DLC a package (its path or file name, and its display name) is, or nullptr.
inline const SupportedDlc* FindSupportedDlc(const std::string& path, const std::string& displayName) {
  for (const SupportedDlc& d : kSupportedDlc)
    if (SameDlcFile(path, d.file) || displayName == d.name) return &d;
  return nullptr;
}

}  // namespace ps
