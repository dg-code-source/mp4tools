#include "mp4split.h"
#include "wasm_mem.h"

#if defined(__wasm__)
void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    unsigned char v = (unsigned char)c;
    for (size_t i = 0; i < n; i++) d[i] = v;
    return dst;
}
#endif

/* Constants and safety limits */
#define MAX_TRACKS        64u
#define MAX_SAMPLES       10000000u
#define MAX_CHUNKS        10000000u
#define MAX_STSC_ENTRIES  10000000u
#define MAX_ELST_ENTRIES  4096u
#define MAX_MOOV_SIZE     (256u * 1024u * 1024u)

#define FOURCC(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8)  | ((uint32_t)(uint8_t)(d)))

#define HANDLER_VIDE FOURCC('v', 'i', 'd', 'e')
#define HANDLER_SOUN FOURCC('s', 'o', 'u', 'n')

/* Big-endian helpers */
static inline uint16_t r_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t r_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static inline int32_t r_i32(const uint8_t *p) {
    return (int32_t)r_u32(p);
}

static inline uint64_t r_u64(const uint8_t *p) {
    return ((uint64_t)r_u32(p) << 32) | (uint64_t)r_u32(p + 4);
}

static inline int64_t r_i64(const uint8_t *p) {
    return (int64_t)r_u64(p);
}

static inline void w_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}

static inline void w_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static inline void w_i32(uint8_t *p, int32_t v) {
    w_u32(p, (uint32_t)v);
}

static inline void w_u64(uint8_t *p, uint64_t v) {
    w_u32(p, (uint32_t)(v >> 32));
    w_u32(p + 4, (uint32_t)(v));
}

static inline void w_i64(uint8_t *p, int64_t v) {
    w_u64(p, (uint64_t)v);
}

/* Libm-free math helpers */
static inline double mp4_abs(double x) {
    return x < 0.0 ? -x : x;
}

static inline int64_t mp4_round_i64(double x) {
    if (x != x) return 0; /* NaN guard */
    if (x >= 9.0e18) return 9000000000000000000LL;
    if (x <= -9.0e18) return -9000000000000000000LL;
    return (x >= 0.0) ? (int64_t)(x + 0.5) : (int64_t)(x - 0.5);
}

static inline uint64_t mp4_round_u64(double x) {
    int64_t v = mp4_round_i64(x);
    return v < 0 ? 0u : (uint64_t)v;
}

/* ISO BMFF box view */
typedef struct {
    uint32_t       type;
    const uint8_t *raw;
    uint64_t       raw_size;
    const uint8_t *payload;
    uint64_t       payload_size;
} Mp4Box;

static int box_next(const uint8_t *data, size_t size, size_t *pos, Mp4Box *out) {
    if (*pos >= size) return 0;
    if (size - *pos < 8) return -1;
    const uint8_t *p = data + *pos;
    uint64_t box_size = r_u32(p);
    uint32_t type = r_u32(p + 4);
    uint64_t hdr = 8;
    if (box_size == 1) {
        if (size - *pos < 16) return -1;
        box_size = r_u64(p + 8);
        hdr = 16;
        if (box_size < 16) return -1;
    } else if (box_size == 0) {
        box_size = (uint64_t)(size - *pos);
    } else if (box_size < 8) {
        return -1;
    }
    if (box_size > (uint64_t)(size - *pos)) return -1;
    out->type = type;
    out->raw = p;
    out->raw_size = box_size;
    out->payload = p + hdr;
    out->payload_size = box_size - hdr;
    *pos += (size_t)box_size;
    return 1;
}

/* Internal structures */
typedef struct {
    uint64_t seg_dur;
    int64_t  media_time;
    int16_t  rate_int;
    int16_t  rate_frac;
} ElstEntry;

typedef struct {
    uint32_t sample_idx;
    double   pts_sec;
} KeyframeRef;

typedef struct {
    /* tkhd */
    uint32_t tkhd_flags;
    uint64_t tkhd_creation;
    uint64_t tkhd_modification;
    uint32_t track_id;
    int16_t  tkhd_layer;
    int16_t  tkhd_alt_group;
    uint16_t tkhd_volume;
    uint8_t  tkhd_matrix[36];
    uint32_t tkhd_width;
    uint32_t tkhd_height;
    uint32_t rotation_deg;

    /* mdhd */
    uint64_t mdhd_creation;
    uint64_t mdhd_modification;
    uint32_t timescale;
    uint16_t language;

    /* hdlr / minf verbatim boxes */
    uint32_t       handler_type;
    const uint8_t *hdlr_payload;
    uint32_t       hdlr_payload_size;
    const uint8_t *media_hdr_raw;     /* vmhd / smhd / nmhd / hmhd / sthd */
    uint32_t       media_hdr_raw_size;
    const uint8_t *dinf_raw;
    uint32_t       dinf_raw_size;
    const uint8_t *stsd_raw;
    uint32_t       stsd_raw_size;
    uint32_t       codec_fourcc;

    /* elst info */
    double   empty_dur_sec;
    int64_t  edit_media_time;
    uint32_t elst_count;

    /* Sample tables */
    uint32_t  sample_count;
    uint64_t *dts;                /* length sample_count + 1; dts[sample_count] = total_dts */
    int32_t  *cto;                /* NULL if no ctts */
    uint32_t  const_sample_size;  /* non-zero if uniform sample size */
    uint32_t *sample_sizes;       /* NULL if const_sample_size != 0 */
    const uint8_t *sdtp_data;     /* NULL or length sample_count */
    uint32_t  sdtp_count;

    /* Sync samples */
    uint8_t      has_stss;
    uint32_t     sync_count;
    uint32_t    *sync_samples;    /* 0-based sorted unique */
    KeyframeRef *keyframes;       /* sorted by pts_sec (only for anchor / video) */
    uint32_t     keyframe_count;

    /* Chunk tables */
    uint32_t  chunk_count;
    uint64_t *chunk_offsets;
    uint32_t *chunk_first_sample;
    uint32_t *chunk_sample_count;
    uint32_t *chunk_sdi;

    /* Timing summary */
    double min_pts_sec;
    double max_end_sec;
} Mp4Track;

typedef struct {
    uint64_t seg_dur;
    int64_t  media_time;
} OutElst;

typedef struct {
    uint32_t count;
    uint32_t delta;
} OutStts;

typedef struct {
    uint32_t count;
    int32_t  offset;
} OutCtts;

typedef struct {
    uint32_t first_chunk;     /* 1-based */
    uint32_t samples_per_chunk;
    uint32_t sdi;
} OutStsc;

typedef struct {
    uint64_t src_offset;
    uint64_t length;
    uint64_t dst_rel_offset;  /* relative to mdat payload start */
    uint32_t track_pos;
    uint32_t local_chunk_idx;
    uint32_t sample_count;
    uint32_t sdi;
} KeptChunk;

typedef struct {
    const Mp4Track *src;
    uint32_t s0;
    uint32_t s1;
    uint32_t sample_count;

    /* Output timing */
    uint64_t mdhd_duration;
    uint64_t tkhd_duration;
    OutElst  elst[2];
    uint32_t elst_count;

    /* Output tables */
    OutStts  *stts;
    uint32_t  stts_count;
    uint8_t   has_ctts;
    uint8_t   ctts_v1;
    OutCtts  *ctts;
    uint32_t  ctts_count;
    uint32_t  out_const_size;
    uint32_t *stss;
    uint32_t  stss_count;
    uint8_t   has_stss;

    /* Output chunks */
    uint32_t  chunk_count;
    uint64_t *chunk_offsets;   /* initially relative to mdat payload, then absolute */
    OutStsc  *stsc;
    uint32_t  stsc_count;
} OutTrack;

/* Byte writer (pass 0: buf == NULL computes size; pass 1: writes bytes) */
typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
    int      overflow;
} ByteWriter;

static inline void bw_bytes(ByteWriter *w, const void *src, size_t n) {
    if (w->overflow) return;
    if (w->buf) {
        if (n > w->cap - w->pos) { w->overflow = 1; return; }
        if (n > 0) memcpy(w->buf + w->pos, src, n);
    }
    w->pos += n;
}

static inline void bw_u8(ByteWriter *w, uint8_t v) {
    if (w->overflow) return;
    if (w->buf) {
        if (w->pos >= w->cap) { w->overflow = 1; return; }
        w->buf[w->pos] = v;
    }
    w->pos += 1;
}

static inline void bw_u16(ByteWriter *w, uint16_t v) {
    uint8_t b[2]; w_u16(b, v); bw_bytes(w, b, 2);
}

static inline void bw_u24(ByteWriter *w, uint32_t v) {
    uint8_t b[3] = { (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)(v) };
    bw_bytes(w, b, 3);
}

static inline void bw_u32(ByteWriter *w, uint32_t v) {
    uint8_t b[4]; w_u32(b, v); bw_bytes(w, b, 4);
}

static inline void bw_i32(ByteWriter *w, int32_t v) {
    uint8_t b[4]; w_i32(b, v); bw_bytes(w, b, 4);
}

static inline void bw_u64(ByteWriter *w, uint64_t v) {
    uint8_t b[8]; w_u64(b, v); bw_bytes(w, b, 8);
}

static inline void bw_i64(ByteWriter *w, int64_t v) {
    uint8_t b[8]; w_i64(b, v); bw_bytes(w, b, 8);
}

static inline void bw_zero(ByteWriter *w, size_t n) {
    if (w->overflow) return;
    if (w->buf) {
        if (n > w->cap - w->pos) { w->overflow = 1; return; }
        if (n > 0) memset(w->buf + w->pos, 0, n);
    }
    w->pos += n;
}

static inline size_t bw_begin_box(ByteWriter *w, uint32_t type) {
    size_t start = w->pos;
    bw_u32(w, 0);
    bw_u32(w, type);
    return start;
}

static inline void bw_end_box(ByteWriter *w, size_t start) {
    if (w->overflow || !w->buf) return;
    if (w->pos < start + 8 || w->pos - start > (size_t)UINT32_MAX) {
        w->overflow = 1;
        return;
    }
    w_u32(w->buf + start, (uint32_t)(w->pos - start));
}

/* Global state */
static Mp4Arena g_arena;
static size_t   g_session_mark = 0;

static uint8_t *g_in_ftyp = NULL;
static uint32_t g_in_ftyp_len = 0;
static uint8_t *g_in_moov = NULL;
static uint32_t g_in_moov_len = 0;

static int      g_is_open = 0;
static uint32_t g_has_mvex = 0;

/* mvhd fields */
static uint64_t g_mvhd_creation = 0;
static uint64_t g_mvhd_modification = 0;
static uint32_t g_mvhd_timescale = 1000;
static uint32_t g_mvhd_rate = 0x00010000u;
static uint16_t g_mvhd_volume = 0x0100u;
static uint8_t  g_mvhd_matrix[36];
static uint32_t g_mvhd_next_track_id = 1;
static double   g_duration_sec = 0.0;

static Mp4Track g_tracks[MAX_TRACKS];
static uint32_t g_track_count = 0;
static uint32_t g_anchor_idx = 0;

