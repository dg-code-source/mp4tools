#define _FILE_OFFSET_BITS 64
#include <jni.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp4split.h"

static char g_last_err[256] = "OK";

static void set_err(const char *msg) {
    if (!msg) msg = "Unknown error";
    size_t n = strlen(msg);
    if (n >= sizeof(g_last_err)) n = sizeof(g_last_err) - 1;
    memcpy(g_last_err, msg, n);
    g_last_err[n] = '\0';
}

static uint32_t read_u32be(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint64_t read_u64be(const uint8_t *p) {
    return ((uint64_t)read_u32be(p) << 32) | (uint64_t)read_u32be(p + 4);
}

static void fourcc_to_str(uint32_t cc, char out[5]) {
    out[0] = (char)((cc >> 24) & 0xFF);
    out[1] = (char)((cc >> 16) & 0xFF);
    out[2] = (char)((cc >> 8) & 0xFF);
    out[3] = (char)(cc & 0xFF);
    out[4] = '\0';
}

static int copy_file_range(FILE *in, FILE *out, uint64_t offset, uint64_t length) {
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

static int32_t open_mp4_path(const char *path) {
    FILE *in = fopen(path, "rb");
    if (!in) {
        set_err("Could not open input MP4 file.");
        return -100;
    }

    if (fseeko(in, 0, SEEK_END) != 0) {
        fclose(in);
        set_err("Could not determine file size.");
        return -101;
    }
    off_t end_off = ftello(in);
    if (end_off < 16) {
        fclose(in);
        set_err("File is too small to be a valid MP4.");
        return -102;
    }
    uint64_t file_size = (uint64_t)end_off;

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
            if (to_read < 16) {
                free(ftyp_buf); free(moov_buf); fclose(in);
                set_err("Truncated 64-bit MP4 box header.");
                return MP4_ERR_CORRUPT;
            }
            bsz = read_u64be(hdr + 8);
            if (bsz < 16) {
                free(ftyp_buf); free(moov_buf); fclose(in);
                set_err("Invalid 64-bit MP4 box size.");
                return MP4_ERR_CORRUPT;
            }
        } else if (bsz == 0) {
            bsz = file_size - pos;
        } else if (bsz < 8) {
            free(ftyp_buf); free(moov_buf); fclose(in);
            set_err("Invalid MP4 box size.");
            return MP4_ERR_CORRUPT;
        }
        if (bsz > file_size - pos) {
            free(ftyp_buf); free(moov_buf); fclose(in);
            set_err("MP4 box extends past end of file.");
            return MP4_ERR_CORRUPT;
        }

        if (btype == 0x66747970u && !ftyp_buf && bsz <= 65536u) {
            ftyp_len = (uint32_t)bsz;
            ftyp_buf = (uint8_t *)malloc(ftyp_len);
            if (!ftyp_buf || fseeko(in, (off_t)pos, SEEK_SET) != 0 ||
                fread(ftyp_buf, 1, ftyp_len, in) != ftyp_len) {
                free(ftyp_buf); free(moov_buf); fclose(in);
                set_err("Failed reading ftyp box.");
                return MP4_ERR_CORRUPT;
            }
        } else if (btype == 0x6d6f6f76u && !moov_buf) {
            if (bsz > 256u * 1024u * 1024u) {
                free(ftyp_buf); fclose(in);
                set_err("MP4 moov metadata exceeds 256 MB limit.");
                return MP4_ERR_LIMIT;
            }
            moov_len = (uint32_t)bsz;
            moov_buf = (uint8_t *)malloc(moov_len);
            if (!moov_buf || fseeko(in, (off_t)pos, SEEK_SET) != 0 ||
                fread(moov_buf, 1, moov_len, in) != moov_len) {
                free(ftyp_buf); free(moov_buf); fclose(in);
                set_err("Failed reading moov metadata.");
                return MP4_ERR_CORRUPT;
            }
        } else if (btype == 0x6d6f6f66u) {
            saw_moof = 1;
        }
        pos += bsz;
    }
    fclose(in);

    if (!moov_buf) {
        free(ftyp_buf);
        if (saw_moof) {
            set_err("Fragmented MP4 (moof) is not supported yet. Use standard MP4.");
            return MP4_ERR_FRAGMENTED;
        }
        set_err("No MP4 moov box found. Make sure this is a valid MP4/M4A/MOV file.");
        return MP4_ERR_CORRUPT;
    }

    int32_t rc = mp4_open_buf(ftyp_buf, ftyp_len, moov_buf, moov_len);
    free(ftyp_buf);
    free(moov_buf);
    if (rc != MP4_OK) {
        set_err(mp4_strerror(rc));
        mp4_reset();
    } else {
        set_err("OK");
    }
    return rc;
}

