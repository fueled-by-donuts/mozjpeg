/*
 * jdhuff.c
 *
 * This file was part of the Independent JPEG Group's software:
 * Copyright (C) 1991-1997, Thomas G. Lane.
 * Lossless JPEG Modifications:
 * Copyright (C) 1999, Ken Murchison.
 * libjpeg-turbo Modifications:
 * Copyright (C) 2009-2011, 2016, 2018-2019, 2022, D. R. Commander.
 * Copyright (C) 2018, Matthias Räncker.
 * For conditions of distribution and use, see the accompanying README.ijg
 * file.
 *
 * This file contains Huffman entropy decoding routines.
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
#include "jpegapicomp.h"
#include "jstdhuff.c"


/*
 * Expanded entropy decoder object for Huffman decoding.
 *
 * The savable_state subrecord contains fields that change within an MCU,
 * but must not be updated permanently until we complete the MCU.
 */

typedef struct {
  int last_dc_val[MAX_COMPS_IN_SCAN]; /* last DC coef for each component */
} savable_state;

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
  d_derived_tbl *dc_derived_tbls[NUM_HUFF_TBLS];
  d_derived_tbl *ac_derived_tbls[NUM_HUFF_TBLS];

  /* Precalculated info set up by start_pass for use in decode_mcu: */

  /* Pointers to derived tables to be used for each block within an MCU */
  d_derived_tbl *dc_cur_tbls[D_MAX_BLOCKS_IN_MCU];
  d_derived_tbl *ac_cur_tbls[D_MAX_BLOCKS_IN_MCU];
  /* Whether we care about the DC and AC coefficient values for each block */
  boolean dc_needed[D_MAX_BLOCKS_IN_MCU];
  boolean ac_needed[D_MAX_BLOCKS_IN_MCU];

#if BIT_BUF_SIZE == 64
  /* Tables that decode two symbols at once, used by decode_mcu_multi(): for
   * each block within an MCU, one for the DC coefficient and the first AC
   * symbol and one for the other AC symbols
   */
  d_multi_tbl *multi_tbls[MAX_COMPS_IN_SCAN];
  const bit_buf_type *dc_multi_tbls[D_MAX_BLOCKS_IN_MCU];
  const bit_buf_type *ac_multi_tbls[D_MAX_BLOCKS_IN_MCU];
#endif
} huff_entropy_decoder;

typedef huff_entropy_decoder *huff_entropy_ptr;

/* Forward declarations */
METHODDEF(boolean) decode_mcu(j_decompress_ptr cinfo, JBLOCKROW *MCU_data);
#if BIT_BUF_SIZE == 64
METHODDEF(boolean) decode_mcu_multi(j_decompress_ptr cinfo,
                                    JBLOCKROW *MCU_data);
#endif


#if BIT_BUF_SIZE == 64

/*
 * Prepare the tables that decode two symbols at once, if they are likely to
 * save more time than it takes to build them.  That is the case if there are
 * at least 15000 bytes of compressed data, or 2 to 3 times as many with short
 * restart intervals.  We don't know how much data there is, but we know the
 * number of blocks and what is in the source buffer.
 */

#define MULTI_MIN_BLOCKS  10000

LOCAL(void)
prepare_multi_tbls(j_decompress_ptr cinfo)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  size_t num_blocks;
  int ci, prev, blkn;
  jpeg_component_info *compptr, *prevptr;
  d_multi_tbl *tbls[MAX_COMPS_IN_SCAN];
  unsigned int dc[1 << MULTI_LOOKAHEAD], ac[1 << MULTI_LOOKAHEAD];

  num_blocks = (size_t)cinfo->MCUs_per_row * cinfo->MCU_rows_in_scan *
               cinfo->blocks_in_MCU;
  if (cinfo->restart_interval) {
    /* They aren't used for the last MCU of an interval. */
    if (cinfo->restart_interval < 4 || num_blocks < MULTI_MIN_BLOCKS)
      return;
  } else {
    if (num_blocks < MULTI_MIN_BLOCKS / 5 ||
        (num_blocks < MULTI_MIN_BLOCKS && cinfo->src->bytes_in_buffer < 15000))
      return;
  }

  for (ci = 0; ci < cinfo->comps_in_scan; ci++) {
    compptr = cinfo->cur_comp_info[ci];
    /* Components often have the same tables. */
    for (prev = 0; prev < ci; prev++) {
      prevptr = cinfo->cur_comp_info[prev];
      if (prevptr->dc_tbl_no == compptr->dc_tbl_no &&
          prevptr->ac_tbl_no == compptr->ac_tbl_no)
        break;
    }
    if (prev == ci) {
      if (entropy->multi_tbls[ci] == NULL)
        entropy->multi_tbls[ci] = (d_multi_tbl *)
          (*cinfo->mem->alloc_large) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                      2 * sizeof(d_multi_tbl));
      jpeg_make_d_single_tbl(entropy->dc_derived_tbls[compptr->dc_tbl_no], dc);
      jpeg_make_d_single_tbl(entropy->ac_derived_tbls[compptr->ac_tbl_no], ac);
      jpeg_make_d_multi_tbl(dc, TRUE, ac, 0, entropy->multi_tbls[ci][0]);
      jpeg_make_d_multi_tbl(ac, FALSE, ac, 0, entropy->multi_tbls[ci][1]);
      tbls[ci] = entropy->multi_tbls[ci];
    } else
      tbls[ci] = tbls[prev];
  }

  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    ci = cinfo->MCU_membership[blkn];
    entropy->dc_multi_tbls[blkn] = tbls[ci][0];
    entropy->ac_multi_tbls[blkn] = tbls[ci][1];
  }
  entropy->pub.decode_mcu = decode_mcu_multi;
}

#endif /* BIT_BUF_SIZE == 64 */


/*
 * Initialize for a Huffman-compressed scan.
 */

