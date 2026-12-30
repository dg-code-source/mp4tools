import { Mp4Splitter, SNAP_FLOOR, SNAP_NEAREST, SNAP_EXACT } from './mp4split-wasm.js';
import {
  isYouTubeUrl,
  buildYtDlpCommand,
  openRemoteMp4,
  assembleRemoteSegment,
} from './remote-mp4.js';

const $ = (id) => document.getElementById(id);

const state = {
  splitter: null,
  file: null,
  fileUrl: null,
  info: null,
  mode: 'points',       // 'points' | 'range' | 'equal'
  equalSubmode: 'count',// 'count' | 'duration'
  splitPointsMs: [],    // sorted interior boundaries (ms)
  excludedKeys: new Set(),
  rangeStartMs: 0,
  rangeEndMs: 0,
  previewStopAtMs: null,
  exports: [],          // [{ name, blob, url, startMs, endMs, size, elapsedMs, copyRanges }]
  sliderMax: 1000,
};

const els = {
  openBtn: $('openBtn'),
  urlModalBtn: $('urlModalBtn'),
  pickHeroBtn: $('pickHeroBtn'),
  heroUrlInput: $('heroUrlInput'),
  heroUrlBtn: $('heroUrlBtn'),
  heroYtdlpBox: $('heroYtdlpBox'),
  fileInput: $('fileInput'),
  dropZone: $('dropZone'),
  emptyState: $('emptyState'),
  workspace: $('workspace'),
  statusBanner: $('statusBanner'),

  fileName: $('fileName'),
  fileSize: $('fileSize'),
  videoEl: $('videoEl'),
  audioOnlyOverlay: $('audioOnlyOverlay'),
  seekSlider: $('seekSlider'),
  segmentHighlights: $('segmentHighlights'),
  keyframeTicks: $('keyframeTicks'),
  splitPins: $('splitPins'),
  curTimeLabel: $('curTimeLabel'),
  durTimeLabel: $('durTimeLabel'),

  playPauseBtn: $('playPauseBtn'),
  playIcon: $('playIcon'),
  pauseIcon: $('pauseIcon'),
  prevKfBtn: $('prevKfBtn'),
  back1sBtn: $('back1sBtn'),
  backFrameBtn: $('backFrameBtn'),
  fwdFrameBtn: $('fwdFrameBtn'),
  fwd1sBtn: $('fwd1sBtn'),
  nextKfBtn: $('nextKfBtn'),
  timeInput: $('timeInput'),
  kfSnapToggle: $('kfSnapToggle'),
  metaChips: $('metaChips'),

  panelPoints: $('panelPoints'),
  panelRange: $('panelRange'),
  panelEqual: $('panelEqual'),
  addPointBtn: $('addPointBtn'),
  clearPointsBtn: $('clearPointsBtn'),
  typeSplitInput: $('typeSplitInput'),
  addTypedPointBtn: $('addTypedPointBtn'),
  typedSplitPreview: $('typedSplitPreview'),
  typedAltBtn: $('typedAltBtn'),

  rangeStartInput: $('rangeStartInput'),
  rangeEndInput: $('rangeEndInput'),
  setStartBtn: $('setStartBtn'),
  setEndBtn: $('setEndBtn'),
  snapEndKfCheck: $('snapEndKfCheck'),
  previewRangeBtn: $('previewRangeBtn'),
  rangePreviewInfo: $('rangePreviewInfo'),

  equalByCountBtn: $('equalByCountBtn'),
  equalByDurBtn: $('equalByDurBtn'),
  equalCountRow: $('equalCountRow'),
  equalDurRow: $('equalDurRow'),
  equalPartsInput: $('equalPartsInput'),
  equalDurInput: $('equalDurInput'),
  generateEqualBtn: $('generateEqualBtn'),

  segmentListSection: $('segmentListSection'),
  segmentSummary: $('segmentSummary'),
  segmentList: $('segmentList'),

  startSplitBtn: $('startSplitBtn'),
  progressWrap: $('progressWrap'),
  progressFill: $('progressFill'),
  progressText: $('progressText'),

  resultsCard: $('resultsCard'),
  resultsMeta: $('resultsMeta'),
  resultsList: $('resultsList'),
  downloadAllBtn: $('downloadAllBtn'),

  previewModal: $('previewModal'),
  modalBackdrop: $('modalBackdrop'),
  modalTitle: $('modalTitle'),
  modalVideo: $('modalVideo'),
  modalMeta: $('modalMeta'),
  closeModalBtn: $('closeModalBtn'),

  urlModal: $('urlModal'),
  urlModalBackdrop: $('urlModalBackdrop'),
  modalUrlInput: $('modalUrlInput'),
  modalUrlLoadBtn: $('modalUrlLoadBtn'),
  modalYtdlpBox: $('modalYtdlpBox'),
  closeUrlModalBtn: $('closeUrlModalBtn'),
};

/* ---------- Formatting & Parsing ---------- */

function formatTime(ms, full = true) {
  const safe = Math.max(0, Math.round(ms));
  const totalSec = Math.floor(safe / 1000);
  const remMs = safe % 1000;
  const h = Math.floor(totalSec / 3600);
  const m = Math.floor((totalSec % 3600) / 60);
  const s = totalSec % 60;
  const pad2 = (n) => String(n).padStart(2, '0');
  const pad3 = (n) => String(n).padStart(3, '0');
  if (full || h > 0) return `${h}:${pad2(m)}:${pad2(s)}.${pad3(remMs)}`;
  return `${m}:${pad2(s)}.${pad3(remMs)}`;
}

function parseTimeMs(str) {
  return parseSmartTime(str, state.info ? state.info.durationMs : 0, { allowBoundary: true }).ms ?? NaN;
}