static int find_primary_video(Mp4TrackInfo *out) {
    uint32_t count = mp4_get_track_count();
    uint32_t anchor = mp4_get_anchor_track();
    Mp4TrackInfo ti;
    if (anchor < count && mp4_get_track_info(anchor, &ti) == MP4_OK &&
        ti.handler_type == 0x76696465u) {
        *out = ti;
        return 1;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (mp4_get_track_info(i, &ti) == MP4_OK && ti.handler_type == 0x76696465u) {
            *out = ti;
            return 1;
        }
    }
    return 0;
}

JNIEXPORT jint JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeOpen(
        JNIEnv *env, jobject thiz, jstring jpath) {
    (void)thiz;
    if (!jpath) {
        set_err("Null input path.");
        return MP4_ERR_INVALID_ARG;
    }
    const char *path = (*env)->GetStringUTFChars(env, jpath, NULL);
    if (!path) {
        set_err("Out of memory reading path.");
        return MP4_ERR_OOM;
    }
    int32_t rc = open_mp4_path(path);
    (*env)->ReleaseStringUTFChars(env, jpath, path);
    return (jint)rc;
}

JNIEXPORT void JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeClose(
        JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    mp4_reset();
    set_err("OK");
}

JNIEXPORT jstring JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeGetLastError(
        JNIEnv *env, jobject thiz) {
    (void)thiz;
    return (*env)->NewStringUTF(env, g_last_err);
}

JNIEXPORT jdouble JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeGetDurationMs(
        JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return (jdouble)mp4_get_duration_ms();
}

