# A windowless document API, shaped like pdfium's

## Intent

Every way of getting pixels out of this library today goes through the control: a host creates a
`WS_CHILD` window on a thread with a message loop, opens a document into it, and calls
`ofd_view_render_to_bitmap`. That is the right shape for a viewer and the wrong one for a
converter, an invoice-archiving service or a test rig: they have no window, they do not want a
message pump, and they render many pages of many documents without ever showing one.

pdfium's shape is what such a host already knows: initialise a library, load a document, ask how
many pages it has, ask a page's size, render that page into a buffer the caller owns, close the
page and the document. Bindings (C#, Java, Python) are written against exactly that sequence.

So: the same page, the same pixels, no window - the document-level half of pdfium's API, over
what this project already parses, lays out and rasterises.

## Goals

- Open an OFD package from a path or from bytes already in memory; ask its page count; open a
  page; ask that page's size in points; render it; close.
- Render into a surface the caller owns: the caller's buffer, the caller's stride, a
  sub-rectangle of it, any rotation that is a multiple of 90 degrees, scaled uniformly to fit.
- The pages this API renders are the pages the control shows: the same templates, layers, seals,
  resources, fallbacks and diagnostics, and the same pixels per backend at the same scale.
- Either rasteriser, chosen by the library the way the control chooses it, reported back.
- Failures a C caller can read: a status per call, and one thread-local message behind them.
  Nothing throws across the boundary.
- Usable from more than one thread at once, one document per thread, without a global lock.

## Non-goals

- Text extraction, search, selection, annotations beyond the seals already drawn, form fields,
  attachments, saving, editing, signature verification. The control's own "Known limitations"
  apply here unchanged; a seal is drawn where its stamp places it and is not verified.
- Print dialogs, PDF output, image-file output (PNG and friends belong to the host's imaging
  code), progress callbacks, cancellation.
- A C++ RAII wrapper. `ofdview.hpp` wraps the control because a window and its lifetime are worth
  an object; this API is C, the way pdfium's is.
- Any promise about a document being used from two threads at once.

## Anti-goals

- A second layout path. If a page renders one way in the control and another way through this
  API, this API is wrong, however it looks. The layout, the seal placement and the page box rule
  must be one implementation, shared.
- A silent backend swap a caller could not see. Whichever rasteriser drew the pixels is
  answerable, per document.

## Constraints

- Windows x64, C++20, MSVC, the existing `vs2026-x64` preset, no new dependency, no new library
  target.
- The public header must not include `<windows.h>`: a binding generator reads it as C, and the
  whole point of the API is that it has nothing to do with a window.
- Nothing that exists today may change name or meaning. The two shared enums (`ofd_status`,
  `ofd_backend`) move into a header both public headers include; every other declaration stays
  where it is and keeps its spelling.
- Every entry point is exception-free, including the ones whose return type cannot carry a
  status.
- `src/ofd` stays platform-free: the extraction there may use nothing from `src/render`.
- Files are committed CRLF, `/W4 /WX /permissive- /utf-8`, and the suite - existing cases
  unchanged - has to stay green under both backends.

## Approaches

Two alternatives were considered and dropped. The cheap one wraps the control in a hidden window
(`ofd_view_create` on an off-screen `WS_POPUP`): pixels today with no refactor, but the caller
then needs a window, a thread that pumps messages and one document per window, and a service that
renders a thousand documents pays a window each. Rejected.

The other dropped option is a second, independent ordering of the same work: parse, lay out, draw,
in one file of its own, sharing nothing with the control. It is the smallest amount of code to
write today and the largest to keep right: the page box rule (a page's own `PhysicalBox` beats
`Document.xml`'s `PageArea`), the template paint order, the seal placement and the recomposition
of a page into a display list would exist twice, and the first divergence is invisible until
someone compares two exports.

Chosen: extract the part of the control's page path that is already window-free - `SealSet`,
`load_seals`, `append_seals` and the body of `ViewCore::lay_out_page` - into `src/ofd/page_layout.*`,
and build the document API on that plus `render::Backend::render_page`, which needs no `HWND`
either (the Direct2D backend builds its renderer in its constructor; GDI+ does the same and
starts GDI+ itself). The control keeps its cache and its event reporting; it loses only the code
this API and it now share. The cost is a refactor of tested code, which the 584 existing cases
guard. The benefit is that "the same pixels" is true by construction rather than by review.

## The API (decided)

Header `include/ofdview/ofd_doc.h`, C, no Windows types, plus `include/ofdview/ofd_status.h`
holding `ofd_status` and `ofd_backend` (moved out of `ofdview.h`, which includes it).

```c
ofd_status   ofd_init(const ofd_init_options* options);   // per thread, refcounted
void         ofd_shutdown(void);
ofd_backend  ofd_init_backend(void);

ofd_status   ofd_doc_open(const wchar_t* utf16_path, ofd_doc** out);
ofd_status   ofd_doc_open_memory(const void* bytes, size_t length, ofd_doc** out);
void         ofd_doc_close(ofd_doc* doc);
int          ofd_doc_page_count(const ofd_doc* doc);
ofd_status   ofd_doc_page_size(const ofd_doc* doc, int index0, double* width_pt, double* height_pt);
ofd_backend  ofd_doc_backend(const ofd_doc* doc);

ofd_status   ofd_page_open(ofd_doc* doc, int index0, ofd_page** out);
void         ofd_page_close(ofd_page* page);
ofd_status   ofd_page_size(const ofd_page* page, double* width_pt, double* height_pt);
const char*  ofd_page_report(const ofd_page* page);
ofd_status   ofd_page_render(ofd_page* page, ofd_surface* surface, int left, int top, int width,
                             int height, int rotate);

ofd_status   ofd_surface_init(ofd_surface* surface, void* pixels, int width, int height, int stride);
ofd_status   ofd_surface_alloc(ofd_surface* surface, int width, int height);
void         ofd_surface_free(ofd_surface* surface);

ofd_status   ofd_last_error(void);
const char*  ofd_last_error_message(void);
```

- `ofd_init` is per thread: it is the thread the COM apartment and the backend factories are made
  on. Its references are counted per thread, and the thread's first successful call settles that
  thread's backend: `OFD_BACKEND_AUTO` reads `OFDVIEW_BACKEND` exactly as the control does, and a
  later call on the same thread naming a different backend is `OFD_E_INVALID_ARG`, because the
  documents it already has cannot have their rasteriser changed under them. It is per thread and
  not per process because the rasteriser is: the COM apartment a backend is made on and the
  factory behind it belong to one thread, and a control already picks a backend per view.
- A document and its pages belong to the thread that opened them. Several documents may be open
  at once, on one thread or on several; a page must be closed before the document it came from.
- `ofd_doc_page_size` and `ofd_page_size` answer **points** (1/72 inch), the unit pdfium reports a
  page in, so an existing pipeline's arithmetic carries over: a page that is 210 mm wide is
  595.28 points. Both answer from the laid-out page - a page's own `PhysicalBox` beats the
  `PageArea` `Document.xml` declares, which is the rule the control already fits against - so
  both lay the page out if it is not laid out yet. A page handle costs one layout of its page
  and every render through it reuses that.
- `ofd_page_render` draws the page into the `width` x `height` box whose top-left pixel is
  (`left`, `top`) in the surface, rotated clockwise by `rotate` (0, 90, 180 or 270) and scaled
  uniformly - one factor for both axes - so the page fits the box, its paper's top-left corner
  at the box's top-left after rotation. It is clipped to the surface: a box that runs off the
  edge draws what fits and fails nothing. The area the page's paper covers is cleared to opaque
  white first; the rest of the surface is left exactly as it was, so a caller may tile pages
  into one surface or render into a buffer it already drew in.
  Pixels are 32bpp premultiplied BGRA in the caller's stride - the same order and the same
  premultiplication as `ofd_bitmap`, so a caller's existing code reads them - and because the
  paper is opaque white, every pixel the page covers ends opaque.
- `ofd_surface_alloc` / `ofd_surface_free` are conveniences (`CoTaskMemAlloc`, like
  `ofd_view_free_bitmap`); writing into a caller's own buffer needs only `ofd_surface_init`.
- `ofd_last_error` and `ofd_last_error_message` are per thread: the status of that thread's most
  recent failed call and its UTF-8 text, `OFD_OK` and `""` when nothing has failed.

## Pixel equality with the control (decided)

The render is `render::Backend::render_page` at `scale = width / page_width_pt` (the tighter of
the two axes, folded the way the export folds DPI), so the backends produce the bitmap they
already produce for `ofd_view_render_to_bitmap`; this API only composes the surface, the
sub-rectangle, the clip and the rotation on top. The two backends still do not agree with each
other - the same page, the same scale, different antialiasing - which is documented for the
control and is equally true here. What is promised is that the pixels of one backend are the
control's pixels of that backend.

The rotation and the placement are exact: a multiple of 90 degrees maps whole pixels onto whole
pixels, so a rotated render never loses a pixel to interpolation. The scale is the only rounding
in the path, and it is the one the control's own export makes.

## How it is built (decided)

| File | Responsibility |
|---|---|
| `include/ofdview/ofd_status.h` | `ofd_status`, `ofd_backend` - the enums both public headers need |
| `include/ofdview/ofd_doc.h` | the document API above, fully documented |
| `src/ofd/page_layout.hpp/.cpp` | `SealSet`, `load_seals`, `append_seals`, `lay_out_page` - the page path both faces share, moved out of `view.cpp` |
| `src/doc/doc_core.hpp/.cpp` | `DocCore` (package, resources, seals, backend, page cache) and `PageCore`; the surface compose, clip and rotate |
| `src/api/ofd_doc_api.cpp` | the C surface and the thread-local last error; the init refcount and the settled backend |
| `tests/test_doc_api.cpp` | the new cases, on the existing fixture |

## What is left to the builder

- The blit-and-rotate loop's exact arithmetic: whole-pixel mapping for 0/90/180/270, and the
  rounding of the destination box, which must keep the page's aspect and never lose a row.
- The size of the page cache `DocCore` keeps (the control keeps three; one per open page handle
  is the reason this API has handles at all).
- The wording of `ofd_page_report`'s text, which should be the control's event text with the
  same sentences, so a host that reads both reads one thing.
- How many laid-out pages `DocCore` keeps beyond the ones open page handles hold: a document-level
  size call lays out a page, and the next call for the same page should not pay for it twice. Settled
  as: a page handle holds its page's own display list, taken when it opened, so a handle's renders
  never depend on the document's three-page cache; the document's cache only serves the
  document-level size and report calls.
