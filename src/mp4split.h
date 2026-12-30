#ifndef MP4SPLIT_H
#define MP4SPLIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__wasm__)
#define MP4_EXPORT(name) __attribute__((export_name(#name)))
#else
#define MP4_EXPORT(name)
#endif

/* Error codes */
#define MP4_OK                 0
#define MP4_ERR_INVALID_ARG   -1
#define MP4_ERR_OOM           -2
#define MP4_ERR_CORRUPT       -3
#define MP4_ERR_UNSUPPORTED   -4
#define MP4_ERR_FRAGMENTED    -5
#define MP4_ERR_NO_TRACKS     -6
#define MP4_ERR_EMPTY_RANGE   -7
#define MP4_ERR_NOT_OPEN      -8
#define MP4_ERR_LIMIT         -9

/* Keyframe snap modes */
#define MP4_SNAP_FLOOR         0  /* last keyframe <= target */
#define MP4_SNAP_NEAREST       1  /* closest keyframe to target */
#define MP4_SNAP_CEIL          2  /* first keyframe >= target */
#define MP4_SNAP_EXACT         3  /* arbitrary timestamp via elst edit list (no re-encode) */

/* Track info returned to caller (packed 48 bytes, little-endian on wasm32) */
typedef struct {
    uint32_t track_id;
    uint32_t handler_type;     /* 'vide', 'soun', ... as big-endian 4CC int */
    uint32_t codec_fourcc;     /* 'avc1', 'hvc1', 'mp4a', ... as big-endian 4CC int */
    uint32_t timescale;
    uint32_t width_px;         /* integer pixels (from tkhd fixed 16.16) */
    uint32_t height_px;
    uint32_t sample_count;
    uint32_t keyframe_count;
    uint32_t rotation_deg;     /* 0, 90, 180, 270 from tkhd matrix */
    uint32_t is_anchor;        /* 1 if primary anchor track */
    double   duration_ms;
} Mp4TrackInfo;

/* Copy-plan range pointing into the original input MP4 file (16 bytes) */
typedef struct {
    uint64_t src_offset;
    uint64_t length;
} Mp4CopyRange;

/* Segment build summary (32 bytes) */
typedef struct {
    double   actual_start_ms;
    double   actual_end_ms;
    uint64_t output_size;      /* total bytes: ftyp + moov + mdat_hdr + mdat_payload */
    uint64_t mdat_payload_size;
} Mp4SegmentMeta;

/* Lifecycle / input staging */
void     mp4_reset(void);
uint8_t *mp4_alloc_ftyp(uint32_t size);
uint8_t *mp4_alloc_moov(uint32_t size);
uint8_t *mp4_get_scratch_ptr(void); /* 256-byte static aligned buffer for out-structs */
int32_t  mp4_open(void);
int32_t  mp4_open_buf(const uint8_t *ftyp_data, uint32_t ftyp_size,
                      const uint8_t *moov_data, uint32_t moov_size);

/* Error reporting */
const char *mp4_strerror(int32_t err);

/* Inspection */
double   mp4_get_duration_ms(void);
uint32_t mp4_get_timescale(void);
uint32_t mp4_get_track_count(void);
int32_t  mp4_get_track_info(uint32_t idx, Mp4TrackInfo *out);
uint32_t mp4_get_anchor_track(void);
uint32_t mp4_get_keyframe_count(void);
double   mp4_get_keyframe_time_ms(uint32_t idx);
double   mp4_find_keyframe_ms(double target_ms, int32_t snap_mode);
uint32_t mp4_has_fragmented_hint(void);

/* Segment building (faststart: ftyp + moov + mdat_hdr + coalesced copy ranges) */
int32_t  mp4_build_segment(double req_start_ms, double req_end_ms,
                           int32_t start_snap_mode, int32_t snap_end_keyframe);

/* Accessors for last built segment */
const uint8_t      *mp4_get_ftyp_ptr(void);
uint32_t            mp4_get_ftyp_len(void);
const uint8_t      *mp4_get_moov_ptr(void);
uint32_t            mp4_get_moov_len(void);
const uint8_t      *mp4_get_mdat_hdr_ptr(void);
uint32_t            mp4_get_mdat_hdr_len(void);
const Mp4CopyRange *mp4_get_copy_plan_ptr(void);
uint32_t            mp4_get_copy_plan_count(void);
int32_t             mp4_get_segment_meta(Mp4SegmentMeta *out);

/* Preview resolved start/end without serializing moov (fast UI update) */
int32_t  mp4_resolve_range(double req_start_ms, double req_end_ms,
                           int32_t start_snap_mode, int32_t snap_end_keyframe,
                           double *out_start_ms, double *out_end_ms);

#ifdef __cplusplus
}
#endif

#endif /* MP4SPLIT_H */
