// Zero-copy WebAssembly wrapper for mp4split.wasm
// Only top-level box headers and the moov box are read into memory;
// mdat video/audio bytes stay in the original File/Blob via Blob.slice().

const MAX_MOOV_BYTES = 256 * 1024 * 1024;
const MAX_FTYP_BYTES = 64 * 1024;

export const SNAP_FLOOR = 0;
export const SNAP_NEAREST = 1;
export const SNAP_CEIL = 2;
export const SNAP_EXACT = 3;

function fourccToString(cc) {
  return String.fromCharCode(
    (cc >>> 24) & 0xff,
    (cc >>> 16) & 0xff,
    (cc >>> 8) & 0xff,
    cc & 0xff
  );
}

function readAscii(view, offset, len) {
  let s = '';
  for (let i = 0; i < len; i++) {
    s += String.fromCharCode(view.getUint8(offset + i));
  }
  return s;
}

function readU64BE(view, offset) {
  const hi = view.getUint32(offset, false);
  const lo = view.getUint32(offset + 4, false);
  return hi * 4294967296 + lo;
}

async function readRangeBytes(file, start, end) {
  const buf = await file.slice(start, end).arrayBuffer();
  return new Uint8Array(buf);
}

function readCString(memBytes, ptr) {
  if (!ptr) return '';
  let end = ptr;
  while (end < memBytes.length && memBytes[end] !== 0) end++;
  return new TextDecoder().decode(memBytes.subarray(ptr, end));
}

export async function scanTopLevelBoxes(file) {
  const size = file.size;
  let pos = 0;
  let ftypRange = null;
  let moovRange = null;
  let sawMoof = false;

  while (pos + 8 <= size) {
    const toRead = Math.min(16, size - pos);
    const hdrBytes = await readRangeBytes(file, pos, pos + toRead);
    if (hdrBytes.byteLength < 8) break;
    const view = new DataView(hdrBytes.buffer, hdrBytes.byteOffset, hdrBytes.byteLength);

    let boxSize = view.getUint32(0, false);
    const type = readAscii(view, 4, 4);
    let hdrSize = 8;

    if (boxSize === 1) {
      if (hdrBytes.byteLength < 16) {
        throw new Error('Truncated 64-bit MP4 box header.');
      }
      boxSize = readU64BE(view, 8);
      hdrSize = 16;
      if (boxSize < 16) throw new Error('Invalid extended MP4 box size.');
    } else if (boxSize === 0) {
      boxSize = size - pos;
    } else if (boxSize < 8) {
      throw new Error(`Invalid MP4 box size (${boxSize}) at offset ${pos}.`);
    }

    if (pos + boxSize > size) {
      throw new Error(`MP4 box "${type}" extends past end of file.`);
    }

    if (type === 'ftyp' && !ftypRange && boxSize <= MAX_FTYP_BYTES) {
      ftypRange = { offset: pos, size: boxSize, hdrSize };
    } else if (type === 'moov' && !moovRange) {
      if (boxSize > MAX_MOOV_BYTES) {
        throw new Error(`MP4 metadata (moov) is too large (${Math.round(boxSize / 1048576)} MB).`);
      }
      moovRange = { offset: pos, size: boxSize, hdrSize };
    } else if (type === 'moof') {
      sawMoof = true;
    }

    pos += boxSize;
  }

  return { ftypRange, moovRange, sawMoof };
}

export class Mp4Splitter {
  constructor(instance) {
    this._instance = instance;
    this._ex = instance.exports;
    this._file = null;
    this._info = null;
  }

  static async load(wasmUrl = new URL('./mp4split.wasm', import.meta.url)) {
    const resp = await fetch(wasmUrl);
    if (!resp.ok) {
      throw new Error(`Failed to load WASM engine (${resp.status} ${resp.statusText}).`);
    }
    let result;
    if (WebAssembly.instantiateStreaming) {
      try {
        result = await WebAssembly.instantiateStreaming(resp.clone(), {});
      } catch {
        const bytes = await resp.arrayBuffer();
        result = await WebAssembly.instantiate(bytes, {});
      }
    } else {
      const bytes = await resp.arrayBuffer();
      result = await WebAssembly.instantiate(bytes, {});
    }
    return new Mp4Splitter(result.instance);
  }

  static fromBytes(wasmBytes) {
    const mod = new WebAssembly.Module(wasmBytes);
    const inst = new WebAssembly.Instance(mod, {});
    return new Mp4Splitter(inst);
  }

  _memU8() {
    return new Uint8Array(this._ex.memory.buffer);
  }

