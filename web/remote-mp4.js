// Client-side helper for loading CORS-enabled direct MP4 URLs via HTTP Range requests
// and generating safe, copyable yt-dlp CLI commands for YouTube URLs.
// Zero backend, zero Python, 100% static GitHub Pages compatible.

const MAX_FULL_DOWNLOAD_BYTES = 300 * 1024 * 1024; // 300 MB safety cap for non-Range fallback

const YOUTUBE_HOSTS = new Set([
  'youtube.com',
  'www.youtube.com',
  'm.youtube.com',
  'music.youtube.com',
  'youtu.be',
  'www.youtu.be',
  'youtube-nocookie.com',
  'www.youtube-nocookie.com',
]);

export function parseHttpUrl(raw) {
  const trimmed = String(raw || '').trim();
  if (!trimmed) throw new Error('Enter a URL first.');
  let parsed;
  try {
    parsed = new URL(trimmed);
  } catch {
    throw new Error('Invalid URL. Include https:// or http://.');
  }
  if (parsed.protocol !== 'http:' && parsed.protocol !== 'https:') {
    throw new Error('Only http:// and https:// URLs are supported.');
  }
  return parsed;
}

export function isYouTubeUrl(raw) {
  try {
    const parsed = parseHttpUrl(raw);
    return YOUTUBE_HOSTS.has(parsed.hostname.toLowerCase());
  } catch {
    return false;
  }
}