/* Output segment buffers (live above g_session_mark) */
static uint8_t      *g_out_ftyp = NULL;
static uint32_t      g_out_ftyp_len = 0;
static uint8_t      *g_out_moov = NULL;
static uint32_t      g_out_moov_len = 0;
static uint8_t       g_out_mdat_hdr[16];
static uint32_t      g_out_mdat_hdr_len = 0;
static Mp4CopyRange *g_out_copy_plan = NULL;
static uint32_t      g_out_copy_count = 0;
static uint8_t       g_scratch[256] __attribute__((aligned(8)));
static Mp4SegmentMeta g_out_meta;

/* Sample timing helpers */
static inline uint32_t trk_sample_size(const Mp4Track *t, uint32_t idx) {
    return t->const_sample_size ? t->const_sample_size : t->sample_sizes[idx];
}

static inline uint64_t trk_sample_dur(const Mp4Track *t, uint32_t idx) {
    return t->dts[idx + 1] - t->dts[idx];
}

static inline int32_t trk_sample_cto(const Mp4Track *t, uint32_t idx) {
    return t->cto ? t->cto[idx] : 0;
}

static inline double trk_sample_pts_sec(const Mp4Track *t, uint32_t idx) {
    int64_t media_pts = (int64_t)t->dts[idx] + (int64_t)trk_sample_cto(t, idx);
    return t->empty_dur_sec + (double)(media_pts - t->edit_media_time) / (double)t->timescale;
}

static uint32_t compute_rotation_deg(const uint8_t m[36]) {
    int64_t a = r_i32(m + 0);
    int64_t b = r_i32(m + 4);
    int64_t c = r_i32(m + 12);
    int64_t d = r_i32(m + 16);
    int64_t abs_a = a < 0 ? -a : a;
    int64_t abs_b = b < 0 ? -b : b;
    if (abs_b > abs_a) {
        if (b > 0 && c < 0) return 90;
        if (b < 0 && c > 0) return 270;
    } else if (a < 0 && d < 0) {
        return 180;
    }
    return 0;
}

/* Iterative heapsorts (no recursion, no libc qsort) */
static void sift_down_u32(uint32_t *a, size_t n, size_t i) {
    while (1) {
        size_t best = i;
        size_t l = 2 * i + 1;
        size_t r = l + 1;
        if (l < n && a[l] > a[best]) best = l;
        if (r < n && a[r] > a[best]) best = r;
        if (best == i) break;
        uint32_t tmp = a[i]; a[i] = a[best]; a[best] = tmp;
        i = best;
    }
}

static void heapsort_u32(uint32_t *a, size_t n) {
    if (n < 2) return;
    for (size_t i = n / 2; i > 0; i--) sift_down_u32(a, n, i - 1);
    for (size_t i = n - 1; i > 0; i--) {
        uint32_t tmp = a[0]; a[0] = a[i]; a[i] = tmp;
        sift_down_u32(a, i, 0);
    }
}

static inline int kf_gt(const KeyframeRef *x, const KeyframeRef *y) {
    if (x->pts_sec != y->pts_sec) return x->pts_sec > y->pts_sec;
    return x->sample_idx > y->sample_idx;
}

static void sift_down_kf(KeyframeRef *a, size_t n, size_t i) {
    while (1) {
        size_t best = i;
        size_t l = 2 * i + 1;
        size_t r = l + 1;
        if (l < n && kf_gt(&a[l], &a[best])) best = l;
        if (r < n && kf_gt(&a[r], &a[best])) best = r;
        if (best == i) break;
        KeyframeRef tmp = a[i]; a[i] = a[best]; a[best] = tmp;
        i = best;
    }
}

static void heapsort_kf(KeyframeRef *a, size_t n) {
    if (n < 2) return;
    for (size_t i = n / 2; i > 0; i--) sift_down_kf(a, n, i - 1);
    for (size_t i = n - 1; i > 0; i--) {
        KeyframeRef tmp = a[0]; a[0] = a[i]; a[i] = tmp;
        sift_down_kf(a, i, 0);
    }
}

static inline int kc_gt(const KeptChunk *x, const KeptChunk *y) {
    if (x->src_offset != y->src_offset) return x->src_offset > y->src_offset;
    if (x->track_pos != y->track_pos) return x->track_pos > y->track_pos;
    return x->local_chunk_idx > y->local_chunk_idx;
}

static void sift_down_kc(KeptChunk *a, size_t n, size_t i) {
    while (1) {
        size_t best = i;
        size_t l = 2 * i + 1;
        size_t r = l + 1;
        if (l < n && kc_gt(&a[l], &a[best])) best = l;
        if (r < n && kc_gt(&a[r], &a[best])) best = r;
        if (best == i) break;
        KeptChunk tmp = a[i]; a[i] = a[best]; a[best] = tmp;
        i = best;
    }
}

static void heapsort_kc(KeptChunk *a, size_t n) {
    if (n < 2) return;
    for (size_t i = n / 2; i > 0; i--) sift_down_kc(a, n, i - 1);
    for (size_t i = n - 1; i > 0; i--) {
        KeptChunk tmp = a[0]; a[0] = a[i]; a[i] = tmp;
        sift_down_kc(a, i, 0);
    }
}

/* Box parsers */
static int32_t parse_mvhd(const uint8_t *p, uint64_t size) {
    if (size < 100) return MP4_ERR_CORRUPT;
    uint8_t ver = p[0];
    size_t off = 4;
    if (ver == 1) {
        if (size < 112) return MP4_ERR_CORRUPT;
        g_mvhd_creation = r_u64(p + off); off += 8;
        g_mvhd_modification = r_u64(p + off); off += 8;
        g_mvhd_timescale = r_u32(p + off); off += 4;
        off += 8; /* duration recomputed from tracks */
    } else if (ver == 0) {
        g_mvhd_creation = r_u32(p + off); off += 4;
        g_mvhd_modification = r_u32(p + off); off += 4;
        g_mvhd_timescale = r_u32(p + off); off += 4;
        off += 4;
    } else {
        return MP4_ERR_UNSUPPORTED;
    }
    if (g_mvhd_timescale == 0) return MP4_ERR_CORRUPT;
    g_mvhd_rate = r_u32(p + off); off += 4;
    g_mvhd_volume = r_u16(p + off); off += 2;
    off += 10; /* reserved */
    memcpy(g_mvhd_matrix, p + off, 36); off += 36;
    off += 24; /* pre_defined */
    g_mvhd_next_track_id = r_u32(p + off);
    return MP4_OK;
}

static int32_t parse_tkhd(Mp4Track *t, const uint8_t *p, uint64_t size) {
    if (size < 84) return MP4_ERR_CORRUPT;
    uint8_t ver = p[0];
    t->tkhd_flags = ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    size_t off = 4;
    if (ver == 1) {
        if (size < 96) return MP4_ERR_CORRUPT;
        t->tkhd_creation = r_u64(p + off); off += 8;
        t->tkhd_modification = r_u64(p + off); off += 8;
        t->track_id = r_u32(p + off); off += 4;
        off += 4; /* reserved */
        off += 8; /* duration */
    } else if (ver == 0) {
        t->tkhd_creation = r_u32(p + off); off += 4;
        t->tkhd_modification = r_u32(p + off); off += 4;
        t->track_id = r_u32(p + off); off += 4;
        off += 4; /* reserved */
        off += 4; /* duration */
    } else {
        return MP4_ERR_UNSUPPORTED;
    }
    off += 8; /* reserved */
    t->tkhd_layer = (int16_t)r_u16(p + off); off += 2;
    t->tkhd_alt_group = (int16_t)r_u16(p + off); off += 2;
    t->tkhd_volume = r_u16(p + off); off += 2;
    off += 2; /* reserved */
    memcpy(t->tkhd_matrix, p + off, 36); off += 36;
    t->tkhd_width = r_u32(p + off); off += 4;
    t->tkhd_height = r_u32(p + off);
    t->rotation_deg = compute_rotation_deg(t->tkhd_matrix);
    return MP4_OK;
}

static int32_t parse_elst(Mp4Track *t, const uint8_t *p, uint64_t size) {
    if (size < 8) return MP4_ERR_CORRUPT;
    uint8_t ver = p[0];
    uint32_t count = r_u32(p + 4);
    if (count > MAX_ELST_ENTRIES) return MP4_ERR_LIMIT;
    size_t entry_sz = (ver == 1) ? 20 : 12;
    if (ver > 1 || (uint64_t)count * entry_sz > size - 8) return MP4_ERR_CORRUPT;

    double empty_dur = 0.0;
    int got_active = 0;
    size_t off = 8;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t seg_dur;
        int64_t media_time;
        if (ver == 1) {
            seg_dur = r_u64(p + off);
            media_time = r_i64(p + off + 8);
            off += 20;
        } else {
            seg_dur = r_u32(p + off);
            media_time = r_i32(p + off + 4);
            off += 12;
        }
        if (!got_active) {
            if (media_time == -1) {
                empty_dur += (double)seg_dur / (double)g_mvhd_timescale;
            } else if (media_time >= 0) {
                t->empty_dur_sec = empty_dur;
                t->edit_media_time = media_time;
                got_active = 1;
            }
        }
    }
    t->elst_count = count;
    return MP4_OK;
}

static int32_t parse_mdhd(Mp4Track *t, const uint8_t *p, uint64_t size) {
    if (size < 24) return MP4_ERR_CORRUPT;
    uint8_t ver = p[0];
    size_t off = 4;
    if (ver == 1) {
        if (size < 36) return MP4_ERR_CORRUPT;
        t->mdhd_creation = r_u64(p + off); off += 8;
        t->mdhd_modification = r_u64(p + off); off += 8;
        t->timescale = r_u32(p + off); off += 4;
        off += 8; /* duration */
    } else if (ver == 0) {
        t->mdhd_creation = r_u32(p + off); off += 4;
        t->mdhd_modification = r_u32(p + off); off += 4;
        t->timescale = r_u32(p + off); off += 4;
        off += 4; /* duration */
    } else {
        return MP4_ERR_UNSUPPORTED;
    }
    if (t->timescale == 0) return MP4_ERR_CORRUPT;
    t->language = r_u16(p + off);
    return MP4_OK;
}

typedef struct {
    const uint8_t *stts_p; uint64_t stts_sz;
    const uint8_t *ctts_p; uint64_t ctts_sz;
    const uint8_t *stsz_p; uint64_t stsz_sz;
    const uint8_t *stz2_p; uint64_t stz2_sz;
    const uint8_t *stsc_p; uint64_t stsc_sz;
    const uint8_t *stco_p; uint64_t stco_sz;
    const uint8_t *co64_p; uint64_t co64_sz;
    const uint8_t *stss_p; uint64_t stss_sz;
    const uint8_t *sdtp_p; uint64_t sdtp_sz;
} StblRaw;

