import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  parseTrace, holesOf, fragmentationScore, replay, blocksAt, hotspots, sizeBuckets, sample,
} from '../src/trace.js';

const ev = (type, addr, size, extra = {}) =>
  ({ type, addr, size, site: 's', seq: 0, ts: 0, live_bytes: 0, ...extra });

test('adjacent blocks leave no holes', () => {
  const blocks = [{ start: 0, size: 16 }, { start: 16 + 184, size: 16 }];
  assert.deepEqual(holesOf(blocks, 160), []);
});

test('gaps beyond the overhead are holes; region jumps are not', () => {
  const blocks = [
    { start: 0, size: 16 }, { start: 300, size: 16 }, { start: 1 << 30, size: 16 },
  ];
  assert.deepEqual(holesOf(blocks, 160), [100]);
});

test('score is 0 for one hole and rises as free space splits', () => {
  assert.equal(fragmentationScore([]), 0);
  assert.equal(fragmentationScore([64]), 0);
  assert.equal(fragmentationScore([50, 50]), 0.5);
});

test('replay follows free and realloc', () => {
  const trace = { stats: {}, events: [
    ev('ALLOC', '0x1000', 16),
    ev('ALLOC', '0x2000', 16),
    ev('REALLOC', '0x3000', 32, { old_ptr: '0x1000' }),
    ev('BUG', '0x3000', 32),
    ev('FREE', '0x2000', 16),
  ] };
  assert.deepEqual(replay(trace).map(f => f.liveCount), [1, 2, 2, 1]);
  assert.deepEqual(blocksAt(trace, 3).map(b => b.addr), ['0x3000']);
});

test('hotspots and size buckets', () => {
  const events = [ev('ALLOC', '0x1', 8), ev('ALLOC', '0x2', 9), ev('ALLOC', '0x3', 999)];
  assert.equal(hotspots(events)[0].count, 3);
  assert.deepEqual(sizeBuckets(events).map(b => b.count), [1, 1, 0, 0, 0, 0, 1]);
});

test('parseTrace rejects other JSON', () => {
  assert.throws(() => parseTrace('{}'), /not a MemAnalyzer trace/);
});

test('recovers a trace cut off by a crash', () => {
  const text = '{\n  "events": [\n    {"type":"ALLOC","size":8,"live_bytes":8},\n    {"type":"AL';
  const t = parseTrace(text);
  assert.equal(t.truncated, true);
  assert.equal(t.stats.total_allocs, 1);
});

test('long traces are sampled, keeping both ends', () => {
  const items = Array.from({ length: 10000 }, (_, i) => i);
  const s = sample(items, 100);
  assert.deepEqual([s.length, s[0], s.at(-1)], [100, 0, 9999]);
});