function parseSmartTime(raw, durationMs, { allowBoundary = false } = {}) {
  let s = String(raw || '').trim().replace(/,/g, '.');
  if (!s) return { ms: null };
  if (s.endsWith(':')) {
    const trimmed = s.replace(/:+$/, '');
    if (trimmed && /^[\d:]+$/.test(trimmed)) {
      const colonCount = (trimmed.match(/:/g) || []).length;
      s = colonCount <= 1 ? `${trimmed}:00` : trimmed;
    } else {
      s = trimmed;
    }
  }
  while (s.endsWith('.')) s = s.slice(0, -1).trim();
  if (!s) return { ms: null };

  const validate = (ms) => {
    if (!Number.isFinite(ms)) return { ms: null, error: 'Invalid time' };
    if (!allowBoundary && ms <= 50) return { ms: null, error: 'Time must be after 0:00.050' };
    if (allowBoundary && ms < 0) return { ms: null, error: 'Time cannot be negative' };
    if (durationMs > 0) {
      if (!allowBoundary && ms >= durationMs - 50) {
        return { ms: null, error: `Must be before video end (${formatTime(durationMs, false)})` };
      }
      if (allowBoundary && ms > durationMs) {
        return { ms: null, error: `Must be <= ${formatTime(durationMs, false)}` };
      }
    }
    return { ms };
  };
  const isOk = (ms) => validate(ms).ms !== null;

  // 1. Unit shorthand: 1h5m10s, 2m30s, 90s, 1.5m
  const unitRe = /(\d+(?:\.\d+)?)\s*(hours?|hrs?|h|minutes?|mins?|m|seconds?|secs?|s)/gi;
  const matches = [...s.matchAll(unitRe)];
  if (matches.length > 0 &&
      matches.map((m) => m[0]).join('').replace(/\s+/g, '').toLowerCase() === s.replace(/\s+/g, '').toLowerCase()) {
    let sec = 0;
    for (const m of matches) {
      const v = parseFloat(m[1]);
      const u = m[2].toLowerCase();
      sec += u.startsWith('h') ? v * 3600 : u.startsWith('m') ? v * 60 : v;
    }
    return validate(Math.round(sec * 1000));
  }

  // 2. Colon or space clock format: 1:23, 1:23.5, 01:02:03, 1 23
  if (/^\d+(?:[:\s]+\d+){1,2}(?:\.\d+)?$/.test(s)) {
    const parts = s.split(/[:\s]+/);
    let sec = 0;
    for (let i = 0; i < parts.length; i++) {
      const v = parseFloat(parts[i]);
      if (i > 0 && v >= 60) return { ms: null, error: 'Minutes/seconds must be < 60' };
      sec = sec * 60 + v;
    }
    return validate(Math.round(sec * 1000));
  }

  // 3. Explicit decimal seconds: 12.5, 90.25
  if (/^\d+\.\d+$/.test(s)) {
    return validate(Math.round(parseFloat(s) * 1000));
  }

  // 4. Digits-only smart numpad shorthand
  if (/^\d+$/.test(s)) {
    const plainSec = Number(s);
    const plainMs = plainSec * 1000;
    if (s.length <= 2) return validate(plainMs);

    if (s.length <= 4) {
      const ss = Number(s.slice(-2));
      const mm = Number(s.slice(0, -2));
      const clockMs = ss < 60 ? (mm * 60 + ss) * 1000 : null;
      const clockOk = clockMs !== null && isOk(clockMs);
      const plainOk = isOk(plainMs);
      if (clockOk && plainOk && clockMs !== plainMs) {
        return { ms: clockMs, altMs: plainMs, altLabel: `${plainSec}s` };
      }
      if (clockOk) return { ms: clockMs };
      if (plainOk) return { ms: plainMs };
      return validate(clockMs ?? plainMs);
    }

    if (s.length <= 6) {
      const ss = Number(s.slice(-2));
      const mm = Number(s.slice(-4, -2));
      const hh = Number(s.slice(0, -4));
      if (mm < 60 && ss < 60) return validate((hh * 3600 + mm * 60 + ss) * 1000);
    }
    return validate(plainMs);
  }

  return { ms: null, error: 'Try 1:23, 1:23.5, 90, 1m30s, or 130' };
}

function formatBytes(bytes) {
  if (!Number.isFinite(bytes) || bytes <= 0) return '0 B';
  if (bytes < 1024) return `${bytes} B`;
  if (bytes < 1048576) return `${(bytes / 1024).toFixed(1)} KB`;
  if (bytes < 1073741824) return `${(bytes / 1048576).toFixed(2)} MB`;
  return `${(bytes / 1073741824).toFixed(2)} GB`;
}

function stripExtension(name) {
  const idx = name.lastIndexOf('.');
  return idx > 0 ? name.slice(0, idx) : name;
}

function getOutputExt(name) {
  const idx = name.lastIndexOf('.');
  if (idx > 0 && name.length - idx <= 6) {
    const ext = name.slice(idx + 1).toLowerCase();
    if (ext === 'm4a' || ext === 'mov' || ext === 'm4v' || ext === 'mp4') return ext;
  }
  return 'mp4';
}

function showBanner(message, type = 'warn') {
  if (!message) {
    els.statusBanner.classList.add('hidden');
    return;
  }
  els.statusBanner.textContent = message;
  els.statusBanner.className = `banner ${type}`;
}

/* ---------- Cleanup ---------- */

function revokeExports() {
  for (const item of state.exports) {
    try { URL.revokeObjectURL(item.url); } catch {}
  }
  state.exports = [];
  els.resultsCard.classList.add('hidden');
  els.resultsList.innerHTML = '';
}

function revokeSourceUrl() {
  if (state.fileUrl) {
    try { URL.revokeObjectURL(state.fileUrl); } catch {}
    state.fileUrl = null;
  }
}

/* ---------- File Loading ---------- */

async function ensureWasm() {
  if (!state.splitter) {
    showBanner('Loading WebAssembly splitter engine...', 'warn');
    state.splitter = await Mp4Splitter.load();
    showBanner('');
  }
  return state.splitter;
}

async function openPreparedFile(file, { previewUrl = null, sourceNote = '' } = {}) {
  if (!file) return;
  revokeExports();
  closePreviewModal();
  showBanner(sourceNote || 'Reading MP4 metadata (no full-file copy)...', 'warn');

  try {
    const splitter = await ensureWasm();
    const info = await splitter.open(file);

    revokeSourceUrl();
    state.file = file;
    state.info = info;
    if (previewUrl) {
      state.fileUrl = null;
      els.videoEl.src = previewUrl;
    } else {
      state.fileUrl = URL.createObjectURL(file);
      els.videoEl.src = state.fileUrl;
    }
    state.splitPointsMs = [];
    state.excludedKeys.clear();
    state.rangeStartMs = 0;
    state.rangeEndMs = Math.round(info.durationMs);
    state.previewStopAtMs = null;

    els.fileName.textContent = file.name;
    els.fileSize.textContent = file.isRemote ? `${formatBytes(file.size)} (Range)` : formatBytes(file.size);
    els.durTimeLabel.textContent = formatTime(info.durationMs, false);
    els.rangeStartInput.value = formatTime(0, true);
    els.rangeEndInput.value = formatTime(info.durationMs, true);
    els.timeInput.value = formatTime(0, true);
    els.seekSlider.max = String(Math.max(1, Math.round(info.durationMs)));
    els.seekSlider.value = '0';

    els.audioOnlyOverlay.classList.toggle('hidden', Boolean(info.videoTrack));
    els.videoEl.load();

    renderMetaChips(info);
    renderKeyframeTicks(info);
    els.emptyState.classList.add('hidden');
    els.workspace.classList.remove('hidden');

    if (info.hasMoofWarning) {
      showBanner('Warning: file also contains moof boxes; only indexed moov samples are split.', 'warn');
    } else if (file.isRemote) {
      showBanner('Remote MP4 opened via HTTP Range requests — only cut bytes download on export.', 'ok');
    } else {
      showBanner('');
    }
    updateUI();
  } catch (err) {
    console.error(err);
    showBanner(err.message || String(err), 'error');
  }
}