static int32_t parse_stbl(Mp4Track *t, const uint8_t *payload, uint64_t size) {
    StblRaw raw;
    memset(&raw, 0, sizeof(raw));

    size_t pos = 0;
    Mp4Box b;
    int r;
    while ((r = box_next(payload, (size_t)size, &pos, &b)) == 1) {
        switch (b.type) {
            case FOURCC('s', 't', 's', 'd'):
                t->stsd_raw = b.raw;
                t->stsd_raw_size = (uint32_t)b.raw_size;
                if (b.payload_size >= 16) {
                    /* entry_count at +4, first sample entry size at +8, fourcc at +12 */
                    t->codec_fourcc = r_u32(b.payload + 12);
                }
                break;
            case FOURCC('s', 't', 't', 's'): raw.stts_p = b.payload; raw.stts_sz = b.payload_size; break;
            case FOURCC('c', 't', 't', 's'): raw.ctts_p = b.payload; raw.ctts_sz = b.payload_size; break;
            case FOURCC('s', 't', 's', 'z'): raw.stsz_p = b.payload; raw.stsz_sz = b.payload_size; break;
            case FOURCC('s', 't', 'z', '2'): raw.stz2_p = b.payload; raw.stz2_sz = b.payload_size; break;
            case FOURCC('s', 't', 's', 'c'): raw.stsc_p = b.payload; raw.stsc_sz = b.payload_size; break;
            case FOURCC('s', 't', 'c', 'o'): raw.stco_p = b.payload; raw.stco_sz = b.payload_size; break;
            case FOURCC('c', 'o', '6', '4'): raw.co64_p = b.payload; raw.co64_sz = b.payload_size; break;
            case FOURCC('s', 't', 's', 's'): raw.stss_p = b.payload; raw.stss_sz = b.payload_size; break;
            case FOURCC('s', 'd', 't', 'p'): raw.sdtp_p = b.payload; raw.sdtp_sz = b.payload_size; break;
            default: break;
        }
    }
    if (r < 0) return MP4_ERR_CORRUPT;

    if (!t->stsd_raw || !raw.stts_p || !raw.stsc_p || (!raw.stco_p && !raw.co64_p) ||
        (!raw.stsz_p && !raw.stz2_p)) {
        return MP4_ERR_CORRUPT;
    }

    /* 1. stts -> sample_count & dts[] */
    if (raw.stts_sz < 8) return MP4_ERR_CORRUPT;
    uint32_t stts_n = r_u32(raw.stts_p + 4);
    if ((uint64_t)stts_n * 8 > raw.stts_sz - 8) return MP4_ERR_CORRUPT;
    uint64_t total_samples = 0;
    for (uint32_t i = 0; i < stts_n; i++) {
        uint32_t cnt = r_u32(raw.stts_p + 8 + (size_t)i * 8);
        total_samples += cnt;
        if (total_samples > MAX_SAMPLES) return MP4_ERR_LIMIT;
    }
    if (total_samples == 0) {
        t->sample_count = 0;
        return MP4_OK;
    }
    uint32_t sc = (uint32_t)total_samples;
    t->sample_count = sc;

    t->dts = (uint64_t *)arena_calloc(&g_arena, (size_t)sc + 1, sizeof(uint64_t));
    if (!t->dts) return MP4_ERR_OOM;
    uint64_t cur_dts = 0;
    uint32_t s_pos = 0;
    for (uint32_t i = 0; i < stts_n; i++) {
        uint32_t cnt = r_u32(raw.stts_p + 8 + (size_t)i * 8);
        uint32_t delta = r_u32(raw.stts_p + 12 + (size_t)i * 8);
        for (uint32_t j = 0; j < cnt; j++) {
            t->dts[s_pos++] = cur_dts;
            cur_dts += delta;
        }
    }
    t->dts[sc] = cur_dts;

    /* 2. ctts (optional) -> cto[] */
    if (raw.ctts_p) {
        if (raw.ctts_sz < 8) return MP4_ERR_CORRUPT;
        uint8_t cver = raw.ctts_p[0];
        if (cver > 1) return MP4_ERR_UNSUPPORTED;
        uint32_t ctts_n = r_u32(raw.ctts_p + 4);
        if ((uint64_t)ctts_n * 8 > raw.ctts_sz - 8) return MP4_ERR_CORRUPT;
        t->cto = (int32_t *)arena_calloc(&g_arena, sc, sizeof(int32_t));
        if (!t->cto) return MP4_ERR_OOM;
        uint32_t c_pos = 0;
        for (uint32_t i = 0; i < ctts_n && c_pos < sc; i++) {
            uint32_t cnt = r_u32(raw.ctts_p + 8 + (size_t)i * 8);
            int32_t off_val = r_i32(raw.ctts_p + 12 + (size_t)i * 8);
            for (uint32_t j = 0; j < cnt && c_pos < sc; j++) {
                t->cto[c_pos++] = off_val;
            }
        }
    }

    /* 3. stsz or stz2 -> sample sizes */
    if (raw.stsz_p) {
        if (raw.stsz_sz < 12) return MP4_ERR_CORRUPT;
        uint32_t const_sz = r_u32(raw.stsz_p + 4);
        uint32_t sz_count = r_u32(raw.stsz_p + 8);
        if (sz_count != sc) return MP4_ERR_CORRUPT;
        if (const_sz != 0) {
            t->const_sample_size = const_sz;
        } else {
            if ((uint64_t)sc * 4 > raw.stsz_sz - 12) return MP4_ERR_CORRUPT;
            t->sample_sizes = (uint32_t *)arena_alloc(&g_arena, (size_t)sc * sizeof(uint32_t));
            if (!t->sample_sizes) return MP4_ERR_OOM;
            for (uint32_t i = 0; i < sc; i++) {
                t->sample_sizes[i] = r_u32(raw.stsz_p + 12 + (size_t)i * 4);
            }
        }
    } else {
        if (raw.stz2_sz < 12) return MP4_ERR_CORRUPT;
        uint32_t field_size = raw.stz2_p[7];
        uint32_t sz_count = r_u32(raw.stz2_p + 8);
        if (sz_count != sc) return MP4_ERR_CORRUPT;
        if (field_size != 4 && field_size != 8 && field_size != 16) return MP4_ERR_UNSUPPORTED;
        uint64_t need = ((uint64_t)sc * field_size + 7) / 8;
        if (need > raw.stz2_sz - 12) return MP4_ERR_CORRUPT;
        t->sample_sizes = (uint32_t *)arena_alloc(&g_arena, (size_t)sc * sizeof(uint32_t));
        if (!t->sample_sizes) return MP4_ERR_OOM;
        const uint8_t *sp = raw.stz2_p + 12;
        for (uint32_t i = 0; i < sc; i++) {
            if (field_size == 16) t->sample_sizes[i] = r_u16(sp + (size_t)i * 2);
            else if (field_size == 8) t->sample_sizes[i] = sp[i];
            else t->sample_sizes[i] = (i & 1u) ? (sp[i >> 1] & 0x0Fu) : (sp[i >> 1] >> 4);
        }
    }

    /* 4. sdtp (optional) */
    if (raw.sdtp_p && raw.sdtp_sz >= 4 + (uint64_t)sc) {
        t->sdtp_data = raw.sdtp_p + 4;
        t->sdtp_count = sc;
    }

    /* 5. stco / co64 -> chunk offsets */
    uint32_t cc = 0;
    if (raw.co64_p) {
        if (raw.co64_sz < 8) return MP4_ERR_CORRUPT;
        cc = r_u32(raw.co64_p + 4);
        if (cc == 0 || cc > MAX_CHUNKS) return MP4_ERR_CORRUPT;
        if ((uint64_t)cc * 8 > raw.co64_sz - 8) return MP4_ERR_CORRUPT;
        t->chunk_offsets = (uint64_t *)arena_alloc(&g_arena, (size_t)cc * sizeof(uint64_t));
        if (!t->chunk_offsets) return MP4_ERR_OOM;
        for (uint32_t i = 0; i < cc; i++) {
            t->chunk_offsets[i] = r_u64(raw.co64_p + 8 + (size_t)i * 8);
        }
    } else {
        if (raw.stco_sz < 8) return MP4_ERR_CORRUPT;
        cc = r_u32(raw.stco_p + 4);
        if (cc == 0 || cc > MAX_CHUNKS) return MP4_ERR_CORRUPT;
        if ((uint64_t)cc * 4 > raw.stco_sz - 8) return MP4_ERR_CORRUPT;
        t->chunk_offsets = (uint64_t *)arena_alloc(&g_arena, (size_t)cc * sizeof(uint64_t));
        if (!t->chunk_offsets) return MP4_ERR_OOM;
        for (uint32_t i = 0; i < cc; i++) {
            t->chunk_offsets[i] = r_u32(raw.stco_p + 8 + (size_t)i * 4);
        }
    }
    t->chunk_count = cc;

    /* 6. stsc -> per-chunk sample ranges */
    if (raw.stsc_sz < 8) return MP4_ERR_CORRUPT;
    uint32_t stsc_n = r_u32(raw.stsc_p + 4);
    if (stsc_n == 0 || stsc_n > MAX_STSC_ENTRIES) return MP4_ERR_CORRUPT;
    if ((uint64_t)stsc_n * 12 > raw.stsc_sz - 8) return MP4_ERR_CORRUPT;

    t->chunk_first_sample = (uint32_t *)arena_alloc(&g_arena, (size_t)cc * sizeof(uint32_t));
    t->chunk_sample_count = (uint32_t *)arena_alloc(&g_arena, (size_t)cc * sizeof(uint32_t));
    t->chunk_sdi = (uint32_t *)arena_alloc(&g_arena, (size_t)cc * sizeof(uint32_t));
    if (!t->chunk_first_sample || !t->chunk_sample_count || !t->chunk_sdi) return MP4_ERR_OOM;

    uint32_t cur_sample = 0;
    for (uint32_t i = 0; i < stsc_n; i++) {
        uint32_t fc = r_u32(raw.stsc_p + 8 + (size_t)i * 12);
        uint32_t spc = r_u32(raw.stsc_p + 12 + (size_t)i * 12);
        uint32_t sdi = r_u32(raw.stsc_p + 16 + (size_t)i * 12);
        if (fc == 0 || fc > cc || spc == 0) return MP4_ERR_CORRUPT;
        uint32_t next_fc = (i + 1 < stsc_n)
            ? r_u32(raw.stsc_p + 8 + (size_t)(i + 1) * 12)
            : (cc + 1);
        if (next_fc <= fc) return MP4_ERR_CORRUPT;
        if (next_fc > cc + 1) next_fc = cc + 1;
        for (uint32_t c = fc - 1; c < next_fc - 1; c++) {
            if (cur_sample >= sc) {
                t->chunk_first_sample[c] = sc;
                t->chunk_sample_count[c] = 0;
                t->chunk_sdi[c] = sdi;
            } else {
                uint32_t rem = sc - cur_sample;
                uint32_t take = spc <= rem ? spc : rem;
                t->chunk_first_sample[c] = cur_sample;
                t->chunk_sample_count[c] = take;
                t->chunk_sdi[c] = sdi;
                cur_sample += take;
            }
        }
    }
    if (cur_sample < sc) return MP4_ERR_CORRUPT;

    /* 7. stss (optional) -> sorted unique 0-based sync samples */
    if (raw.stss_p) {
        if (raw.stss_sz < 8) return MP4_ERR_CORRUPT;
        uint32_t ss_n = r_u32(raw.stss_p + 4);
        if ((uint64_t)ss_n * 4 > raw.stss_sz - 8) return MP4_ERR_CORRUPT;
        t->has_stss = 1;
        if (ss_n > 0) {
            uint32_t *ss = (uint32_t *)arena_alloc(&g_arena, (size_t)ss_n * sizeof(uint32_t));
            if (!ss) return MP4_ERR_OOM;
            uint32_t valid = 0;
            for (uint32_t i = 0; i < ss_n; i++) {
                uint32_t idx1 = r_u32(raw.stss_p + 8 + (size_t)i * 4);
                if (idx1 >= 1 && idx1 <= sc) {
                    ss[valid++] = idx1 - 1;
                }
            }
            heapsort_u32(ss, valid);
            uint32_t uniq = 0;
            for (uint32_t i = 0; i < valid; i++) {
                if (uniq == 0 || ss[i] != ss[uniq - 1]) ss[uniq++] = ss[i];
            }
            t->sync_samples = ss;
            t->sync_count = uniq;
        }
        if (t->sync_count == 0 && t->handler_type == HANDLER_VIDE) {
            return MP4_ERR_UNSUPPORTED;
        }
    } else {
        t->has_stss = 0;
        t->sync_count = sc;
    }

    /* 8. Presentation timeline min/max */
    double min_pts = trk_sample_pts_sec(t, 0);
    double max_end = min_pts + (double)trk_sample_dur(t, 0) / (double)t->timescale;
    for (uint32_t i = 0; i < sc; i++) {
        double p0 = trk_sample_pts_sec(t, i);
        double p1 = p0 + (double)trk_sample_dur(t, i) / (double)t->timescale;
        if (p0 < min_pts) min_pts = p0;
        if (p1 > max_end) max_end = p1;
    }
    t->min_pts_sec = min_pts;
    t->max_end_sec = max_end;

    /* Build sorted keyframe reference list for video tracks */
    if (t->handler_type == HANDLER_VIDE) {
        uint32_t kn = t->has_stss ? t->sync_count : t->sample_count;
        t->keyframes = (KeyframeRef *)arena_alloc(&g_arena, (size_t)kn * sizeof(KeyframeRef));
        if (!t->keyframes) return MP4_ERR_OOM;
        for (uint32_t i = 0; i < kn; i++) {
            uint32_t sidx = t->has_stss ? t->sync_samples[i] : i;
            t->keyframes[i].sample_idx = sidx;
            t->keyframes[i].pts_sec = trk_sample_pts_sec(t, sidx);
        }
        heapsort_kf(t->keyframes, kn);
        t->keyframe_count = kn;
    } else {
        t->keyframe_count = t->has_stss ? t->sync_count : t->sample_count;
    }

    return MP4_OK;
}

