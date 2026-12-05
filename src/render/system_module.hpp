#pragma once

// The system DLLs this library uses without linking against them.
//
// Direct2D and DirectWrite are resolved through `LoadLibrary` + `GetProcAddress` instead of an
// import library, so a process reaches them only when a run actually needs them: an import would
// map both into every process that links `ofdview.lib`, including a host that paints through GDI+
// alone. The import tables of the demo and the tests are checked for it
// (tests/test_no_d3d_imports.cpp), and the demo reports what a run really loaded.
//
// A loaded module is kept for the life of the process and never freed: font faces and render
// targets handed out earlier point into it, and a face outliving its module is a lifetime question
// this layer has no way to answer. The cost is one handle per DLL that a run genuinely used.

namespace ofd::render {

// The address of `name` in `module`, or null when the DLL is not installed or does not export that
// symbol. Never throws: a machine without Direct2D is a backend that cannot be created, which the
// caller reports as an error the host can fall back from.
void* system_proc(const wchar_t* module, const char* name) noexcept;

}  // namespace ofd::render
