/*
 * jdphuff.c
 *
 * This file was part of the Independent JPEG Group's software:
 * Copyright (C) 1995-1997, Thomas G. Lane.
 * Lossless JPEG Modifications:
 * Copyright (C) 1999, Ken Murchison.
 * libjpeg-turbo Modifications:
 * Copyright (C) 2015-2016, 2018-2022, D. R. Commander.
 * For conditions of distribution and use, see the accompanying README.ijg
 * file.
 *
 * This file contains Huffman entropy decoding routines for progressive JPEG.
 *
 * Much of the complexity here has to do with supporting input suspension.
 * If the data source module demands suspension, we want to be able to back
 * up to the start of the current MCU.  To do this, we copy state variables
 * into local working storage, and update them back to the permanent
 * storage only upon successful completion of an MCU.
 *
 * NOTE: All referenced figures are from
 * Recommendation ITU-T T.81 (1992) | ISO/IEC 10918-1:1994.
 */

#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jdhuff.h"             /* Declarations shared with jd*huff.c */
#include <limits.h>


#ifdef D_PROGRESSIVE_SUPPORTED

/*
 * Expanded entropy decoder object for progressive Huffman decoding.
 *
 * The savable_state subrecord contains fields that change within an MCU,
 * but must not be updated permanently until we complete the MCU.
 */

typedef struct {
  unsigned int EOBRUN;                  /* remaining EOBs in EOBRUN */
  int last_dc_val[MAX_COMPS_IN_SCAN];   /* last DC coef for each component */
} savable_state;

#if BIT_BUF_SIZE == 64
typedef struct {
  /* zigzag_bits[i][n] has bit k set if coefficient k (in zigzag order) is one
   * of coefficients 4 * i to 4 * i + 3 (in natural order) and the bit of n
   * that corresponds to it is set.
   */
  bit_buf_type zigzag_bits[DCTSIZE2 / 4][16];
  /* The positions of the bits that are set in a byte, and their number */
  UINT8 set_bits[256][8];
  UINT8 num_set_bits[256];
  /* Decodes a symbol and the sign that follows: 8 bits for the number of bits
   * used, 8 bits for the run length, 16 bits for the new coefficient.
   * It is 0 for codes that don't fit and for other symbols, such as EOB.
   */
  int symbols[1 << (HUFF_LOOKAHEAD + 1)];
} refine_tables;
#endif

typedef struct {
  struct jpeg_entropy_decoder pub; /* public fields */

  /* These fields are loaded into local variables at start of each MCU.
   * In case of suspension, we exit WITHOUT updating them.
   */
  bitread_perm_state bitstate;  /* Bit buffer at start of MCU */
  savable_state saved;          /* Other state at start of MCU */

  /* These fields are NOT loaded into local working state. */
  unsigned int restarts_to_go;  /* MCUs left in this restart interval */

  /* Pointers to derived tables (these workspaces have image lifespan) */
  d_derived_tbl *derived_tbls[NUM_HUFF_TBLS];

  d_derived_tbl *ac_derived_tbl; /* active table during an AC scan */

#if BIT_BUF_SIZE == 64
  /* Table that decodes two symbols at once in an initial AC scan */
  d_multi_tbl *multi_tbl;
  /* Tables for finding the nonzero coefficients in an AC refinement scan */
  refine_tables *refine_tbls;
#endif
} phuff_entropy_decoder;

typedef phuff_entropy_decoder *phuff_entropy_ptr;

/* Forward declarations */
METHODDEF(boolean) decode_mcu_DC_first(j_decompress_ptr cinfo,
                                       JBLOCKROW *MCU_data);
METHODDEF(boolean) decode_mcu_AC_first(j_decompress_ptr cinfo,
                                       JBLOCKROW *MCU_data);
METHODDEF(boolean) decode_mcu_DC_refine(j_decompress_ptr cinfo,
                                        JBLOCKROW *MCU_data);
METHODDEF(boolean) decode_mcu_AC_refine(j_decompress_ptr cinfo,
                                        JBLOCKROW *MCU_data);
#if BIT_BUF_SIZE == 64
METHODDEF(JDIMENSION) decode_blocks_AC_first(j_decompress_ptr cinfo,
                                             JBLOCKROW blocks,
                                             JDIMENSION num_blocks);
METHODDEF(JDIMENSION) decode_blocks_AC_refine(j_decompress_ptr cinfo,
                                              JBLOCKROW blocks,
                                              JDIMENSION num_blocks);


/*
 * Return a 4-bit number in which there is a bit set for each of the 4
 * coefficients that is nonzero.  Which one depends on the byte order.
 */

INLINE LOCAL(int)
nonzero_coefs(const JCOEF *coef)
{
  bit_buf_type coefs, low_bits = ~(bit_buf_type)0 / 0xFFFF * 0x7FFF;

  memcpy(&coefs, coef, 4 * sizeof(JCOEF));
  /* Set the high bit of those that are nonzero, and clear all others. */
  coefs = (((coefs & low_bits) + low_bits) | coefs) & ~low_bits;
  /* Gather the high bits. */
  return (int)(((coefs >> 15) *
                (((bit_buf_type)1 << 48) | ((bit_buf_type)1 << 33) |
                 ((bit_buf_type)1 << 18) | ((bit_buf_type)1 << 3))) >> 48);
}