static int32_t parse_trak(const uint8_t *payload, uint64_t size) {
    if (g_track_count >= MAX_TRACKS) return MP4_OK;
    Mp4Track *t = &g_tracks[g_track_count];
    memset(t, 0, sizeof(*t));

    int has_tkhd = 0, has_mdia = 0, has_mdhd = 0, has_hdlr = 0, has_minf = 0, has_stbl = 0;
    const uint8_t *edts_p = NULL; uint64_t edts_sz = 0;
    const uint8_t *mdia_p = NULL; uint64_t mdia_sz = 0;

    size_t pos = 0;
    Mp4Box b;
    int r;
    while ((r = box_next(payload, (size_t)size, &pos, &b)) == 1) {
        if (b.type == FOURCC('t', 'k', 'h', 'd')) {
            int32_t err = parse_tkhd(t, b.payload, b.payload_size);
            if (err != MP4_OK) return err;
            has_tkhd = 1;
        } else if (b.type == FOURCC('e', 'd', 't', 's')) {
            edts_p = b.payload; edts_sz = b.payload_size;
        } else if (b.type == FOURCC('m', 'd', 'i', 'a')) {
            mdia_p = b.payload; mdia_sz = b.payload_size;
            has_mdia = 1;
        }
    }
    if (r < 0) return MP4_ERR_CORRUPT;
    if (!has_tkhd || !has_mdia) return MP4_ERR_CORRUPT;

    if (edts_p) {
        size_t ep = 0;
        Mp4Box eb;
        while ((r = box_next(edts_p, (size_t)edts_sz, &ep, &eb)) == 1) {
            if (eb.type == FOURCC('e', 'l', 's', 't')) {
                int32_t err = parse_elst(t, eb.payload, eb.payload_size);
                if (err != MP4_OK) return err;
                break;
            }
        }
        if (r < 0) return MP4_ERR_CORRUPT;
    }

    const uint8_t *minf_p = NULL; uint64_t minf_sz = 0;
    size_t mp = 0;
    Mp4Box mb;
    while ((r = box_next(mdia_p, (size_t)mdia_sz, &mp, &mb)) == 1) {
        if (mb.type == FOURCC('m', 'd', 'h', 'd')) {
            int32_t err = parse_mdhd(t, mb.payload, mb.payload_size);
            if (err != MP4_OK) return err;
            has_mdhd = 1;
        } else if (mb.type == FOURCC('h', 'd', 'l', 'r')) {
            if (mb.payload_size < 24) return MP4_ERR_CORRUPT;
            t->handler_type = r_u32(mb.payload + 8);
            t->hdlr_payload = mb.payload;
            t->hdlr_payload_size = (uint32_t)mb.payload_size;
            has_hdlr = 1;
        } else if (mb.type == FOURCC('m', 'i', 'n', 'f')) {
            minf_p = mb.payload; minf_sz = mb.payload_size;
            has_minf = 1;
        }
    }
    if (r < 0) return MP4_ERR_CORRUPT;
    if (!has_mdhd || !has_hdlr || !has_minf) return MP4_ERR_CORRUPT;

    /* Keep only video and audio tracks */
    if (t->handler_type != HANDLER_VIDE && t->handler_type != HANDLER_SOUN) {
        return MP4_OK;
    }

    const uint8_t *stbl_p = NULL; uint64_t stbl_sz = 0;
    size_t np = 0;
    Mp4Box nb;
    while ((r = box_next(minf_p, (size_t)minf_sz, &np, &nb)) == 1) {
        switch (nb.type) {
            case FOURCC('v', 'm', 'h', 'd'):
            case FOURCC('s', 'm', 'h', 'd'):
            case FOURCC('n', 'm', 'h', 'd'):
            case FOURCC('h', 'm', 'h', 'd'):
            case FOURCC('s', 't', 'h', 'd'):
                t->media_hdr_raw = nb.raw;
                t->media_hdr_raw_size = (uint32_t)nb.raw_size;
                break;
            case FOURCC('d', 'i', 'n', 'f'):
                t->dinf_raw = nb.raw;
                t->dinf_raw_size = (uint32_t)nb.raw_size;
                break;
            case FOURCC('s', 't', 'b', 'l'):
                stbl_p = nb.payload; stbl_sz = nb.payload_size;
                has_stbl = 1;
                break;
            default: break;
        }
    }
    if (r < 0 || !has_stbl) return MP4_ERR_CORRUPT;

    int32_t err = parse_stbl(t, stbl_p, stbl_sz);
    if (err != MP4_OK) return err;
    if (t->sample_count == 0) return MP4_OK;

    g_track_count++;
    return MP4_OK;
}

/* Public lifecycle & input API */
MP4_EXPORT(mp4_reset)
void mp4_reset(void) {
    arena_destroy(&g_arena);
    arena_init(&g_arena);
    g_session_mark = 0;
    g_in_ftyp = NULL;
    g_in_ftyp_len = 0;
    g_in_moov = NULL;
    g_in_moov_len = 0;
    g_is_open = 0;
    g_has_mvex = 0;
    g_mvhd_creation = 0;
    g_mvhd_modification = 0;
    g_mvhd_timescale = 1000;
    g_mvhd_rate = 0x00010000u;
    g_mvhd_volume = 0x0100u;
    memset(g_mvhd_matrix, 0, sizeof(g_mvhd_matrix));
    w_u32(g_mvhd_matrix + 0, 0x00010000u);
    w_u32(g_mvhd_matrix + 16, 0x00010000u);
    w_u32(g_mvhd_matrix + 32, 0x40000000u);
    g_mvhd_next_track_id = 1;
    g_duration_sec = 0.0;
    g_track_count = 0;
    g_anchor_idx = 0;
    g_out_ftyp = NULL;
    g_out_ftyp_len = 0;
    g_out_moov = NULL;
    g_out_moov_len = 0;
    g_out_mdat_hdr_len = 0;
    g_out_copy_plan = NULL;
    g_out_copy_count = 0;
    memset(&g_out_meta, 0, sizeof(g_out_meta));
}

MP4_EXPORT(mp4_alloc_ftyp)
uint8_t *mp4_alloc_ftyp(uint32_t size) {
    if (size == 0 || size > 65536u) return NULL;
    uint8_t *p = (uint8_t *)arena_alloc(&g_arena, size);
    if (!p) return NULL;
    g_in_ftyp = p;
    g_in_ftyp_len = size;
    return p;
}

MP4_EXPORT(mp4_alloc_moov)
uint8_t *mp4_alloc_moov(uint32_t size) {
    if (size < 8 || size > MAX_MOOV_SIZE) return NULL;
    uint8_t *p = (uint8_t *)arena_alloc(&g_arena, size);
    if (!p) return NULL;
    g_in_moov = p;
    g_in_moov_len = size;
    return p;
}

MP4_EXPORT(mp4_get_scratch_ptr)
uint8_t *mp4_get_scratch_ptr(void) {
    return g_scratch;
}

MP4_EXPORT(mp4_open)
int32_t mp4_open(void) {
    if (!g_in_moov || g_in_moov_len < 8) return MP4_ERR_INVALID_ARG;
    g_is_open = 0;
    g_track_count = 0;
    g_has_mvex = 0;

    /* Accept either full moov box (header + children) or raw moov children */
    const uint8_t *moov_payload = g_in_moov;
    uint64_t moov_payload_sz = g_in_moov_len;
    size_t top_pos = 0;
    Mp4Box top_box;
    int r = box_next(g_in_moov, g_in_moov_len, &top_pos, &top_box);
    if (r == 1 && top_box.type == FOURCC('m', 'o', 'o', 'v')) {
        moov_payload = top_box.payload;
        moov_payload_sz = top_box.payload_size;
    } else if (r != 1) {
        return MP4_ERR_CORRUPT;
    }

    int has_mvhd = 0;
    size_t pos = 0;
    Mp4Box b;
    while ((r = box_next(moov_payload, (size_t)moov_payload_sz, &pos, &b)) == 1) {
        if (b.type == FOURCC('m', 'v', 'h', 'd')) {
            int32_t err = parse_mvhd(b.payload, b.payload_size);
            if (err != MP4_OK) return err;
            has_mvhd = 1;
        } else if (b.type == FOURCC('m', 'v', 'e', 'x')) {
            g_has_mvex = 1;
        }
    }
    if (r < 0 || !has_mvhd) return MP4_ERR_CORRUPT;
    if (g_has_mvex) return MP4_ERR_FRAGMENTED;

    /* Parse trak boxes after mvhd so g_mvhd_timescale is already set */
    pos = 0;
    while ((r = box_next(moov_payload, (size_t)moov_payload_sz, &pos, &b)) == 1) {
        if (b.type == FOURCC('t', 'r', 'a', 'k')) {
            int32_t err = parse_trak(b.payload, b.payload_size);
            if (err != MP4_OK) return err;
        }
    }
    if (r < 0) return MP4_ERR_CORRUPT;
    if (g_track_count == 0) return MP4_ERR_NO_TRACKS;

    /* Select anchor track: prefer video track with > 1 sample, else any video, else audio */
    int chosen = -1;
    for (uint32_t i = 0; i < g_track_count; i++) {
        if (g_tracks[i].handler_type == HANDLER_VIDE && g_tracks[i].sample_count > 1) {
            chosen = (int)i;
            break;
        }
    }
    if (chosen < 0) {
        for (uint32_t i = 0; i < g_track_count; i++) {
            if (g_tracks[i].handler_type == HANDLER_VIDE) { chosen = (int)i; break; }
        }
    }
    if (chosen < 0) chosen = 0;
    g_anchor_idx = (uint32_t)chosen;

    double max_dur = 0.0;
    for (uint32_t i = 0; i < g_track_count; i++) {
        if (g_tracks[i].max_end_sec > max_dur) max_dur = g_tracks[i].max_end_sec;
    }
    /* Prefer anchor track duration if non-zero (avoids trailing audio padding drift) */
    g_duration_sec = (g_tracks[g_anchor_idx].max_end_sec > 0.0)
        ? g_tracks[g_anchor_idx].max_end_sec
        : max_dur;
    if (g_duration_sec < 0.0) g_duration_sec = 0.0;

    g_session_mark = arena_mark(&g_arena);
    g_is_open = 1;
    return MP4_OK;
}