METHODDEF(void)
start_pass_huff_decoder(j_decompress_ptr cinfo)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  int ci, blkn, dctbl, actbl;
  d_derived_tbl **pdtbl;
  jpeg_component_info *compptr;

  /* Check that the scan parameters Ss, Se, Ah/Al are OK for sequential JPEG.
   * This ought to be an error condition, but we make it a warning because
   * there are some baseline files out there with all zeroes in these bytes.
   */
  if (cinfo->Ss != 0 || cinfo->Se != DCTSIZE2 - 1 ||
      cinfo->Ah != 0 || cinfo->Al != 0)
    WARNMS(cinfo, JWRN_NOT_SEQUENTIAL);

  for (ci = 0; ci < cinfo->comps_in_scan; ci++) {
    compptr = cinfo->cur_comp_info[ci];
    dctbl = compptr->dc_tbl_no;
    actbl = compptr->ac_tbl_no;
    /* Compute derived values for Huffman tables */
    /* We may do this more than once for a table, but it's not expensive */
    pdtbl = (d_derived_tbl **)(entropy->dc_derived_tbls) + dctbl;
    jpeg_make_d_derived_tbl(cinfo, TRUE, dctbl, pdtbl);
    pdtbl = (d_derived_tbl **)(entropy->ac_derived_tbls) + actbl;
    jpeg_make_d_derived_tbl(cinfo, FALSE, actbl, pdtbl);
    /* Initialize DC predictions to 0 */
    entropy->saved.last_dc_val[ci] = 0;
  }

  /* Precalculate decoding info for each block in an MCU of this scan */
  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    ci = cinfo->MCU_membership[blkn];
    compptr = cinfo->cur_comp_info[ci];
    /* Precalculate which table to use for each block */
    entropy->dc_cur_tbls[blkn] = entropy->dc_derived_tbls[compptr->dc_tbl_no];
    entropy->ac_cur_tbls[blkn] = entropy->ac_derived_tbls[compptr->ac_tbl_no];
    /* Decide whether we really care about the coefficient values */
    if (compptr->component_needed) {
      entropy->dc_needed[blkn] = TRUE;
      /* we don't need the ACs if producing a 1/8th-size image */
      entropy->ac_needed[blkn] = (compptr->_DCT_scaled_size > 1);
    } else {
      entropy->dc_needed[blkn] = entropy->ac_needed[blkn] = FALSE;
    }
  }

  entropy->pub.decode_mcu = decode_mcu;
#if BIT_BUF_SIZE == 64
  prepare_multi_tbls(cinfo);
#endif

  /* Initialize bitread state variables */
  entropy->bitstate.bits_left = 0;
  entropy->bitstate.get_buffer = 0; /* unnecessary, but keeps Purify quiet */
  entropy->pub.insufficient_data = FALSE;

  /* Initialize restart counter */
  entropy->restarts_to_go = cinfo->restart_interval;
}


/*
 * Compute the derived values for a Huffman table.
 * This routine also performs some validation checks on the table.
 *
 * Note this is also used by jdphuff.c and jdlhuff.c.
 */

GLOBAL(void)
jpeg_make_d_derived_tbl(j_decompress_ptr cinfo, boolean isDC, int tblno,
                        d_derived_tbl **pdtbl)
{
  JHUFF_TBL *htbl;
  d_derived_tbl *dtbl;
  int p, i, l, si, numsymbols;
  int lookbits, ctr;
  char huffsize[257];
  unsigned int huffcode[257];
  unsigned int code;

  /* Note that huffsize[] and huffcode[] are filled in code-length order,
   * paralleling the order of the symbols themselves in htbl->huffval[].
   */

  /* Find the input Huffman table */
  if (tblno < 0 || tblno >= NUM_HUFF_TBLS)
    ERREXIT1(cinfo, JERR_NO_HUFF_TABLE, tblno);
  htbl =
    isDC ? cinfo->dc_huff_tbl_ptrs[tblno] : cinfo->ac_huff_tbl_ptrs[tblno];
  if (htbl == NULL)
    ERREXIT1(cinfo, JERR_NO_HUFF_TABLE, tblno);

  /* Allocate a workspace if we haven't already done so. */
  if (*pdtbl == NULL)
    *pdtbl = (d_derived_tbl *)
      (*cinfo->mem->alloc_small) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                  sizeof(d_derived_tbl));
  dtbl = *pdtbl;
  dtbl->pub = htbl;             /* fill in back link */

  /* Figure C.1: make table of Huffman code length for each symbol */

  p = 0;
  for (l = 1; l <= 16; l++) {
    i = (int)htbl->bits[l];
    if (i < 0 || p + i > 256)   /* protect against table overrun */
      ERREXIT(cinfo, JERR_BAD_HUFF_TABLE);
    while (i--)
      huffsize[p++] = (char)l;
  }
  huffsize[p] = 0;
  numsymbols = p;

  /* Figure C.2: generate the codes themselves */
  /* We also validate that the counts represent a legal Huffman code tree. */

  code = 0;
  si = huffsize[0];
  p = 0;
  while (huffsize[p]) {
    while (((int)huffsize[p]) == si) {
      huffcode[p++] = code;
      code++;
    }
    /* code is now 1 more than the last code used for codelength si; but
     * it must still fit in si bits, since no code is allowed to be all ones.
     */
    if (((JLONG)code) >= (((JLONG)1) << si))
      ERREXIT(cinfo, JERR_BAD_HUFF_TABLE);
    code <<= 1;
    si++;
  }

  /* Figure F.15: generate decoding tables for bit-sequential decoding */

  p = 0;
  for (l = 1; l <= 16; l++) {
    if (htbl->bits[l]) {
      /* valoffset[l] = huffval[] index of 1st symbol of code length l,
       * minus the minimum code of length l
       */
      dtbl->valoffset[l] = (JLONG)p - (JLONG)huffcode[p];
      p += htbl->bits[l];
      dtbl->maxcode[l] = huffcode[p - 1]; /* maximum code of length l */
    } else {
      dtbl->maxcode[l] = -1;    /* -1 if no codes of this length */
    }
  }
  dtbl->valoffset[17] = 0;
  dtbl->maxcode[17] = 0xFFFFFL; /* ensures jpeg_huff_decode terminates */

  /* Compute lookahead tables to speed up decoding.
   * First we set all the table entries to 0, indicating "too long";
   * then we iterate through the Huffman codes that are short enough and
   * fill in all the entries that correspond to bit sequences starting
   * with that code.
   */

  for (i = 0; i < (1 << HUFF_LOOKAHEAD); i++)
    dtbl->lookup[i] = (HUFF_LOOKAHEAD + 1) << HUFF_LOOKAHEAD;

  p = 0;
  for (l = 1; l <= HUFF_LOOKAHEAD; l++) {
    for (i = 1; i <= (int)htbl->bits[l]; i++, p++) {
      /* l = current code's length, p = its index in huffcode[] & huffval[]. */
      /* Generate left-justified code followed by all possible bit sequences */
      lookbits = huffcode[p] << (HUFF_LOOKAHEAD - l);
      for (ctr = 1 << (HUFF_LOOKAHEAD - l); ctr > 0; ctr--) {
        dtbl->lookup[lookbits] = (l << HUFF_LOOKAHEAD) | htbl->huffval[p];
        lookbits++;
      }
    }
  }

  /* Validate symbols as being reasonable.
   * For AC tables, we make no check, but accept all byte values 0..255.
   * For DC tables, we require the symbols to be in range 0..15 in lossy mode
   * and 0..16 in lossless mode.  (Tighter bounds could be applied depending on
   * the data depth and mode, but this is sufficient to ensure safe decoding.)
   */
  if (isDC) {
    for (i = 0; i < numsymbols; i++) {
      int sym = htbl->huffval[i];
      if (sym < 0 || sym > (cinfo->master->lossless ? 16 : 15))
        ERREXIT(cinfo, JERR_BAD_HUFF_TABLE);
    }
  }
}