async function handleFileSelected(file) {
  await openPreparedFile(file);
}

async function copyText(text, btn) {
  const prev = btn ? btn.textContent : '';
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      await navigator.clipboard.writeText(text);
    } else {
      const ta = document.createElement('textarea');
      ta.value = text;
      ta.style.position = 'fixed';
      ta.style.opacity = '0';
      document.body.appendChild(ta);
      ta.focus();
      ta.select();
      document.execCommand('copy');
      ta.remove();
    }
    if (btn) {
      btn.textContent = 'Copied!';
      setTimeout(() => { btn.textContent = prev; }, 1400);
    }
  } catch {
    if (btn) btn.textContent = 'Select & Copy';
  }
}

function renderYtDlpBox(container, urlStr, { highlighted = false } = {}) {
  const cmd = buildYtDlpCommand(urlStr);
  const setupCmd = 'pkg install yt-dlp ffmpeg';
  container.classList.remove('hidden');
  container.innerHTML = '';

  const title = document.createElement('div');
  title.className = highlighted ? 'ytdlp-title' : 'ytdlp-title neutral';
  title.textContent = highlighted
    ? 'YouTube links cannot run directly on static GitHub Pages — download locally with yt-dlp, then open the MP4 here:'
    : 'Optional yt-dlp command (Termux / Desktop) to save a compatible H.264/AAC MP4:';

  const row = document.createElement('div');
  row.className = 'ytdlp-cmd-row';

  const pre = document.createElement('pre');
  pre.className = 'ytdlp-cmd';
  pre.textContent = cmd;

  const copyBtn = document.createElement('button');
  copyBtn.type = 'button';
  copyBtn.className = 'btn btn-primary btn-xs';
  copyBtn.textContent = 'Copy';
  copyBtn.addEventListener('click', () => copyText(cmd, copyBtn));

  row.appendChild(pre);
  row.appendChild(copyBtn);

  const tip = document.createElement('p');
  tip.className = 'ytdlp-tip';
  tip.textContent = `Android Termux setup: ${setupCmd}. Only download videos you own or have permission to save.`;

  container.appendChild(title);
  container.appendChild(row);
  container.appendChild(tip);
}

async function handleUrlLoad(rawUrl, ytdlpContainer, { closeModalOnSuccess = false } = {}) {
  const trimmed = String(rawUrl || '').trim();
  if (!trimmed) {
    showBanner('Paste a direct CORS-enabled .mp4 URL or a YouTube link.', 'warn');
    return;
  }

  if (isYouTubeUrl(trimmed)) {
    renderYtDlpBox(ytdlpContainer, trimmed, { highlighted: true });
    showBanner('YouTube link detected — copy the yt-dlp command below, download locally, then open the MP4.', 'warn');
    return;
  }

  ytdlpContainer.classList.add('hidden');
  const setStatus = (msg) => showBanner(msg, 'warn');

  try {
    const opened = await openRemoteMp4(trimmed, setStatus);
    if (closeModalOnSuccess) closeUrlModal();
    await openPreparedFile(opened.file, {
      previewUrl: opened.sourceUrl,
      sourceNote: opened.mode === 'range'
        ? 'Reading remote MP4 moov metadata via HTTP Range...'
        : 'Reading downloaded MP4 metadata...',
    });
  } catch (err) {
    if (err && err.code === 'YOUTUBE_URL') {
      renderYtDlpBox(ytdlpContainer, err.url, { highlighted: true });
    }
    showBanner(err.message || String(err), 'error');
  }
}

function openUrlModal() {
  if (!els.modalUrlInput.value && els.heroUrlInput.value) {
    els.modalUrlInput.value = els.heroUrlInput.value;
  }
  renderYtDlpBox(els.modalYtdlpBox, els.modalUrlInput.value, {
    highlighted: isYouTubeUrl(els.modalUrlInput.value),
  });
  els.urlModal.classList.remove('hidden');
  els.modalUrlInput.focus();
}

function closeUrlModal() {
  els.urlModal.classList.add('hidden');
}

function renderMetaChips(info) {
  const chips = [];
  if (info.videoTrack) {
    const v = info.videoTrack;
    chips.push(`${v.width}×${v.height}`);
    if (v.rotation) chips.push(`Rotated ${v.rotation}°`);
    chips.push(`Video: ${v.codec}`);
    chips.push(`${info.fps.toFixed(info.fps % 1 === 0 ? 0 : 2)} fps`);
    chips.push(`${info.keyframes.length} keyframes`);
  } else {
    chips.push('Audio-only');
  }
  for (const a of info.audioTracks) {
    chips.push(`Audio: ${a.codec}`);
  }
  chips.push(`moov: ${formatBytes(info.moovSize)}`);
  els.metaChips.innerHTML = chips.map((c) => `<span class="pill">${escapeHtml(c)}</span>`).join('');
}

function renderKeyframeTicks(info) {
  const dur = info.durationMs || 1;
  const kfs = info.keyframes;
  const maxTicks = 240;
  const step = kfs.length > maxTicks ? Math.ceil(kfs.length / maxTicks) : 1;
  const frag = document.createDocumentFragment();
  for (let i = 0; i < kfs.length; i += step) {
    const pct = Math.max(0, Math.min(100, (kfs[i] / dur) * 100));
    const el = document.createElement('div');
    el.className = 'kf-tick';
    el.style.left = `${pct.toFixed(3)}%`;
    frag.appendChild(el);
  }
  els.keyframeTicks.innerHTML = '';
  els.keyframeTicks.appendChild(frag);
}

function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[c]));
}

/* ---------- Seek & Preview ---------- */

function getCurrentMs() {
  if (!state.info) return 0;
  return Math.max(0, Math.min(state.info.durationMs, els.videoEl.currentTime * 1000));
}