int32_t mp4_open_buf(const uint8_t *ftyp_data, uint32_t ftyp_size,
                     const uint8_t *moov_data, uint32_t moov_size) {
    mp4_reset();
    if (ftyp_data && ftyp_size > 0) {
        uint8_t *f = mp4_alloc_ftyp(ftyp_size);
        if (!f) return MP4_ERR_OOM;
        memcpy(f, ftyp_data, ftyp_size);
    }
    if (!moov_data || moov_size < 8) return MP4_ERR_INVALID_ARG;
    uint8_t *m = mp4_alloc_moov(moov_size);
    if (!m) return MP4_ERR_OOM;
    memcpy(m, moov_data, moov_size);
    return mp4_open();
}

MP4_EXPORT(mp4_strerror)
const char *mp4_strerror(int32_t err) {
    switch (err) {
        case MP4_OK:             return "OK";
        case MP4_ERR_INVALID_ARG:return "Invalid argument";
        case MP4_ERR_OOM:        return "Out of memory";
        case MP4_ERR_CORRUPT:    return "Corrupt or invalid MP4 metadata";
        case MP4_ERR_UNSUPPORTED:return "Unsupported MP4 box or table version";
        case MP4_ERR_FRAGMENTED: return "Fragmented MP4 (moof/mvex) is not supported yet";
        case MP4_ERR_NO_TRACKS:  return "No supported video or audio tracks found";
        case MP4_ERR_EMPTY_RANGE:return "Requested time range produced no media samples";
        case MP4_ERR_NOT_OPEN:   return "No MP4 file is open";
        case MP4_ERR_LIMIT:      return "MP4 exceeds internal safety limits";
        default:                 return "Unknown error";
    }
}

/* Inspection API */
MP4_EXPORT(mp4_get_duration_ms)
double mp4_get_duration_ms(void) {
    return g_is_open ? g_duration_sec * 1000.0 : 0.0;
}

MP4_EXPORT(mp4_get_timescale)
uint32_t mp4_get_timescale(void) {
    return g_is_open ? g_mvhd_timescale : 0;
}

MP4_EXPORT(mp4_get_track_count)
uint32_t mp4_get_track_count(void) {
    return g_is_open ? g_track_count : 0;
}

MP4_EXPORT(mp4_get_anchor_track)
uint32_t mp4_get_anchor_track(void) {
    return g_is_open ? g_anchor_idx : 0;
}

MP4_EXPORT(mp4_has_fragmented_hint)
uint32_t mp4_has_fragmented_hint(void) {
    return g_has_mvex;
}

MP4_EXPORT(mp4_get_track_info)
int32_t mp4_get_track_info(uint32_t idx, Mp4TrackInfo *out) {
    if (!g_is_open) return MP4_ERR_NOT_OPEN;
    if (!out || idx >= g_track_count) return MP4_ERR_INVALID_ARG;
    const Mp4Track *t = &g_tracks[idx];
    out->track_id = t->track_id;
    out->handler_type = t->handler_type;
    out->codec_fourcc = t->codec_fourcc;
    out->timescale = t->timescale;
    out->width_px = t->tkhd_width >> 16;
    out->height_px = t->tkhd_height >> 16;
    out->sample_count = t->sample_count;
    out->keyframe_count = t->keyframe_count;
    out->rotation_deg = t->rotation_deg;
    out->is_anchor = (idx == g_anchor_idx) ? 1u : 0u;
    out->duration_ms = t->max_end_sec * 1000.0;
    return MP4_OK;
}

MP4_EXPORT(mp4_get_keyframe_count)
uint32_t mp4_get_keyframe_count(void) {
    if (!g_is_open) return 0;
    return g_tracks[g_anchor_idx].keyframe_count;
}

static double anchor_kf_time_sec(uint32_t kidx) {
    const Mp4Track *a = &g_tracks[g_anchor_idx];
    if (a->keyframes) return a->keyframes[kidx].pts_sec;
    uint32_t sidx = a->has_stss ? a->sync_samples[kidx] : kidx;
    return trk_sample_pts_sec(a, sidx);
}

static uint32_t anchor_kf_sample(uint32_t kidx) {
    const Mp4Track *a = &g_tracks[g_anchor_idx];
    if (a->keyframes) return a->keyframes[kidx].sample_idx;
    return a->has_stss ? a->sync_samples[kidx] : kidx;
}

MP4_EXPORT(mp4_get_keyframe_time_ms)
double mp4_get_keyframe_time_ms(uint32_t idx) {
    if (!g_is_open) return -1.0;
    const Mp4Track *a = &g_tracks[g_anchor_idx];
    if (idx >= a->keyframe_count) return -1.0;
    double sec = anchor_kf_time_sec(idx);
    if (sec < 0.0) sec = 0.0;
    return sec * 1000.0;
}

static uint32_t find_anchor_kf_idx(double target_sec, int32_t snap_mode) {
    const Mp4Track *a = &g_tracks[g_anchor_idx];
    uint32_t n = a->keyframe_count;
    if (n <= 1) return 0;

    /* Binary search: first keyframe with pts_sec >= target_sec - 1e-6 */
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        if (anchor_kf_time_sec(mid) < target_sec - 1e-6) lo = mid + 1;
        else hi = mid;
    }

    if (snap_mode == MP4_SNAP_CEIL) {
        return lo < n ? lo : n - 1;
    }
    if (snap_mode == MP4_SNAP_NEAREST) {
        if (lo == 0) return 0;
        if (lo >= n) return n - 1;
        double d_prev = mp4_abs(target_sec - anchor_kf_time_sec(lo - 1));
        double d_next = mp4_abs(anchor_kf_time_sec(lo) - target_sec);
        return (d_prev <= d_next) ? (lo - 1) : lo;
    }
    /* MP4_SNAP_FLOOR */
    if (lo < n && mp4_abs(anchor_kf_time_sec(lo) - target_sec) <= 1e-6) return lo;
    return (lo > 0) ? (lo - 1) : 0;
}

MP4_EXPORT(mp4_find_keyframe_ms)
double mp4_find_keyframe_ms(double target_ms, int32_t snap_mode) {
    if (!g_is_open) return -1.0;
    if (target_ms < 0.0) target_ms = 0.0;
    uint32_t k = find_anchor_kf_idx(target_ms / 1000.0, snap_mode);
    double sec = anchor_kf_time_sec(k);
    if (sec < 0.0) sec = 0.0;
    return sec * 1000.0;
}

/* Resolve exact sample range [s0, s1) and movie timeline [actual_start, actual_end] */
static int32_t resolve_anchor_range(double req_start_ms, double req_end_ms,
                                    int32_t start_snap_mode, int32_t snap_end_kf,
                                    uint32_t *out_s0, uint32_t *out_s1,
                                    double *out_start_sec, double *out_end_sec) {
    const Mp4Track *a = &g_tracks[g_anchor_idx];
    if (a->sample_count == 0) return MP4_ERR_EMPTY_RANGE;

    double dur_ms = g_duration_sec * 1000.0;
    if (req_start_ms < 0.0) req_start_ms = 0.0;
    if (req_end_ms > dur_ms) req_end_ms = dur_ms;
    if (req_start_ms >= dur_ms || req_end_ms <= req_start_ms + 0.5) {
        return MP4_ERR_EMPTY_RANGE;
    }

    double req_start_sec = req_start_ms / 1000.0;
    double req_end_sec = req_end_ms / 1000.0;

    uint32_t kf0;
    uint32_t s0;
    double actual_start_sec;
    if (start_snap_mode == MP4_SNAP_EXACT) {
        /* Decode from floor keyframe <= req_start_sec, hide prefix via elst (zero re-encode) */
        kf0 = find_anchor_kf_idx(req_start_sec, MP4_SNAP_FLOOR);
        s0 = anchor_kf_sample(kf0);
        double kf_pts = trk_sample_pts_sec(a, s0);
        actual_start_sec = (req_start_sec > kf_pts) ? req_start_sec : kf_pts;
    } else {
        kf0 = find_anchor_kf_idx(req_start_sec, start_snap_mode);
        s0 = anchor_kf_sample(kf0);
        actual_start_sec = trk_sample_pts_sec(a, s0);
    }

    uint32_t s1 = a->sample_count;
    double actual_end_sec = a->max_end_sec;

    if (req_end_sec < g_duration_sec - 1e-4) {
        if (snap_end_kf) {
            uint32_t kf1 = find_anchor_kf_idx(req_end_sec, MP4_SNAP_NEAREST);
            if (kf1 <= kf0) {
                if (kf0 + 1 < a->keyframe_count) {
                    kf1 = kf0 + 1;
                } else {
                    s1 = a->sample_count;
                    actual_end_sec = a->max_end_sec;
                    goto done;
                }
            }
            s1 = anchor_kf_sample(kf1);
            if (s1 <= s0) {
                s1 = a->sample_count;
                actual_end_sec = a->max_end_sec;
            } else {
                actual_end_sec = trk_sample_pts_sec(a, s1);
            }
        } else {
            /* Keep through the last sample whose PTS < req_end_sec (safe for B-frame deps) */
            uint32_t last_needed = s0;
            int found = 0;
            double max_kept_end = actual_start_sec;
            for (uint32_t i = s0; i < a->sample_count; i++) {
                double pts = trk_sample_pts_sec(a, i);
                if (pts < req_end_sec - 1e-6) {
                    last_needed = i;
                    found = 1;
                    double end_t = pts + (double)trk_sample_dur(a, i) / (double)a->timescale;
                    if (end_t > max_kept_end) max_kept_end = end_t;
                }
            }
            if (!found) return MP4_ERR_EMPTY_RANGE;
            s1 = last_needed + 1;
            actual_end_sec = req_end_sec < max_kept_end ? req_end_sec : max_kept_end;
        }
    }

done:
    if (s1 <= s0 || actual_end_sec <= actual_start_sec + 1e-6) {
        return MP4_ERR_EMPTY_RANGE;
    }
    *out_s0 = s0;
    *out_s1 = s1;
    *out_start_sec = actual_start_sec;
    *out_end_sec = actual_end_sec;
    return MP4_OK;
}