/*
 * Set up decoding of many blocks at once, if this is an AC scan with enough
 * blocks to make up for the time that it takes to build the tables.
 */

#define MULTI_MIN_BLOCKS  2000

LOCAL(void)
prepare_decode_blocks(j_decompress_ptr cinfo)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  refine_tables *tbls;
  int i, k, n, look;

  entropy->pub.decode_blocks = NULL;
  if (cinfo->Ss == 0 || cinfo->restart_interval != 0 ||
      (size_t)cinfo->MCUs_per_row * cinfo->MCU_rows_in_scan < MULTI_MIN_BLOCKS)
    return;

  if (cinfo->Ah == 0) {
    unsigned int singletbl[1 << MULTI_LOOKAHEAD];

    if (entropy->multi_tbl == NULL)
      entropy->multi_tbl = (d_multi_tbl *)
        (*cinfo->mem->alloc_large) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                    sizeof(d_multi_tbl));
    jpeg_make_d_single_tbl(entropy->ac_derived_tbl, singletbl);
    jpeg_make_d_multi_tbl(singletbl, FALSE, singletbl, cinfo->Al,
                          *entropy->multi_tbl);
    entropy->pub.decode_blocks = decode_blocks_AC_first;
  } else {
    if (entropy->refine_tbls == NULL) {
      entropy->refine_tbls = tbls = (refine_tables *)
        (*cinfo->mem->alloc_small) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                    sizeof(refine_tables));
      memset(tbls, 0, sizeof(refine_tables));
      for (k = 0; k < DCTSIZE2; k++) {
        JCOEF coefs[4] = { 0, 0, 0, 0 };

        i = jpeg_natural_order[k];
        coefs[i & 3] = 1;
        for (n = 0; n < 16; n++) {
          if (n & nonzero_coefs(coefs))
            tbls->zigzag_bits[i >> 2][n] |= (bit_buf_type)1 << k;
        }
      }
      for (n = 0; n < 256; n++) {
        for (i = 0; i < 8; i++) {
          if ((n >> i) & 1)
            tbls->set_bits[n][tbls->num_set_bits[n]++] = (UINT8)i;
        }
      }
    }
    tbls = entropy->refine_tbls;
    for (i = 0; i < (1 << (HUFF_LOOKAHEAD + 1)); i++) {
      look = entropy->ac_derived_tbl->lookup[i >> 1];
      n = look >> HUFF_LOOKAHEAD;
      k = look & ((1 << HUFF_LOOKAHEAD) - 1);
      tbls->symbols[i] = 0;
      if (n <= HUFF_LOOKAHEAD && (k & 15) == 1)
        tbls->symbols[i] = (n + 1) | ((k >> 4) << 8) |
          LEFT_SHIFT((i >> (HUFF_LOOKAHEAD - n)) & 1 ? 1 : -1, cinfo->Al + 16);
    }
    entropy->pub.decode_blocks = decode_blocks_AC_refine;
  }
}
#endif /* BIT_BUF_SIZE == 64 */


/*
 * Initialize for a Huffman-compressed scan.
 */

