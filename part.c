/* part <file.ppm> <quality> <reps>
 * Compresses a PPM with the library's default (progressive, trellis) settings and times quantize_trellis() alone:
 * prints its CPU time in ns per block, the whole compression in ms, and a hash of the files.
 * Link with -Wl,--wrap=quantize_trellis against either version's static library. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "jpeglib.h"
typedef struct c_derived_tbl c_derived_tbl;
static double part; static long blocks;
static double now(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
void __real_quantize_trellis(j_compress_ptr, c_derived_tbl *, c_derived_tbl *, JBLOCKROW, JBLOCKROW, JDIMENSION, JQUANT_TBL *, double *, double *, JCOEF *, JBLOCKROW, JBLOCKROW);
void __wrap_quantize_trellis(j_compress_ptr c, c_derived_tbl *d, c_derived_tbl *a, JBLOCKROW b, JBLOCKROW s, JDIMENSION n, JQUANT_TBL *q, double *ns, double *nc, JCOEF *l, JBLOCKROW ba, JBLOCKROW sa) {
  double t = now(); __real_quantize_trellis(c, d, a, b, s, n, q, ns, nc, l, ba, sa); part += now() - t; blocks += n; }
int main(int argc, char **v) {
  int w, h, reps = atoi(v[3]); FILE *f = fopen(v[1], "rb"); if (!f || fscanf(f, "P6 %d %d 255", &w, &h) != 2) return 1; fgetc(f);
  unsigned char *p = malloc((size_t)w * h * 3); if (fread(p, 3 * w, h, f) != (size_t)h) return 1;
  unsigned long long H = 14695981039346656037ULL; double t = 0;
  for (int r = 0; r <= reps; r++) {
    if (r == 1) { t = now(); part = 0; blocks = 0; }
    struct jpeg_compress_struct c; struct jpeg_error_mgr e; unsigned char *out = NULL; unsigned long n = 0;
    c.err = jpeg_std_error(&e); jpeg_create_compress(&c); jpeg_mem_dest(&c, &out, &n);
    c.image_width = w; c.image_height = h; c.input_components = 3; c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c); jpeg_set_quality(&c, atoi(v[2]), TRUE); jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) { JSAMPROW row = p + (size_t)c.next_scanline * w * 3; jpeg_write_scanlines(&c, &row, 1); }
    jpeg_finish_compress(&c); jpeg_destroy_compress(&c);
    for (unsigned long i = 0; i < n; i++) H = (H ^ out[i]) * 1099511628211ULL; free(out);
  }
  printf("%.2f %.3f %016llx\n", part / blocks, (now() - t) / 1e6 / reps, H); return 0;
}
