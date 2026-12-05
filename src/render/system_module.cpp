#include "render/system_module.hpp"

#include <windows.h>

#include <mutex>
#include <string>
#include <unordered_map>

namespace ofd::render {
namespace {

// One handle per module, made once. The lock covers the map and the load, so two threads asking
// for the same DLL at the same moment load it once.
struct Modules {
  std::mutex lock;
  std::unordered_map<std::wstring, HMODULE> handles;

  HMODULE get(const wchar_t* module) {
    const std::lock_guard<std::mutex> held(lock);
    const auto found = handles.find(module);
    if (found != handles.end()) {
      return found->second;
    }
    // A DLL that is not installed stays null in the map, so the miss is remembered too: a machine
    // without Direct2D must not go back to the disk on every repaint.
    const HMODULE handle = ::LoadLibraryW(module);
    handles.emplace(std::wstring(module), handle);
    return handle;
  }
};

}  // namespace

void* system_proc(const wchar_t* module, const char* name) noexcept {
  if (module == nullptr || name == nullptr) {
    return nullptr;
  }
  // Deliberately leaked: unloading it in a static destructor would leave any face or target built
  // on it pointing into memory the loader has taken back, and the run is over at that point anyway.
  static Modules* modules = new Modules();
  const HMODULE handle = modules->get(module);
  if (handle == nullptr) {
    return nullptr;
  }
  const FARPROC proc = ::GetProcAddress(handle, name);
  return proc == nullptr ? nullptr : reinterpret_cast<void*>(proc);
}

}  // namespace ofd::render
