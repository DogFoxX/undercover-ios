// Applies a title update's executable patch: xexpatch <default.xex> <default.xexp> <out.xex>
#include <cstdio>
#include <xex_patcher.h>

int main(int argc, char** argv) {
  if (argc < 4) return 2;
  auto r = XexPatcher::apply(argv[1], argv[2], argv[3]);
  if (r != XexPatcher::Result::Success) {
    printf("patch failed (%d)\n", int(r));
    return 1;
  }
  puts("patched");
  return 0;
}
