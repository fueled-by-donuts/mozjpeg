/* Encodes with random settings of the library API and prints a hash of each file; run with the base and the new library.
 * usage: enc seed count image.ppm... */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <setjmp.h>
#include <unistd.h>
#include <sys/wait.h>
#include "jpeglib.h"
static unsigned long long s0; static unsigned rnd(void) { s0 ^= s0 << 13; s0 ^= s0 >> 7; s0 ^= s0 << 17; return (unsigned)((s0 * 0x9E3779B97F4A7C15ull) >> 32); }
static int R(int n) { return rnd() % (unsigned)n; } static double U(void) { return (rnd() + 0.5) / 4294967296.0; }
static jmp_buf jb; static char msg[JMSG_LENGTH_MAX]; static void bye(j_common_ptr c) { c->err->format_message(c, msg); longjmp(jb, 1); }
static void quiet(j_common_ptr c) { }
int main(int argc, char **argv) {
  int seed = atoi(argv[1]), count = atoi(argv[2]), t, i; struct { int w, h; unsigned char *p; } im[8]; int ni = 0;
  for (i = 3; i < argc; i++) { FILE *f = fopen(argv[i], "rb"); int w, h; fscanf(f, "P6 %d %d 255", &w, &h); fgetc(f); im[ni].w = w; im[ni].h = h; im[ni].p = malloc(3 * w * h); if (fread(im[ni].p, 3, w * h, f) != w * h) return 2; fclose(f); ni++; }
  for (t = seed; t < seed + count; t++) {
    int status; pid_t pid = fork(); /* some settings crash the base commit, too */
    if (pid) { waitpid(pid, &status, 0); if (status) { printf("%d status %d\n", t, status); fflush(stdout); } continue; }
    struct jpeg_compress_struct ci; struct jpeg_error_mgr je; unsigned char *volatile out = NULL; unsigned long len = 0; int k, x, y, w, h, noise; unsigned long long hash = 1469598103934665603ull; unsigned char *row; unsigned char *bufp = NULL;
    s0 = t * 0x9E3779B97F4A7C15ull + 7; for (i = 0; i < 4; i++) rnd();
    msg[0] = 0; ci.err = jpeg_std_error(&je); je.error_exit = bye; je.output_message = quiet; row = malloc(3 * 4096);
    if (!setjmp(jb)) {
      jpeg_create_compress(&ci); jpeg_mem_dest(&ci, &bufp, &len);
      k = R(ni); w = 1 + R(R(3) ? im[k].w : 40); h = 1 + R(R(3) ? im[k].h : 40); x = R(im[k].w - w + 1); y = R(im[k].h - h + 1); noise = R(4) ? 0 : 1 + R(255);
      ci.image_width = w; ci.image_height = h; ci.input_components = 3; ci.in_color_space = JCS_RGB;
      if (!R(4)) jpeg_c_set_int_param(&ci, JINT_COMPRESS_PROFILE, JCP_FASTEST);
      jpeg_set_defaults(&ci);
      if (!R(3)) jpeg_c_set_int_param(&ci, JINT_BASE_QUANT_TBL_IDX, R(9));
      jpeg_set_quality(&ci, 1 + R(100), R(2));
      if (!R(4)) { unsigned tb[64]; int n; for (n = 0; n < 2; n++) { int sc = 1 << R(17); for (i = 0; i < 64; i++) tb[i] = 1 + R(sc); jpeg_add_quant_table(&ci, n, tb, 100, R(2)); } }
      if (!R(5)) jpeg_set_colorspace(&ci, R(2) ? JCS_GRAYSCALE : JCS_RGB);
      for (i = 0; i < ci.num_components; i++) if (R(2)) { ci.comp_info[i].h_samp_factor = 1 + R(2); ci.comp_info[i].v_samp_factor = 1 + R(2); }
      ci.dct_method = R(3); ci.optimize_coding = R(2); if (!R(4)) ci.restart_in_rows = 1 + R(3); if (!R(8)) ci.smoothing_factor = R(101);
      jpeg_c_set_bool_param(&ci, JBOOLEAN_OPTIMIZE_SCANS, R(2)); 
      k = R(3); if (k == 0) { ci.scan_info = NULL; ci.num_scans = 0; jpeg_c_set_bool_param(&ci, JBOOLEAN_OPTIMIZE_SCANS, FALSE); } else if (k == 1) jpeg_simple_progression(&ci);
      jpeg_c_set_bool_param(&ci, JBOOLEAN_TRELLIS_QUANT, R(10) != 0); jpeg_c_set_bool_param(&ci, JBOOLEAN_TRELLIS_QUANT_DC, R(3) != 0);
      jpeg_c_set_bool_param(&ci, JBOOLEAN_TRELLIS_EOB_OPT, !R(3)); jpeg_c_set_bool_param(&ci, JBOOLEAN_USE_LAMBDA_WEIGHT_TBL, R(2)); jpeg_c_set_bool_param(&ci, JBOOLEAN_USE_SCANS_IN_TRELLIS, R(2));
      jpeg_c_set_bool_param(&ci, JBOOLEAN_TRELLIS_Q_OPT, !R(3)); jpeg_c_set_bool_param(&ci, JBOOLEAN_OVERSHOOT_DERINGING, R(2));
      if (!R(3)) { jpeg_c_set_float_param(&ci, JFLOAT_LAMBDA_LOG_SCALE1, (float)(U() * 30)); jpeg_c_set_float_param(&ci, JFLOAT_LAMBDA_LOG_SCALE2, R(3) ? (float)(U() * 30) : 0.f); }
      if (!R(3)) jpeg_c_set_float_param(&ci, JFLOAT_TRELLIS_DELTA_DC_WEIGHT, (float)U());
      if (!R(3)) jpeg_c_set_int_param(&ci, JINT_TRELLIS_FREQ_SPLIT, 1 + R(62)); jpeg_c_set_int_param(&ci, JINT_TRELLIS_NUM_LOOPS, 1 + R(3)); jpeg_c_set_int_param(&ci, JINT_DC_SCAN_OPT_MODE, R(3));
      jpeg_start_compress(&ci, TRUE);
      k = 0; { int id; for (id = 0; id < ni; id++) ; }
      s0 = t * 77ull + 5; { int id = 0; (void)id; }
      { /* the same image choice as above */ unsigned long long keep = s0; int q; s0 = t * 0x9E3779B97F4A7C15ull + 7; for (i = 0; i < 4; i++) rnd(); k = R(ni); s0 = keep; for (q = 0; q < h; q++) { JSAMPROW r = row; memcpy(row, im[k].p + 3 * ((y + q) * im[k].w + x), 3 * w); if (noise) for (i = 0; i < 3 * w; i++) { int v = row[i] + R(noise) - noise / 2; row[i] = v < 0 ? 0 : v > 255 ? 255 : v; } jpeg_write_scanlines(&ci, &r, 1); } }
      jpeg_finish_compress(&ci);
    }
    for (i = 0; !msg[0] && i < (int)len; i++) hash = (hash ^ bufp[i]) * 1099511628211ull;
    printf("%d %dx%d %lu %016llx warnings %ld %s\n", t, w, h, msg[0] ? 0 : len, hash, je.num_warnings, msg);
    jpeg_destroy_compress(&ci); free(bufp); free(row); fflush(stdout); _exit(0);
  }
  return 0;
}