/*
 * Figure F.12: extend sign bit.
 * On some machines, a shift and add will be faster than a table lookup.
 */

#define AVOID_TABLES
#ifdef AVOID_TABLES

#define NEG_1  ((unsigned int)-1)
#define HUFF_EXTEND(x, s) \
  ((x) + ((((x) - (1 << ((s) - 1))) >> 31) & (((NEG_1) << (s)) + 1)))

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


#if BIT_BUF_SIZE == 64

/*
 * Compute tables that decode more than one symbol per lookup.  See jdhuff.h.
 */

GLOBAL(void)
jpeg_make_d_single_tbl(d_derived_tbl *dtbl, unsigned int *singletbl)
{
  JHUFF_TBL *htbl = dtbl->pub;
  int l, i, p, s, nbits, look, ctr, value;

  /* The codes are in ascending order when they are left-justified. */
  look = p = 0;
  for (l = 1; l <= MULTI_LOOKAHEAD; l++) {
    for (i = 1; i <= (int)htbl->bits[l]; i++, p++) {
      s = htbl->huffval[p] & 15;
      nbits = l + s;
      for (ctr = 0; ctr < (1 << (MULTI_LOOKAHEAD - l)); ctr++, look++) {
        if (nbits > MULTI_LOOKAHEAD) {
          singletbl[look] = 0;
          continue;
        }
        value = 0;
        if (s) {
          value = (ctr >> (MULTI_LOOKAHEAD - nbits)) & ((1 << s) - 1);
          value = HUFF_EXTEND(value, s);
        }
        singletbl[look] = nbits | (htbl->huffval[p] << 8) |
                          ((unsigned int)value << 16);
      }
    }
  }
  /* Longer codes */
  for (; look < (1 << MULTI_LOOKAHEAD); look++)
    singletbl[look] = 0;
}


GLOBAL(void)
jpeg_make_d_multi_tbl(const unsigned int *firsttbl, boolean isDC,
                      const unsigned int *actbl, int Al,
                      bit_buf_type *multitbl)
{
  int look;

  for (look = 0; look < (1 << MULTI_LOOKAHEAD); look++) {
    unsigned int first = firsttbl[look], second;
    int nbits = first & 0xFF, symbol = (first >> 8) & 0xFF;
    int pos1 = symbol >> 4, pos2 = pos1, covered = pos1 + 1;
    unsigned int val1 = (first >> 16) << Al, val2 = val1;

    if (nbits == 0 || (!isDC && symbol != 0 && (symbol & 15) == 0)) {
      /* It doesn't fit, or it is a ZRL or an EOBn. */
      nbits = pos2 = 0;
      pos1 = covered = MULTI_NONE;
    } else if (!isDC && symbol == 0) {
      covered = MULTI_EOB;
      val2 = nbits;
    } else {
      /* Add the second symbol if all of it is there. */
      second = actbl[(look << nbits) & ((1 << MULTI_LOOKAHEAD) - 1)];
      symbol = (second >> 8) & 0xFF;
      if (second != 0 && nbits + (int)(second & 0xFF) <= MULTI_LOOKAHEAD) {
        if (symbol == 0) {
          nbits += second & 0xFF;
          covered = MULTI_EOB;
          pos2 = 1;
          val2 = second & 0xFF;
        } else if ((symbol & 15) != 0 && covered + (symbol >> 4) < 16) {
          nbits += second & 0xFF;
          pos2 = covered + (symbol >> 4);
          covered = pos2 + 1;
          val2 = (second >> 16) << Al;
        }
      }
    }
    multitbl[look] = (bit_buf_type)(nbits | (covered << 8) | (pos1 << 16) |
                                    (pos2 << 24)) |
                     ((bit_buf_type)(val1 & 0xFFFF) << 32) |
                     ((bit_buf_type)(val2 & 0xFFFF) << 48);
  }
}

#endif /* BIT_BUF_SIZE == 64 */


/*
 * Out-of-line code for bit fetching (shared with jdphuff.c and jdlhuff.c).
 * See jdhuff.h for info about usage.
 * Note: current values of get_buffer and bits_left are passed as parameters,
 * but are returned in the corresponding fields of the state struct.
 *
 * On most machines MIN_GET_BITS should be 25 to allow the full 32-bit width
 * of get_buffer to be used.  (On machines with wider words, an even larger
 * buffer could be used.)  However, on some machines 32-bit shifts are
 * quite slow and take time proportional to the number of places shifted.
 * (This is true with most PC compilers, for instance.)  In this case it may
 * be a win to set MIN_GET_BITS to the minimum value of 15.  This reduces the
 * average shift distance at the cost of more calls to jpeg_fill_bit_buffer.
 */