METHODDEF(void)
start_pass_phuff_decoder(j_decompress_ptr cinfo)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  boolean is_DC_band, bad;
  int ci, coefi, tbl;
  d_derived_tbl **pdtbl;
  int *coef_bit_ptr, *prev_coef_bit_ptr;
  jpeg_component_info *compptr;

  is_DC_band = (cinfo->Ss == 0);

  /* Validate scan parameters */
  bad = FALSE;
  if (is_DC_band) {
    if (cinfo->Se != 0)
      bad = TRUE;
  } else {
    /* need not check Ss/Se < 0 since they came from unsigned bytes */
    if (cinfo->Ss > cinfo->Se || cinfo->Se >= DCTSIZE2)
      bad = TRUE;
    /* AC scans may have only one component */
    if (cinfo->comps_in_scan != 1)
      bad = TRUE;
  }
  if (cinfo->Ah != 0) {
    /* Successive approximation refinement scan: must have Al = Ah-1. */
    if (cinfo->Al != cinfo->Ah - 1)
      bad = TRUE;
  }
  if (cinfo->Al > 13)           /* need not check for < 0 */
    bad = TRUE;
  /* Arguably the maximum Al value should be less than 13 for 8-bit precision,
   * but the spec doesn't say so, and we try to be liberal about what we
   * accept.  Note: large Al values could result in out-of-range DC
   * coefficients during early scans, leading to bizarre displays due to
   * overflows in the IDCT math.  But we won't crash.
   */
  if (bad)
    ERREXIT4(cinfo, JERR_BAD_PROGRESSION,
             cinfo->Ss, cinfo->Se, cinfo->Ah, cinfo->Al);
  /* Update progression status, and verify that scan order is legal.
   * Note that inter-scan inconsistencies are treated as warnings
   * not fatal errors ... not clear if this is right way to behave.
   */
  for (ci = 0; ci < cinfo->comps_in_scan; ci++) {
    int cindex = cinfo->cur_comp_info[ci]->component_index;
    coef_bit_ptr = &cinfo->coef_bits[cindex][0];
    prev_coef_bit_ptr = &cinfo->coef_bits[cindex + cinfo->num_components][0];
    if (!is_DC_band && coef_bit_ptr[0] < 0) /* AC without prior DC scan */
      WARNMS2(cinfo, JWRN_BOGUS_PROGRESSION, cindex, 0);
    for (coefi = MIN(cinfo->Ss, 1); coefi <= MAX(cinfo->Se, 9); coefi++) {
      if (cinfo->input_scan_number > 1)
        prev_coef_bit_ptr[coefi] = coef_bit_ptr[coefi];
      else
        prev_coef_bit_ptr[coefi] = 0;
    }
    for (coefi = cinfo->Ss; coefi <= cinfo->Se; coefi++) {
      int expected = (coef_bit_ptr[coefi] < 0) ? 0 : coef_bit_ptr[coefi];
      if (cinfo->Ah != expected)
        WARNMS2(cinfo, JWRN_BOGUS_PROGRESSION, cindex, coefi);
      coef_bit_ptr[coefi] = cinfo->Al;
    }
  }

  /* Select MCU decoding routine */
  if (cinfo->Ah == 0) {
    if (is_DC_band)
      entropy->pub.decode_mcu = decode_mcu_DC_first;
    else
      entropy->pub.decode_mcu = decode_mcu_AC_first;
  } else {
    if (is_DC_band)
      entropy->pub.decode_mcu = decode_mcu_DC_refine;
    else
      entropy->pub.decode_mcu = decode_mcu_AC_refine;
  }

  for (ci = 0; ci < cinfo->comps_in_scan; ci++) {
    compptr = cinfo->cur_comp_info[ci];
    /* Make sure requested tables are present, and compute derived tables.
     * We may build same derived table more than once, but it's not expensive.
     */
    if (is_DC_band) {
      if (cinfo->Ah == 0) {     /* DC refinement needs no table */
        tbl = compptr->dc_tbl_no;
        pdtbl = (d_derived_tbl **)(entropy->derived_tbls) + tbl;
        jpeg_make_d_derived_tbl(cinfo, TRUE, tbl, pdtbl);
      }
    } else {
      tbl = compptr->ac_tbl_no;
      pdtbl = (d_derived_tbl **)(entropy->derived_tbls) + tbl;
      jpeg_make_d_derived_tbl(cinfo, FALSE, tbl, pdtbl);
      /* remember the single active table */
      entropy->ac_derived_tbl = entropy->derived_tbls[tbl];
    }
    /* Initialize DC predictions to 0 */
    entropy->saved.last_dc_val[ci] = 0;
  }

  /* Initialize bitread state variables */
  entropy->bitstate.bits_left = 0;
  entropy->bitstate.get_buffer = 0; /* unnecessary, but keeps Purify quiet */
  entropy->pub.insufficient_data = FALSE;

  /* Initialize private state variables */
  entropy->saved.EOBRUN = 0;

  /* Initialize restart counter */
  entropy->restarts_to_go = cinfo->restart_interval;

#if BIT_BUF_SIZE == 64
  prepare_decode_blocks(cinfo);
#endif
}


/*
 * Figure F.12: extend sign bit.
 * On some machines, a shift and add will be faster than a table lookup.
 */

#define AVOID_TABLES
#ifdef AVOID_TABLES

#define NEG_1  ((unsigned)-1)
#define HUFF_EXTEND(x, s) \
  ((x) < (1 << ((s) - 1)) ? (x) + (((NEG_1) << (s)) + 1) : (x))

#else

#define HUFF_EXTEND(x, s) \
  ((x) < extend_test[s] ? (x) + extend_offset[s] : (x))

static const int extend_test[16] = {   /* entry n is 2**(n-1) */
  0, 0x0001, 0x0002, 0x0004, 0x0008, 0x0010, 0x0020, 0x0040, 0x0080,
  0x0100, 0x0200, 0x0400, 0x0800, 0x1000, 0x2000, 0x4000
};

static const int extend_offset[16] = { /* entry n is (-1 << n) + 1 */
  0, ((-1) << 1) + 1, ((-1) << 2) + 1, ((-1) << 3) + 1, ((-1) << 4) + 1,
  ((-1) << 5) + 1, ((-1) << 6) + 1, ((-1) << 7) + 1, ((-1) << 8) + 1,
  ((-1) << 9) + 1, ((-1) << 10) + 1, ((-1) << 11) + 1, ((-1) << 12) + 1,
  ((-1) << 13) + 1, ((-1) << 14) + 1, ((-1) << 15) + 1
};

#endif /* AVOID_TABLES */


/*
 * Check for a restart marker & resynchronize decoder.
 * Returns FALSE if must suspend.
 */

LOCAL(boolean)
process_restart(j_decompress_ptr cinfo)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  int ci;

  /* Throw away any unused bits remaining in bit buffer; */
  /* include any full bytes in next_marker's count of discarded bytes */
  cinfo->marker->discarded_bytes += entropy->bitstate.bits_left / 8;
  entropy->bitstate.bits_left = 0;

  /* Advance past the RSTn marker */
  if (!(*cinfo->marker->read_restart_marker) (cinfo))
    return FALSE;

  /* Re-initialize DC predictions to 0 */
  for (ci = 0; ci < cinfo->comps_in_scan; ci++)
    entropy->saved.last_dc_val[ci] = 0;
  /* Re-init EOB run count, too */
  entropy->saved.EOBRUN = 0;

  /* Reset restart counter */
  entropy->restarts_to_go = cinfo->restart_interval;

  /* Reset out-of-data flag, unless read_restart_marker left us smack up
   * against a marker.  In that case we will end up treating the next data
   * segment as empty, and we can avoid producing bogus output pixels by
   * leaving the flag set.
   */
  if (cinfo->unread_marker == 0)
    entropy->pub.insufficient_data = FALSE;

  return TRUE;
}


