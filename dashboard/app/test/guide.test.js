import test from 'node:test';
import assert from 'node:assert/strict';
import { TOPICS, TOUR, bugsFor, placeName } from '../src/guide.js';

test('every bug type the engine reports has a topic', () => {
  const covered = TOPICS.flatMap(t => t.types);
  for (const type of ['LEAK', 'USE_AFTER_FREE', 'DOUBLE_FREE', 'INVALID_FREE', 'OVERFLOW', 'UNDERFLOW'])
    assert.ok(covered.includes(type), type);
});

test('bugsFor picks only the bugs of a topic', () => {
  const events = [{ type: 'ALLOC' }, { type: 'BUG', bug: 'LEAK' }, { type: 'BUG', bug: 'UNDERFLOW' }];
  const count = id => bugsFor(events, TOPICS.find(t => t.id === id)).length;
  assert.equal(count('leak'), 1);
  assert.equal(count('overflow'), 1);
  assert.equal(count('basics'), 0);
});

test('tour targets are unique', () => {
  assert.equal(new Set(TOUR.map(s => s.target)).size, TOUR.length);
});

test('placeName drops the allocator name and offset', () => {
  assert.equal(placeName('malloc@make_node+0x1f'), 'make_node');
  assert.equal(placeName('sched_reap_task'), 'sched_reap_task');
});
