/* loads captured calls and runs quantize_trellis on them */
#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jchuff.h"
#include "cap.h"
#include <time.h>
typedef struct { cap_hdr h; JBLOCK *src, *coef0, *coef, *sa, *ca; JQUANT_TBL qt; } call;
static JBLOCK *rd(FILE *f, int n) { JBLOCK *p = malloc(128 * n); if (fread(p, 128, n, f) != n) exit(3); return p; }
static call *load(const char *fn, int *nc) {
  FILE *f = fopen(fn, "rb"); call *c = NULL; int n = 0; cap_hdr h;
  while (fread(&h, sizeof h, 1, f) == 1) {
    c = realloc(c, (n + 1) * sizeof(call)); memset(&c[n], 0, sizeof(call)); c[n].h = h;
    c[n].src = rd(f, h.num_blocks); c[n].coef0 = rd(f, h.num_blocks); c[n].coef = malloc(128 * h.num_blocks);
    if (h.has_coef_above) { c[n].sa = rd(f, h.num_blocks); c[n].ca = rd(f, h.num_blocks); }
    memcpy(c[n].qt.quantval, h.q, 128); n++;
  }
  fclose(f); *nc = n; return c;
}
static void setup(struct jpeg_compress_struct *ci, struct jpeg_comp_master *m, const cap_hdr *h) {
  ci->master = m; ci->data_precision = h->prec; ci->Ss = h->Ss; ci->Se = h->Se;
  m->trellis_eob_opt = h->eob_opt; m->trellis_q_opt = h->q_opt; m->trellis_quant_dc = h->qdc; m->use_lambda_weight_tbl = h->wtbl;
  m->lambda_log_scale1 = h->l1; m->lambda_log_scale2 = h->l2; m->trellis_delta_dc_weight = h->dcw;
}