/*
 * Huffman MCU decoding.
 * Each of these routines decodes and returns one MCU's worth of
 * Huffman-compressed coefficients.
 * The coefficients are reordered from zigzag order into natural array order,
 * but are not dequantized.
 *
 * The i'th block of the MCU is stored into the block pointed to by
 * MCU_data[i].  WE ASSUME THIS AREA IS INITIALLY ZEROED BY THE CALLER.
 *
 * We return FALSE if data source requested suspension.  In that case no
 * changes have been made to permanent state.  (Exception: some output
 * coefficients may already have been assigned.  This is harmless for
 * spectral selection, since we'll just re-assign them on the next call.
 * Successive approximation AC refinement has to be more careful, however.)
 */

/*
 * MCU decoding for DC initial scan (either spectral selection,
 * or first pass of successive approximation).
 */

METHODDEF(boolean)
decode_mcu_DC_first(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  int Al = cinfo->Al;
  register int s, r;
  int blkn, ci;
  JBLOCKROW block;
  BITREAD_STATE_VARS;
  savable_state state;
  d_derived_tbl *tbl;
  jpeg_component_info *compptr;

  /* Process restart marker if needed; may have to suspend */
  if (cinfo->restart_interval) {
    if (entropy->restarts_to_go == 0)
      if (!process_restart(cinfo))
        return FALSE;
  }

  /* If we've run out of data, just leave the MCU set to zeroes.
   * This way, we return uniform gray for the remainder of the segment.
   */
  if (!entropy->pub.insufficient_data) {

    /* Load up working state */
    BITREAD_LOAD_STATE(cinfo, entropy->bitstate);
    state = entropy->saved;

    /* Outer loop handles each block in the MCU */

    for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
      block = MCU_data[blkn];
      ci = cinfo->MCU_membership[blkn];
      compptr = cinfo->cur_comp_info[ci];
      tbl = entropy->derived_tbls[compptr->dc_tbl_no];

      /* Decode a single block's worth of coefficients */

      /* Section F.2.2.1: decode the DC coefficient difference */
      HUFF_DECODE(s, br_state, tbl, return FALSE, label1);
      if (s) {
        CHECK_BIT_BUFFER(br_state, s, return FALSE);
        r = GET_BITS(s);
        s = HUFF_EXTEND(r, s);
      }

      /* Convert DC difference to actual value, update last_dc_val */
      if ((state.last_dc_val[ci] >= 0 &&
           s > INT_MAX - state.last_dc_val[ci]) ||
          (state.last_dc_val[ci] < 0 && s < INT_MIN - state.last_dc_val[ci]))
        ERREXIT(cinfo, JERR_BAD_DCT_COEF);
      s += state.last_dc_val[ci];
      state.last_dc_val[ci] = s;
      /* Scale and output the coefficient (assumes jpeg_natural_order[0]=0) */
      (*block)[0] = (JCOEF)LEFT_SHIFT(s, Al);
    }

    /* Completed MCU, so update state */
    BITREAD_SAVE_STATE(cinfo, entropy->bitstate);
    entropy->saved = state;
  }

  /* Account for restart interval (no-op if not using restarts) */
  if (cinfo->restart_interval)
    entropy->restarts_to_go--;

  return TRUE;
}


/*
 * MCU decoding for AC initial scan (either spectral selection,
 * or first pass of successive approximation).
 */