MP4_EXPORT(mp4_resolve_range)
int32_t mp4_resolve_range(double req_start_ms, double req_end_ms,
                          int32_t start_snap_mode, int32_t snap_end_keyframe,
                          double *out_start_ms, double *out_end_ms) {
    if (!g_is_open) return MP4_ERR_NOT_OPEN;
    uint32_t s0 = 0, s1 = 0;
    double st = 0.0, en = 0.0;
    int32_t err = resolve_anchor_range(req_start_ms, req_end_ms,
                                       start_snap_mode, snap_end_keyframe,
                                       &s0, &s1, &st, &en);
    if (err != MP4_OK) return err;
    if (out_start_ms) *out_start_ms = (st < 0.0 ? 0.0 : st) * 1000.0;
    if (out_end_ms) *out_end_ms = (en < 0.0 ? 0.0 : en) * 1000.0;
    return MP4_OK;
}

/* Locate chunk index containing sample s */
static uint32_t find_chunk_for_sample(const Mp4Track *t, uint32_t s) {
    uint32_t lo = 0, hi = t->chunk_count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t cs = t->chunk_first_sample[mid];
        uint32_t ce = cs + t->chunk_sample_count[mid];
        if (s >= ce) lo = mid + 1;
        else if (s < cs) hi = mid;
        else return mid;
    }
    return t->chunk_count ? t->chunk_count - 1 : 0;
}

/* Output moov serializer (pass 0 computes size, pass 1 writes) */
static void write_moov(ByteWriter *w, const OutTrack *otrks, uint32_t otrk_count,
                       uint64_t movie_dur_mvhd, int use_co64) {
    size_t moov = bw_begin_box(w, FOURCC('m', 'o', 'o', 'v'));

    /* mvhd */
    {
        int v1 = (g_mvhd_creation > UINT32_MAX || g_mvhd_modification > UINT32_MAX ||
                  movie_dur_mvhd > UINT32_MAX);
        size_t b = bw_begin_box(w, FOURCC('m', 'v', 'h', 'd'));
        bw_u8(w, v1 ? 1 : 0);
        bw_u24(w, 0);
        if (v1) {
            bw_u64(w, g_mvhd_creation);
            bw_u64(w, g_mvhd_modification);
            bw_u32(w, g_mvhd_timescale);
            bw_u64(w, movie_dur_mvhd);
        } else {
            bw_u32(w, (uint32_t)g_mvhd_creation);
            bw_u32(w, (uint32_t)g_mvhd_modification);
            bw_u32(w, g_mvhd_timescale);
            bw_u32(w, (uint32_t)movie_dur_mvhd);
        }
        bw_u32(w, g_mvhd_rate);
        bw_u16(w, g_mvhd_volume);
        bw_zero(w, 10);
        bw_bytes(w, g_mvhd_matrix, 36);
        bw_zero(w, 24);
        uint32_t next_id = g_mvhd_next_track_id;
        for (uint32_t i = 0; i < otrk_count; i++) {
            if (otrks[i].src->track_id >= next_id) next_id = otrks[i].src->track_id + 1;
        }
        bw_u32(w, next_id);
        bw_end_box(w, b);
    }

    for (uint32_t ti = 0; ti < otrk_count; ti++) {
        const OutTrack *ot = &otrks[ti];
        const Mp4Track *st = ot->src;
        size_t trak = bw_begin_box(w, FOURCC('t', 'r', 'a', 'k'));

        /* tkhd */
        {
            int v1 = (st->tkhd_creation > UINT32_MAX || st->tkhd_modification > UINT32_MAX ||
                      ot->tkhd_duration > UINT32_MAX);
            size_t b = bw_begin_box(w, FOURCC('t', 'k', 'h', 'd'));
            bw_u8(w, v1 ? 1 : 0);
            bw_u24(w, st->tkhd_flags);
            if (v1) {
                bw_u64(w, st->tkhd_creation);
                bw_u64(w, st->tkhd_modification);
                bw_u32(w, st->track_id);
                bw_u32(w, 0);
                bw_u64(w, ot->tkhd_duration);
            } else {
                bw_u32(w, (uint32_t)st->tkhd_creation);
                bw_u32(w, (uint32_t)st->tkhd_modification);
                bw_u32(w, st->track_id);
                bw_u32(w, 0);
                bw_u32(w, (uint32_t)ot->tkhd_duration);
            }
            bw_zero(w, 8);
            bw_u16(w, (uint16_t)st->tkhd_layer);
            bw_u16(w, (uint16_t)st->tkhd_alt_group);
            bw_u16(w, st->tkhd_volume);
            bw_u16(w, 0);
            bw_bytes(w, st->tkhd_matrix, 36);
            bw_u32(w, st->tkhd_width);
            bw_u32(w, st->tkhd_height);
            bw_end_box(w, b);
        }

        /* edts / elst */
        if (ot->elst_count > 0) {
            int v1 = 0;
            for (uint32_t ei = 0; ei < ot->elst_count; ei++) {
                if (ot->elst[ei].seg_dur > UINT32_MAX ||
                    ot->elst[ei].media_time > INT32_MAX ||
                    ot->elst[ei].media_time < -1) {
                    v1 = 1;
                }
            }
            size_t edts = bw_begin_box(w, FOURCC('e', 'd', 't', 's'));
            size_t elst = bw_begin_box(w, FOURCC('e', 'l', 's', 't'));
            bw_u8(w, v1 ? 1 : 0);
            bw_u24(w, 0);
            bw_u32(w, ot->elst_count);
            for (uint32_t ei = 0; ei < ot->elst_count; ei++) {
                if (v1) {
                    bw_u64(w, ot->elst[ei].seg_dur);
                    bw_i64(w, ot->elst[ei].media_time);
                } else {
                    bw_u32(w, (uint32_t)ot->elst[ei].seg_dur);
                    bw_i32(w, (int32_t)ot->elst[ei].media_time);
                }
                bw_u16(w, 1); /* media_rate_integer = 1 */
                bw_u16(w, 0); /* media_rate_fraction = 0 */
            }
            bw_end_box(w, elst);
            bw_end_box(w, edts);
        }

        /* mdia */
        {
            size_t mdia = bw_begin_box(w, FOURCC('m', 'd', 'i', 'a'));

            /* mdhd */
            {
                int v1 = (st->mdhd_creation > UINT32_MAX || st->mdhd_modification > UINT32_MAX ||
                          ot->mdhd_duration > UINT32_MAX);
                size_t b = bw_begin_box(w, FOURCC('m', 'd', 'h', 'd'));
                bw_u8(w, v1 ? 1 : 0);
                bw_u24(w, 0);
                if (v1) {
                    bw_u64(w, st->mdhd_creation);
                    bw_u64(w, st->mdhd_modification);
                    bw_u32(w, st->timescale);
                    bw_u64(w, ot->mdhd_duration);
                } else {
                    bw_u32(w, (uint32_t)st->mdhd_creation);
                    bw_u32(w, (uint32_t)st->mdhd_modification);
                    bw_u32(w, st->timescale);
                    bw_u32(w, (uint32_t)ot->mdhd_duration);
                }
                bw_u16(w, st->language);
                bw_u16(w, 0);
                bw_end_box(w, b);
            }

            /* hdlr */
            {
                size_t b = bw_begin_box(w, FOURCC('h', 'd', 'l', 'r'));
                bw_bytes(w, st->hdlr_payload, st->hdlr_payload_size);
                bw_end_box(w, b);
            }

            /* minf */
            {
                size_t minf = bw_begin_box(w, FOURCC('m', 'i', 'n', 'f'));
                if (st->media_hdr_raw) {
                    bw_bytes(w, st->media_hdr_raw, st->media_hdr_raw_size);
                } else if (st->handler_type == HANDLER_VIDE) {
                    size_t vmhd = bw_begin_box(w, FOURCC('v', 'm', 'h', 'd'));
                    bw_u32(w, 1); /* flags = 1 */
                    bw_zero(w, 8);
                    bw_end_box(w, vmhd);
                } else {
                    size_t smhd = bw_begin_box(w, FOURCC('s', 'm', 'h', 'd'));
                    bw_zero(w, 8);
                    bw_end_box(w, smhd);
                }
                if (st->dinf_raw) {
                    bw_bytes(w, st->dinf_raw, st->dinf_raw_size);
                } else {
                    size_t dinf = bw_begin_box(w, FOURCC('d', 'i', 'n', 'f'));
                    size_t dref = bw_begin_box(w, FOURCC('d', 'r', 'e', 'f'));
                    bw_u32(w, 0);
                    bw_u32(w, 1);
                    size_t url = bw_begin_box(w, FOURCC('u', 'r', 'l', ' '));
                    bw_u32(w, 1); /* self-contained */
                    bw_end_box(w, url);
                    bw_end_box(w, dref);
                    bw_end_box(w, dinf);
                }

                /* stbl */
                {
                    size_t stbl = bw_begin_box(w, FOURCC('s', 't', 'b', 'l'));

                    /* stsd verbatim */
                    bw_bytes(w, st->stsd_raw, st->stsd_raw_size);

                    /* stts */
                    {
                        size_t b = bw_begin_box(w, FOURCC('s', 't', 't', 's'));
                        bw_u32(w, 0);
                        bw_u32(w, ot->stts_count);
                        for (uint32_t i = 0; i < ot->stts_count; i++) {
                            bw_u32(w, ot->stts[i].count);
                            bw_u32(w, ot->stts[i].delta);
                        }
                        bw_end_box(w, b);
                    }

                    /* ctts */
                    if (ot->has_ctts) {
                        size_t b = bw_begin_box(w, FOURCC('c', 't', 't', 's'));
                        bw_u8(w, ot->ctts_v1 ? 1 : 0);
                        bw_u24(w, 0);
                        bw_u32(w, ot->ctts_count);
                        for (uint32_t i = 0; i < ot->ctts_count; i++) {
                            bw_u32(w, ot->ctts[i].count);
                            if (ot->ctts_v1) bw_i32(w, ot->ctts[i].offset);
                            else bw_u32(w, (uint32_t)ot->ctts[i].offset);
                        }
                        bw_end_box(w, b);
                    }

                    /* stss */
                    if (ot->has_stss) {
                        size_t b = bw_begin_box(w, FOURCC('s', 't', 's', 's'));
                        bw_u32(w, 0);
                        bw_u32(w, ot->stss_count);
                        for (uint32_t i = 0; i < ot->stss_count; i++) {
                            bw_u32(w, ot->stss[i]);
                        }
                        bw_end_box(w, b);
                    }

                    /* sdtp */
                    if (st->sdtp_data && ot->s1 <= st->sdtp_count) {
                        size_t b = bw_begin_box(w, FOURCC('s', 'd', 't', 'p'));
                        bw_u32(w, 0);
                        bw_bytes(w, st->sdtp_data + ot->s0, ot->sample_count);
                        bw_end_box(w, b);
                    }

                    /* stsc */
                    {
                        size_t b = bw_begin_box(w, FOURCC('s', 't', 's', 'c'));
                        bw_u32(w, 0);
                        bw_u32(w, ot->stsc_count);
                        for (uint32_t i = 0; i < ot->stsc_count; i++) {
                            bw_u32(w, ot->stsc[i].first_chunk);
                            bw_u32(w, ot->stsc[i].samples_per_chunk);
                            bw_u32(w, ot->stsc[i].sdi);
                        }
                        bw_end_box(w, b);
                    }

                    /* stsz */
                    {
                        size_t b = bw_begin_box(w, FOURCC('s', 't', 's', 'z'));
                        bw_u32(w, 0);
                        bw_u32(w, ot->out_const_size);
                        bw_u32(w, ot->sample_count);
                        if (ot->out_const_size == 0) {
                            for (uint32_t i = ot->s0; i < ot->s1; i++) {
                                bw_u32(w, trk_sample_size(st, i));
                            }
                        }
                        bw_end_box(w, b);
                    }

                    /* stco or co64 */
                    if (use_co64) {
                        size_t b = bw_begin_box(w, FOURCC('c', 'o', '6', '4'));
                        bw_u32(w, 0);
                        bw_u32(w, ot->chunk_count);
                        for (uint32_t i = 0; i < ot->chunk_count; i++) {
                            bw_u64(w, ot->chunk_offsets[i]);
                        }
                        bw_end_box(w, b);
                    } else {
                        size_t b = bw_begin_box(w, FOURCC('s', 't', 'c', 'o'));
                        bw_u32(w, 0);
                        bw_u32(w, ot->chunk_count);
                        for (uint32_t i = 0; i < ot->chunk_count; i++) {
                            bw_u32(w, (uint32_t)ot->chunk_offsets[i]);
                        }
                        bw_end_box(w, b);
                    }

                    bw_end_box(w, stbl);
                }
                bw_end_box(w, minf);
            }
            bw_end_box(w, mdia);
        }
        bw_end_box(w, trak);
    }
    bw_end_box(w, moov);
}