function seekToMs(ms, { snap = els.kfSnapToggle.checked, updateInput = true } = {}) {
  if (!state.info) return 0;
  let target = Math.max(0, Math.min(state.info.durationMs, ms));
  if (snap && state.info.videoTrack) {
    target = state.splitter.findKeyframeMs(target, SNAP_NEAREST);
  }
  els.videoEl.currentTime = target / 1000;
  els.seekSlider.value = String(Math.round(target));
  els.curTimeLabel.textContent = formatTime(target, false);
  if (updateInput) els.timeInput.value = formatTime(target, true);
  return target;
}

function jumpKeyframe(direction) {
  if (!state.info) return;
  const cur = getCurrentMs();
  const kfs = state.info.keyframes;
  if (!kfs.length) return;
  let target = cur;
  if (direction < 0) {
    for (let i = kfs.length - 1; i >= 0; i--) {
      if (kfs[i] < cur - 15) { target = kfs[i]; break; }
    }
  } else {
    for (let i = 0; i < kfs.length; i++) {
      if (kfs[i] > cur + 15) { target = kfs[i]; break; }
    }
  }
  seekToMs(target, { snap: false });
}

/* ---------- Segment Computation ---------- */

function segKey(startMs, endMs) {
  return `${Math.round(startMs)}-${Math.round(endMs)}`;
}

function getPointSegments() {
  if (!state.info || state.splitPointsMs.length === 0) return [];
  const dur = state.info.durationMs;
  const boundaries = [0, ...state.splitPointsMs, dur];
  const useKf = els.kfSnapToggle.checked;
  const segs = [];
  for (let i = 0; i < boundaries.length - 1; i++) {
    const reqS = boundaries[i];
    const reqE = boundaries[i + 1];
    if (reqE - reqS < 10) continue;
    const startSnapMode = useKf ? (i === 0 ? SNAP_FLOOR : SNAP_NEAREST) : SNAP_EXACT;
    const snapEndKeyframe = useKf && i < boundaries.length - 2;
    try {
      const resolved = state.splitter.resolveRange(reqS, reqE, {
        startSnapMode,
        snapEndKeyframe,
      });
      if (resolved.endMs - resolved.startMs < 10) continue;
      const key = segKey(resolved.startMs, resolved.endMs);
      segs.push({
        index: segs.length,
        reqStartMs: reqS,
        reqEndMs: reqE,
        startMs: resolved.startMs,
        endMs: resolved.endMs,
        startSnapMode,
        snapEndKeyframe,
        checked: !state.excludedKeys.has(key),
        key,
        pointIndexAfter: i < boundaries.length - 2 ? i : -1,
      });
    } catch {
      // Skip degenerate segments
    }
  }
  return segs;
}

function updateTypedPreview() {
  const raw = els.typeSplitInput.value;
  els.typedAltBtn.classList.add('hidden');
  els.typedSplitPreview.classList.remove('typed-preview-ok', 'typed-preview-err');
  if (!raw.trim()) {
    els.typedSplitPreview.textContent = 'Smart time: 1:23.5, 90, 1m30s, 130 → 1:30';
    return;
  }
  const dur = state.info ? state.info.durationMs : 0;
  const parsed = parseSmartTime(raw, dur);
  if (parsed.ms !== null) {
    let snapNote = '';
    if (els.kfSnapToggle.checked && state.info?.videoTrack) {
      const kf = state.splitter.findKeyframeMs(parsed.ms, SNAP_NEAREST);
      if (Math.abs(kf - parsed.ms) > 10) snapNote = ` (snaps to ${formatTime(kf, false)})`;
    }
    els.typedSplitPreview.textContent = `Will add: ${formatTime(parsed.ms, false)}${snapNote}`;
    els.typedSplitPreview.classList.add('typed-preview-ok');
    if (parsed.altMs !== undefined && parsed.altLabel) {
      els.typedAltBtn.textContent = `Use ${formatTime(parsed.altMs, false)} (${parsed.altLabel})`;
      els.typedAltBtn.dataset.ms = String(parsed.altMs);
      els.typedAltBtn.classList.remove('hidden');
    }
  } else {
    els.typedSplitPreview.textContent = parsed.error || 'Invalid time';
    els.typedSplitPreview.classList.add('typed-preview-err');
  }
}

function submitTypedSplitPoint() {
  if (!state.info) return;
  const parsed = parseSmartTime(els.typeSplitInput.value, state.info.durationMs);
  if (parsed.ms === null) {
    showBanner(parsed.error || 'Enter a valid split time.', 'warn');
    return;
  }
  addSplitPointAt(parsed.ms);
  els.typeSplitInput.value = '';
  updateTypedPreview();
  seekToMs(parsed.ms, { snap: els.kfSnapToggle.checked });
}

function addSplitPointAt(rawMs) {
  if (!state.info) return;
  const dur = state.info.durationMs;
  let p = Math.max(0, Math.min(dur, rawMs));
  if (els.kfSnapToggle.checked && state.info.videoTrack) {
    p = state.splitter.findKeyframeMs(p, SNAP_NEAREST);
  }
  if (p <= 50 || p >= dur - 50) {
    showBanner('Move away from the very start or end to add a split point.', 'warn');
    return;
  }
  if (state.splitPointsMs.some((x) => Math.abs(x - p) < 50)) {
    showBanner(`A split point already exists at ${formatTime(p, true)}.`, 'warn');
    return;
  }
  state.splitPointsMs.push(p);
  state.splitPointsMs.sort((a, b) => a - b);
  showBanner('');
  updateUI();
}

function generateEqualPoints() {
  if (!state.info) return;
  const dur = state.info.durationMs;
  const targets = [];

  if (state.equalSubmode === 'count') {
    const n = Math.max(2, Math.min(100, parseInt(els.equalPartsInput.value, 10) || 2));
    for (let i = 1; i < n; i++) {
      targets.push((dur * i) / n);
    }
  } else {
    const sec = Math.max(1, parseFloat(els.equalDurInput.value) || 30);
    const stepMs = sec * 1000;
    for (let t = stepMs; t < dur - 250; t += stepMs) {
      targets.push(t);
    }
  }

  const pts = [];
  for (const t of targets) {
    const snapped = (els.kfSnapToggle.checked && state.info.videoTrack)
      ? state.splitter.findKeyframeMs(t, SNAP_NEAREST)
      : Math.round(t);
    if (snapped > 50 && snapped < dur - 50 && !pts.some((x) => Math.abs(x - snapped) < 50)) {
      pts.push(snapped);
    }
  }
  pts.sort((a, b) => a - b);
  if (pts.length === 0) {
    showBanner('Video is too short for those settings.', 'warn');
    return;
  }
  state.splitPointsMs = pts;
  state.excludedKeys.clear();
  const modeLabel = els.kfSnapToggle.checked ? 'keyframe-aligned' : 'exact (no re-encode)';
  showBanner(`Generated ${pts.length + 1} ${modeLabel} parts.`, 'ok');
  updateUI();
}