METHODDEF(boolean)
decode_mcu_AC_first(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  int Se = cinfo->Se;
  int Al = cinfo->Al;
  register int s, k, r;
  unsigned int EOBRUN;
  JBLOCKROW block;
  BITREAD_STATE_VARS;
  d_derived_tbl *tbl;

  /* Process restart marker if needed; may have to suspend */
  if (cinfo->restart_interval) {
    if (entropy->restarts_to_go == 0)
      if (!process_restart(cinfo))
        return FALSE;
  }

  /* If we've run out of data, just leave the MCU set to zeroes.
   * This way, we return uniform gray for the remainder of the segment.
   */
  if (!entropy->pub.insufficient_data) {

    /* Load up working state.
     * We can avoid loading/saving bitread state if in an EOB run.
     */
    EOBRUN = entropy->saved.EOBRUN;     /* only part of saved state we need */

    /* There is always only one block per MCU */

    if (EOBRUN > 0)             /* if it's a band of zeroes... */
      EOBRUN--;                 /* ...process it now (we do nothing) */
    else {
      BITREAD_LOAD_STATE(cinfo, entropy->bitstate);
      block = MCU_data[0];
      tbl = entropy->ac_derived_tbl;

      for (k = cinfo->Ss; k <= Se; k++) {
        HUFF_DECODE(s, br_state, tbl, return FALSE, label2);
        r = s >> 4;
        s &= 15;
        if (s) {
          k += r;
          CHECK_BIT_BUFFER(br_state, s, return FALSE);
          r = GET_BITS(s);
          s = HUFF_EXTEND(r, s);
          /* Scale and output coefficient in natural (dezigzagged) order */
          (*block)[jpeg_natural_order[k]] = (JCOEF)LEFT_SHIFT(s, Al);
        } else {
          if (r == 15) {        /* ZRL */
            k += 15;            /* skip 15 zeroes in band */
          } else {              /* EOBr, run length is 2^r + appended bits */
            EOBRUN = 1 << r;
            if (r) {            /* EOBr, r > 0 */
              CHECK_BIT_BUFFER(br_state, r, return FALSE);
              r = GET_BITS(r);
              EOBRUN += r;
            }
            EOBRUN--;           /* this band is processed at this moment */
            break;              /* force end-of-band */
          }
        }
      }

      BITREAD_SAVE_STATE(cinfo, entropy->bitstate);
    }

    /* Completed MCU, so update state */
    entropy->saved.EOBRUN = EOBRUN;     /* only part of saved state we need */
  }

  /* Account for restart interval (no-op if not using restarts) */
  if (cinfo->restart_interval)
    entropy->restarts_to_go--;

  return TRUE;
}


/*
 * MCU decoding for DC successive approximation refinement scan.
 * Note: we assume such scans can be multi-component, although the spec
 * is not very clear on the point.
 */

METHODDEF(boolean)
decode_mcu_DC_refine(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  int p1 = 1 << cinfo->Al;      /* 1 in the bit position being coded */
  int blkn;
  JBLOCKROW block;
  BITREAD_STATE_VARS;

  /* Process restart marker if needed; may have to suspend */
  if (cinfo->restart_interval) {
    if (entropy->restarts_to_go == 0)
      if (!process_restart(cinfo))
        return FALSE;
  }

  /* Not worth the cycles to check insufficient_data here,
   * since we will not change the data anyway if we read zeroes.
   */

  /* Load up working state */
  BITREAD_LOAD_STATE(cinfo, entropy->bitstate);

  /* Outer loop handles each block in the MCU */

  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    block = MCU_data[blkn];

    /* Encoded data is simply the next bit of the two's-complement DC value */
    CHECK_BIT_BUFFER(br_state, 1, return FALSE);
    if (GET_BITS(1))
      (*block)[0] |= p1;
    /* Note: since we use |=, repeating the assignment later is safe */
  }

  /* Completed MCU, so update state */
  BITREAD_SAVE_STATE(cinfo, entropy->bitstate);

  /* Account for restart interval (no-op if not using restarts) */
  if (cinfo->restart_interval)
    entropy->restarts_to_go--;

  return TRUE;
}


/*
 * MCU decoding for AC successive approximation refinement scan.
 */