#ifdef SLOW_SHIFT_32
#define MIN_GET_BITS  15        /* minimum allowable value */
#else
#define MIN_GET_BITS  (BIT_BUF_SIZE - 7)
#endif


GLOBAL(boolean)
jpeg_fill_bit_buffer(bitread_working_state *state,
                     register bit_buf_type get_buffer, register int bits_left,
                     int nbits)
/* Load up the bit buffer to a depth of at least nbits */
{
  /* Copy heavily used state fields into locals (hopefully registers) */
  register const JOCTET *next_input_byte = state->next_input_byte;
  register size_t bytes_in_buffer = state->bytes_in_buffer;
  j_decompress_ptr cinfo = state->cinfo;

  /* Attempt to load at least MIN_GET_BITS bits into get_buffer. */
  /* (It is assumed that no request will be for more than that many bits.) */
  /* We fail to do so only if we hit a marker or are forced to suspend. */

  if (cinfo->unread_marker == 0) {      /* cannot advance past a marker */
    while (bits_left < MIN_GET_BITS) {
      register int c;

      /* Attempt to read a byte */
      if (bytes_in_buffer == 0) {
        if (!(*cinfo->src->fill_input_buffer) (cinfo))
          return FALSE;
        next_input_byte = cinfo->src->next_input_byte;
        bytes_in_buffer = cinfo->src->bytes_in_buffer;
      }
      bytes_in_buffer--;
      c = *next_input_byte++;

      /* If it's 0xFF, check and discard stuffed zero byte */
      if (c == 0xFF) {
        /* Loop here to discard any padding FF's on terminating marker,
         * so that we can save a valid unread_marker value.  NOTE: we will
         * accept multiple FF's followed by a 0 as meaning a single FF data
         * byte.  This data pattern is not valid according to the standard.
         */
        do {
          if (bytes_in_buffer == 0) {
            if (!(*cinfo->src->fill_input_buffer) (cinfo))
              return FALSE;
            next_input_byte = cinfo->src->next_input_byte;
            bytes_in_buffer = cinfo->src->bytes_in_buffer;
          }
          bytes_in_buffer--;
          c = *next_input_byte++;
        } while (c == 0xFF);

        if (c == 0) {
          /* Found FF/00, which represents an FF data byte */
          c = 0xFF;
        } else {
          /* Oops, it's actually a marker indicating end of compressed data.
           * Save the marker code for later use.
           * Fine point: it might appear that we should save the marker into
           * bitread working state, not straight into permanent state.  But
           * once we have hit a marker, we cannot need to suspend within the
           * current MCU, because we will read no more bytes from the data
           * source.  So it is OK to update permanent state right away.
           */
          cinfo->unread_marker = c;
          /* See if we need to insert some fake zero bits. */
          goto no_more_bytes;
        }
      }

      /* OK, load c into get_buffer */
      get_buffer = (get_buffer << 8) | c;
      bits_left += 8;
    } /* end while */
  } else {
no_more_bytes:
    /* We get here if we've read the marker that terminates the compressed
     * data segment.  There should be enough bits in the buffer register
     * to satisfy the request; if so, no problem.
     */
    if (nbits > bits_left) {
      /* Uh-oh.  Report corrupted data to user and stuff zeroes into
       * the data stream, so that we can produce some kind of image.
       * We use a nonvolatile flag to ensure that only one warning message
       * appears per data segment.
       */
      if (!cinfo->entropy->insufficient_data) {
        WARNMS(cinfo, JWRN_HIT_MARKER);
        cinfo->entropy->insufficient_data = TRUE;
      }
      /* Fill the buffer with zero bits */
      get_buffer <<= MIN_GET_BITS - bits_left;
      bits_left = MIN_GET_BITS;
    }
  }

  /* Unload the local registers */
  state->next_input_byte = next_input_byte;
  state->bytes_in_buffer = bytes_in_buffer;
  state->get_buffer = get_buffer;
  state->bits_left = bits_left;

  return TRUE;
}


/* Macro version of the above, which performs much better but does not
   handle markers.  We have to hand off any blocks with markers to the
   slower routines. */

#define GET_BYTE { \
  register int c0, c1; \
  c0 = *buffer++; \
  c1 = *buffer; \
  /* Pre-execute most common case */ \
  get_buffer = (get_buffer << 8) | c0; \
  bits_left += 8; \
  if (c0 == 0xFF) { \
    /* Pre-execute case of FF/00, which represents an FF data byte */ \
    buffer++; \
    if (c1 != 0) { \
      /* Oops, it's actually a marker indicating end of compressed data. */ \
      cinfo->unread_marker = c1; \
      /* Back out pre-execution and fill the buffer with zero bits */ \
      buffer -= 2; \
      get_buffer &= ~0xFF; \
    } \
  } \
}

#if SIZEOF_SIZE_T == 8 || defined(_WIN64) || (defined(__x86_64__) && defined(__ILP32__))

/* Pre-fetch 48 bytes, because the holding register is 64-bit */
#define FILL_BIT_BUFFER_FAST \
  if (bits_left <= 16) { \
    GET_BYTE GET_BYTE GET_BYTE GET_BYTE GET_BYTE GET_BYTE \
  }

#else

/* Pre-fetch 16 bytes, because the holding register is 32-bit */
#define FILL_BIT_BUFFER_FAST \
  if (bits_left <= 16) { \
    GET_BYTE GET_BYTE \
  }

#endif


/*
 * Out-of-line code for Huffman code decoding.
 * See jdhuff.h for info about usage.
 */