JNIEXPORT jboolean JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeHasVideo(
        JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    Mp4TrackInfo vi;
    return find_primary_video(&vi) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeGetSummary(
        JNIEnv *env, jobject thiz) {
    (void)thiz;
    char buf[256];
    Mp4TrackInfo vi;
    int has_v = find_primary_video(&vi);
    uint32_t count = mp4_get_track_count();
    char acodec[5] = "";
    for (uint32_t i = 0; i < count; i++) {
        Mp4TrackInfo ti;
        if (mp4_get_track_info(i, &ti) == MP4_OK && ti.handler_type == 0x736f756eu) {
            fourcc_to_str(ti.codec_fourcc, acodec);
            break;
        }
    }
    if (has_v) {
        char vcodec[5];
        fourcc_to_str(vi.codec_fourcc, vcodec);
        double fps = vi.duration_ms > 0.0 ? ((double)vi.sample_count * 1000.0 / vi.duration_ms) : 0.0;
        if (acodec[0] && vi.rotation_deg != 0) {
            snprintf(buf, sizeof(buf), "%ux%u (%u°) • %s+%s • %.1f fps • %u KF",
                     vi.width_px, vi.height_px, vi.rotation_deg, vcodec, acodec, fps,
                     mp4_get_keyframe_count());
        } else if (acodec[0]) {
            snprintf(buf, sizeof(buf), "%ux%u • %s+%s • %.1f fps • %u KF",
                     vi.width_px, vi.height_px, vcodec, acodec, fps, mp4_get_keyframe_count());
        } else {
            snprintf(buf, sizeof(buf), "%ux%u • %s (video-only) • %.1f fps • %u KF",
                     vi.width_px, vi.height_px, vcodec, fps, mp4_get_keyframe_count());
        }
    } else if (acodec[0]) {
        snprintf(buf, sizeof(buf), "Audio-only • %s", acodec);
    } else {
        snprintf(buf, sizeof(buf), "MP4 • %u track(s)", count);
    }
    return (*env)->NewStringUTF(env, buf);
}

JNIEXPORT jdoubleArray JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeGetKeyframesMs(
        JNIEnv *env, jobject thiz) {
    (void)thiz;
    uint32_t n = mp4_get_keyframe_count();
    jdoubleArray arr = (*env)->NewDoubleArray(env, (jsize)n);
    if (!arr || n == 0) return arr;
    jdouble *tmp = (jdouble *)malloc((size_t)n * sizeof(jdouble));
    if (!tmp) return NULL;
    for (uint32_t i = 0; i < n; i++) {
        tmp[i] = (jdouble)mp4_get_keyframe_time_ms(i);
    }
    (*env)->SetDoubleArrayRegion(env, arr, 0, (jsize)n, tmp);
    free(tmp);
    return arr;
}

JNIEXPORT jdouble JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeFindKeyframeMs(
        JNIEnv *env, jobject thiz, jdouble target_ms, jint snap_mode) {
    (void)env; (void)thiz;
    return (jdouble)mp4_find_keyframe_ms((double)target_ms, (int32_t)snap_mode);
}

JNIEXPORT jdoubleArray JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeResolveRange(
        JNIEnv *env, jobject thiz, jdouble req_start_ms, jdouble req_end_ms,
        jint start_snap_mode, jboolean snap_end_kf) {
    (void)thiz;
    double out_s = 0.0, out_e = 0.0;
    int32_t rc = mp4_resolve_range((double)req_start_ms, (double)req_end_ms,
                                   (int32_t)start_snap_mode, snap_end_kf ? 1 : 0,
                                   &out_s, &out_e);
    if (rc != MP4_OK) {
        set_err(mp4_strerror(rc));
        return NULL;
    }
    jdouble vals[2] = { out_s, out_e };
    jdoubleArray arr = (*env)->NewDoubleArray(env, 2);
    if (arr) (*env)->SetDoubleArrayRegion(env, arr, 0, 2, vals);
    return arr;
}

JNIEXPORT jdoubleArray JNICALL
Java_io_github_dgcodesource_mp4splitter_Mp4SplitNative_nativeSplitToFile(
        JNIEnv *env, jobject thiz, jstring jin_path, jstring jout_path,
        jdouble req_start_ms, jdouble req_end_ms,
        jint start_snap_mode, jboolean snap_end_kf) {
    (void)thiz;
    if (!jin_path || !jout_path) {
        set_err("Invalid input or output path.");
        return NULL;
    }

    int32_t rc = mp4_build_segment((double)req_start_ms, (double)req_end_ms,
                                   (int32_t)start_snap_mode, snap_end_kf ? 1 : 0);
    if (rc != MP4_OK) {
        set_err(mp4_strerror(rc));
        return NULL;
    }

    const char *in_path = (*env)->GetStringUTFChars(env, jin_path, NULL);
    const char *out_path = (*env)->GetStringUTFChars(env, jout_path, NULL);
    if (!in_path || !out_path) {
        if (in_path) (*env)->ReleaseStringUTFChars(env, jin_path, in_path);
        if (out_path) (*env)->ReleaseStringUTFChars(env, jout_path, out_path);
        set_err("Out of memory reading paths.");
        return NULL;
    }

    FILE *in = fopen(in_path, "rb");
    FILE *out = in ? fopen(out_path, "wb") : NULL;
    if (!in || !out) {
        if (in) fclose(in);
        if (out) fclose(out);
        (*env)->ReleaseStringUTFChars(env, jin_path, in_path);
        (*env)->ReleaseStringUTFChars(env, jout_path, out_path);
        set_err("Failed opening input or output MP4 file.");
        return NULL;
    }

    fseeko(in, 0, SEEK_END);
    uint64_t file_size = (uint64_t)ftello(in);

    int ok = 1;
    if (fwrite(mp4_get_ftyp_ptr(), 1, mp4_get_ftyp_len(), out) != mp4_get_ftyp_len() ||
        fwrite(mp4_get_moov_ptr(), 1, mp4_get_moov_len(), out) != mp4_get_moov_len() ||
        fwrite(mp4_get_mdat_hdr_ptr(), 1, mp4_get_mdat_hdr_len(), out) != mp4_get_mdat_hdr_len()) {
        set_err("Failed writing MP4 headers.");
        ok = 0;
    }

    if (ok) {
        uint32_t plan_n = mp4_get_copy_plan_count();
        const Mp4CopyRange *plan = mp4_get_copy_plan_ptr();
        for (uint32_t i = 0; i < plan_n; i++) {
            if (plan[i].src_offset > file_size || plan[i].length > file_size - plan[i].src_offset) {
                set_err("Source media offset out of bounds.");
                ok = 0;
                break;
            }
            if (copy_file_range(in, out, plan[i].src_offset, plan[i].length) != 0) {
                set_err("I/O error while copying MP4 media bytes.");
                ok = 0;
                break;
            }
        }
    }

    if (fclose(out) != 0 && ok) {
        set_err("Failed flushing output MP4 file.");
        ok = 0;
    }
    fclose(in);
    (*env)->ReleaseStringUTFChars(env, jin_path, in_path);
    (*env)->ReleaseStringUTFChars(env, jout_path, out_path);

    if (!ok) {
        return NULL;
    }

    Mp4SegmentMeta meta;
    mp4_get_segment_meta(&meta);
    set_err("OK");
    jdouble vals[3] = { meta.actual_start_ms, meta.actual_end_ms, (double)meta.output_size };
    jdoubleArray arr = (*env)->NewDoubleArray(env, 3);
    if (arr) (*env)->SetDoubleArrayRegion(env, arr, 0, 3, vals);
    return arr;
}
