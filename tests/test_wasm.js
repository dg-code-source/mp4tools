#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');
const assert = require('assert');

const ROOT = path.resolve(__dirname, '..');
const TMP = '/tmp/mp4split_wasm_tests';
fs.mkdirSync(TMP, { recursive: true });

function makeFileAdapter(filePath) {
  const stat = fs.statSync(filePath);
  const fd = fs.openSync(filePath, 'r');
  let readBytes = 0;
  let sliceCalls = 0;
  return {
    name: path.basename(filePath),
    size: stat.size,
    getReadBytes: () => readBytes,
    getSliceCalls: () => sliceCalls,
    slice(start, end) {
      const s = Math.max(0, start);
      const e = Math.min(stat.size, end);
      const len = Math.max(0, e - s);
      sliceCalls++;
      return {
        size: len,
        async arrayBuffer() {
          const buf = Buffer.allocUnsafe(len);
          if (len > 0) fs.readSync(fd, buf, 0, len, s);
          readBytes += len;
          return buf.buffer.slice(buf.byteOffset, buf.byteOffset + buf.byteLength);
        },
        _readSync() {
          const buf = Buffer.allocUnsafe(len);
          if (len > 0) fs.readSync(fd, buf, 0, len, s);
          return buf;
        },
      };
    },
    close() {
      fs.closeSync(fd);
    },
  };
}

function writeRawSegment(inPath, outPath, raw) {
  const inFd = fs.openSync(inPath, 'r');
  const outFd = fs.openSync(outPath, 'w');
  try {
    fs.writeSync(outFd, raw.ftyp);
    fs.writeSync(outFd, raw.moov);
    fs.writeSync(outFd, raw.mdatHdr);
    const buf = Buffer.allocUnsafe(65536);
    for (const r of raw.ranges) {
      let rem = r.length;
      let off = r.offset;
      while (rem > 0) {
        const take = Math.min(rem, buf.length);
        const got = fs.readSync(inFd, buf, 0, take, off);
        if (got !== take) throw new Error(`Short read at ${off}`);
        fs.writeSync(outFd, buf, 0, take);
        off += take;
        rem -= take;
      }
    }
  } finally {
    fs.closeSync(inFd);
    fs.closeSync(outFd);
  }
}

function ffprobeJson(filePath) {
  const out = execFileSync('ffprobe', [
    '-v', 'error',
    '-show_entries', 'format=duration,size:stream=codec_type,codec_name,nb_frames,start_time,duration,width,height:stream_side_data=rotation',
    '-of', 'json',
    filePath,
  ], { encoding: 'utf8' });
  return JSON.parse(out);
}

function verifyDecode(filePath) {
  execFileSync('ffmpeg', ['-v', 'error', '-i', filePath, '-f', 'null', '-'], { stdio: 'pipe' });
}

function checkFaststart(filePath) {
  const fd = fs.openSync(filePath, 'r');
  let pos = 0;
  let moovOff = -1, mdatOff = -1;
  const size = fs.statSync(filePath).size;
  const hdr = Buffer.allocUnsafe(16);
  while (pos + 8 <= size) {
    fs.readSync(fd, hdr, 0, Math.min(16, size - pos), pos);
    let bsz = hdr.readUInt32BE(0);
    const type = hdr.toString('ascii', 4, 8);
    if (bsz === 1) bsz = Number(hdr.readBigUInt64BE(8));
    else if (bsz === 0) bsz = size - pos;
    if (type === 'moov') moovOff = pos;
    if (type === 'mdat') mdatOff = pos;
    pos += bsz;
  }
  fs.closeSync(fd);
  assert(moovOff >= 0 && mdatOff >= 0, 'Missing moov or mdat in output');
  assert(moovOff < mdatOff, `Expected faststart (moov ${moovOff} < mdat ${mdatOff})`);
  assert.strictEqual(pos, size, `Box sizes (${pos}) != file size (${size})`);
}