METHODDEF(boolean)
decode_mcu_AC_refine(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  int Se = cinfo->Se;
  int p1 = 1 << cinfo->Al;        /* 1 in the bit position being coded */
  int m1 = (NEG_1) << cinfo->Al;  /* -1 in the bit position being coded */
  register int s, k, r;
  unsigned int EOBRUN;
  JBLOCKROW block;
  JCOEFPTR thiscoef;
  BITREAD_STATE_VARS;
  d_derived_tbl *tbl;
  int num_newnz;
  int newnz_pos[DCTSIZE2];

  /* Process restart marker if needed; may have to suspend */
  if (cinfo->restart_interval) {
    if (entropy->restarts_to_go == 0)
      if (!process_restart(cinfo))
        return FALSE;
  }

  /* If we've run out of data, don't modify the MCU.
   */
  if (!entropy->pub.insufficient_data) {

    /* Load up working state */
    BITREAD_LOAD_STATE(cinfo, entropy->bitstate);
    EOBRUN = entropy->saved.EOBRUN; /* only part of saved state we need */

    /* There is always only one block per MCU */
    block = MCU_data[0];
    tbl = entropy->ac_derived_tbl;

    /* If we are forced to suspend, we must undo the assignments to any newly
     * nonzero coefficients in the block, because otherwise we'd get confused
     * next time about which coefficients were already nonzero.
     * But we need not undo addition of bits to already-nonzero coefficients;
     * instead, we can test the current bit to see if we already did it.
     */
    num_newnz = 0;

    /* initialize coefficient loop counter to start of band */
    k = cinfo->Ss;

    if (EOBRUN == 0) {
      for (; k <= Se; k++) {
        HUFF_DECODE(s, br_state, tbl, goto undoit, label3);
        r = s >> 4;
        s &= 15;
        if (s) {
          if (s != 1)           /* size of new coef should always be 1 */
            WARNMS(cinfo, JWRN_HUFF_BAD_CODE);
          CHECK_BIT_BUFFER(br_state, 1, goto undoit);
          if (GET_BITS(1))
            s = p1;             /* newly nonzero coef is positive */
          else
            s = m1;             /* newly nonzero coef is negative */
        } else {
          if (r != 15) {
            EOBRUN = 1 << r;    /* EOBr, run length is 2^r + appended bits */
            if (r) {
              CHECK_BIT_BUFFER(br_state, r, goto undoit);
              r = GET_BITS(r);
              EOBRUN += r;
            }
            break;              /* rest of block is handled by EOB logic */
          }
          /* note s = 0 for processing ZRL */
        }
        /* Advance over already-nonzero coefs and r still-zero coefs,
         * appending correction bits to the nonzeroes.  A correction bit is 1
         * if the absolute value of the coefficient must be increased.
         */
        do {
          thiscoef = *block + jpeg_natural_order[k];
          if (*thiscoef != 0) {
            CHECK_BIT_BUFFER(br_state, 1, goto undoit);
            if (GET_BITS(1)) {
              if ((*thiscoef & p1) == 0) { /* do nothing if already set it */
                if (*thiscoef >= 0)
                  *thiscoef += (JCOEF)p1;
                else
                  *thiscoef += (JCOEF)m1;
              }
            }
          } else {
            if (--r < 0)
              break;            /* reached target zero coefficient */
          }
          k++;
        } while (k <= Se);
        if (s) {
          int pos = jpeg_natural_order[k];
          /* Output newly nonzero coefficient */
          (*block)[pos] = (JCOEF)s;
          /* Remember its position in case we have to suspend */
          newnz_pos[num_newnz++] = pos;
        }
      }
    }

    if (EOBRUN > 0) {
      /* Scan any remaining coefficient positions after the end-of-band
       * (the last newly nonzero coefficient, if any).  Append a correction
       * bit to each already-nonzero coefficient.  A correction bit is 1
       * if the absolute value of the coefficient must be increased.
       */
      for (; k <= Se; k++) {
        thiscoef = *block + jpeg_natural_order[k];
        if (*thiscoef != 0) {
          CHECK_BIT_BUFFER(br_state, 1, goto undoit);
          if (GET_BITS(1)) {
            if ((*thiscoef & p1) == 0) { /* do nothing if already changed it */
              if (*thiscoef >= 0)
                *thiscoef += (JCOEF)p1;
              else
                *thiscoef += (JCOEF)m1;
            }
          }
        }
      }
      /* Count one block completed in EOB run */
      EOBRUN--;
    }

    /* Completed MCU, so update state */
    BITREAD_SAVE_STATE(cinfo, entropy->bitstate);
    entropy->saved.EOBRUN = EOBRUN; /* only part of saved state we need */
  }

  /* Account for restart interval (no-op if not using restarts) */
  if (cinfo->restart_interval)
    entropy->restarts_to_go--;

  return TRUE;

undoit:
  /* Re-zero any output coefficients that we made newly nonzero */
  while (num_newnz > 0)
    (*block)[newnz_pos[--num_newnz]] = 0;

  return FALSE;
}


#if BIT_BUF_SIZE == 64

/*
 * Decoding of many blocks at once.
 *
 * These functions decode the same as the ones above, but only clean data (see
 * jdhuff.h).  They stop at the first block that has anything else in it.
 */

/*
 * Blocks of an AC initial scan
 */

METHODDEF(JDIMENSION)
decode_blocks_AC_first(j_decompress_ptr cinfo, JBLOCKROW blocks,
                       JDIMENSION num_blocks)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  const bit_buf_type *multitbl = *entropy->multi_tbl;
  d_derived_tbl *tbl = entropy->ac_derived_tbl;
  int Se = cinfo->Se, Al = cinfo->Al;
  int s, k, r, l, num_bits;
  unsigned int EOBRUN = entropy->saved.EOBRUN;
  JDIMENSION blkn = 0;
  JCOEFPTR block;
  const JOCTET *next_byte;
  bit_buf_type bits, entry;

  if (entropy->pub.insufficient_data || cinfo->unread_marker != 0)
    return 0;

  CLEAN_LOAD_STATE(cinfo, entropy->bitstate)

  for (;;) {
    /* Skip the blocks of an EOB run */
    if (EOBRUN > 0) {
      JDIMENSION run = MIN(EOBRUN, num_blocks - blkn);

      EOBRUN -= run;
      blkn += run;
    }
    /* This is the state in which we return if we can't decode a block. */
    CLEAN_SAVE_STATE(cinfo, entropy->bitstate)
    entropy->saved.EOBRUN = EOBRUN;
    if (blkn == num_blocks ||
        cinfo->src->bytes_in_buffer < CLEAN_MAX_BYTES(1))
      return blkn;

    block = blocks[blkn];
    k = cinfo->Ss;
    do {
      /* decode_mcu_AC_first() refills the bit buffer if there are less than 8
       * bits left after the first symbol.
       */
      if (num_bits >= MULTI_LOOKAHEAD + HUFF_LOOKAHEAD) {
        entry = multitbl[bits >> (BIT_BUF_SIZE - MULTI_LOOKAHEAD)];
        r = k + MULTI_POS1(entry);
        if (r < Se) {           /* there may be a second symbol */
          bits <<= entry & 63;
          num_bits -= (int)entry & 63;
          if (entry & (MULTI_EOB << 8)) {
            if (MULTI_POS2(entry))
              block[jpeg_natural_order[r]] = MULTI_VAL1(entry);
            break;
          }
          block[jpeg_natural_order[r]] = MULTI_VAL1(entry);
          block[jpeg_natural_order[k + MULTI_POS2(entry)]] = MULTI_VAL2(entry);
          k += MULTI_COVERED(entry);
          continue;
        }
      }

      CLEAN_HUFF_DECODE(s, l, tbl, return blkn)
      r = s >> 4;
      s &= 15;
      if (s) {
        k += r;
        CLEAN_CHECK_BIT_BUFFER(s, return blkn)
        r = (int)CLEAN_PEEK_BITS(s);
        CLEAN_DROP_BITS(s)
        s = HUFF_EXTEND(r, s);
        block[jpeg_natural_order[k]] = (JCOEF)LEFT_SHIFT(s, Al);
        k++;
      } else if (r == 15) {
        k += 16;
      } else {
        CLEAN_CHECK_BIT_BUFFER(r, return blkn)
        EOBRUN = (1 << r) - 1 + (int)CLEAN_PEEK_BITS(r);
        CLEAN_DROP_BITS(r)
        break;
      }
    } while (k <= Se);
    blkn++;
  }
}