  _memView() {
    return new DataView(this._ex.memory.buffer);
  }

  _errMessage(code) {
    const ptr = this._ex.mp4_strerror(code);
    return readCString(this._memU8(), ptr) || `Error ${code}`;
  }

  close() {
    this._ex.mp4_reset();
    this._file = null;
    this._info = null;
  }

  async open(file) {
    if (!file || typeof file.slice !== 'function' || typeof file.size !== 'number') {
      throw new Error('Invalid file object.');
    }
    if (file.size < 16) {
      throw new Error('File is too small to be a valid MP4.');
    }

    const { ftypRange, moovRange, sawMoof } = await scanTopLevelBoxes(file);
    if (!moovRange) {
      if (sawMoof) {
        throw new Error('Fragmented MP4 (moof) is not supported yet. Please remux as standard MP4.');
      }
      throw new Error('No MP4 "moov" box found. Make sure this is a valid MP4/M4A/MOV file.');
    }

    const ftypBytes = ftypRange
      ? await readRangeBytes(file, ftypRange.offset, ftypRange.offset + ftypRange.size)
      : null;
    const moovBytes = await readRangeBytes(
      file,
      moovRange.offset,
      moovRange.offset + moovRange.size
    );

    this._ex.mp4_reset();

    if (ftypBytes && ftypBytes.byteLength > 0) {
      const fPtr = this._ex.mp4_alloc_ftyp(ftypBytes.byteLength);
      if (!fPtr) throw new Error('Out of WASM memory while staging ftyp.');
      this._memU8().set(ftypBytes, fPtr);
    }

    const mPtr = this._ex.mp4_alloc_moov(moovBytes.byteLength);
    if (!mPtr) throw new Error('Out of WASM memory while staging moov.');
    this._memU8().set(moovBytes, mPtr);

    const rc = this._ex.mp4_open();
    if (rc !== 0) {
      const msg = this._errMessage(rc);
      this._ex.mp4_reset();
      throw new Error(msg);
    }

    this._file = file;
    this._info = this._readInfo(moovBytes.byteLength, moovRange.offset, sawMoof);
    return this._info;
  }

  _readInfo(moovSize, moovOffset, sawMoof) {
    const ex = this._ex;
    const scratch = ex.mp4_get_scratch_ptr();
    const durationMs = ex.mp4_get_duration_ms();
    const timescale = ex.mp4_get_timescale();
    const trackCount = ex.mp4_get_track_count();
    const anchorTrack = ex.mp4_get_anchor_track();
    const kfCount = ex.mp4_get_keyframe_count();

    const tracks = [];
    for (let i = 0; i < trackCount; i++) {
      const rc = ex.mp4_get_track_info(i, scratch);
      if (rc !== 0) continue;
      const v = this._memView();
      const t = {
        index: i,
        trackId: v.getUint32(scratch + 0, true),
        handler: fourccToString(v.getUint32(scratch + 4, true)),
        codec: fourccToString(v.getUint32(scratch + 8, true)),
        timescale: v.getUint32(scratch + 12, true),
        width: v.getUint32(scratch + 16, true),
        height: v.getUint32(scratch + 20, true),
        sampleCount: v.getUint32(scratch + 24, true),
        keyframeCount: v.getUint32(scratch + 28, true),
        rotation: v.getUint32(scratch + 32, true),
        isAnchor: v.getUint32(scratch + 36, true) === 1,
        durationMs: v.getFloat64(scratch + 40, true),
      };
      tracks.push(t);
    }

    const keyframes = new Float64Array(kfCount);
    for (let i = 0; i < kfCount; i++) {
      keyframes[i] = ex.mp4_get_keyframe_time_ms(i);
    }

    const videoTrack = tracks.find((t) => t.handler === 'vide' && t.isAnchor)
      || tracks.find((t) => t.handler === 'vide')
      || null;
    const audioTracks = tracks.filter((t) => t.handler === 'soun');
    const fps = videoTrack && videoTrack.durationMs > 0
      ? (videoTrack.sampleCount * 1000) / videoTrack.durationMs
      : 30;

    return {
      durationMs,
      timescale,
      anchorTrack,
      tracks,
      videoTrack,
      audioTracks,
      fps,
      keyframes,
      moovSize,
      moovOffset,
      hasMoofWarning: sawMoof,
      fileSize: this._file.size,
      fileName: this._file.name || 'video.mp4',
    };
  }

  getInfo() {
    return this._info;
  }

