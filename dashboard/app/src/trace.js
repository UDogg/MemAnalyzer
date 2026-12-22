// Pure trace analysis: no React or DOM here, so it can be unit tested.

// Heap bytes between two neighbouring blocks that are not a hole: guards and
// red zone (reported by the engine) plus malloc's own header and rounding.
const MALLOC_SLOP = 24;
const DEFAULT_OVERHEAD = 160;
// A gap this large separates two memory regions rather than being a hole.
const REGION_GAP = 1 << 20;

// Rebuilds a trace whose program died before the file was closed.
function recover(text) {
  const events = [];
  for (const line of text.split('\n')) {
    try {
      const e = JSON.parse(line.trim().replace(/,$/, ''));
      if (e?.type) events.push(e);
    } catch { /* header, or a half-written last line */ }
  }
  const of = type => events.filter(e => e.type === type);
  const bugs = of('BUG');
  const count = (...names) => bugs.filter(b => names.includes(b.bug)).length;
  return { truncated: true, events, stats: {
    total_allocs: of('ALLOC').length,
    total_frees: of('FREE').length,
    total_reallocs: of('REALLOC').length,
    total_bytes_allocated: of('ALLOC').reduce((n, e) => n + e.size, 0)
      + of('REALLOC').reduce((n, e) => n + e.new_size, 0),
    peak_live_bytes: events.reduce((n, e) => Math.max(n, e.live_bytes), 0),
    current_live_bytes: events.at(-1)?.live_bytes ?? 0,
    bugs_detected: bugs.length,
    canary_violations: count('OVERFLOW', 'UNDERFLOW'),
  } };
}

export function parseTrace(text) {
  let data;
  try {
    data = JSON.parse(text);
  } catch (err) {
    if (!text.startsWith('{\n  "events": [')) throw err;
    return recover(text);
  }
  if (!data || !Array.isArray(data.events) || !data.stats)
    throw new Error('not a MemAnalyzer trace (needs "events" and "stats")');
  return data;
}

// At most `limit` items, evenly spaced, always keeping the last one.
export function sample(items, limit) {
  if (items.length <= limit) return items;
  const step = (items.length - 1) / (limit - 1);
  return Array.from({ length: limit }, (_, i) => items[Math.round(i * step)]);
}

export function holesOf(blocks, overhead) {
  const sorted = [...blocks].sort((a, b) => a.start - b.start);
  const holes = [];
  for (let i = 1; i < sorted.length; i++) {
    const gap = sorted[i].start - (sorted[i - 1].start + sorted[i - 1].size);
    const free = gap - overhead - MALLOC_SLOP;
    if (free > 0 && gap < REGION_GAP) holes.push(free);
  }
  return holes;
}

// External fragmentation: the share of hole bytes outside the largest hole.
export function fragmentationScore(holes) {
  if (!holes.length) return 0;
  const total = holes.reduce((a, b) => a + b, 0);
  return 1 - holes.reduce((a, b) => Math.max(a, b), 0) / total;
}

const isHeapOp = e => e.type === 'ALLOC' || e.type === 'FREE' || e.type === 'REALLOC';

function apply(live, e) {
  if (e.type === 'FREE') { live.delete(e.addr); return; }
  if (e.type === 'REALLOC') live.delete(e.old_ptr);
  live.set(e.addr, {
    addr: e.addr, start: parseInt(e.addr, 16), size: e.size, site: e.site,
  });
}

// Heap summaries at up to `limit` allocator calls. Block lists aren't kept,
// so long traces stay small; use blocksAt() for the heap at one step.
export function replay({ events, stats }, limit = 200) {
  const overhead = stats.block_overhead ?? DEFAULT_OVERHEAD;
  const ops = events.filter(isHeapOp);
  const wanted = new Set(sample(ops.map((_, i) => i), limit));
  const live = new Map();
  const frames = [];
  ops.forEach((e, step) => {
    apply(live, e);
    if (!wanted.has(step)) return;
    const holes = holesOf(live.values(), overhead);
    frames.push({
      step,
      liveCount: live.size,
      holeBytes: holes.reduce((a, b) => a + b, 0),
      largestHole: holes.reduce((a, b) => Math.max(a, b), 0),
      score: fragmentationScore(holes),
    });
  });
  return frames;
}

export function blocksAt({ events }, step) {
  const live = new Map();
  events.filter(isHeapOp).slice(0, step + 1).forEach(e => apply(live, e));
  return [...live.values()];
}

export function hotspots(events, limit = 10) {
  const sites = new Map();
  for (const e of events) {
    if (e.type !== 'ALLOC' && e.type !== 'REALLOC') continue;
    const s = sites.get(e.site) ?? { site: e.site, count: 0, bytes: 0 };
    s.count++;
    s.bytes += e.size;
    sites.set(e.site, s);
  }
  return [...sites.values()]
    .sort((a, b) => b.count - a.count || b.bytes - a.bytes)
    .slice(0, limit);
}

export function sizeBuckets(events) {
  const limits = [8, 16, 32, 64, 128, 256, Infinity];
  const buckets = limits.map((max, i) => {
    const min = i ? limits[i - 1] + 1 : 0;
    const label = max === Infinity ? '>256' : i ? `${min}-${max}` : '≤8';
    return { label, min, max, count: 0, bytes: 0 };
  });
  for (const e of events) {
    if (e.type !== 'ALLOC') continue;
    const b = buckets.find(x => e.size <= x.max);
    b.count++;
    b.bytes += e.size;
  }
  return buckets;
}

export function fmtBytes(n) {
  if (n >= 1048576) return `${(n / 1048576).toFixed(2)}MB`;
  if (n >= 1024) return `${(n / 1024).toFixed(1)}KB`;
  return `${n}B`;
}