/*
 * Blocks of an AC refinement scan
 */

/* Fetch nbits correction bits and append them to corr.
 * decode_mcu_AC_refine() fetches them one by one, so it refills the bit buffer
 * when it is empty.
 */

#define CLEAN_GET_CORRECTIONS(nbits, failaction) { \
  l = nbits; \
  while (l > num_bits) { \
    corr = (corr << num_bits) | CLEAN_PEEK_BITS(num_bits); \
    l -= num_bits; \
    bits = 0;  num_bits = 0; \
    CLEAN_CHECK_BIT_BUFFER(1, failaction) \
  } \
  corr = (corr << l) | CLEAN_PEEK_BITS(l); \
  CLEAN_DROP_BITS(l) \
}

/* Store the positions of the bits that are set in a 64-bit mask. */

#define LIST_SET_BITS(list, count, mask) { \
  bit_buf_type positions, rest = mask; \
  count = 0; \
  for (i = 0; i < DCTSIZE2; i += 8, rest >>= 8) { \
    memcpy(&positions, tbls->set_bits[rest & 0xFF], 8); \
    positions += ~(bit_buf_type)0 / 0xFF * i; \
    memcpy(list + count, &positions, 8); \
    count += tbls->num_set_bits[rest & 0xFF]; \
  } \
}