function ffmpegGen(args) {
  execFileSync('ffmpeg', ['-y', '-v', 'error', ...args], { stdio: 'pipe' });
}

function hasEncoder(name) {
  const out = execFileSync('ffmpeg', ['-hide_banner', '-encoders'], { encoding: 'utf8' });
  return out.includes(` ${name} `);
}

function countVideoFrames(info) {
  const v = info.streams.find((s) => s.codec_type === 'video');
  return v ? parseInt(v.nb_frames, 10) : 0;
}

function getRotation(info) {
  const v = info.streams.find((s) => s.codec_type === 'video');
  if (!v || !v.side_data_list) return 0;
  const d = v.side_data_list.find((x) => typeof x.rotation === 'number');
  if (!d) return 0;
  return ((Math.round(d.rotation) % 360) + 360) % 360;
}

async function main() {
  const wasmWrapperSrc = fs.readFileSync(path.join(ROOT, 'web/mp4split-wasm.js'), 'utf8');
  const mod = await import('data:text/javascript;base64,' + Buffer.from(wasmWrapperSrc).toString('base64'));
  const { Mp4Splitter, SNAP_FLOOR, SNAP_NEAREST, SNAP_EXACT } = mod;
  const wasmBytes = fs.readFileSync(path.join(ROOT, 'web/mp4split.wasm'));
  const splitter = Mp4Splitter.fromBytes(wasmBytes);

  let passed = 0;
  async function runTest(name, fn) {
    process.stdout.write(`- ${name}... `);
    await fn();
    passed++;
    console.log('PASS');
  }

  // Fixture 1: H.264 High profile B-frames (ctts v0) + AAC faststart
  const fBframes = path.join(TMP, 'bframes_v0.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=10:size=320x240:rate=30',
    '-f', 'lavfi', '-i', 'sine=frequency=440:duration=10',
    '-c:v', 'libx264', '-profile:v', 'high', '-bf', '2', '-g', '60', '-keyint_min', '60', '-sc_threshold', '0',
    '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '64k', '-movflags', '+faststart',
    fBframes,
  ]);

  await runTest('B-frames ctts v0 + AAC 3-part split & zero-copy metadata read', async () => {
    const adapter = makeFileAdapter(fBframes);
    try {
      const info = await splitter.open(adapter);
      assert.strictEqual(info.tracks.length, 2);
      assert.strictEqual(info.videoTrack.codec, 'avc1');
      assert.strictEqual(info.keyframes.length, 5);
      // Verify only box headers + ftyp + moov were read, NOT mdat
      assert(adapter.getReadBytes() < adapter.size * 0.25, `Read too much: ${adapter.getReadBytes()} / ${adapter.size}`);

      const splits = [[0, 4000, SNAP_FLOOR, true], [4000, 8000, SNAP_NEAREST, true], [8000, 10000, SNAP_NEAREST, true]];
      let totalFrames = 0;
      let totalDur = 0;
      for (let i = 0; i < splits.length; i++) {
        const [s, e, sm, se] = splits[i];
        const raw = splitter.buildSegmentRaw(s, e, { startSnapMode: sm, snapEndKeyframe: se });
        const out = path.join(TMP, `bf_v0_${i + 1}.mp4`);
        writeRawSegment(fBframes, out, raw);
        checkFaststart(out);
        verifyDecode(out);
        const probe = ffprobeJson(out);
        assert.strictEqual(Number(probe.format.size), raw.outputSize);
        const v = probe.streams.find((x) => x.codec_type === 'video');
        const a = probe.streams.find((x) => x.codec_type === 'audio');
        assert(Math.abs(parseFloat(v.start_time)) < 0.02, `video start_time=${v.start_time}`);
        assert(Math.abs(parseFloat(a.start_time)) < 0.02, `audio start_time=${a.start_time}`);
        totalFrames += countVideoFrames(probe);
        totalDur += parseFloat(probe.format.duration);
      }
      assert.strictEqual(totalFrames, 300, `Expected 300 total frames, got ${totalFrames}`);
      assert(Math.abs(totalDur - 10.0) < 0.05, `Expected 10.0s total duration, got ${totalDur}`);
    } finally {
      adapter.close();
    }
  });

  await runTest('Non-keyframe end time range trim (2300ms -> 7500ms)', async () => {
    const adapter = makeFileAdapter(fBframes);
    try {
      await splitter.open(adapter);
      const res = splitter.resolveRange(2300, 7500, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: false });
      assert(Math.abs(res.startMs - 2000) < 20, `start=${res.startMs}`);
      assert(Math.abs(res.endMs - 7500) < 100, `end=${res.endMs}`);
      const raw = splitter.buildSegmentRaw(2300, 7500, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: false });
      const out = path.join(TMP, 'bf_trim.mp4');
      writeRawSegment(fBframes, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const probe = ffprobeJson(out);
      assert(Math.abs(parseFloat(probe.format.duration) - 5.5) < 0.15, `dur=${probe.format.duration}`);
    } finally {
      adapter.close();
    }
  });

  // Fixture 2: ctts v1 (negative composition offsets)
  const fCttsV1 = path.join(TMP, 'bframes_v1.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=8:size=320x240:rate=30',
    '-f', 'lavfi', '-i', 'sine=frequency=523:duration=8',
    '-c:v', 'libx264', '-profile:v', 'high', '-bf', '3', '-g', '60', '-keyint_min', '60', '-sc_threshold', '0',
    '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '64k', '-movflags', '+faststart+negative_cts_offsets',
    fCttsV1,
  ]);

  await runTest('Negative CTS offsets (ctts v1) split & decode', async () => {
    const adapter = makeFileAdapter(fCttsV1);
    try {
      await splitter.open(adapter);
      const r1 = splitter.buildSegmentRaw(0, 4000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
      const r2 = splitter.buildSegmentRaw(4000, 8000, { startSnapMode: SNAP_NEAREST, snapEndKeyframe: true });
      const o1 = path.join(TMP, 'bf_v1_1.mp4');
      const o2 = path.join(TMP, 'bf_v1_2.mp4');
      writeRawSegment(fCttsV1, o1, r1);
      writeRawSegment(fCttsV1, o2, r2);
      checkFaststart(o1);
      checkFaststart(o2);
      verifyDecode(o1);
      verifyDecode(o2);
      const p1 = ffprobeJson(o1);
      const p2 = ffprobeJson(o2);
      assert.strictEqual(countVideoFrames(p1) + countVideoFrames(p2), 240);
      assert(Math.abs(parseFloat(p1.format.duration) - 4.0) < 0.05);
      assert(Math.abs(parseFloat(p2.format.duration) - 4.0) < 0.05);
    } finally {
      adapter.close();
    }
  });

  // Fixture 3: Non-faststart (mdat before moov)
  const fTailMoov = path.join(TMP, 'tail_moov.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=6:size=320x240:rate=25',
    '-f', 'lavfi', '-i', 'sine=frequency=330:duration=6',
    '-c:v', 'libx264', '-g', '50', '-keyint_min', '50', '-sc_threshold', '0',
    '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '64k',
    fTailMoov,
  ]);

  await runTest('Non-faststart (moov at EOF) -> faststart output', async () => {
    const adapter = makeFileAdapter(fTailMoov);
    try {
      const info = await splitter.open(adapter);
      assert(info.moovOffset > 1000, `Expected moov near EOF, got ${info.moovOffset}`);
      const raw = splitter.buildSegmentRaw(2000, 6000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: false });
      const out = path.join(TMP, 'tail_out.mp4');
      writeRawSegment(fTailMoov, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const p = ffprobeJson(out);
      assert(Math.abs(parseFloat(p.format.duration) - 4.0) < 0.08, `dur=${p.format.duration}`);
    } finally {
      adapter.close();
    }
  });

  // Fixture 4: Portrait 90-degree rotated MP4 (common on Android cameras)
  const fRotBase = path.join(TMP, 'portrait_base.mp4');
  const fRot = path.join(TMP, 'portrait_90.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=6:size=320x240:rate=30',
    '-f', 'lavfi', '-i', 'sine=frequency=400:duration=6',
    '-c:v', 'libx264', '-g', '30', '-keyint_min', '30', '-sc_threshold', '0',
    '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '64k',
    fRotBase,
  ]);
  ffmpegGen([
    '-display_rotation:v:0', '90', '-i', fRotBase,
    '-c', 'copy', fRot,
  ]);

  await runTest('Android portrait rotation matrix preserved', async () => {
    const adapter = makeFileAdapter(fRot);
    try {
      const info = await splitter.open(adapter);
      assert(info.videoTrack.rotation === 90 || info.videoTrack.rotation === 270, `rot=${info.videoTrack.rotation}`);
      const expectedRot = getRotation(ffprobeJson(fRot));
      const raw = splitter.buildSegmentRaw(2000, 5000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
      const out = path.join(TMP, 'portrait_out.mp4');
      writeRawSegment(fRot, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const outRot = getRotation(ffprobeJson(out));
      assert.strictEqual(outRot, expectedRot, `Expected rotation ${expectedRot}, got ${outRot}`);
    } finally {
      adapter.close();
    }
  });

  // Fixture 5: Audio-only M4A
  const fAudio = path.join(TMP, 'audio_only.m4a');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'sine=frequency=660:duration=8',
    '-c:a', 'aac', '-b:a', '96k', '-movflags', '+faststart',
    fAudio,
  ]);

  await runTest('Audio-only M4A split', async () => {
    const adapter = makeFileAdapter(fAudio);
    try {
      const info = await splitter.open(adapter);
      assert.strictEqual(info.videoTrack, null);
      assert.strictEqual(info.audioTracks.length, 1);
      const raw = splitter.buildSegmentRaw(2000, 6000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: false });
      const out = path.join(TMP, 'audio_out.m4a');
      writeRawSegment(fAudio, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const p = ffprobeJson(out);
      assert(Math.abs(parseFloat(p.format.duration) - 4.0) < 0.08, `dur=${p.format.duration}`);
    } finally {
      adapter.close();
    }
  });

  // Fixture 6: Video-only MP4
  const fVideoOnly = path.join(TMP, 'video_only.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=6:size=320x240:rate=30',
    '-c:v', 'libx264', '-g', '30', '-keyint_min', '30', '-sc_threshold', '0',
    '-pix_fmt', 'yuv420p', '-an', '-movflags', '+faststart',
    fVideoOnly,
  ]);

  await runTest('Video-only MP4 split', async () => {
    const adapter = makeFileAdapter(fVideoOnly);
    try {
      const info = await splitter.open(adapter);
      assert.strictEqual(info.audioTracks.length, 0);
      const raw = splitter.buildSegmentRaw(1000, 4000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
      const out = path.join(TMP, 'video_only_out.mp4');
      writeRawSegment(fVideoOnly, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const p = ffprobeJson(out);
      assert.strictEqual(countVideoFrames(p), 90);
    } finally {
      adapter.close();
    }
  });

  // Fixture 7: Multi-audio MP4 (video + 2 audio tracks)
  const fMultiAudio = path.join(TMP, 'multi_audio.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=6:size=320x240:rate=30',
    '-f', 'lavfi', '-i', 'sine=frequency=440:duration=6',
    '-f', 'lavfi', '-i', 'sine=frequency=880:duration=6',
    '-map', '0:v', '-map', '1:a', '-map', '2:a',
    '-c:v', 'libx264', '-g', '30', '-keyint_min', '30', '-sc_threshold', '0',
    '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '64k', '-movflags', '+faststart',
    fMultiAudio,
  ]);

  await runTest('Multi-audio MP4 (1 video + 2 audio tracks)', async () => {
    const adapter = makeFileAdapter(fMultiAudio);
    try {
      const info = await splitter.open(adapter);
      assert.strictEqual(info.audioTracks.length, 2);
      const raw = splitter.buildSegmentRaw(2000, 5000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
      const out = path.join(TMP, 'multi_audio_out.mp4');
      writeRawSegment(fMultiAudio, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const p = ffprobeJson(out);
      assert.strictEqual(p.streams.length, 3);
      assert.strictEqual(countVideoFrames(p), 90);
    } finally {
      adapter.close();
    }
  });

  // Fixture 8: H.265/HEVC if available
  if (hasEncoder('libx265')) {
    const fHevc = path.join(TMP, 'hevc.mp4');
    ffmpegGen([
      '-f', 'lavfi', '-i', 'testsrc=duration=6:size=320x240:rate=30',
      '-f', 'lavfi', '-i', 'sine=frequency=440:duration=6',
      '-c:v', 'libx265', '-tag:v', 'hvc1', '-x265-params', 'keyint=60:min-keyint=60:scenecut=0:log-level=error',
      '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '64k', '-movflags', '+faststart',
      fHevc,
    ]);
    await runTest('HEVC (hvc1) + AAC split & decode', async () => {
      const adapter = makeFileAdapter(fHevc);
      try {
        const info = await splitter.open(adapter);
        assert.strictEqual(info.videoTrack.codec, 'hvc1');
        const raw = splitter.buildSegmentRaw(2000, 6000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
        const out = path.join(TMP, 'hevc_out.mp4');
        writeRawSegment(fHevc, out, raw);
        checkFaststart(out);
        verifyDecode(out);
        const p = ffprobeJson(out);
        assert(Math.abs(parseFloat(p.format.duration) - 4.0) < 0.05, `hevc dur=${p.format.duration}`);
        const v = p.streams.find((x) => x.codec_type === 'video');
        assert(Math.abs(parseFloat(v.start_time)) < 0.02, `hevc start=${v.start_time}`);
        // Open-GOP HEVC may keep leading RASL packets hidden via elst; verify decoded frame count
        const decoded = execFileSync('ffprobe', [
          '-v', 'error', '-select_streams', 'v:0', '-count_frames',
          '-show_entries', 'stream=nb_read_frames', '-of', 'csv=p=0', out,
        ], { encoding: 'utf8' }).trim();
        assert.strictEqual(parseInt(decoded, 10), 120, `hevc decoded frames=${decoded}`);
      } finally {
        adapter.close();
      }
    });
  }

  // Fixture 9: Error handling (fragmented MP4, garbage, invalid range)
  const fFrag = path.join(TMP, 'frag.mp4');
  ffmpegGen([
    '-f', 'lavfi', '-i', 'testsrc=duration=4:size=160x120:rate=25',
    '-c:v', 'libx264', '-pix_fmt', 'yuv420p',
    '-movflags', 'frag_keyframe+empty_moov+default_base_moof',
    fFrag,
  ]);

  await runTest('Fragmented MP4 rejected cleanly', async () => {
    const adapter = makeFileAdapter(fFrag);
    try {
      await assert.rejects(() => splitter.open(adapter), /Fragmented MP4/i);
    } finally {
      adapter.close();
    }
  });

  const fBad = path.join(TMP, 'garbage.mp4');
  fs.writeFileSync(fBad, Buffer.from('not an mp4 file at all, just random garbage bytes 1234567890'));
  await runTest('Corrupt/garbage file rejected cleanly', async () => {
    const adapter = makeFileAdapter(fBad);
    try {
      await assert.rejects(() => splitter.open(adapter));
    } finally {
      adapter.close();
    }
  });

  await runTest('Invalid ranges rejected after reopening valid file', async () => {
    const adapter = makeFileAdapter(fBframes);
    try {
      await splitter.open(adapter);
      assert.throws(() => splitter.buildSegmentRaw(5000, 5000));
      assert.throws(() => splitter.buildSegmentRaw(8000, 3000));
      assert.throws(() => splitter.buildSegmentRaw(20000, 25000));
      // Valid call still works after errors (arena cleanly reset)
      const ok = splitter.buildSegmentRaw(0, 2000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
      assert(ok.outputSize > 1000);
    } finally {
      adapter.close();
    }
  });

  await runTest('Arbitrary non-keyframe split via elst (no re-encode: 2500ms -> 6750ms)', async () => {
    const adapter = makeFileAdapter(fBframes);
    try {
      await splitter.open(adapter);
      const res = splitter.resolveRange(2500, 6750, { startSnapMode: SNAP_EXACT, snapEndKeyframe: false });
      assert(Math.abs(res.startMs - 2500) < 1, `expected start=2500, got ${res.startMs}`);
      assert(Math.abs(res.endMs - 6750) < 1, `expected end=6750, got ${res.endMs}`);

      const raw = splitter.buildSegmentRaw(2500, 6750, { startSnapMode: SNAP_EXACT, snapEndKeyframe: false });
      const out = path.join(TMP, 'exact_elst_mid.mp4');
      writeRawSegment(fBframes, out, raw);
      checkFaststart(out);
      verifyDecode(out);
      const p = ffprobeJson(out);
      const v = p.streams.find((x) => x.codec_type === 'video');
      const a = p.streams.find((x) => x.codec_type === 'audio');
      assert(Math.abs(parseFloat(p.format.duration) - 4.25) < 0.05, `exact dur=${p.format.duration}`);
      assert(Math.abs(parseFloat(v.start_time)) < 0.02, `exact video start=${v.start_time}`);
      assert(Math.abs(parseFloat(a.start_time)) < 0.02, `exact audio start=${a.start_time}`);
      // Check decoded presented video frame count (~4.25s * 30fps = 127-128 frames)
      const decoded = parseInt(execFileSync('ffprobe', [
        '-v', 'error', '-select_streams', 'v:0', '-count_frames',
        '-show_entries', 'stream=nb_read_frames', '-of', 'csv=p=0', out,
      ], { encoding: 'utf8' }).trim(), 10);
      assert(decoded >= 126 && decoded <= 129, `expected ~128 decoded frames, got ${decoded}`);

      // Verify consecutive arbitrary split [0..2500], [2500..6750], [6750..10000] sums to ~300 frames
      let sumDur = 0;
      for (const [idx, [s, e]] of [[0, 2500], [2500, 6750], [6750, 10000]].entries()) {
        const rPart = splitter.buildSegmentRaw(s, e, { startSnapMode: SNAP_EXACT, snapEndKeyframe: false });
        const pOut = path.join(TMP, `exact_part_${idx + 1}.mp4`);
        writeRawSegment(fBframes, pOut, rPart);
        checkFaststart(pOut);
        verifyDecode(pOut);
        sumDur += parseFloat(ffprobeJson(pOut).format.duration);
      }
      assert(Math.abs(sumDur - 10.0) < 0.05, `expected sumDur=10.0, got ${sumDur}`);
    } finally {
      adapter.close();
    }
  });

  // Note: test Blob assembly path in Node 18
  await runTest('Browser Blob.slice() assembly (Mp4Splitter.buildSegment)', async () => {
    const fileBlob = new Blob([fs.readFileSync(fBframes)], { type: 'video/mp4' });
    fileBlob.name = 'bframes_v0.mp4';
    await splitter.open(fileBlob);
    const seg = splitter.buildSegment(0, 4000, { startSnapMode: SNAP_FLOOR, snapEndKeyframe: true });
    assert(seg.blob instanceof Blob);
    assert.strictEqual(seg.blob.size, seg.outputSize);
    assert.strictEqual(seg.blob.type, 'video/mp4');
    const out = path.join(TMP, 'blob_out.mp4');
    fs.writeFileSync(out, Buffer.from(await seg.blob.arrayBuffer()));
    checkFaststart(out);
    verifyDecode(out);
  });

  console.log(`\nAll ${passed} WASM tests passed!`);
}

main().catch((err) => {
  console.error('\nTEST FAILED:', err);
  process.exit(1);
});
