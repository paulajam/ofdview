#include "test_framework.hpp"

#include <cstdio>
#include <cstring>

namespace {

// Returns false when the command line is unusable; *filter stays nullptr unless
// --filter was given, which run_all() treats as "run every case", and *skip_backend
// stays nullptr unless --skip-backend was, which runs the cases of every backend.
bool parse_args(int argc, char** argv, const char** filter, const char** skip_backend) {
  for (int index = 1; index < argc; ++index) {
    if (std::strcmp(argv[index], "--filter") == 0) {
      if (index + 1 >= argc) {
        std::fprintf(stderr, "--filter requires a substring argument\n");
        return false;
      }
      *filter = argv[++index];
    } else if (std::strcmp(argv[index], "--skip-backend") == 0) {
      // A run is one backend's: the cases that need another one are skipped and counted, which is
      // how one executable covers both.
      if (index + 1 >= argc) {
        std::fprintf(stderr, "--skip-backend requires a backend name: direct2d or gdiplus\n");
        return false;
      }
      *skip_backend = argv[++index];
      if (!ofd::test::is_backend_name(*skip_backend)) {
        std::fprintf(stderr, "--skip-backend takes direct2d or gdiplus, not %s\n", *skip_backend);
        return false;
      }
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
  const char* skip_backend = nullptr;
  if (!parse_args(argc, argv, &filter, &skip_backend)) {
    return 2;
  }
  return ofd::test::Registry::instance().run_all(filter, skip_backend);
}