GLOBAL(int)
jpeg_huff_decode(bitread_working_state *state,
                 register bit_buf_type get_buffer, register int bits_left,
                 d_derived_tbl *htbl, int min_bits)
{
  register int l = min_bits;
  register JLONG code;

  /* HUFF_DECODE has determined that the code is at least min_bits */
  /* bits long, so fetch that many bits in one swoop. */

  CHECK_BIT_BUFFER(*state, l, return -1);
  code = GET_BITS(l);

  /* Collect the rest of the Huffman code one bit at a time. */
  /* This is per Figure F.16. */

  while (code > htbl->maxcode[l]) {
    code <<= 1;
    CHECK_BIT_BUFFER(*state, 1, return -1);
    code |= GET_BITS(1);
    l++;
  }

  /* Unload the local registers */
  state->get_buffer = get_buffer;
  state->bits_left = bits_left;

  /* With garbage input we may reach the sentinel value l = 17. */

  if (l > 16) {
    WARNMS(state->cinfo, JWRN_HUFF_BAD_CODE);
    return 0;                   /* fake a zero as the safest result */
  }

  return htbl->pub->huffval[(int)(code + htbl->valoffset[l])];
}


/*
 * Check for a restart marker & resynchronize decoder.
 * Returns FALSE if must suspend.
 */

LOCAL(boolean)
process_restart(j_decompress_ptr cinfo)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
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


#if BIT_BUF_SIZE == 64

GLOBAL(boolean)
jpeg_fill_clean_bit_buffer(clean_bitread_state *state)
{
  while (state->num_bits <= BIT_BUF_SIZE - 8) {
    int c = *state->next_byte++;

    if (c == 0xFF && *state->next_byte++ != 0)
      return FALSE;
    state->bits |= (bit_buf_type)c << (BIT_BUF_SIZE - 8 - state->num_bits);
    state->num_bits += 8;
  }
  return TRUE;
}


/*
 * Equivalent of decode_mcu_slow() for clean data (see jdhuff.h) that decodes
 * up to two symbols at once.  Returns FALSE if the data isn't clean.
 */

LOCAL(boolean)
decode_mcu_slow_multi(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  const bit_buf_type *multitbl;
  d_derived_tbl *tbl;
  int blkn, ci, s, k, r, l, num_bits;
  const JOCTET *next_byte;
  bit_buf_type bits, entry;
  savable_state state = entropy->saved;
  JBLOCK unused;

  CLEAN_LOAD_STATE(cinfo, entropy->bitstate)

  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    JCOEFPTR coef =
      MCU_data && entropy->ac_needed[blkn] ? *MCU_data[blkn] : unused;

    multitbl = entropy->dc_multi_tbls[blkn];
    tbl = entropy->dc_cur_tbls[blkn];
    k = 0;
    do {
      /* decode_mcu_slow() refills the bit buffer if there are less than 8 bits
       * left after the first symbol.
       */
      if (num_bits >= MULTI_LOOKAHEAD + HUFF_LOOKAHEAD) {
        entry = multitbl[bits >> (BIT_BUF_SIZE - MULTI_LOOKAHEAD)];
        r = k + MULTI_POS1(entry);
        if (r < DCTSIZE2 - 1) { /* there may be a second symbol */
          bits <<= entry & 63;
          num_bits -= (int)entry & 63;
          if (entry & (MULTI_EOB << 8)) {
            if (MULTI_POS2(entry))
              coef[jpeg_natural_order[r]] = MULTI_VAL1(entry);
            break;
          }
          coef[jpeg_natural_order[r]] = MULTI_VAL1(entry);
          coef[jpeg_natural_order[k + MULTI_POS2(entry)]] = MULTI_VAL2(entry);
          k += MULTI_COVERED(entry);
          multitbl = entropy->ac_multi_tbls[blkn];
          tbl = entropy->ac_cur_tbls[blkn];
          continue;
        }
      }

      CLEAN_HUFF_DECODE(s, l, tbl, return FALSE)
      r = s >> 4;
      s &= 15;
      if (s) {
        CLEAN_CHECK_BIT_BUFFER(s, return FALSE)
        l = (int)CLEAN_PEEK_BITS(s);
        CLEAN_DROP_BITS(s)
        coef[jpeg_natural_order[k + r]] = (JCOEF)HUFF_EXTEND(l, s);
        k += r + 1;
      } else if (k == 0) {
        coef[0] = 0;
        k = 1;
      } else if (r == 15) {
        k += 16;
      } else
        break;
      multitbl = entropy->ac_multi_tbls[blkn];
      tbl = entropy->ac_cur_tbls[blkn];
    } while (k < DCTSIZE2);

    if (entropy->dc_needed[blkn]) {
      /* Refer to the comment in decode_mcu_slow() regarding overflow. */
      ci = cinfo->MCU_membership[blkn];
      state.last_dc_val[ci] =
        (int)((unsigned int)state.last_dc_val[ci] + (unsigned int)coef[0]);
      if (MCU_data)
        (*MCU_data[blkn])[0] = (JCOEF)state.last_dc_val[ci];
    }
  }

  CLEAN_SAVE_STATE(cinfo, entropy->bitstate)
  entropy->saved = state;
  return TRUE;
}

#endif /* BIT_BUF_SIZE == 64 */


#if defined(__has_feature)
#if __has_feature(undefined_behavior_sanitizer)
__attribute__((no_sanitize("signed-integer-overflow"),
               no_sanitize("unsigned-integer-overflow")))
