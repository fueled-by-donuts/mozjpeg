/* Differential test: quantize_trellis() of the base commit against the new one.
 * usage: difft seed million_blocks [captures...] */
#include "calls.h"
#include <math.h>
#include "jpegapicomp.h"
#include "jdct.h"
extern void quantize_trellis_base(j_compress_ptr, c_derived_tbl *, c_derived_tbl *, JBLOCKROW, JBLOCKROW, JDIMENSION, JQUANT_TBL *, double *, double *, JCOEF *, JBLOCKROW, JBLOCKROW);
extern void quantize_trellis(j_compress_ptr, c_derived_tbl *, c_derived_tbl *, JBLOCKROW, JBLOCKROW, JDIMENSION, JQUANT_TBL *, double *, double *, JCOEF *, JBLOCKROW, JBLOCKROW);
long ret[4];
#ifndef NOWRAP
int __real_jsimd_quantize_trellis(void *, JBLOCKROW, JBLOCKROW, JDIMENSION, int, int, const UINT16 *, const char *, const char *, double, double, int, JCOEF *);
int __wrap_jsimd_quantize_trellis(void *w, JBLOCKROW a, JBLOCKROW b, JDIMENSION n, int s, int e, const UINT16 *q, const char *d, const char *c, double x, double y, int k, JCOEF *l)
{ int r = __real_jsimd_quantize_trellis(w, a, b, n, s, e, q, d, c, x, y, k, l); ret[r == 1 && k == 0 ? 3 : r]++; return r; }
#endif
static unsigned long long s0;
static unsigned rnd(void) { s0 ^= s0 << 13; s0 ^= s0 >> 7; s0 ^= s0 << 17; return (unsigned)((s0 * 0x9E3779B97F4A7C15ull) >> 32); }
static int R(int n) { return rnd() % (unsigned)n; }
static double U(void) { return (rnd() + 0.5) / 4294967296.0; }
static const int zig[64] = {0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63};
#define MAXB 500
#define G 2
static JBLOCK src[MAXB + 2 * G], init[MAXB + 2 * G], a[MAXB + 2 * G], b[MAXB + 2 * G], above[MAXB], cabove[MAXB], srccopy[MAXB + 2 * G];
static UINT16 q[64];
static int clampc(double v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int)lrint(v); }
static double lap(double scale) { double u = U() - 0.5; return (u < 0 ? 1 : -1) * scale * log(1 - 2 * fabs(u) + 1e-12); }
/* With costs beyond 1e38, both versions read elements of run_start[] that were never written.  Give them the same garbage. */
static __attribute__((noinline)) void fill_stack(int c) { volatile char a[1 << 17]; memset((void *)a, c, sizeof a); __asm__ volatile("" :: "r"(a) : "memory"); }
static void *exact_alloc(j_common_ptr c, int pool, size_t n) { void *p; if (posix_memalign(&p, 32, n)) exit(4); memset(p, 0xA5, n); return p; }
int main(int argc, char **argv) {
  struct jpeg_compress_struct ci; struct jpeg_error_mgr je; unsigned char *mem = NULL; unsigned long ml = 0;
  long long goal, blocks = 0, calls = 0, nz = 0; int nc = 0, i, k; call *cap = NULL; long long by[8] = {0};
  s0 = strtoull(argv[1], 0, 0) * 0x9E3779B97F4A7C15ull + 1; goal = (long long)(atof(argv[2]) * 1e6);
  for (i = 3; i < argc; i++) { int n; call *c = load(argv[i], &n); cap = realloc(cap, (nc + n) * sizeof(call)); memcpy(cap + nc, c, n * sizeof(call)); nc += n; }
  ci.err = jpeg_std_error(&je); jpeg_create_compress(&ci); jpeg_mem_dest(&ci, &mem, &ml); ci.image_width = 64; ci.image_height = 64; ci.input_components = 3; ci.in_color_space = JCS_RGB;
  jpeg_set_defaults(&ci); ci.master->trellis_quant = TRUE;
#if defined(HAVE_PRIV)
#endif
  if (getenv("EXACT")) ci.mem->alloc_large = exact_alloc; /* so that sanitizers see the end */
  jinit_forward_dct(&ci);
  while (blocks < goal) {
    c_derived_tbl dc, ac; JQUANT_TBL qt; int n, qmode = R(12), hmode = R(10), bmode = R(9), smode, has_above; double qs, bs; JCOEF la, lb, lv; double ns1[64], nc1[64], ns2[64], nc2[64];
    call *cc = nc ? &cap[R(nc)] : NULL;
    n = R(3) ? 1 + R(70) : R(4) ? 1 + R(9) : 1 + R(MAXB);
    /* quantization table */
    memset(&qt, 0, sizeof qt); qs = exp(U() * 7 - 2.5);
    for (i = 0; i < 64; i++) {
      double v;
      if (qmode < 5) v = (16 + 1.5 * (i % 8 + i / 8) * (i % 8 + i / 8) / 2) * qs;
      else if (qmode < 7 && cc) v = cc->qt.quantval[i];
      else if (qmode == 7) v = 1 + R(255);
      else if (qmode == 8) v = floor(exp(U() * 11.1));
      else if (qmode == 9) v = 1 + R(4);
      else if (qmode == 10) v = floor(qs) ;
      else v = R(8) ? 1 + R(50) : 1 + R(65535);
      qt.quantval[i] = v < 1 ? 1 : v > 65535 ? 65535 : (UINT16)v;
    }
    /* code lengths */
    memset(&dc, 0, sizeof dc); memset(&ac, 0, sizeof ac);
    if (cc && hmode < 6) { dc = cc->h.dc; ac = cc->h.ac; }
    else if (hmode == 6 || hmode < 6) { for (i = 0; i < 256; i++) { dc.ehufsi[i] = 1 + R(16); ac.ehufsi[i] = 1 + R(16); } }
    else if (hmode == 7) { int l = 1 + R(12), m = 1 + R(12); for (i = 0; i < 256; i++) { dc.ehufsi[i] = l; ac.ehufsi[i] = m; } }
    else if (hmode == 8) { int m = 2 + R(30); for (i = 0; i < 256; i++) { dc.ehufsi[i] = R(m) ? 1 + R(16) : 0; ac.ehufsi[i] = R(m) ? 1 + R(16) : 0; } }
    else { for (i = 0; i < 256; i++) { dc.ehufsi[i] = MIN(16, 2 + (i & 15)); ac.ehufsi[i] = MIN(16, 2 + (i >> 4) + (i & 15) / 2 + R(2)); } ac.ehufsi[0] = 1 + R(5); if (!R(8)) ac.ehufsi[0xf0] = 0; }
    /* settings */
    ci.data_precision = R(10) ? 8 : 12;
    smode = R(8);
    ci.Ss = 1; ci.Se = 63;
    if (smode == 0) ci.Ss = 0; else if (smode == 1) ci.Se = 8; else if (smode == 2) ci.Ss = 9; else if (smode == 3) { ci.Ss = R(64); ci.Se = R(64); } else if (smode == 4 && !R(4)) { ci.Ss = ci.Se = 1 + R(63); }
    ci.master->trellis_eob_opt = !R(6); ci.master->trellis_q_opt = !R(4); ci.master->trellis_quant_dc = R(4) != 0; ci.master->use_lambda_weight_tbl = R(2);
    ci.master->lambda_log_scale1 = 14.75f; ci.master->lambda_log_scale2 = 16.5f;
    switch (R(8)) {
    case 0: ci.master->lambda_log_scale1 = (float)(U() * 30 - 5); ci.master->lambda_log_scale2 = (float)(U() * 30); break;
    case 1: ci.master->lambda_log_scale1 = (float)(U() * 25); ci.master->lambda_log_scale2 = 0; break;
    case 2: ci.master->lambda_log_scale1 = (float)(14.75 + U() * 4 - 2); break;
    case 3: if (!R(4)) { ci.master->lambda_log_scale1 = (float)(U() * 2400 - 1200); ci.master->lambda_log_scale2 = (float)(U() * 1300 - 100); } else if (R(3) == 0) { ci.master->lambda_log_scale2 = (float)(U() * 40); ci.master->lambda_log_scale1 = (float)(ci.master->lambda_log_scale2 + 50 + U() * 60); }
    }
    /* With infinite costs, the base commit follows uninitialized pointers. */
    if (ci.master->lambda_log_scale1 > 80) ci.master->trellis_eob_opt = 0;
    ci.master->trellis_delta_dc_weight = R(3) ? 0 : (float)(U() * 2 - 0.5);
    has_above = R(2);
    /* blocks */
    bs = exp(U() * 9 - 1);
    for (k = 0; k < n + 2 * G; k++) for (i = 0; i < 64; i++) src[k][i] = init[k][i] = (JCOEF)rnd();
    if (bmode < 3 && cc) { for (k = 0; k < n; k++) memcpy(src[G + k], cc->src[(k + (int)(calls % cc->h.num_blocks)) % cc->h.num_blocks], 128); }
    else for (k = 0; k < n; k++) {
      double level = bmode == 8 ? exp(U() * 10 - 1) : bs;
      for (i = 0; i < 64; i++) { int z = zig[i]; double v, d = 1.0 + (z % 8) + z / 8; int qq = qt.quantval[z];
        switch (bmode) {
        case 3: case 8: v = lap(level * 4 / d); break;                               /* natural image like */
        case 4: v = lap(qq * 8 * exp(R(7) - 4)); break;                              /* near the step */
        case 5: v = (2 * R(6) + 1) * 4 * qq + R(3) - 1; if (R(2)) v = -v; if (R(3)) v = 0; break; /* rounding boundary */
        case 6: v = R(30) ? 0 : (R(2) ? 1 : -1) * (4 * qq * (1 + R(9))); break;       /* sparse, long runs, ties */
        case 7: v = R(20) ? (R(2 * (int)bs + 1) - (int)bs) : R(2) ? -32768 : 32767; break;
        default: v = lap(bs); }
        if (i == 0 && R(2)) v = (k ? src[G + k - 1][0] : 0) + lap(8 * qq * 2);
        src[G + k][z] = clampc(v); }
    }
    for (k = 0; k < n; k++) { if (R(4)) for (i = 0; i < 64; i++) init[G + k][i] = (src[G + k][i] + (src[G + k][i] < 0 ? -4 : 4) * qt.quantval[i]) / (8 * qt.quantval[i]); }
    if (has_above) for (k = 0; k < n; k++) for (i = 0; i < 64; i++) { above[k][i] = src[G + k][i] + R(64) - 32; cabove[k][i] = clampc((double)above[k][i] / (8 * qt.quantval[i])); }
    memcpy(srccopy, src, sizeof src); memcpy(a, init, sizeof a); memcpy(b, init, sizeof b);
    for (i = 0; i < 64; i++) { ns1[i] = ns2[i] = R(1000); nc1[i] = nc2[i] = U(); }
    lv = R(4) ? R(200) - 100 : (JCOEF)rnd(); la = lb = lv;
    fill_stack(calls & 1 ? 0 : 11); quantize_trellis_base(&ci, &dc, &ac, a + G, src + G, n, &qt, ns1, nc1, &la, has_above ? cabove : NULL, has_above ? above : NULL);
    fill_stack(calls & 1 ? 0 : 11);
    if (getenv("EXACT")) { /* odd alignment and nothing behind the blocks */
      char *x = malloc(n * 128 + 2), *y = malloc(n * 128 + 2); memcpy(x + 2, b + G, n * 128); memcpy(y + 2, src + G, n * 128);
      quantize_trellis(&ci, &dc, &ac, (JBLOCKROW)(x + 2), (JBLOCKROW)(y + 2), n, &qt, ns2, nc2, &lb, has_above ? cabove : NULL, has_above ? above : NULL);
      memcpy(b + G, x + 2, n * 128); free(x); free(y);
    } else quantize_trellis(&ci, &dc, &ac, b + G, src + G, n, &qt, ns2, nc2, &lb, has_above ? cabove : NULL, has_above ? above : NULL);
    if (la != lb || memcmp(a, b, (n + 2 * G) * 128) || memcmp(ns1, ns2, sizeof ns1) || memcmp(nc1, nc2, sizeof nc1) || memcmp(src, srccopy, (n + 2 * G) * 128)) {
      printf("DIFF call %lld n %d Ss %d Se %d prec %d eob %d qopt %d qdc %d l1 %g l2 %g dcw %g above %d q %d h %d b %d last %d/%d\n", calls, n, ci.Ss, ci.Se, ci.data_precision, ci.master->trellis_eob_opt, ci.master->trellis_q_opt, ci.master->trellis_quant_dc, ci.master->lambda_log_scale1, ci.master->lambda_log_scale2, ci.master->trellis_delta_dc_weight, has_above, qmode, hmode, bmode, la, lb);
      for (k = 0; k < n + 2 * G; k++) if (memcmp(a[k], b[k], 128)) { printf(" block %d:", k - G); for (i = 0; i < 64; i++) if (a[k][zig[i]] != b[k][zig[i]]) printf(" [%d] src %d q %d base %d new %d;", i, src[k][zig[i]], qt.quantval[zig[i]], a[k][zig[i]], b[k][zig[i]]); puts(""); break; }
      if (getenv("GO")) { if (++by[7] > 20) return 1; } else return 1;
    }
    calls++; blocks += n; for (k = 0; k < n; k += 7) for (i = 0; i < 64; i++) nz += b[k + G][i] != 0;
  }
  printf("ok seed %s: %lld calls, %lld blocks, %.1f nonzero/block; simd returned: 0 %ld, 1 %ld (+%ld without DC), 2 %ld\n", argv[1], calls, blocks, nz * 7.0 / blocks, ret[0], ret[1], ret[3], ret[2]);
  return 0;
}
