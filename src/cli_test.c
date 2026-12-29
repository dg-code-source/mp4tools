#define _FILE_OFFSET_BITS 64
#include "mp4split.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t read_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint64_t read_u64be(const uint8_t *p) {
    return ((uint64_t)read_u32be(p) << 32) | (uint64_t)read_u32be(p + 4);
}

static void fourcc_str(uint32_t cc, char out[5]) {
    out[0] = (char)((cc >> 24) & 0xFF);
    out[1] = (char)((cc >> 16) & 0xFF);
    out[2] = (char)((cc >> 8) & 0xFF);
    out[3] = (char)(cc & 0xFF);
    out[4] = '\0';
}

static int copy_range(FILE *in, FILE *out, uint64_t offset, uint64_t length) {
    uint8_t buf[65536];
    if (fseeko(in, (off_t)offset, SEEK_SET) != 0) return -1;
    uint64_t rem = length;
    while (rem > 0) {
        size_t chunk = rem > sizeof(buf) ? sizeof(buf) : (size_t)rem;
        if (fread(buf, 1, chunk, in) != chunk) return -1;
        if (fwrite(buf, 1, chunk, out) != chunk) return -1;
        rem -= chunk;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage:\n"
                        "  %s info <input.mp4>\n"
                        "  %s split <input.mp4> <output.mp4> <start_ms> <end_ms> [snap_mode=0] [snap_end=0]\n",
                argv[0], argv[0]);
        return 1;
    }

    const char *mode = argv[1];
    const char *in_path = argv[2];
    FILE *in = fopen(in_path, "rb");
    if (!in) { perror("fopen input"); return 1; }

    fseeko(in, 0, SEEK_END);
    uint64_t file_size = (uint64_t)ftello(in);
    fseeko(in, 0, SEEK_SET);

    uint8_t *ftyp_buf = NULL;
    uint32_t ftyp_len = 0;
    uint8_t *moov_buf = NULL;
    uint32_t moov_len = 0;
    int saw_moof = 0;

    uint64_t pos = 0;
    while (pos + 8 <= file_size) {
        uint8_t hdr[16];
        size_t to_read = (file_size - pos >= 16) ? 16 : 8;
        if (fseeko(in, (off_t)pos, SEEK_SET) != 0) break;
        if (fread(hdr, 1, to_read, in) != to_read) break;
        uint64_t bsz = read_u32be(hdr);
        uint32_t btype = read_u32be(hdr + 4);
        if (bsz == 1) {
            if (to_read < 16) { fprintf(stderr, "Truncated extended box header\n"); fclose(in); return 2; }
            bsz = read_u64be(hdr + 8);
            if (bsz < 16) { fprintf(stderr, "Invalid extended box size\n"); fclose(in); return 2; }
        } else if (bsz == 0) {
            bsz = file_size - pos;
        } else if (bsz < 8) {
            fprintf(stderr, "Invalid box size\n"); fclose(in); return 2;
        }
        if (bsz > file_size - pos) {
            fprintf(stderr, "Box extends past EOF\n"); fclose(in); return 2;
        }

        if (btype == 0x66747970u && bsz <= 65536u && !ftyp_buf) { /* ftyp */
            ftyp_len = (uint32_t)bsz;
            ftyp_buf = (uint8_t *)malloc(ftyp_len);
            fseeko(in, (off_t)pos, SEEK_SET);
            if (!ftyp_buf || fread(ftyp_buf, 1, ftyp_len, in) != ftyp_len) {
                fprintf(stderr, "Failed reading ftyp\n"); fclose(in); free(ftyp_buf); free(moov_buf); return 2;
            }
        } else if (btype == 0x6d6f6f76u) { /* moov */
            if (bsz > 256u * 1024u * 1024u) {
                fprintf(stderr, "moov too large\n"); fclose(in); free(ftyp_buf); free(moov_buf); return 2;
            }
            moov_len = (uint32_t)bsz;
            moov_buf = (uint8_t *)malloc(moov_len);
            fseeko(in, (off_t)pos, SEEK_SET);
            if (!moov_buf || fread(moov_buf, 1, moov_len, in) != moov_len) {
                fprintf(stderr, "Failed reading moov\n"); fclose(in); free(ftyp_buf); free(moov_buf); return 2;
            }
        } else if (btype == 0x6d6f6f66u) { /* moof */
            saw_moof = 1;
        }
        pos += bsz;
    }

    if (!moov_buf) {
        fprintf(stderr, "No moov box found%s\n", saw_moof ? " (fragmented)" : "");
        free(ftyp_buf); fclose(in);
        return 3;
    }

    int32_t err = mp4_open_buf(ftyp_buf, ftyp_len, moov_buf, moov_len);
    free(ftyp_buf);
    free(moov_buf);
    if (err != MP4_OK) {
        fprintf(stderr, "mp4_open failed: %d (%s)\n", err, mp4_strerror(err));
        mp4_reset(); fclose(in);
        return 4;
    }

    if (strcmp(mode, "info") == 0) {
        printf("duration_ms=%.3f timescale=%u tracks=%u anchor=%u keyframes=%u\n",
               mp4_get_duration_ms(), mp4_get_timescale(), mp4_get_track_count(),
               mp4_get_anchor_track(), mp4_get_keyframe_count());
        for (uint32_t i = 0; i < mp4_get_track_count(); i++) {
            Mp4TrackInfo ti;
            mp4_get_track_info(i, &ti);
            char h[5], c[5];
            fourcc_str(ti.handler_type, h);
            fourcc_str(ti.codec_fourcc, c);
            printf("  track[%u]: id=%u handler=%s codec=%s %ux%u rot=%u ts=%u samples=%u kf=%u dur=%.3fms anchor=%u\n",
                   i, ti.track_id, h, c, ti.width_px, ti.height_px, ti.rotation_deg,
                   ti.timescale, ti.sample_count, ti.keyframe_count, ti.duration_ms, ti.is_anchor);
        }
        mp4_reset(); fclose(in);
        return 0;
    }

    if (strcmp(mode, "split") == 0) {
        if (argc < 6) {
            fprintf(stderr, "split needs <in> <out> <start_ms> <end_ms> [snap_mode] [snap_end]\n");
            mp4_reset(); fclose(in); return 1;
        }
        const char *out_path = argv[3];
        double start_ms = atof(argv[4]);
        double end_ms = atof(argv[5]);
        int32_t snap_mode = (argc >= 7) ? atoi(argv[6]) : 0;
        int32_t snap_end = (argc >= 8) ? atoi(argv[7]) : 0;

        err = mp4_build_segment(start_ms, end_ms, snap_mode, snap_end);
        if (err != MP4_OK) {
            fprintf(stderr, "mp4_build_segment failed: %d (%s)\n", err, mp4_strerror(err));
            mp4_reset(); fclose(in); return 5;
        }

        Mp4SegmentMeta meta;
        mp4_get_segment_meta(&meta);
        FILE *out = fopen(out_path, "wb");
        if (!out) { perror("fopen output"); mp4_reset(); fclose(in); return 6; }

        if (fwrite(mp4_get_ftyp_ptr(), 1, mp4_get_ftyp_len(), out) != mp4_get_ftyp_len() ||
            fwrite(mp4_get_moov_ptr(), 1, mp4_get_moov_len(), out) != mp4_get_moov_len() ||
            fwrite(mp4_get_mdat_hdr_ptr(), 1, mp4_get_mdat_hdr_len(), out) != mp4_get_mdat_hdr_len()) {
            fprintf(stderr, "Failed writing headers\n");
            fclose(out); mp4_reset(); fclose(in); return 7;
        }

        uint32_t plan_n = mp4_get_copy_plan_count();
        const Mp4CopyRange *plan = mp4_get_copy_plan_ptr();
        for (uint32_t i = 0; i < plan_n; i++) {
            if (plan[i].src_offset > file_size || plan[i].length > file_size - plan[i].src_offset) {
                fprintf(stderr, "Copy range out of bounds: off=%llu len=%llu file=%llu\n",
                        (unsigned long long)plan[i].src_offset,
                        (unsigned long long)plan[i].length,
                        (unsigned long long)file_size);
                fclose(out); mp4_reset(); fclose(in); return 8;
            }
            if (copy_range(in, out, plan[i].src_offset, plan[i].length) != 0) {
                fprintf(stderr, "Failed copying range %u\n", i);
                fclose(out); mp4_reset(); fclose(in); return 9;
            }
        }
        fclose(out);
        printf("wrote %s: actual=[%.3fms, %.3fms] dur=%.3fms bytes=%llu copy_ranges=%u moov=%u\n",
               out_path, meta.actual_start_ms, meta.actual_end_ms,
               meta.actual_end_ms - meta.actual_start_ms,
               (unsigned long long)meta.output_size, plan_n, mp4_get_moov_len());
        mp4_reset(); fclose(in);
        return 0;
    }

    fprintf(stderr, "Unknown mode: %s\n", mode);
    mp4_reset(); fclose(in);
    return 1;
}
