// Dumps the decrypted/decompressed XEX image plus its section table.
// xexdump <default.xex> <out.bin>   (prints: base size entry, then sections)
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
#include <image.h>
#include <xex.h>

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  std::ifstream in(argv[1], std::ios::binary);
  std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)), {});
  Image img = Image::ParseImage(d.data(), d.size());
  if (!img.data) { puts("load failed"); return 1; }
  FILE* f = fopen(argv[2], "wb");
  fwrite(img.data.get(), 1, img.size, f);
  fclose(f);
  printf("base %zx size %x entry %zx\n", img.base, img.size, img.entry_point);
  for (auto& s : img.sections) printf("section %s %zx %x flags %x\n", std::string(s.name).c_str(), s.base, s.size, s.flags);
  return 0;
}
