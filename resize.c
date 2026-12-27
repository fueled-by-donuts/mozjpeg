/* resize <in> <width> <jpeg|png|webp|gif|avif> <reps> [out]
 * Loads an image, resizes it and saves it with libvips, as an image server does for one request.
 * Prints the CPU time of one repetition in ms (after one that isn't counted), the size and a hash (FNV-1a) of the result.
 * With <in> = "-" it reads lines "file width format" from stdin instead and prints size and hash, or the error.
 *   gcc -O2 resize.c -o resize $(pkg-config --cflags --libs vips) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <vips/vips.h>
static double cpu(void) { struct rusage r; getrusage(RUSAGE_SELF, &r); return (r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1e3 + (r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1e3; }
static int save(VipsImage *im, const char *f, void **out, size_t *n) {
  if (!strcmp(f, "png")) return vips_pngsave_buffer(im, out, n, "keep", VIPS_FOREIGN_KEEP_NONE, "compression", 6, "filter", VIPS_FOREIGN_PNG_FILTER_ALL, "bitdepth", 8, NULL);
  if (!strcmp(f, "webp")) return vips_webpsave_buffer(im, out, n, "keep", VIPS_FOREIGN_KEEP_NONE, "Q", 75, "effort", 4, NULL);
  if (!strcmp(f, "gif")) return vips_gifsave_buffer(im, out, n, "keep", VIPS_FOREIGN_KEEP_NONE, "effort", 7, NULL);
  if (!strcmp(f, "avif")) return vips_heifsave_buffer(im, out, n, "keep", VIPS_FOREIGN_KEEP_NONE, "Q", 50, "compression", VIPS_FOREIGN_HEIF_COMPRESSION_AV1, "effort", 3, NULL);
  return vips_jpegsave_buffer(im, out, n, "keep", VIPS_FOREIGN_KEEP_NONE, "Q", 75, "interlace", TRUE, "trellis_quant", TRUE, "quant_table", 3, "overshoot_deringing", TRUE, "optimize_coding", TRUE, NULL);
}
static int once(const void *b, size_t len, int width, const char *f, void **out, size_t *n) {
  VipsImage *t;
  if (vips_thumbnail_buffer((void *)b, len, &t, width, "height", 100000, "size", VIPS_SIZE_DOWN, "output_profile", "srgb", NULL)) return -1;
  int r = save(t, f, out, n); g_object_unref(t); return r;
}
static char *hash(const unsigned char *p, size_t n) { guint64 h = 14695981039346656037ULL; for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ULL; return g_strdup_printf("%016" G_GINT64_MODIFIER "x", h); }
int main(int argc, char **v) {
  if (VIPS_INIT(v[0])) return 1;
  vips_cache_set_max(0); vips_concurrency_set(1);
  if (argc == 2) {
    char line[4096], file[4000], f[16]; int w;
    while (fgets(line, sizeof line, stdin)) if (sscanf(line, "%3999s %d %15s", file, &w, f) == 3) {
      gchar *b; gsize len; void *out = NULL; size_t n = 0; if (!g_file_get_contents(file, &b, &len, NULL)) { printf("%s unreadable\n", file); continue; }
      vips_error_clear();
      if (once(b, len, w, f, &out, &n)) { char *e = g_strdelimit(g_strdup(vips_error_buffer()), "\n", '/'); printf("%s %d %s ERR %s\n", file, w, f, e); g_free(e); }
      else { char *h = hash(out, n); printf("%s %d %s %zu %s\n", file, w, f, n, h); g_free(h); g_free(out); }
      g_free(b); }
    return 0;
  }
  if (argc < 5) return 1;
  gchar *b; gsize len; if (!g_file_get_contents(v[1], &b, &len, NULL)) return 1;
  int reps = atoi(v[4]); void *out = NULL; size_t n = 0; double t0 = 0;
  for (int i = 0; i <= reps; i++) { if (i == 1) t0 = cpu(); g_free(out); out = NULL; if (once(b, len, atoi(v[2]), v[3], &out, &n)) vips_error_exit(NULL); }
  printf("%.3f %zu %s\n", (cpu() - t0) / reps, n, hash(out, n));
  if (argc > 5) g_file_set_contents(v[5], out, n, NULL);
  return 0;
}