#endif
#endif
LOCAL(boolean)
decode_mcu_slow(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  BITREAD_STATE_VARS;
  int blkn;
  savable_state state;
  /* Outer loop handles each block in the MCU */

  /* Load up working state */
  BITREAD_LOAD_STATE(cinfo, entropy->bitstate);
  state = entropy->saved;

  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    JBLOCKROW block = MCU_data ? MCU_data[blkn] : NULL;
    d_derived_tbl *dctbl = entropy->dc_cur_tbls[blkn];
    d_derived_tbl *actbl = entropy->ac_cur_tbls[blkn];
    register int s, k, r;

    /* Decode a single block's worth of coefficients */

    /* Section F.2.2.1: decode the DC coefficient difference */
    HUFF_DECODE(s, br_state, dctbl, return FALSE, label1);
    if (s) {
      CHECK_BIT_BUFFER(br_state, s, return FALSE);
      r = GET_BITS(s);
      s = HUFF_EXTEND(r, s);
    }

    if (entropy->dc_needed[blkn]) {
      /* Convert DC difference to actual value, update last_dc_val */
      int ci = cinfo->MCU_membership[blkn];
      /* Certain malformed JPEG images produce repeated DC coefficient
       * differences of 2047 or -2047, which causes state.last_dc_val[ci] to
       * grow until it overflows or underflows a 32-bit signed integer.  This
       * behavior is, to the best of our understanding, innocuous, and it is
       * unclear how to work around it without potentially affecting
       * performance.  Thus, we (hopefully temporarily) suppress UBSan integer
       * overflow errors for this function and decode_mcu_fast().
       */
      s += state.last_dc_val[ci];
      state.last_dc_val[ci] = s;
      if (block) {
        /* Output the DC coefficient (assumes jpeg_natural_order[0] = 0) */
        (*block)[0] = (JCOEF)s;
      }
    }

    if (entropy->ac_needed[blkn] && block) {

      /* Section F.2.2.2: decode the AC coefficients */
      /* Since zeroes are skipped, output area must be cleared beforehand */
      for (k = 1; k < DCTSIZE2; k++) {
        HUFF_DECODE(s, br_state, actbl, return FALSE, label2);

        r = s >> 4;
        s &= 15;

        if (s) {
          k += r;
          CHECK_BIT_BUFFER(br_state, s, return FALSE);
          r = GET_BITS(s);
          s = HUFF_EXTEND(r, s);
          /* Output coefficient in natural (dezigzagged) order.
           * Note: the extra entries in jpeg_natural_order[] will save us
           * if k >= DCTSIZE2, which could happen if the data is corrupted.
           */
          (*block)[jpeg_natural_order[k]] = (JCOEF)s;
        } else {
          if (r != 15)
            break;
          k += 15;
        }
      }

    } else {

      /* Section F.2.2.2: decode the AC coefficients */
      /* In this path we just discard the values */
      for (k = 1; k < DCTSIZE2; k++) {
        HUFF_DECODE(s, br_state, actbl, return FALSE, label3);

        r = s >> 4;
        s &= 15;

        if (s) {
          k += r;
          CHECK_BIT_BUFFER(br_state, s, return FALSE);
          DROP_BITS(s);
        } else {
          if (r != 15)
            break;
          k += 15;
        }
      }
    }
  }

  /* Completed MCU, so update state */
  BITREAD_SAVE_STATE(cinfo, entropy->bitstate);
  entropy->saved = state;
  return TRUE;
}


#if defined(__has_feature)
#if __has_feature(undefined_behavior_sanitizer)
__attribute__((no_sanitize("signed-integer-overflow"),
               no_sanitize("unsigned-integer-overflow")))
#endif
#endif
LOCAL(boolean)
decode_mcu_fast(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  BITREAD_STATE_VARS;
  JOCTET *buffer;
  int blkn;
  savable_state state;
  /* Outer loop handles each block in the MCU */

  /* Load up working state */
  BITREAD_LOAD_STATE(cinfo, entropy->bitstate);
  buffer = (JOCTET *)br_state.next_input_byte;
  state = entropy->saved;

  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    JBLOCKROW block = MCU_data ? MCU_data[blkn] : NULL;
    d_derived_tbl *dctbl = entropy->dc_cur_tbls[blkn];
    d_derived_tbl *actbl = entropy->ac_cur_tbls[blkn];
    register int s, k, r, l;

    HUFF_DECODE_FAST(s, l, dctbl);
    if (s) {
      FILL_BIT_BUFFER_FAST
      r = GET_BITS(s);
      s = HUFF_EXTEND(r, s);
    }

    if (entropy->dc_needed[blkn]) {
      int ci = cinfo->MCU_membership[blkn];
      /* Refer to the comment in decode_mcu_slow() regarding the supression of
       * a UBSan integer overflow error in this line of code.
       */
      s += state.last_dc_val[ci];
      state.last_dc_val[ci] = s;
      if (block)
        (*block)[0] = (JCOEF)s;
    }

    if (entropy->ac_needed[blkn] && block) {

      for (k = 1; k < DCTSIZE2; k++) {
        HUFF_DECODE_FAST(s, l, actbl);
        r = s >> 4;
        s &= 15;

        if (s) {
          k += r;
          FILL_BIT_BUFFER_FAST
          r = GET_BITS(s);
          s = HUFF_EXTEND(r, s);
          (*block)[jpeg_natural_order[k]] = (JCOEF)s;
        } else {
          if (r != 15) break;
          k += 15;
        }
      }

    } else {

      for (k = 1; k < DCTSIZE2; k++) {
        HUFF_DECODE_FAST(s, l, actbl);
        r = s >> 4;
        s &= 15;

        if (s) {
          k += r;
          FILL_BIT_BUFFER_FAST
          DROP_BITS(s);
        } else {
          if (r != 15) break;
          k += 15;
        }
      }
    }
  }

  if (cinfo->unread_marker != 0) {
    cinfo->unread_marker = 0;
    return FALSE;
  }

  br_state.bytes_in_buffer -= (buffer - br_state.next_input_byte);
  br_state.next_input_byte = buffer;
  BITREAD_SAVE_STATE(cinfo, entropy->bitstate);
  entropy->saved = state;
  return TRUE;
}


#if BIT_BUF_SIZE == 64

/*
 * Equivalent of decode_mcu_fast() that decodes up to two symbols at once.
 * Returns FALSE, like decode_mcu_fast(), if there is a marker.
 *
 * The bit buffer is left-justified here (the next bit is the highest) and is
 * refilled at other times than in decode_mcu_fast().  To make sure that this
 * doesn't show, we compute at the end how much decode_mcu_fast() would have
 * fetched and leave the rest in the source buffer.
 */

typedef struct {
  const JOCTET *next_byte;      /* => next byte to read */
  const JOCTET *end;            /* => end of source buffer */
  bit_buf_type bits;            /* unused bits, left-justified */
  int num_bits;                 /* # of them */
  int num_stuffed;              /* # of stuffed zero bytes that were skipped */
  int num_fake;                 /* # of zero bytes added after a marker */
} multi_state;