/* Build output ftyp */
static int32_t build_out_ftyp(void) {
    if (g_in_ftyp && g_in_ftyp_len >= 16 &&
        r_u32(g_in_ftyp + 4) == FOURCC('f', 't', 'y', 'p') &&
        r_u32(g_in_ftyp) == g_in_ftyp_len) {
        g_out_ftyp = (uint8_t *)arena_alloc(&g_arena, g_in_ftyp_len);
        if (!g_out_ftyp) return MP4_ERR_OOM;
        memcpy(g_out_ftyp, g_in_ftyp, g_in_ftyp_len);
        g_out_ftyp_len = g_in_ftyp_len;
        return MP4_OK;
    }
    /* Standard fallback ftyp: isom / 512 / isom, iso2, mp41 */
    static const uint8_t default_ftyp[28] = {
        0, 0, 0, 28, 'f', 't', 'y', 'p',
        'i', 's', 'o', 'm',
        0, 0, 2, 0,
        'i', 's', 'o', 'm',
        'i', 's', 'o', '2',
        'm', 'p', '4', '1'
    };
    g_out_ftyp = (uint8_t *)arena_alloc(&g_arena, sizeof(default_ftyp));
    if (!g_out_ftyp) return MP4_ERR_OOM;
    memcpy(g_out_ftyp, default_ftyp, sizeof(default_ftyp));
    g_out_ftyp_len = (uint32_t)sizeof(default_ftyp);
    return MP4_OK;
}