/* ---------- UI Rendering ---------- */

function updateUI() {
  if (!state.info) return;
  const isRange = state.mode === 'range';
  els.segmentListSection.classList.toggle('hidden', isRange);

  if (isRange) {
    updateRangePreview();
    renderTimelineOverlay([]);
  } else {
    const segs = getPointSegments();
    renderSegmentList(segs);
    renderTimelineOverlay(segs);
    const selectedCount = segs.filter((s) => s.checked).length;
    els.startSplitBtn.disabled = selectedCount === 0;
    els.startSplitBtn.textContent = selectedCount > 0
      ? `Start Splitting (${selectedCount} ${selectedCount === 1 ? 'clip' : 'clips'})`
      : 'Add Split Points First';
  }
}

function updateRangePreview() {
  const s = state.rangeStartMs;
  const e = state.rangeEndMs;
  const snapEnd = els.snapEndKfCheck.checked;
  if (!Number.isFinite(s) || !Number.isFinite(e) || e <= s) {
    els.rangePreviewInfo.textContent = 'End time must be after start time.';
    els.startSplitBtn.disabled = true;
    els.startSplitBtn.textContent = 'Invalid Time Range';
    return;
  }
  try {
    const startSnapMode = els.kfSnapToggle.checked ? SNAP_FLOOR : SNAP_EXACT;
    const res = state.splitter.resolveRange(s, e, {
      startSnapMode,
      snapEndKeyframe: snapEnd,
    });
    const dur = res.endMs - res.startMs;
    const estBytes = state.info.durationMs > 0
      ? (state.file.size * dur) / state.info.durationMs
      : 0;
    const modeLabel = els.kfSnapToggle.checked ? 'keyframe start' : 'exact edit-list, no re-encode';
    els.rangePreviewInfo.textContent =
      `Lossless cut (${modeLabel}): ${formatTime(res.startMs)} → ${formatTime(res.endMs)} (${formatTime(dur, false)}, ~${formatBytes(estBytes)})`;
    els.startSplitBtn.disabled = false;
    els.startSplitBtn.textContent = 'Export Lossless Clip';
  } catch (err) {
    els.rangePreviewInfo.textContent = err.message;
    els.startSplitBtn.disabled = true;
    els.startSplitBtn.textContent = 'Invalid Time Range';
  }
}

function renderTimelineOverlay(segs) {
  const dur = state.info.durationMs || 1;
  els.segmentHighlights.innerHTML = '';
  els.splitPins.innerHTML = '';

  if (state.mode === 'range') {
    if (state.rangeEndMs > state.rangeStartMs) {
      const band = document.createElement('div');
      band.className = 'seg-band range';
      band.style.left = `${Math.max(0, (state.rangeStartMs / dur) * 100)}%`;
      band.style.width = `${Math.min(100, ((state.rangeEndMs - state.rangeStartMs) / dur) * 100)}%`;
      els.segmentHighlights.appendChild(band);
    }
    return;
  }

  segs.forEach((seg, i) => {
    if (!seg.checked) return;
    const band = document.createElement('div');
    band.className = i % 2 === 1 ? 'seg-band alt' : 'seg-band';
    band.style.left = `${Math.max(0, (seg.startMs / dur) * 100)}%`;
    band.style.width = `${Math.max(0, ((seg.endMs - seg.startMs) / dur) * 100)}%`;
    els.segmentHighlights.appendChild(band);
  });

  state.splitPointsMs.forEach((p) => {
    const pin = document.createElement('div');
    pin.className = 'split-pin';
    pin.style.left = `${Math.max(0, Math.min(100, (p / dur) * 100))}%`;
    els.splitPins.appendChild(pin);
  });
}

function renderSegmentList(segs) {
  els.segmentList.innerHTML = '';
  if (segs.length === 0) {
    els.segmentSummary.textContent = 'No split points yet';
    return;
  }
  const checked = segs.filter((s) => s.checked).length;
  els.segmentSummary.textContent = `${checked} of ${segs.length} selected`;

  for (const seg of segs) {
    const dur = seg.endMs - seg.startMs;
    const estBytes = state.info.durationMs > 0
      ? (state.file.size * dur) / state.info.durationMs
      : 0;
    const num = String(seg.index + 1).padStart(2, '0');

    const row = document.createElement('div');
    row.className = 'seg-item';

    const cb = document.createElement('input');
    cb.type = 'checkbox';
    cb.checked = seg.checked;
    cb.ariaLabel = `Include segment ${num}`;
    cb.addEventListener('change', () => {
      if (cb.checked) state.excludedKeys.delete(seg.key);
      else state.excludedKeys.add(seg.key);
      updateUI();
    });

    const body = document.createElement('div');
    body.className = 'seg-body';
    body.innerHTML = `
      <div class="seg-title">
        <span>#${num}</span>
        <span>${formatTime(seg.startMs, false)} → ${formatTime(seg.endMs, false)}</span>
      </div>
      <div class="seg-sub">${formatTime(dur, false)} • ~${formatBytes(estBytes)}</div>
    `;
    body.addEventListener('click', () => {
      seekToMs(seg.startMs, { snap: false });
    });

    row.appendChild(cb);
    row.appendChild(body);

    if (seg.pointIndexAfter >= 0) {
      const rmBtn = document.createElement('button');
      rmBtn.type = 'button';
      rmBtn.className = 'btn btn-danger-ghost';
      rmBtn.title = `Remove split point at ${formatTime(state.splitPointsMs[seg.pointIndexAfter], true)}`;
      rmBtn.textContent = '×';
      rmBtn.addEventListener('click', () => {
        state.splitPointsMs.splice(seg.pointIndexAfter, 1);
        updateUI();
      });
      row.appendChild(rmBtn);
    }

    els.segmentList.appendChild(row);
  }
}

/* ---------- Splitting & Exporting ---------- */