METHODDEF(JDIMENSION)
decode_blocks_AC_refine(j_decompress_ptr cinfo, JBLOCKROW blocks,
                        JDIMENSION num_blocks)
{
  phuff_entropy_ptr entropy = (phuff_entropy_ptr)cinfo->entropy;
  const refine_tables *tbls = entropy->refine_tbls;
  d_derived_tbl *tbl = entropy->ac_derived_tbl;
  int Ss = cinfo->Ss, Se = cinfo->Se, Al = cinfo->Al;
  int i, s, k, r, l, pos, num_corr, num_zeros, num_nonzeros, last_coef;
  int num_bits;
  unsigned int EOBRUN = entropy->saved.EOBRUN;
  JDIMENSION blkn;
  JCOEFPTR block;
  /* Bit k is set if coefficient k (in zigzag order) is in the band. */
  bit_buf_type band =
    (~(bit_buf_type)0 >> (63 - Se)) & (~(bit_buf_type)0 << Ss);
  bit_buf_type nonzero, corr, bits;
  const JOCTET *next_byte, *end;
  clean_bitread_state block_state;
  UINT8 list[DCTSIZE2 + 16], *next_zero;

  if (entropy->pub.insufficient_data || cinfo->unread_marker != 0)
    return 0;

  CLEAN_LOAD_STATE(cinfo, entropy->bitstate)
  end = next_byte + cinfo->src->bytes_in_buffer;

  for (blkn = 0; blkn < num_blocks; blkn++) {
    /* This is the state in which we return if we can't decode the block. */
    block_state.next_byte = next_byte;
    block_state.bits = bits;
    block_state.num_bits = num_bits;
    entropy->saved.EOBRUN = EOBRUN;
    if ((size_t)(end - next_byte) < CLEAN_MAX_BYTES(1))
      break;
    block = blocks[blkn];

    /* Find the coefficients that are already nonzero. */
    nonzero = 0;
    for (i = 0; i < DCTSIZE2; i += 4)
      nonzero |= tbls->zigzag_bits[i >> 2][nonzero_coefs(block + i)];
    nonzero &= band;

    /* The correction bits of these coefficients, in zigzag order */
    corr = 0;
    /* The new coefficient of a run that goes past the end of the band.  (This
     * is an error, and jpeg_natural_order[] makes sure that it is harmless.)
     */
    last_coef = 0;

    if (EOBRUN == 0) {
      /* List the coefficients that are zero, and add 16 positions after the
       * band because a run may be longer than what is left.
       */
      LIST_SET_BITS(list, num_zeros, ~nonzero & band)
      memset(list + num_zeros, DCTSIZE2, 16);
      num_nonzeros = Se - Ss + 1 - num_zeros;
      next_zero = list;
      k = Ss;
      for (;;) {
        CLEAN_CHECK_BIT_BUFFER(HUFF_LOOKAHEAD, goto undoit)
        i = tbls->symbols[bits >> (BIT_BUF_SIZE - HUFF_LOOKAHEAD - 1)];
        l = i & 0xFF;
        r = (i >> 8) & 0xFF;
        /* Advance over already-nonzero coefs and r still-zero coefs. */
        pos = next_zero[r];
        num_corr = pos - k - r;
        if (l != 0 && pos < Se && l + num_corr <= num_bits) {
          bits <<= l;
          num_bits -= l + num_corr;
          corr = (corr << num_corr) | CLEAN_PEEK_BITS(num_corr);
          bits <<= num_corr;
          block[jpeg_natural_order[pos]] = (JCOEF)(i >> 16);
          next_zero += r + 1;
          k = pos + 1;
          continue;
        }

        CLEAN_HUFF_DECODE(s, l, tbl, goto undoit)
        r = s >> 4;
        s &= 15;
        if (s > 1)              /* size of new coef should always be 1 */
          goto undoit;
        if (s == 0 && r != 15) {
          CLEAN_CHECK_BIT_BUFFER(r, goto undoit)
          EOBRUN = (1 << r) + (int)CLEAN_PEEK_BITS(r);
          CLEAN_DROP_BITS(r)
          break;                /* rest of block is handled by EOB logic */
        }
        i = 0;
        if (s) {
          CLEAN_CHECK_BIT_BUFFER(1, goto undoit)
          i = (bits >> (BIT_BUF_SIZE - 1)) ? 1 << Al : -(1 << Al);
          CLEAN_DROP_BITS(1)
        }
        pos = next_zero[r];
        if (pos > Se) {
          num_corr = num_nonzeros - (k - Ss - (int)(next_zero - list));
          CLEAN_GET_CORRECTIONS(num_corr, goto undoit)
          last_coef = i;
          break;
        }
        CLEAN_GET_CORRECTIONS(pos - k - r, goto undoit)
        if (s)                  /* newly nonzero coef */
          block[jpeg_natural_order[pos]] = (JCOEF)i;
        next_zero += r + 1;
        k = pos + 1;
        if (k > Se)
          break;
      }
      num_corr = num_nonzeros - (k - Ss - (int)(next_zero - list));
    } else {
      if (nonzero == 0) {
        EOBRUN--;
        continue;
      }
      num_corr = 0;
      for (i = 0; i < DCTSIZE2; i += 8)
        num_corr += tbls->num_set_bits[(nonzero >> i) & 0xFF];
    }

    if (EOBRUN > 0) {
      CLEAN_GET_CORRECTIONS(num_corr, goto undoit)
      EOBRUN--;
    }

    if (corr != 0) {
      LIST_SET_BITS(list, num_nonzeros, nonzero)
      for (i = 0; i < num_nonzeros; i++) {
        s = block[jpeg_natural_order[list[i]]];
        /* do nothing if already set it */
        r = ((int)(corr >> (num_nonzeros - 1 - i)) & ~(s >> Al) & 1) << Al;
        block[jpeg_natural_order[list[i]]] = (JCOEF)(s + (s >= 0 ? r : -r));
      }
    }
    if (last_coef != 0)
      block[jpeg_natural_order[Se + 1]] = (JCOEF)last_coef;
  }

  entropy->saved.EOBRUN = EOBRUN;
  CLEAN_SAVE_STATE(cinfo, entropy->bitstate)
  return blkn;

undoit:
  /* Re-zero any output coefficients that we made newly nonzero */
  if (entropy->saved.EOBRUN == 0) {
    for (i = 0; i < num_zeros; i++)
      block[jpeg_natural_order[list[i]]] = 0;
  }
  next_byte = block_state.next_byte;
  bits = block_state.bits;
  num_bits = block_state.num_bits;
  CLEAN_SAVE_STATE(cinfo, entropy->bitstate)
  return blkn;
}

#endif /* BIT_BUF_SIZE == 64 */


/*
 * Module initialization routine for progressive Huffman entropy decoding.
 */

GLOBAL(void)
jinit_phuff_decoder(j_decompress_ptr cinfo)
{
  phuff_entropy_ptr entropy;
  int *coef_bit_ptr;
  int ci, i;

  entropy = (phuff_entropy_ptr)
    (*cinfo->mem->alloc_small) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                sizeof(phuff_entropy_decoder));
  cinfo->entropy = (struct jpeg_entropy_decoder *)entropy;
  entropy->pub.start_pass = start_pass_phuff_decoder;
  entropy->pub.decode_blocks = NULL;
#if BIT_BUF_SIZE == 64
  entropy->multi_tbl = NULL;
  entropy->refine_tbls = NULL;
#endif

  /* Mark derived tables unallocated */
  for (i = 0; i < NUM_HUFF_TBLS; i++) {
    entropy->derived_tbls[i] = NULL;
  }

  /* Create progression status table */
  cinfo->coef_bits = (int (*)[DCTSIZE2])
    (*cinfo->mem->alloc_small) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                cinfo->num_components * 2 * DCTSIZE2 *
                                sizeof(int));
  coef_bit_ptr = &cinfo->coef_bits[0][0];
  for (ci = 0; ci < cinfo->num_components; ci++)
    for (i = 0; i < DCTSIZE2; i++)
      *coef_bit_ptr++ = -1;
}

#endif /* D_PROGRESSIVE_SUPPORTED */
