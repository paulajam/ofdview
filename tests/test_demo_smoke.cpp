// Tests for the demo host: that the executable this build produced is where the tests can find
// it, and that running it the way the README says -- open a package, export a page -- works end
// to end. The demo is the only subject that runs the whole chain in one real process: WinMain,
// the control's window and device, the package, the offscreen render and the WIC PNG encoder.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <windows.h>

#include "ofd_fixture.hpp"
#include "test_framework.hpp"

namespace {

constexpr wchar_t kDemoName[] = L"ofdview_demo.exe";

// The directory this test executable sits in. Both configurations put their artifacts in one
// per-configuration directory, so a Debug run tests the Debug demo and a Release run the
// Release one, without either of them naming the other.
std::filesystem::path executable_directory() {
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD length =
        ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0) {
      return {};
    }
    if (length < static_cast<DWORD>(buffer.size())) {
      buffer.resize(length);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
  return std::filesystem::path(buffer).parent_path();
}

// The demo executable, or an empty path when this build has none. Beside the test executable is
// where a build puts it; the working directory is only the fallback of a test run from the build
// root, where the binary sits in the Debug or Release subdirectory.
std::filesystem::path demo_binary() {
  std::vector<std::filesystem::path> directories;
  const std::filesystem::path beside = executable_directory();
  if (!beside.empty()) {
    directories.push_back(beside);
  }
  std::error_code error;
  const std::filesystem::path working = std::filesystem::current_path(error);
  if (!error) {
    directories.push_back(working);
    directories.push_back(working / L"Debug");
    directories.push_back(working / L"Release");
  }
  for (const std::filesystem::path& directory : directories) {
    const std::filesystem::path candidate = directory / kDemoName;
    if (std::filesystem::exists(candidate)) {
      return candidate;
    }
  }
  return {};
}

// A file that goes away with the test. The demo takes paths, so both the package it opens and
// the PNG it writes have to be real files.
class TemporaryFile {
 public:
  explicit TemporaryFile(const wchar_t* extension) {
    static int counter = 0;
    std::error_code error;
    path_ = std::filesystem::temp_directory_path(error) /
            (std::wstring(L"ofdview_demo_") + std::to_wstring(::GetCurrentProcessId()) +
             L"_" + std::to_wstring(++counter) + extension);
  }

  ~TemporaryFile() {
    std::error_code error;
    std::filesystem::remove(path_, error);
  }

  TemporaryFile(const TemporaryFile&) = delete;
  TemporaryFile& operator=(const TemporaryFile&) = delete;

  const std::filesystem::path& path() const noexcept { return path_; }

  void write(const std::vector<std::byte>& bytes) const {
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }

 private:
  std::filesystem::path path_;
};

// One big-endian 32-bit field of a PNG header.
std::uint32_t big_endian(const unsigned char* bytes) {
  return (static_cast<std::uint32_t>(bytes[0]) << 24) |
         (static_cast<std::uint32_t>(bytes[1]) << 16) |
         (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}

}  // namespace

TEST(demo_binary_exists) {
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());
  CHECK(std::filesystem::exists(demo));
  CHECK(demo.filename() == kDemoName);
  // The build writes the executable into its configuration's directory; a test that starts from
  // the build root has to find either, never one hard-coded name.
  const std::wstring configuration = demo.parent_path().filename().wstring();
  CHECK(configuration == L"Debug" || configuration == L"Release");
}

TEST(demo_smoke_run_opens_fixture_and_exports_png) {
  const std::filesystem::path demo = demo_binary();
  REQUIRE(!demo.empty());

  TemporaryFile package(L".ofd");
  package.write(ofd::test::make_minimal_ofd(1, 210.0f, 297.0f));
  TemporaryFile png(L".png");
  std::error_code ignored;
  std::filesystem::remove(png.path(), ignored);

  const std::wstring command = L"\"" + demo.wstring() + L"\" --export-png \"" +
                               package.path().wstring() + L"\" \"" +
                               png.path().wstring() + L"\"";
  std::wstring mutable_command = command;

  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  REQUIRE(::CreateProcessW(demo.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != FALSE);
  ::CloseHandle(process.hThread);

  // A demo that hangs is a test that never finishes: the wait is the guard.
  const DWORD waited = ::WaitForSingleObject(process.hProcess, 60000);
  if (waited != WAIT_OBJECT_0) {
    ::TerminateProcess(process.hProcess, 1);
  }
  DWORD exit_code = 1;
  if (waited == WAIT_OBJECT_0) {
    ::GetExitCodeProcess(process.hProcess, &exit_code);
  }
  ::CloseHandle(process.hProcess);
  REQUIRE(waited == WAIT_OBJECT_0);
  CHECK_EQ(exit_code, 0u);

  // What the demo wrote is a PNG of the page: the signature, and the header's pixel size in the
  // page's own proportion. The absolute size is the page at whatever DPI the machine runs at;
  // pinning that belongs to the C API test, not to a separate process.
  std::ifstream file(png.path(), std::ios::binary);
  REQUIRE(file.is_open());
  std::vector<unsigned char> header(24, 0);
  file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
  REQUIRE(file.gcount() == static_cast<std::streamsize>(header.size()));

  const unsigned char signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  CHECK(std::memcmp(header.data(), signature, sizeof signature) == 0);
  REQUIRE(std::memcmp(header.data() + 12, "IHDR", 4) == 0);
  const std::uint32_t width = big_endian(header.data() + 16);
  const std::uint32_t height = big_endian(header.data() + 20);
  CHECK(width > 0);
  CHECK(height > 0);
  // 210 by 297 mm: the exported image has the page's shape, whatever it was rendered at.
  CHECK(std::abs(static_cast<double>(width) / static_cast<double>(height) - 210.0 / 297.0) <
        0.01);
}