async function runSplit() {
  if (!state.info || !state.file) return;
  revokeExports();

  const baseName = stripExtension(state.file.name);
  const ext = getOutputExt(state.file.name);
  let jobs = [];

  if (state.mode === 'range') {
    jobs = [{
      name: `${baseName}_clip.${ext}`,
      reqStartMs: state.rangeStartMs,
      reqEndMs: state.rangeEndMs,
      startSnapMode: els.kfSnapToggle.checked ? SNAP_FLOOR : SNAP_EXACT,
      snapEndKeyframe: els.snapEndKfCheck.checked,
    }];
  } else {
    const segs = getPointSegments().filter((s) => s.checked);
    jobs = segs.map((s, idx) => ({
      name: `${baseName}${String(idx + 1).padStart(2, '0')}.${ext}`,
      reqStartMs: s.reqStartMs,
      reqEndMs: s.reqEndMs,
      startSnapMode: s.startSnapMode,
      snapEndKeyframe: s.snapEndKeyframe,
    }));
  }

  if (jobs.length === 0) return;

  els.startSplitBtn.disabled = true;
  els.progressWrap.classList.remove('hidden');
  els.progressFill.style.width = '0%';
  els.progressText.textContent = `Preparing ${jobs.length} clip(s)...`;
  showBanner('');

  const tStart = performance.now();
  try {
    for (let i = 0; i < jobs.length; i++) {
      const job = jobs[i];
      els.progressText.textContent = `Splitting ${job.name} (${i + 1}/${jobs.length})...`;
      await new Promise((r) => setTimeout(r, 0));

      let blob;
      let out;
      if (state.file.isRemote) {
        out = state.splitter.buildSegmentRaw(job.reqStartMs, job.reqEndMs, {
          startSnapMode: job.startSnapMode,
          snapEndKeyframe: job.snapEndKeyframe,
        });
        blob = await assembleRemoteSegment(state.file, out, (loaded, total) => {
          const frac = total > 0 ? loaded / total : 1;
          const pct = Math.round(((i + frac) / jobs.length) * 100);
          els.progressFill.style.width = `${pct}%`;
          els.progressText.textContent =
            `Fetching ${job.name}: ${formatBytes(loaded)} / ${formatBytes(total)} (${i + 1}/${jobs.length})`;
        });
      } else {
        out = state.splitter.buildSegment(job.reqStartMs, job.reqEndMs, {
          startSnapMode: job.startSnapMode,
          snapEndKeyframe: job.snapEndKeyframe,
        });
        blob = out.blob;
      }
      const url = URL.createObjectURL(blob);
      state.exports.push({
        name: job.name,
        blob,
        url,
        startMs: out.actualStartMs,
        endMs: out.actualEndMs,
        size: blob.size,
        elapsedMs: out.elapsedMs,
        copyRanges: out.copyRanges,
      });

      const pct = Math.round(((i + 1) / jobs.length) * 100);
      els.progressFill.style.width = `${pct}%`;
    }

    const totalMs = Math.round(performance.now() - tStart);
    renderResults(totalMs);
    els.progressText.textContent = 'Done!';
    els.resultsCard.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  } catch (err) {
    console.error(err);
    showBanner(`Split failed: ${err.message || err}`, 'error');
  } finally {
    setTimeout(() => els.progressWrap.classList.add('hidden'), 600);
    updateUI();
  }
}

function triggerDownload(item) {
  const a = document.createElement('a');
  a.href = item.url;
  a.download = item.name;
  document.body.appendChild(a);
  a.click();
  a.remove();
}

function canShareFiles(item) {
  try {
    if (!navigator.share || !navigator.canShare) return false;
    const f = new File([item.blob], item.name, { type: 'video/mp4' });
    return navigator.canShare({ files: [f] });
  } catch {
    return false;
  }
}

function renderResults(totalMs) {
  els.resultsCard.classList.remove('hidden');
  els.resultsMeta.textContent =
    `Created ${state.exports.length} lossless ${state.exports.length === 1 ? 'clip' : 'clips'} in ${totalMs} ms • Zero re-encoding`;
  els.downloadAllBtn.classList.toggle('hidden', state.exports.length < 2);
  els.resultsList.innerHTML = '';

  for (const item of state.exports) {
    const dur = item.endMs - item.startMs;
    const card = document.createElement('div');
    card.className = 'result-item';

    const nameEl = document.createElement('div');
    nameEl.className = 'result-name';
    nameEl.textContent = item.name;

    const renameRow = document.createElement('div');
    renameRow.className = 'result-rename-row hidden';
    const renameInput = document.createElement('input');
    renameInput.type = 'text';
    renameInput.className = 'input';
    const saveRenameBtn = document.createElement('button');
    saveRenameBtn.type = 'button';
    saveRenameBtn.className = 'btn btn-primary btn-xs';
    saveRenameBtn.textContent = 'Save';
    const cancelRenameBtn = document.createElement('button');
    cancelRenameBtn.type = 'button';
    cancelRenameBtn.className = 'btn btn-secondary btn-xs';
    cancelRenameBtn.textContent = 'Cancel';

    const applyRename = () => {
      const ext = getOutputExt(item.name);
      const raw = renameInput.value.trim().replace(/[\\/:*?"<>|]/g, '_');
      if (!raw) {
        showBanner('Filename cannot be empty.', 'warn');
        return;
      }
      const next = raw.toLowerCase().endsWith(`.${ext}`) ? raw : `${raw}.${ext}`;
      item.name = next;
      nameEl.textContent = next;
      renameRow.classList.add('hidden');
      nameEl.classList.remove('hidden');
      showBanner(`Renamed clip to ${next}`, 'ok');
    };
    saveRenameBtn.addEventListener('click', applyRename);
    renameInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') applyRename();
      if (e.key === 'Escape') {
        renameRow.classList.add('hidden');
        nameEl.classList.remove('hidden');
      }
    });
    cancelRenameBtn.addEventListener('click', () => {
      renameRow.classList.add('hidden');
      nameEl.classList.remove('hidden');
    });
    renameRow.appendChild(renameInput);
    renameRow.appendChild(saveRenameBtn);
    renameRow.appendChild(cancelRenameBtn);

    const metaEl = document.createElement('div');
    metaEl.className = 'result-meta';
    metaEl.textContent =
      `${formatTime(item.startMs, false)} → ${formatTime(item.endMs, false)} (${formatTime(dur, false)}) • ${formatBytes(item.size)} • ${item.copyRanges} ${item.copyRanges === 1 ? 'slice' : 'slices'}`;

    const actions = document.createElement('div');
    actions.className = 'result-actions';

    const previewBtn = document.createElement('button');
    previewBtn.type = 'button';
    previewBtn.className = 'btn btn-secondary btn-sm';
    previewBtn.textContent = 'Preview';
    previewBtn.addEventListener('click', () => openPreviewModal(item));

    const renameBtn = document.createElement('button');
    renameBtn.type = 'button';
    renameBtn.className = 'btn btn-secondary btn-sm';
    renameBtn.textContent = 'Rename';
    renameBtn.addEventListener('click', () => {
      renameInput.value = stripExtension(item.name);
      nameEl.classList.add('hidden');
      renameRow.classList.remove('hidden');
      renameInput.focus();
      renameInput.select();
    });

    const dlBtn = document.createElement('button');
    dlBtn.type = 'button';
    dlBtn.className = 'btn btn-primary btn-sm';
    dlBtn.textContent = 'Download';
    dlBtn.addEventListener('click', () => triggerDownload(item));

    actions.appendChild(previewBtn);
    actions.appendChild(renameBtn);
    if (canShareFiles(item)) {
      const shareBtn = document.createElement('button');
      shareBtn.type = 'button';
      shareBtn.className = 'btn btn-secondary btn-sm';
      shareBtn.textContent = 'Share';
      shareBtn.addEventListener('click', async () => {
        try {
          const f = new File([item.blob], item.name, { type: 'video/mp4' });
          await navigator.share({ files: [f], title: stripExtension(item.name) });
        } catch (err) {
          if (err && err.name !== 'AbortError') showBanner(`Share failed: ${err.message}`, 'warn');
        }
      });
      actions.appendChild(shareBtn);
    }
    actions.appendChild(dlBtn);

    if (state.info && state.info.videoTrack) {
      const ytBtn = document.createElement('button');
      ytBtn.type = 'button';
      ytBtn.className = 'btn btn-youtube btn-sm';
      ytBtn.textContent = 'Upload to YouTube';
      ytBtn.addEventListener('click', async () => {
        if (canShareFiles(item)) {
          try {
            const f = new File([item.blob], item.name, { type: 'video/mp4' });
            await navigator.share({ files: [f], title: stripExtension(item.name) });
            return;
          } catch (err) {
            if (err && err.name === 'AbortError') return;
          }
        }
        triggerDownload(item);
        window.open('https://studio.youtube.com/', '_blank', 'noopener,noreferrer');
        showBanner('Clip downloaded — select it in YouTube Studio to upload.', 'ok');
      });
      actions.appendChild(ytBtn);
    }

    card.appendChild(nameEl);
    card.appendChild(renameRow);
    card.appendChild(metaEl);
    card.appendChild(actions);
    els.resultsList.appendChild(card);
  }
}