/* Main segment builder */
MP4_EXPORT(mp4_build_segment)
int32_t mp4_build_segment(double req_start_ms, double req_end_ms,
                          int32_t start_snap_mode, int32_t snap_end_keyframe) {
    if (!g_is_open) return MP4_ERR_NOT_OPEN;

    /* Reset temporary output arena (keeps parsed session intact) */
    arena_reset_to(&g_arena, g_session_mark);
    g_out_ftyp = NULL; g_out_ftyp_len = 0;
    g_out_moov = NULL; g_out_moov_len = 0;
    g_out_mdat_hdr_len = 0;
    g_out_copy_plan = NULL; g_out_copy_count = 0;
    memset(&g_out_meta, 0, sizeof(g_out_meta));

    uint32_t a_s0 = 0, a_s1 = 0;
    double actual_start_sec = 0.0, actual_end_sec = 0.0;
    int32_t err = resolve_anchor_range(req_start_ms, req_end_ms,
                                       start_snap_mode, snap_end_keyframe,
                                       &a_s0, &a_s1,
                                       &actual_start_sec, &actual_end_sec);
    if (err != MP4_OK) return err;

    double seg_dur_sec = actual_end_sec - actual_start_sec;
    uint64_t seg_dur_mvhd = mp4_round_u64(seg_dur_sec * (double)g_mvhd_timescale);
    if (seg_dur_mvhd == 0) seg_dur_mvhd = 1;

    OutTrack *otrks = (OutTrack *)arena_calloc(&g_arena, g_track_count, sizeof(OutTrack));
    if (!otrks) return MP4_ERR_OOM;
    uint32_t otrk_count = 0;
    uint32_t total_kept_chunks = 0;

    for (uint32_t ti = 0; ti < g_track_count; ti++) {
        const Mp4Track *st = &g_tracks[ti];
        uint32_t s0 = 0, s1 = 0;

        if (ti == g_anchor_idx) {
            s0 = a_s0;
            s1 = a_s1;
        } else if (st->handler_type == HANDLER_VIDE) {
            /* Secondary video track: align to keyframe <= actual_start_sec */
            uint32_t kn = st->keyframe_count;
            uint32_t best_k = 0;
            for (uint32_t k = 0; k < kn; k++) {
                double kp = st->keyframes ? st->keyframes[k].pts_sec
                    : trk_sample_pts_sec(st, st->has_stss ? st->sync_samples[k] : k);
                if (kp <= actual_start_sec + 1e-6) best_k = k;
                else break;
            }
            s0 = st->keyframes ? st->keyframes[best_k].sample_idx
                : (st->has_stss ? st->sync_samples[best_k] : best_k);
            uint32_t last_needed = s0;
            int found = 0;
            for (uint32_t i = s0; i < st->sample_count; i++) {
                if (trk_sample_pts_sec(st, i) < actual_end_sec - 1e-6) {
                    last_needed = i; found = 1;
                }
            }
            if (!found) continue;
            s1 = last_needed + 1;
        } else {
            /* Audio track: binary search last sample with pts <= actual_start_sec + 1e-6 */
            uint32_t lo = 0, hi = st->sample_count;
            while (lo < hi) {
                uint32_t mid = lo + ((hi - lo) >> 1);
                if (trk_sample_pts_sec(st, mid) <= actual_start_sec + 1e-6) lo = mid + 1;
                else hi = mid;
            }
            s0 = (lo > 0) ? (lo - 1) : 0;
            /* Advance if s0 ends before actual_start_sec (avoids unnecessary negative trim) */
            while (s0 + 1 < st->sample_count &&
                   trk_sample_pts_sec(st, s0 + 1) <= actual_start_sec + 1e-6) {
                s0++;
            }
            /* End: first sample with pts >= actual_end_sec - 1e-6 */
            uint32_t elo = s0, ehi = st->sample_count;
            while (elo < ehi) {
                uint32_t mid = elo + ((ehi - elo) >> 1);
                if (trk_sample_pts_sec(st, mid) < actual_end_sec - 1e-6) elo = mid + 1;
                else ehi = mid;
            }
            s1 = elo;
            if (s1 <= s0) continue;
        }

        if (s1 <= s0) continue;
        uint32_t sc = s1 - s0;

        OutTrack *ot = &otrks[otrk_count++];
        ot->src = st;
        ot->s0 = s0;
        ot->s1 = s1;
        ot->sample_count = sc;
        ot->mdhd_duration = st->dts[s1] - st->dts[s0];

        /* stts RLE */
        ot->stts = (OutStts *)arena_alloc(&g_arena, (size_t)sc * sizeof(OutStts));
        if (!ot->stts) return MP4_ERR_OOM;
        uint32_t stts_n = 0;
        for (uint32_t i = s0; i < s1; i++) {
            uint64_t d64 = trk_sample_dur(st, i);
            uint32_t d = (d64 > UINT32_MAX) ? UINT32_MAX : (uint32_t)d64;
            if (stts_n > 0 && ot->stts[stts_n - 1].delta == d) {
                ot->stts[stts_n - 1].count++;
            } else {
                ot->stts[stts_n].count = 1;
                ot->stts[stts_n].delta = d;
                stts_n++;
            }
        }
        ot->stts_count = stts_n;

        /* ctts RLE + elst media_time calculation */
        int64_t cto_shift = 0;
        if (st->cto) {
            int32_t cto0 = st->cto[s0];
            if (cto0 < 0) cto_shift = -(int64_t)cto0;

            int any_nz = 0, any_neg = 0;
            ot->ctts = (OutCtts *)arena_alloc(&g_arena, (size_t)sc * sizeof(OutCtts));
            if (!ot->ctts) return MP4_ERR_OOM;
            uint32_t ctts_n = 0;
            for (uint32_t i = s0; i < s1; i++) {
                int64_t c64 = (int64_t)st->cto[i] + cto_shift;
                if (c64 > INT32_MAX) c64 = INT32_MAX;
                if (c64 < INT32_MIN) c64 = INT32_MIN;
                int32_t c = (int32_t)c64;
                if (c != 0) any_nz = 1;
                if (c < 0) any_neg = 1;
                if (ctts_n > 0 && ot->ctts[ctts_n - 1].offset == c) {
                    ot->ctts[ctts_n - 1].count++;
                } else {
                    ot->ctts[ctts_n].count = 1;
                    ot->ctts[ctts_n].offset = c;
                    ctts_n++;
                }
            }
            if (any_nz) {
                ot->has_ctts = 1;
                ot->ctts_v1 = any_neg ? 1 : 0;
                ot->ctts_count = ctts_n;
            }
        }

        /* Compute edit list (elst) for frame/sample-accurate A/V sync */
        double s0_pts_sec = trk_sample_pts_sec(st, s0);
        int64_t s0_new_pts_ticks = (int64_t)trk_sample_cto(st, s0) + cto_shift;
        if (s0_new_pts_ticks < 0) s0_new_pts_ticks = 0;

        if (ti == g_anchor_idx) {
            int64_t trim = 0;
            if (s0_pts_sec < actual_start_sec - 1e-6) {
                trim = mp4_round_i64((actual_start_sec - s0_pts_sec) * (double)st->timescale);
                if (trim < 0) trim = 0;
            }
            ot->elst_count = 1;
            ot->elst[0].seg_dur = seg_dur_mvhd;
            ot->elst[0].media_time = s0_new_pts_ticks + trim;
            ot->tkhd_duration = seg_dur_mvhd;
        } else if (s0_pts_sec < actual_start_sec - 1e-6) {
            int64_t trim = mp4_round_i64((actual_start_sec - s0_pts_sec) * (double)st->timescale);
            if (trim < 0) trim = 0;
            ot->elst_count = 1;
            ot->elst[0].seg_dur = seg_dur_mvhd;
            ot->elst[0].media_time = s0_new_pts_ticks + trim;
            ot->tkhd_duration = seg_dur_mvhd;
        } else if (s0_pts_sec > actual_start_sec + 1e-4) {
            uint64_t gap = mp4_round_u64((s0_pts_sec - actual_start_sec) * (double)g_mvhd_timescale);
            if (gap > 0 && gap < seg_dur_mvhd) {
                ot->elst_count = 2;
                ot->elst[0].seg_dur = gap;
                ot->elst[0].media_time = -1;
                ot->elst[1].seg_dur = seg_dur_mvhd - gap;
                ot->elst[1].media_time = s0_new_pts_ticks;
                ot->tkhd_duration = seg_dur_mvhd;
            } else {
                ot->elst_count = 1;
                ot->elst[0].seg_dur = seg_dur_mvhd;
                ot->elst[0].media_time = s0_new_pts_ticks;
                ot->tkhd_duration = seg_dur_mvhd;
            }
        } else {
            ot->elst_count = 1;
            ot->elst[0].seg_dur = seg_dur_mvhd;
            ot->elst[0].media_time = s0_new_pts_ticks;
            ot->tkhd_duration = seg_dur_mvhd;
        }

        /* stss */
        if (st->has_stss) {
            ot->has_stss = 1;
            ot->stss = (uint32_t *)arena_alloc(&g_arena, (size_t)sc * sizeof(uint32_t));
            if (!ot->stss) return MP4_ERR_OOM;
            uint32_t lo = 0, hi = st->sync_count;
            while (lo < hi) {
                uint32_t mid = lo + ((hi - lo) >> 1);
                if (st->sync_samples[mid] < s0) lo = mid + 1;
                else hi = mid;
            }
            uint32_t sn = 0;
            for (uint32_t i = lo; i < st->sync_count && st->sync_samples[i] < s1; i++) {
                ot->stss[sn++] = (st->sync_samples[i] - s0) + 1;
            }
            ot->stss_count = sn;
        }

        /* Constant sample size check */
        if (st->const_sample_size != 0) {
            ot->out_const_size = st->const_sample_size;
        } else {
            uint32_t first_sz = st->sample_sizes[s0];
            int uniform = (first_sz != 0);
            for (uint32_t i = s0 + 1; i < s1 && uniform; i++) {
                if (st->sample_sizes[i] != first_sz) uniform = 0;
            }
            ot->out_const_size = uniform ? first_sz : 0;
        }

        /* Count chunks covered by [s0, s1) */
        uint32_t c0 = find_chunk_for_sample(st, s0);
        uint32_t c1 = find_chunk_for_sample(st, s1 - 1);
        if (c1 < c0) return MP4_ERR_CORRUPT;
        ot->chunk_count = (c1 - c0) + 1;
        total_kept_chunks += ot->chunk_count;
    }

    if (otrk_count == 0 || total_kept_chunks == 0) return MP4_ERR_EMPTY_RANGE;

    /* Collect kept chunks across all tracks (trimming partial boundary chunks) */
    KeptChunk *chunks = (KeptChunk *)arena_alloc(&g_arena, (size_t)total_kept_chunks * sizeof(KeptChunk));
    if (!chunks) return MP4_ERR_OOM;
    uint32_t kpos = 0;

    for (uint32_t ti = 0; ti < otrk_count; ti++) {
        OutTrack *ot = &otrks[ti];
        const Mp4Track *st = ot->src;
        uint32_t c0 = find_chunk_for_sample(st, ot->s0);
        uint32_t c1 = find_chunk_for_sample(st, ot->s1 - 1);

        ot->chunk_offsets = (uint64_t *)arena_calloc(&g_arena, ot->chunk_count, sizeof(uint64_t));
        ot->stsc = (OutStsc *)arena_alloc(&g_arena, (size_t)ot->chunk_count * sizeof(OutStsc));
        if (!ot->chunk_offsets || !ot->stsc) return MP4_ERR_OOM;

        uint32_t stsc_n = 0;
        uint32_t prev_spc = 0, prev_sdi = 0;
        uint32_t local_c = 0;

        for (uint32_t c = c0; c <= c1; c++) {
            uint32_t cs = st->chunk_first_sample[c];
            uint32_t ce = cs + st->chunk_sample_count[c];
            uint32_t ks = cs > ot->s0 ? cs : ot->s0;
            uint32_t ke = ce < ot->s1 ? ce : ot->s1;
            if (ke <= ks) continue;

            uint64_t skip_bytes = 0;
            for (uint32_t j = cs; j < ks; j++) skip_bytes += trk_sample_size(st, j);
            uint64_t keep_bytes = 0;
            for (uint32_t j = ks; j < ke; j++) keep_bytes += trk_sample_size(st, j);
            if (skip_bytes > UINT64_MAX - st->chunk_offsets[c]) return MP4_ERR_CORRUPT;

            KeptChunk *kc = &chunks[kpos++];
            kc->src_offset = st->chunk_offsets[c] + skip_bytes;
            kc->length = keep_bytes;
            kc->dst_rel_offset = 0;
            kc->track_pos = ti;
            kc->local_chunk_idx = local_c;
            kc->sample_count = ke - ks;
            kc->sdi = st->chunk_sdi[c];

            if (stsc_n == 0 || kc->sample_count != prev_spc || kc->sdi != prev_sdi) {
                ot->stsc[stsc_n].first_chunk = local_c + 1;
                ot->stsc[stsc_n].samples_per_chunk = kc->sample_count;
                ot->stsc[stsc_n].sdi = kc->sdi;
                stsc_n++;
                prev_spc = kc->sample_count;
                prev_sdi = kc->sdi;
            }
            local_c++;
        }
        ot->chunk_count = local_c;
        ot->stsc_count = stsc_n;
    }

    if (kpos == 0) return MP4_ERR_EMPTY_RANGE;

    /* Sort kept chunks by source byte offset to preserve interleaving & coalesce slices */
    heapsort_kc(chunks, kpos);

    Mp4CopyRange *plan = (Mp4CopyRange *)arena_alloc(&g_arena, (size_t)kpos * sizeof(Mp4CopyRange));
    if (!plan) return MP4_ERR_OOM;
    uint32_t plan_n = 0;
    uint64_t mdat_payload = 0;

    for (uint32_t i = 0; i < kpos; i++) {
        KeptChunk *kc = &chunks[i];
        kc->dst_rel_offset = mdat_payload;
        if (kc->length > 0) {
            if (plan_n > 0 &&
                plan[plan_n - 1].src_offset + plan[plan_n - 1].length == kc->src_offset) {
                plan[plan_n - 1].length += kc->length;
            } else {
                plan[plan_n].src_offset = kc->src_offset;
                plan[plan_n].length = kc->length;
                plan_n++;
            }
            mdat_payload += kc->length;
        }
    }

    if (mdat_payload == 0) return MP4_ERR_EMPTY_RANGE;

    /* Compute movie duration from kept tracks */
    uint64_t movie_dur_mvhd = 0;
    for (uint32_t ti = 0; ti < otrk_count; ti++) {
        if (otrks[ti].tkhd_duration > movie_dur_mvhd) movie_dur_mvhd = otrks[ti].tkhd_duration;
    }

    /* Build output ftyp */
    err = build_out_ftyp();
    if (err != MP4_OK) return err;

    /* Measure moov size with stco first; switch to co64 if any chunk offset > UINT32_MAX */
    ByteWriter measure;
    memset(&measure, 0, sizeof(measure));
    write_moov(&measure, otrks, otrk_count, movie_dur_mvhd, 0);
    if (measure.overflow || measure.pos > MAX_MOOV_SIZE) return MP4_ERR_LIMIT;

    int use_co64 = 0;
    uint64_t est_end = (uint64_t)g_out_ftyp_len + (uint64_t)measure.pos + 8u + mdat_payload;
    uint32_t mdat_hdr_len = (mdat_payload + 8u > (uint64_t)UINT32_MAX) ? 16u : 8u;
    if (est_end > (uint64_t)UINT32_MAX || mdat_hdr_len == 16u) {
        use_co64 = 1;
        memset(&measure, 0, sizeof(measure));
        write_moov(&measure, otrks, otrk_count, movie_dur_mvhd, 1);
        if (measure.overflow || measure.pos > MAX_MOOV_SIZE) return MP4_ERR_LIMIT;
    }

    uint32_t moov_len = (uint32_t)measure.pos;
    uint64_t mdat_payload_abs = (uint64_t)g_out_ftyp_len + (uint64_t)moov_len + (uint64_t)mdat_hdr_len;

    /* Finalize absolute chunk offsets in each track */
    for (uint32_t i = 0; i < kpos; i++) {
        const KeptChunk *kc = &chunks[i];
        otrks[kc->track_pos].chunk_offsets[kc->local_chunk_idx] =
            mdat_payload_abs + kc->dst_rel_offset;
    }

    /* Serialize final moov */
    g_out_moov = (uint8_t *)arena_alloc(&g_arena, moov_len);
    if (!g_out_moov) return MP4_ERR_OOM;
    ByteWriter wr;
    wr.buf = g_out_moov;
    wr.cap = moov_len;
    wr.pos = 0;
    wr.overflow = 0;
    write_moov(&wr, otrks, otrk_count, movie_dur_mvhd, use_co64);
    if (wr.overflow || wr.pos != moov_len) return MP4_ERR_CORRUPT;
    g_out_moov_len = moov_len;

    /* Build mdat header */
    if (mdat_hdr_len == 16u) {
        w_u32(g_out_mdat_hdr + 0, 1u);
        w_u32(g_out_mdat_hdr + 4, FOURCC('m', 'd', 'a', 't'));
        w_u64(g_out_mdat_hdr + 8, mdat_payload + 16u);
    } else {
        w_u32(g_out_mdat_hdr + 0, (uint32_t)(mdat_payload + 8u));
        w_u32(g_out_mdat_hdr + 4, FOURCC('m', 'd', 'a', 't'));
    }
    g_out_mdat_hdr_len = mdat_hdr_len;

    g_out_copy_plan = plan;
    g_out_copy_count = plan_n;
    g_out_meta.actual_start_ms = (actual_start_sec < 0.0 ? 0.0 : actual_start_sec) * 1000.0;
    g_out_meta.actual_end_ms = (actual_end_sec < 0.0 ? 0.0 : actual_end_sec) * 1000.0;
    g_out_meta.mdat_payload_size = mdat_payload;
    g_out_meta.output_size = mdat_payload_abs + mdat_payload;
    return MP4_OK;
}

/* Output accessors */
MP4_EXPORT(mp4_get_ftyp_ptr)
const uint8_t *mp4_get_ftyp_ptr(void) { return g_out_ftyp; }

MP4_EXPORT(mp4_get_ftyp_len)
uint32_t mp4_get_ftyp_len(void) { return g_out_ftyp_len; }

MP4_EXPORT(mp4_get_moov_ptr)
const uint8_t *mp4_get_moov_ptr(void) { return g_out_moov; }

MP4_EXPORT(mp4_get_moov_len)
uint32_t mp4_get_moov_len(void) { return g_out_moov_len; }

MP4_EXPORT(mp4_get_mdat_hdr_ptr)
const uint8_t *mp4_get_mdat_hdr_ptr(void) { return g_out_mdat_hdr; }

MP4_EXPORT(mp4_get_mdat_hdr_len)
uint32_t mp4_get_mdat_hdr_len(void) { return g_out_mdat_hdr_len; }

MP4_EXPORT(mp4_get_copy_plan_ptr)
const Mp4CopyRange *mp4_get_copy_plan_ptr(void) { return g_out_copy_plan; }

MP4_EXPORT(mp4_get_copy_plan_count)
uint32_t mp4_get_copy_plan_count(void) { return g_out_copy_count; }

MP4_EXPORT(mp4_get_segment_meta)
int32_t mp4_get_segment_meta(Mp4SegmentMeta *out) {
    if (!out || !g_out_moov) return MP4_ERR_NOT_OPEN;
    *out = g_out_meta;
    return MP4_OK;
}
