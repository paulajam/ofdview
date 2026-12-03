#include "test_framework.hpp"

#include <cstdio>
#include <cstring>

namespace {

// Returns false when the command line is unusable; *filter stays nullptr unless
// --filter was given, which run_all() treats as "run every case".
bool parse_args(int argc, char** argv, const char** filter) {
  for (int index = 1; index < argc; ++index) {
    if (std::strcmp(argv[index], "--filter") == 0) {
      if (index + 1 >= argc) {
        std::fprintf(stderr, "--filter requires a substring argument\n");
        return false;
      }
      *filter = argv[++index];
    } else {
      std::fprintf(stderr, "unknown argument: %s\n", argv[index]);
      return false;
    }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  const char* filter = nullptr;
  if (!parse_args(argc, argv, &filter)) {
    return 2;
  }
  return ofd::test::Registry::instance().run_all(filter);
}
