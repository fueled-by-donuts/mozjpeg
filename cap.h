/* on-disk form of one quantize_trellis() call: struct, then src, coef, src_above, coef_above */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
  int num_blocks, Ss, Se, prec, eob_opt, q_opt, qdc, wtbl, has_src_above, has_coef_above, last_dc;
  float l1, l2, dcw;
  c_derived_tbl dc, ac;
  UINT16 q[64];
} cap_hdr;