function openPreviewModal(item) {
  els.modalTitle.textContent = item.name;
  els.modalVideo.src = item.url;
  els.modalMeta.textContent =
    `${formatTime(item.startMs, true)} → ${formatTime(item.endMs, true)} • ${formatBytes(item.size)} • built in ${item.elapsedMs.toFixed(1)} ms`;
  els.previewModal.classList.remove('hidden');
  els.modalVideo.play().catch(() => {});
}

function closePreviewModal() {
  els.modalVideo.pause();
  els.modalVideo.removeAttribute('src');
  els.modalVideo.load();
  els.previewModal.classList.add('hidden');
}

/* ---------- Mode Switching ---------- */

function setMode(mode) {
  state.mode = mode;
  document.querySelectorAll('.tab').forEach((btn) => {
    const active = btn.dataset.mode === mode;
    btn.classList.toggle('active', active);
    btn.setAttribute('aria-selected', String(active));
  });
  els.panelPoints.classList.toggle('hidden', mode !== 'points');
  els.panelRange.classList.toggle('hidden', mode !== 'range');
  els.panelEqual.classList.toggle('hidden', mode !== 'equal');
  updateUI();
}

function setEqualSubmode(sub) {
  state.equalSubmode = sub;
  els.equalByCountBtn.classList.toggle('active', sub === 'count');
  els.equalByDurBtn.classList.toggle('active', sub === 'duration');
  els.equalCountRow.classList.toggle('hidden', sub !== 'count');
  els.equalDurRow.classList.toggle('hidden', sub !== 'duration');
}

/* ---------- Event Listeners ---------- */

els.openBtn.addEventListener('click', () => els.fileInput.click());
els.urlModalBtn.addEventListener('click', openUrlModal);
els.pickHeroBtn.addEventListener('click', () => els.fileInput.click());
els.heroUrlBtn.addEventListener('click', () => handleUrlLoad(els.heroUrlInput.value, els.heroYtdlpBox));
els.heroUrlInput.addEventListener('keydown', (e) => {
  if (e.key === 'Enter') handleUrlLoad(els.heroUrlInput.value, els.heroYtdlpBox);
});
els.heroUrlInput.addEventListener('input', () => {
  const val = els.heroUrlInput.value.trim();
  if (isYouTubeUrl(val)) renderYtDlpBox(els.heroYtdlpBox, val, { highlighted: true });
  else els.heroYtdlpBox.classList.add('hidden');
});
els.modalUrlLoadBtn.addEventListener('click', () =>
  handleUrlLoad(els.modalUrlInput.value, els.modalYtdlpBox, { closeModalOnSuccess: true })
);
els.modalUrlInput.addEventListener('keydown', (e) => {
  if (e.key === 'Enter') {
    handleUrlLoad(els.modalUrlInput.value, els.modalYtdlpBox, { closeModalOnSuccess: true });
  }
});
els.modalUrlInput.addEventListener('input', () => {
  const val = els.modalUrlInput.value.trim();
  renderYtDlpBox(els.modalYtdlpBox, val, { highlighted: isYouTubeUrl(val) });
});
els.closeUrlModalBtn.addEventListener('click', closeUrlModal);
els.urlModalBackdrop.addEventListener('click', closeUrlModal);
els.fileInput.addEventListener('change', () => {
  const file = els.fileInput.files && els.fileInput.files[0];
  if (file) handleFileSelected(file);
  els.fileInput.value = '';
});

['dragenter', 'dragover'].forEach((ev) => {
  els.dropZone.addEventListener(ev, (e) => {
    e.preventDefault();
    els.dropZone.classList.add('dragover');
  });
});
['dragleave', 'drop'].forEach((ev) => {
  els.dropZone.addEventListener(ev, (e) => {
    e.preventDefault();
    els.dropZone.classList.remove('dragover');
  });
});
els.dropZone.addEventListener('drop', (e) => {
  const file = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
  if (file) handleFileSelected(file);
});

els.playPauseBtn.addEventListener('click', () => {
  if (!state.info) return;
  if (els.videoEl.paused) {
    state.previewStopAtMs = null;
    els.videoEl.play().catch(() => {});
  } else {
    els.videoEl.pause();
  }
});

els.videoEl.addEventListener('play', () => {
  els.playIcon.classList.add('hidden');
  els.pauseIcon.classList.remove('hidden');
});
els.videoEl.addEventListener('pause', () => {
  els.playIcon.classList.remove('hidden');
  els.pauseIcon.classList.add('hidden');
});
els.videoEl.addEventListener('error', () => {
  if (state.info) {
    showBanner('Browser cannot preview this codec here, but lossless WASM splitting still works.', 'warn');
  }
});