export function shellQuoteSingle(value) {
  return `'${String(value).replace(/'/g, `'\\''`)}'`;
}

export function buildYtDlpCommand(urlStr) {
  const target = urlStr ? String(urlStr).trim() : 'https://www.youtube.com/watch?v=VIDEO_ID';
  // Prefer H.264 (avc1) + AAC (m4a) merged as standard non-fragmented MP4
  // so the file works in both Android browser preview and the WASM splitter.
  return `yt-dlp -f "bv*[vcodec^=avc1][ext=mp4]+ba[ext=m4a]/b[ext=mp4]" --merge-output-format mp4 -o "%(title)s.mp4" ${shellQuoteSingle(target)}`;
}

function fileNameFromUrl(parsed) {
  const seg = parsed.pathname.split('/').filter(Boolean).pop() || '';
  let name = 'remote.mp4';
  if (seg) {
    try { name = decodeURIComponent(seg); } catch { name = seg; }
  }
  if (!/\.(mp4|m4v|m4a|mov)$/i.test(name)) {
    name = `${name}.mp4`;
  }
  return name.slice(0, 120);
}

function parseContentRangeTotal(header) {
  if (!header) return null;
  const m = /bytes\s+\d+-\d+\/(\d+)/i.exec(header);
  if (!m) return null;
  const total = Number(m[1]);
  return Number.isSafeInteger(total) && total > 0 ? total : null;
}

async function fetchExactRange(url, start, endExclusive) {
  const expected = endExclusive - start;
  if (expected <= 0) return new ArrayBuffer(0);
  const resp = await fetch(url, {
    method: 'GET',
    headers: { Range: `bytes=${start}-${endExclusive - 1}` },
    mode: 'cors',
  });
  if (resp.status === 206) {
    const buf = await resp.arrayBuffer();
    if (buf.byteLength !== expected) {
      throw new Error(`Remote server returned ${buf.byteLength} bytes for a ${expected}-byte range.`);
    }
    return buf;
  }
  if (resp.status === 200) {
    const buf = await resp.arrayBuffer();
    if (endExclusive > buf.byteLength) {
      throw new Error('Remote range exceeded returned body length.');
    }
    return buf.slice(start, endExclusive);
  }
  throw new Error(`HTTP ${resp.status} while reading remote byte range ${start}-${endExclusive - 1}.`);
}

function createRangeAdapter(url, name, size) {
  return {
    isRemote: true,
    url,
    name,
    size,
    slice(start, end) {
      const s = Math.max(0, start);
      const e = Math.min(size, end);
      const len = Math.max(0, e - s);
      return {
        size: len,
        async arrayBuffer() {
          return fetchExactRange(url, s, e);
        },
      };
    },
  };
}

export async function openRemoteMp4(rawUrl, onStatus = () => {}) {
  const parsed = parseHttpUrl(rawUrl);
  if (isYouTubeUrl(parsed.href)) {
    const err = new Error('YouTube links cannot be fetched directly in a static browser page.');
    err.code = 'YOUTUBE_URL';
    err.url = parsed.href;
    throw err;
  }

  const url = parsed.href;
  const name = fileNameFromUrl(parsed);
  onStatus('Checking remote MP4 URL (CORS & HTTP Range)...');

  let probe;
  try {
    probe = await fetch(url, {
      method: 'GET',
      headers: { Range: 'bytes=0-0' },
      mode: 'cors',
    });
  } catch {
    throw new Error(
      'Browser could not read this URL (likely blocked by CORS or network error). ' +
      'Direct links must allow cross-origin GET/Range requests, or download locally with yt-dlp and pick the file.'
    );
  }

  if (!probe.ok && probe.status !== 206) {
    throw new Error(`Server returned HTTP ${probe.status} ${probe.statusText || ''}`.trim() + '.');
  }

  const contentType = (probe.headers.get('content-type') || '').toLowerCase();
  if (contentType.includes('text/html') || contentType.includes('application/json')) {
    try { await probe.body?.cancel?.(); } catch {}
    throw new Error(`URL returned ${contentType}, not an MP4 video file.`);
  }

  if (probe.status === 206) {
    const total = parseContentRangeTotal(probe.headers.get('content-range'));
    try { await probe.body?.cancel?.(); } catch {}
    if (!total) {
      throw new Error(
        'Server sent 206 Partial Content without an exposed Content-Range header ' +
        '(cross-origin servers must set Access-Control-Expose-Headers: Content-Range).'
      );
    }
    return {
      file: createRangeAdapter(url, name, total),
      sourceUrl: url,
      mode: 'range',
    };
  }

  // Fallback: server supports CORS but returned 200 (no Range support)
  const cl = Number(probe.headers.get('content-length') || '0');
  if (Number.isFinite(cl) && cl > MAX_FULL_DOWNLOAD_BYTES) {
    try { await probe.body?.cancel?.(); } catch {}
    throw new Error(
      `Server does not support HTTP Range requests and file is ${(cl / 1048576).toFixed(0)} MB ` +
      `(above the ${MAX_FULL_DOWNLOAD_BYTES / 1048576} MB browser fallback limit). Download locally first.`
    );
  }

  let received = 0;
  const chunks = [];
  if (probe.body && typeof probe.body.getReader === 'function') {
    const reader = probe.body.getReader();
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      chunks.push(value);
      received += value.byteLength;
      if (received > MAX_FULL_DOWNLOAD_BYTES) {
        try { await reader.cancel(); } catch {}
        throw new Error(`Download exceeded the ${MAX_FULL_DOWNLOAD_BYTES / 1048576} MB mobile fallback limit.`);
      }
      const label = cl > 0
        ? `Downloading MP4 (no Range support): ${(received / 1048576).toFixed(1)} / ${(cl / 1048576).toFixed(1)} MB`
        : `Downloading MP4 (no Range support): ${(received / 1048576).toFixed(1)} MB`;
      onStatus(label);
    }
  } else {
    chunks.push(new Uint8Array(await probe.arrayBuffer()));
  }

  const file = typeof File === 'function'
    ? new File(chunks, name, { type: 'video/mp4' })
    : Object.assign(new Blob(chunks, { type: 'video/mp4' }), { name });
  return {
    file,
    sourceUrl: null,
    mode: 'full',
  };
}

export async function assembleRemoteSegment(adapter, raw, onProgress = () => {}) {
  const totalBytes = raw.ranges.reduce((sum, r) => sum + r.length, 0);
  let loadedBytes = 0;
  const parts = [raw.ftyp, raw.moov, raw.mdatHdr];

  for (let i = 0; i < raw.ranges.length; i++) {
    const r = raw.ranges[i];
    const buf = await fetchExactRange(adapter.url, r.offset, r.offset + r.length);
    parts.push(buf);
    loadedBytes += buf.byteLength;
    onProgress(loadedBytes, totalBytes, i + 1, raw.ranges.length);
  }

  return new Blob(parts, { type: 'video/mp4' });
}