/* Load at least 56 bits, one byte at a time. */

LOCAL(void)
refill_bytewise(multi_state *state)
{
  while (state->num_bits < 56) {
    const JOCTET *ptr = state->next_byte;
    int c = 0;

    if (state->num_fake || ptr == state->end ||
        (*ptr == 0xFF && (ptr + 1 == state->end || ptr[1] != 0))) {
      state->num_fake++;
    } else {
      c = *ptr;
      if (c == 0xFF) {
        state->next_byte++;
        state->num_stuffed++;
      }
      state->next_byte++;
    }
    state->bits |= (bit_buf_type)c << (56 - state->num_bits);
    state->num_bits += 8;
  }
}

/* Only the low 8 bits of num_bits are valid between refills. */

#define MULTI_REFILL { \
  num_bits &= 0xFF; \
  if (next_byte <= last_8_bytes && \
      (next = PEEK_8_BYTES(next_byte), !HAS_FF(next))) { \
    bits |= next >> num_bits; \
    next_byte += (63 - num_bits) >> 3; \
    num_bits |= 56; \
  } else { \
    state.next_byte = next_byte; \
    state.bits = bits; \
    state.num_bits = (int)num_bits; \
    refill_bytewise(&state); \
    next_byte = state.next_byte; \
    bits = state.bits; \
    num_bits = state.num_bits; \
  } \
}

#define MULTI_STEP(tbl) { \
  entry = (tbl)[bits >> (64 - MULTI_LOOKAHEAD)]; \
  bits <<= entry & 63; \
  num_bits -= entry; \
  order = jpeg_natural_order + k; \
  k += MULTI_COVERED(entry); \
  if (k > last_k) goto leave; \
  coef[order[MULTI_POS1(entry)]] = MULTI_VAL1(entry); \
  coef[order[MULTI_POS2(entry)]] = MULTI_VAL2(entry); \
}

LOCAL(boolean)
decode_mcu_fast_multi(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  multi_state state;
  const JOCTET *start = cinfo->src->next_input_byte;
  const JOCTET *next_byte = start;
  const JOCTET *last_8_bytes = start + cinfo->src->bytes_in_buffer - 8;
  bit_buf_type bits, num_bits, next, entry;
  int bits_left = entropy->bitstate.bits_left;
  int blkn, ci, k, l, r, s, last_bits = 0, loaded, wanted;
  /* No table entry covers more than 16 coefficients, so the first symbol of an
   * entry can't be the last one of a block if we start here or before.
   */
  const int last_k = DCTSIZE2 - 1 - 16;
  const int *order;
  savable_state saved = entropy->saved;
  JBLOCK unused;

  state.end = start + cinfo->src->bytes_in_buffer;
  state.num_stuffed = state.num_fake = 0;
  num_bits = bits_left;
  bits = bits_left ? entropy->bitstate.get_buffer << (64 - bits_left) : 0;

  for (blkn = 0; blkn < cinfo->blocks_in_MCU; blkn++) {
    const bit_buf_type *actbl = entropy->ac_multi_tbls[blkn];
    JCOEFPTR coef =
      MCU_data && entropy->ac_needed[blkn] ? *MCU_data[blkn] : unused;

    /* The tables use no more than 11 bits, so there are enough for 5 steps. */
    k = 0;
    MULTI_REFILL
    MULTI_STEP(entropy->dc_multi_tbls[blkn])
    for (;;) {
next_symbols:
      MULTI_STEP(actbl)
      MULTI_STEP(actbl)
      MULTI_STEP(actbl)
      MULTI_STEP(actbl)
      MULTI_REFILL
    }

leave:
    if (entry & (MULTI_EOB << 8)) {
      /* Store the value before the EOB, if any. */
      (MULTI_POS2(entry) ? coef : unused)[order[MULTI_POS1(entry)]] =
        MULTI_VAL1(entry);
      last_bits = MULTI_EOB_BITS(entry);
    } else {
      if (entry & (MULTI_NONE << 8)) {
        k -= MULTI_NONE;
      } else {
        coef[order[MULTI_POS1(entry)]] = MULTI_VAL1(entry);
        coef[order[MULTI_POS2(entry)]] = MULTI_VAL2(entry);
      }

      /* Decode one symbol, or the rest of the block if it is almost over. */
      do {
        d_derived_tbl *htbl =
          k ? entropy->ac_cur_tbls[blkn] : entropy->dc_cur_tbls[blkn];

        MULTI_REFILL
        s = htbl->lookup[bits >> (64 - HUFF_LOOKAHEAD)];
        l = s >> HUFF_LOOKAHEAD;
        s &= (1 << HUFF_LOOKAHEAD) - 1;
        if (l > HUFF_LOOKAHEAD) {
          while ((s = (int)(bits >> (64 - l))) > htbl->maxcode[l])
            l++;
          if (l > 16)
            s = 0;
          else
            s = htbl->pub->huffval[(int)(s + htbl->valoffset[l]) & 0xFF];
        }
        bits <<= l;
        num_bits -= l;
        last_bits = l;

        r = s >> 4;
        s &= 15;
        if (s) {
          l = (int)(bits >> (64 - s));
          bits <<= s;
          num_bits -= s;
          last_bits = s;
          coef[jpeg_natural_order[k + r]] = (JCOEF)HUFF_EXTEND(l, s);
          k += r + 1;
        } else if (k == 0) {
          coef[0] = 0;
          k = 1;
        } else if (r == 15) {
          k += 16;
        } else
          break;
        if (k <= last_k) {
          MULTI_REFILL
          goto next_symbols;
        }
      } while (k < DCTSIZE2);
    }

    if (entropy->dc_needed[blkn]) {
      /* Refer to the comment in decode_mcu_slow() regarding overflow. */
      ci = cinfo->MCU_membership[blkn];
      saved.last_dc_val[ci] =
        (int)((unsigned int)saved.last_dc_val[ci] + (unsigned int)coef[0]);
      if (MCU_data)
        (*MCU_data[blkn])[0] = (JCOEF)saved.last_dc_val[ci];
    }
  }

  /* decode_mcu_fast() fetches 6 bytes whenever it is about to decode a symbol
   * or a value and there are 16 bits or less.  Compute how many it would have
   * fetched up to the last symbol or value, and return to that state.
   */
  num_bits &= 0xFF;
  loaded = (int)(next_byte - start) - state.num_stuffed;
  bits_left = (int)num_bits - (loaded + state.num_fake) * 8;
  wanted = bits_left + last_bits > 16 ? 0 :
           ((16 - bits_left - last_bits) / 48 + 1) * 6;
  bits_left += wanted * 8;

  if (wanted > loaded) {
    state.next_byte = next_byte;
    state.bits = bits;
    state.num_bits = (int)num_bits;
    refill_bytewise(&state);
    next_byte = state.next_byte;
    bits = state.bits;
    loaded = (int)(next_byte - start) - state.num_stuffed;
    /* If there is a marker in these bytes, then it is up to decode_mcu(). */
    if (wanted > loaded)
      return FALSE;
  }
  for (; loaded > wanted; loaded--) {
    next_byte--;
    if (*next_byte == 0 && next_byte > start && next_byte[-1] == 0xFF)
      next_byte--;
  }

  entropy->bitstate.get_buffer = (bits >> 1) >> (63 - bits_left);
  entropy->bitstate.bits_left = bits_left;
  entropy->saved = saved;
  cinfo->src->next_input_byte = next_byte;
  cinfo->src->bytes_in_buffer -= next_byte - start;
  return TRUE;
}

