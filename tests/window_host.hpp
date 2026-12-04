#pragma once

// The parent every test control is created in: a WS_POPUP window of the process's own class. A
// popup needs no desktop to be on, and the control's own messages still arrive because they are
// sent to its window rather than posted to a screen.

#include <windows.h>

namespace ofd::test {

class MessageWindow {
 public:
  // A host that is really shown -- off the edge of the desktop, without taking focus -- is what
  // a test needs when it wants to see a window's update region: Windows only accumulates one
  // for a window it considers visible. Every other test keeps the host hidden.
  explicit MessageWindow(bool visible) {
    if (!register_class()) {
      return;
    }
    const DWORD style = visible ? WS_POPUP | WS_VISIBLE : WS_POPUP;
    const DWORD ex_style = visible ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0;
    const int origin = visible ? -32000 : 0;
    hwnd_ = ::CreateWindowExW(ex_style, kClassName, L"", style, origin, origin, 1024, 768,
                              nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
  }

  MessageWindow() : MessageWindow(false) {}

  ~MessageWindow() { destroy(); }

  MessageWindow(const MessageWindow&) = delete;
  MessageWindow& operator=(const MessageWindow&) = delete;

  HWND get() const noexcept { return hwnd_; }

  // Destroys the host window the way the host itself would, which takes the control's window
  // with it.
  void destroy() noexcept {
    if (hwnd_ != nullptr) {
      ::DestroyWindow(hwnd_);
      hwnd_ = nullptr;
    }
  }

 private:
  // The class is the process's, not the test's: register it once.
  static bool register_class() {
    static const bool registered = [] {
      WNDCLASSEXW window_class{};
      window_class.cbSize = sizeof window_class;
      window_class.lpfnWndProc = ::DefWindowProcW;
      window_class.hInstance = ::GetModuleHandleW(nullptr);
      window_class.lpszClassName = kClassName;
      return ::RegisterClassExW(&window_class) != 0 ||
             ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
  }

  static constexpr wchar_t kClassName[] = L"OfdViewTestHost";

  HWND hwnd_{nullptr};
};

}  // namespace ofd::test
