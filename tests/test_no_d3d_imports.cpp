// Guards the reason this backend was moved back to Direct2D 1.0 render targets: the executables
// must not import a Direct3D DLL. The check reads the PE import directory of the running
// executable and of the demo beside it, so it fails the day something links Direct3D again --
// whatever the runtime path it sits on. What it cannot see is a LoadLibrary at run time, which
// would leave the import directory untouched; the requirement is about linkage, and that is what
// this reads.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "test_framework.hpp"

namespace {

using Bytes = std::vector<std::uint8_t>;

// Reads a whole file, or throws: a guard that silently reads nothing would pass.
Bytes read_file(const std::filesystem::path& file) {
  const HANDLE handle = ::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    throw std::runtime_error("cannot open " + file.string());
  }
  struct Close {
    HANDLE handle;
    ~Close() { ::CloseHandle(handle); }
  } closing{handle};

  LARGE_INTEGER size{};
  if (!::GetFileSizeEx(handle, &size) || size.QuadPart <= 0) {
    throw std::runtime_error("cannot size " + file.string());
  }
  Bytes bytes(static_cast<std::size_t>(size.QuadPart));
  std::size_t read = 0;
  while (read < bytes.size()) {
    DWORD chunk = 0;
    const DWORD want = static_cast<DWORD>(bytes.size() - read);
    if (!::ReadFile(handle, bytes.data() + read, want, &chunk, nullptr) || chunk == 0) {
      throw std::runtime_error("cannot read " + file.string());
    }
    read += chunk;
  }
  return bytes;
}

template <typename T>
T load_at(const Bytes& bytes, std::size_t offset) {
  if (offset > bytes.size() || sizeof(T) > bytes.size() - offset) {
    throw std::runtime_error("the image is truncated");
  }
  T value{};
  std::memcpy(&value, bytes.data() + offset, sizeof value);
  return value;
}

std::string lower(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return text;
}

// The DLL names in an image's import directory, lower case.
std::vector<std::string> imported_modules(const std::filesystem::path& exe) {
  const Bytes bytes = read_file(exe);

  const IMAGE_DOS_HEADER dos = load_at<IMAGE_DOS_HEADER>(bytes, 0);
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) {
    throw std::runtime_error(exe.string() + " is not a PE image");
  }
  const std::size_t nt = static_cast<std::size_t>(dos.e_lfanew);
  if (load_at<DWORD>(bytes, nt) != IMAGE_NT_SIGNATURE) {
    throw std::runtime_error(exe.string() + " has no NT headers");
  }
  const IMAGE_FILE_HEADER file = load_at<IMAGE_FILE_HEADER>(bytes, nt + 4);
  const std::size_t optional = nt + 4 + sizeof(IMAGE_FILE_HEADER);
  const WORD magic = load_at<WORD>(bytes, optional);
  // x64 is what this project builds; a 32-bit image would mean the guard stopped looking at the
  // executables this build makes.
  if (magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    throw std::runtime_error(exe.string() + " is not a 64-bit image");
  }
  const IMAGE_OPTIONAL_HEADER64 header = load_at<IMAGE_OPTIONAL_HEADER64>(bytes, optional);
  const IMAGE_DATA_DIRECTORY imports =
      header.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (imports.VirtualAddress == 0 || imports.Size == 0) {
    return {};
  }

  // The directories are RVAs; the bytes on disk are addressed by file offset.
  const std::size_t sections = optional + file.SizeOfOptionalHeader;
  auto offset_of = [&](std::uint32_t rva) -> std::size_t {
    for (WORD index = 0; index < file.NumberOfSections; ++index) {
      const IMAGE_SECTION_HEADER section =
          load_at<IMAGE_SECTION_HEADER>(bytes, sections + index * sizeof(IMAGE_SECTION_HEADER));
      const std::size_t span =
          section.Misc.VirtualSize > section.SizeOfRawData ? section.Misc.VirtualSize
                                                         : section.SizeOfRawData;
      if (rva >= section.VirtualAddress && rva < section.VirtualAddress + span) {
        return static_cast<std::size_t>(rva - section.VirtualAddress) + section.PointerToRawData;
      }
    }
    throw std::runtime_error(exe.string() + ": an import RVA points outside every section");
  };

  std::vector<std::string> modules;
  for (std::size_t at = offset_of(imports.VirtualAddress);; at += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
    const IMAGE_IMPORT_DESCRIPTOR descriptor = load_at<IMAGE_IMPORT_DESCRIPTOR>(bytes, at);
    if (descriptor.Name == 0) {
      break;  // the array ends with an all-zero entry
    }
    const std::size_t name_at = offset_of(descriptor.Name);
    if (name_at >= bytes.size()) {
      throw std::runtime_error(exe.string() + ": an import name starts past the end");
    }
    std::string name;
    for (std::size_t cursor = name_at; cursor < bytes.size() && bytes[cursor] != 0; ++cursor) {
      name.push_back(static_cast<char>(bytes[cursor]));
    }
    modules.push_back(lower(std::move(name)));
  }
  return modules;
}

std::filesystem::path current_executable() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    const DWORD written =
        ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (written == 0) {
      throw std::runtime_error("cannot name the running executable");
    }
    if (written < buffer.size()) {
      return std::filesystem::path(std::wstring(buffer.data(), written));
    }
    buffer.resize(buffer.size() * 2);
  }
}

}  // namespace

TEST(the_executable_imports_no_direct3d) {
  const std::vector<std::string> modules = imported_modules(current_executable());
  REQUIRE(!modules.empty());  // an empty list would make every check below vacuous
  for (const std::string& module : modules) {
    CHECK(module != "d3d11.dll");
    CHECK(module != "d3d12.dll");
    CHECK(module != "dxgi.dll");
  }
}

// Direct2D and DirectWrite are reached through `LoadLibrary` the first time a run needs them, not
// through the import table. A static import maps them into every process that links this library --
// a host painting through GDI+ alone would pay for a rasteriser it never asked for, and for the
// text engine behind it.
TEST(the_executable_does_not_import_direct2d_or_directwrite) {
  const std::vector<std::string> modules = imported_modules(current_executable());
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d2d1.dll");
    CHECK(module != "dwrite.dll");
  }
}

TEST(the_demo_does_not_import_direct2d_or_directwrite) {
  const std::filesystem::path demo = current_executable().parent_path() / "ofdview_demo.exe";
  if (!std::filesystem::exists(demo)) {
    return;
  }
  const std::vector<std::string> modules = imported_modules(demo);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d2d1.dll");
    CHECK(module != "dwrite.dll");
  }
}

TEST(the_demo_imports_no_direct3d) {
  // The demo links the same library and nothing else that draws: it is the executable a host
  // ships, so it is worth looking at separately.
  const std::filesystem::path demo = current_executable().parent_path() / "ofdview_demo.exe";
  if (!std::filesystem::exists(demo)) {
    return;  // a test run whose demo was not built beside it
  }
  const std::vector<std::string> modules = imported_modules(demo);
  REQUIRE(!modules.empty());
  for (const std::string& module : modules) {
    CHECK(module != "d3d11.dll");
    CHECK(module != "d3d12.dll");
    CHECK(module != "dxgi.dll");
  }
}