#endif /* BIT_BUF_SIZE == 64 */


/*
 * Decode and return one MCU's worth of Huffman-compressed coefficients.
 * The coefficients are reordered from zigzag order into natural array order,
 * but are not dequantized.
 *
 * The i'th block of the MCU is stored into the block pointed to by
 * MCU_data[i].  WE ASSUME THIS AREA HAS BEEN ZEROED BY THE CALLER.
 * (Wholesale zeroing is usually a little faster than retail...)
 *
 * Returns FALSE if data source requested suspension.  In that case no
 * changes have been made to permanent state.  (Exception: some output
 * coefficients may already have been assigned.  This is harmless for
 * this module, since we'll just re-assign them on the next call.)
 */

#define BUFSIZE  (DCTSIZE2 * 8)

METHODDEF(boolean)
decode_mcu(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  int usefast = 1;

  /* Process restart marker if needed; may have to suspend */
  if (cinfo->restart_interval) {
    if (entropy->restarts_to_go == 0)
      if (!process_restart(cinfo))
        return FALSE;
    usefast = 0;
  }

  if (cinfo->src->bytes_in_buffer < BUFSIZE * (size_t)cinfo->blocks_in_MCU ||
      cinfo->unread_marker != 0)
    usefast = 0;

  /* If we've run out of data, just leave the MCU set to zeroes.
   * This way, we return uniform gray for the remainder of the segment.
   */
  if (!entropy->pub.insufficient_data) {

    if (usefast) {
      if (!decode_mcu_fast(cinfo, MCU_data)) goto use_slow;
    } else {
use_slow:
      if (!decode_mcu_slow(cinfo, MCU_data)) return FALSE;
    }

  }

  /* Account for restart interval (no-op if not using restarts) */
  if (cinfo->restart_interval)
    entropy->restarts_to_go--;

  return TRUE;
}


#if BIT_BUF_SIZE == 64

/*
 * The same, used if there are tables that decode two symbols at once.
 */

METHODDEF(boolean)
decode_mcu_multi(j_decompress_ptr cinfo, JBLOCKROW *MCU_data)
{
  huff_entropy_ptr entropy = (huff_entropy_ptr)cinfo->entropy;
  size_t bytes_in_buffer = cinfo->src->bytes_in_buffer;

  if (!entropy->pub.insufficient_data && cinfo->unread_marker == 0) {
    if (cinfo->restart_interval) {
      /* The last MCU before a marker usually isn't clean.  (The bytes that
       * decode_mcu_slow() fetches in advance include the marker.)
       */
      if (entropy->restarts_to_go > 1 &&
          bytes_in_buffer >= CLEAN_MAX_BYTES(cinfo->blocks_in_MCU) &&
          decode_mcu_slow_multi(cinfo, MCU_data)) {
        entropy->restarts_to_go--;
        return TRUE;
      }
    } else {
      if (bytes_in_buffer >= BUFSIZE * (size_t)cinfo->blocks_in_MCU &&
          decode_mcu_fast_multi(cinfo, MCU_data))
        return TRUE;
    }
  }

  return decode_mcu(cinfo, MCU_data);
}

#endif /* BIT_BUF_SIZE == 64 */


/*
 * Module initialization routine for Huffman entropy decoding.
 */

GLOBAL(void)
jinit_huff_decoder(j_decompress_ptr cinfo)
{
  huff_entropy_ptr entropy;
  int i;

  /* Motion JPEG frames typically do not include the Huffman tables if they
     are the default tables.  Thus, if the tables are not set by the time
     the Huffman decoder is initialized (usually within the body of
     jpeg_start_decompress()), we set them to default values. */
  std_huff_tables((j_common_ptr)cinfo);

  entropy = (huff_entropy_ptr)
    (*cinfo->mem->alloc_small) ((j_common_ptr)cinfo, JPOOL_IMAGE,
                                sizeof(huff_entropy_decoder));
  cinfo->entropy = (struct jpeg_entropy_decoder *)entropy;
  entropy->pub.start_pass = start_pass_huff_decoder;
  entropy->pub.decode_mcu = decode_mcu;
  entropy->pub.decode_blocks = NULL;

  /* Mark tables unallocated */
  for (i = 0; i < NUM_HUFF_TBLS; i++) {
    entropy->dc_derived_tbls[i] = entropy->ac_derived_tbls[i] = NULL;
  }
#if BIT_BUF_SIZE == 64
  for (i = 0; i < MAX_COMPS_IN_SCAN; i++)
    entropy->multi_tbls[i] = NULL;
#endif
}