  findKeyframeMs(targetMs, snapMode = SNAP_NEAREST) {
    if (!this._info) throw new Error('No MP4 file is open.');
    return this._ex.mp4_find_keyframe_ms(targetMs, snapMode);
  }

  resolveRange(reqStartMs, reqEndMs, { startSnapMode = SNAP_FLOOR, snapEndKeyframe = false } = {}) {
    if (!this._info) throw new Error('No MP4 file is open.');
    const scratch = this._ex.mp4_get_scratch_ptr();
    const rc = this._ex.mp4_resolve_range(
      reqStartMs,
      reqEndMs,
      startSnapMode,
      snapEndKeyframe ? 1 : 0,
      scratch,
      scratch + 8
    );
    if (rc !== 0) {
      throw new Error(this._errMessage(rc));
    }
    const v = this._memView();
    return {
      startMs: v.getFloat64(scratch, true),
      endMs: v.getFloat64(scratch + 8, true),
    };
  }

  buildSegmentRaw(reqStartMs, reqEndMs, { startSnapMode = SNAP_FLOOR, snapEndKeyframe = false } = {}) {
    if (!this._info || !this._file) throw new Error('No MP4 file is open.');
    const t0 = performance.now();
    const ex = this._ex;
    const rc = ex.mp4_build_segment(
      reqStartMs,
      reqEndMs,
      startSnapMode,
      snapEndKeyframe ? 1 : 0
    );
    if (rc !== 0) {
      throw new Error(this._errMessage(rc));
    }

    const scratch = ex.mp4_get_scratch_ptr();
    const mrc = ex.mp4_get_segment_meta(scratch);
    if (mrc !== 0) {
      throw new Error(this._errMessage(mrc));
    }

    const mem = this._memU8();
    const view = this._memView();

    const actualStartMs = view.getFloat64(scratch + 0, true);
    const actualEndMs = view.getFloat64(scratch + 8, true);
    const outputSize = Number(view.getBigUint64(scratch + 16, true));
    const mdatPayloadSize = Number(view.getBigUint64(scratch + 24, true));

    const ftypPtr = ex.mp4_get_ftyp_ptr();
    const ftypLen = ex.mp4_get_ftyp_len();
    const moovPtr = ex.mp4_get_moov_ptr();
    const moovLen = ex.mp4_get_moov_len();
    const mdatHdrPtr = ex.mp4_get_mdat_hdr_ptr();
    const mdatHdrLen = ex.mp4_get_mdat_hdr_len();

    // Copy small metadata boxes out of WASM linear memory so subsequent calls stay independent
    const ftyp = mem.slice(ftypPtr, ftypPtr + ftypLen);
    const moov = mem.slice(moovPtr, moovPtr + moovLen);
    const mdatHdr = mem.slice(mdatHdrPtr, mdatHdrPtr + mdatHdrLen);

    const planPtr = ex.mp4_get_copy_plan_ptr();
    const planCount = ex.mp4_get_copy_plan_count();
    const ranges = new Array(planCount);
    const fileSize = this._file.size;

    for (let i = 0; i < planCount; i++) {
      const base = planPtr + i * 16;
      const offset = Number(view.getBigUint64(base, true));
      const length = Number(view.getBigUint64(base + 8, true));
      if (offset < 0 || length < 0 || offset + length > fileSize) {
        throw new Error(`Chunk offset out of bounds (${offset}+${length} > ${fileSize}).`);
      }
      ranges[i] = { offset, length };
    }

    const elapsedMs = performance.now() - t0;
    return {
      ftyp,
      moov,
      mdatHdr,
      ranges,
      actualStartMs,
      actualEndMs,
      outputSize,
      mdatPayloadSize,
      copyRanges: planCount,
      moovSize: moovLen,
      elapsedMs,
    };
  }

  buildSegment(reqStartMs, reqEndMs, options = {}) {
    const raw = this.buildSegmentRaw(reqStartMs, reqEndMs, options);
    const parts = [raw.ftyp, raw.moov, raw.mdatHdr];
    for (let i = 0; i < raw.ranges.length; i++) {
      const r = raw.ranges[i];
      parts.push(this._file.slice(r.offset, r.offset + r.length));
    }
    const blob = new Blob(parts, { type: 'video/mp4' });
    return {
      blob,
      actualStartMs: raw.actualStartMs,
      actualEndMs: raw.actualEndMs,
      outputSize: raw.outputSize,
      mdatPayloadSize: raw.mdatPayloadSize,
      copyRanges: raw.copyRanges,
      moovSize: raw.moovSize,
      elapsedMs: raw.elapsedMs,
    };
  }
}
