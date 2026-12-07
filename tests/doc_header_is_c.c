/* The document API's header is one a C caller -- and a binding generator -- reads: this file is
   compiled as C by the test target, so a construct the language does not have fails the build. */

#include "ofdview/ofd_doc.h"
#include "ofdview/ofd_status.h"

int ofdview_doc_header_is_c(void);

int ofdview_doc_header_is_c(void) {
  ofd_surface surface = {0, 0, 0, 0};
  const ofd_init_options options = {0, OFD_BACKEND_AUTO};
  return (int)OFD_OK + (int)options.backend + (int)sizeof surface;
}