window.addEventListener('keydown', (e) => {
  if (e.code === 'Space' && state.info && !['INPUT', 'TEXTAREA', 'BUTTON'].includes(document.activeElement?.tagName)) {
    e.preventDefault();
    els.playPauseBtn.click();
  }
});

els.videoEl.addEventListener('timeupdate', () => {
  if (!state.info) return;
  const ms = getCurrentMs();
  els.seekSlider.value = String(Math.round(ms));
  els.curTimeLabel.textContent = formatTime(ms, false);
  if (document.activeElement !== els.timeInput) {
    els.timeInput.value = formatTime(ms, true);
  }
  if (state.previewStopAtMs !== null && ms >= state.previewStopAtMs) {
    els.videoEl.pause();
    state.previewStopAtMs = null;
  }
});

els.seekSlider.addEventListener('input', () => {
  if (!state.info) return;
  const ms = Number(els.seekSlider.value);
  els.curTimeLabel.textContent = formatTime(ms, false);
  els.timeInput.value = formatTime(ms, true);
  els.videoEl.currentTime = ms / 1000;
});
els.seekSlider.addEventListener('change', () => {
  if (!state.info || !els.kfSnapToggle.checked) return;
  seekToMs(Number(els.seekSlider.value), { snap: true });
});

els.timeInput.addEventListener('change', () => {
  const ms = parseTimeMs(els.timeInput.value);
  if (Number.isFinite(ms)) seekToMs(ms);
});

els.prevKfBtn.addEventListener('click', () => jumpKeyframe(-1));
els.nextKfBtn.addEventListener('click', () => jumpKeyframe(1));
els.back1sBtn.addEventListener('click', () => seekToMs(getCurrentMs() - 1000, { snap: els.kfSnapToggle.checked }));
els.fwd1sBtn.addEventListener('click', () => seekToMs(getCurrentMs() + 1000, { snap: els.kfSnapToggle.checked }));
els.backFrameBtn.addEventListener('click', () => {
  const step = state.info ? 1000 / Math.max(1, state.info.fps) : 33.33;
  seekToMs(getCurrentMs() - step, { snap: false });
});
els.fwdFrameBtn.addEventListener('click', () => {
  const step = state.info ? 1000 / Math.max(1, state.info.fps) : 33.33;
  seekToMs(getCurrentMs() + step, { snap: false });
});

document.querySelectorAll('.tab').forEach((btn) => {
  btn.addEventListener('click', () => setMode(btn.dataset.mode));
});

els.addPointBtn.addEventListener('click', () => addSplitPointAt(getCurrentMs()));
els.typeSplitInput.addEventListener('input', updateTypedPreview);
els.typeSplitInput.addEventListener('keydown', (e) => {
  if (e.key === 'Enter') submitTypedSplitPoint();
});
els.addTypedPointBtn.addEventListener('click', submitTypedSplitPoint);
els.typedAltBtn.addEventListener('click', () => {
  const alt = Number(els.typedAltBtn.dataset.ms);
  if (Number.isFinite(alt)) {
    addSplitPointAt(alt);
    els.typeSplitInput.value = '';
    updateTypedPreview();
    seekToMs(alt, { snap: els.kfSnapToggle.checked });
  }
});
els.kfSnapToggle.addEventListener('change', () => {
  updateTypedPreview();
  updateUI();
});
els.clearPointsBtn.addEventListener('click', () => {
  state.splitPointsMs = [];
  state.excludedKeys.clear();
  showBanner('');
  updateUI();
});

els.setStartBtn.addEventListener('click', () => {
  if (!state.info) return;
  const ms = els.kfSnapToggle.checked
    ? state.splitter.findKeyframeMs(getCurrentMs(), SNAP_FLOOR)
    : getCurrentMs();
  state.rangeStartMs = Math.round(ms);
  els.rangeStartInput.value = formatTime(state.rangeStartMs, true);
  updateUI();
});
els.setEndBtn.addEventListener('click', () => {
  if (!state.info) return;
  const ms = els.snapEndKfCheck.checked
    ? state.splitter.findKeyframeMs(getCurrentMs(), SNAP_NEAREST)
    : getCurrentMs();
  state.rangeEndMs = Math.round(ms);
  els.rangeEndInput.value = formatTime(state.rangeEndMs, true);
  updateUI();
});
els.rangeStartInput.addEventListener('change', () => {
  const ms = parseTimeMs(els.rangeStartInput.value);
  if (Number.isFinite(ms)) state.rangeStartMs = ms;
  updateUI();
});
els.rangeEndInput.addEventListener('change', () => {
  const ms = parseTimeMs(els.rangeEndInput.value);
  if (Number.isFinite(ms)) state.rangeEndMs = ms;
  updateUI();
});
els.snapEndKfCheck.addEventListener('change', updateUI);
els.previewRangeBtn.addEventListener('click', () => {
  if (!state.info || state.rangeEndMs <= state.rangeStartMs) return;
  try {
    const res = state.splitter.resolveRange(state.rangeStartMs, state.rangeEndMs, {
      startSnapMode: SNAP_FLOOR,
      snapEndKeyframe: els.snapEndKfCheck.checked,
    });
    seekToMs(res.startMs, { snap: false });
    state.previewStopAtMs = res.endMs;
    els.videoEl.play().catch(() => {});
  } catch (err) {
    showBanner(err.message, 'warn');
  }
});

els.equalByCountBtn.addEventListener('click', () => setEqualSubmode('count'));
els.equalByDurBtn.addEventListener('click', () => setEqualSubmode('duration'));
document.querySelectorAll('[data-parts]').forEach((btn) => {
  btn.addEventListener('click', () => {
    els.equalPartsInput.value = btn.dataset.parts;
    generateEqualPoints();
  });
});
document.querySelectorAll('[data-dur]').forEach((btn) => {
  btn.addEventListener('click', () => {
    els.equalDurInput.value = btn.dataset.dur;
    generateEqualPoints();
  });
});
els.generateEqualBtn.addEventListener('click', generateEqualPoints);

els.startSplitBtn.addEventListener('click', runSplit);
els.downloadAllBtn.addEventListener('click', async () => {
  for (let i = 0; i < state.exports.length; i++) {
    triggerDownload(state.exports[i]);
    if (i + 1 < state.exports.length) {
      await new Promise((r) => setTimeout(r, 350));
    }
  }
});

els.closeModalBtn.addEventListener('click', closePreviewModal);
els.modalBackdrop.addEventListener('click', closePreviewModal);

window.addEventListener('beforeunload', () => {
  revokeExports();
  revokeSourceUrl();
});

// Preload WASM silently on startup
ensureWasm().catch((err) => {
  showBanner(`Failed to initialize WebAssembly: ${err.message}`, 'error');
});
