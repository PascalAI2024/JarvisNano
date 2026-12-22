import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

const root = fileURLToPath(new URL('../', import.meta.url));
const { prefix, suffix } = JSON.parse(execFileSync('python3', ['-B', '-c', `
import json, runpy
probe = runpy.run_path('scripts/tools-template-probe.py')
print(json.dumps(probe['load_firmware']()[0]['board_poll']))
`], { cwd: root, encoding: 'utf8' }));
const projectId = 'example-board-'.padEnd(48, 'x');
const base = 1800000000000;
const stamp = t => new Date(base + t).toISOString();
const input = (q, t = 0) => `${q}:${base + t}`;
const outcome = (sequence, status, workItemId, t, text) => ({
  sequence, type: `work_item.${status}`, at: stamp(t), workItemId,
  details: status === 'completed' ? { result: { summary: text } } : { reason: text },
});
const page = (nextCursor, entries = [], { hasMore = false, cursorGap = false, time = 1000 } = {}) =>
  ({ nextCursor, entries, hasMore, cursorGap, generatedAt: stamp(time) });
const briefing = q => ['coordinatorBriefing', { projectId, afterSequence: q, limit: 200 }];
const item = id => ['listWorkItems', { projectId, workItemId: id, detail: 'summary' }];
const resync = ['listWorkItems', { projectId, detail: 'summary', status: ['completed', 'blocked'] }];
const finish = (q, c, d, s = '', n = '', r = '', time = 1000) =>
  ({ p: projectId, q, m: base + time, c, d, s, n, r });

function gateway(replies) {
  let at = 0;
  const guard = (allowed, group) => new Proxy(Object.create(null), { get(_, name) {
    assert.ok(Object.hasOwn(allowed, name), `forbidden gateway access: ${group}${name}`);
    return allowed[name];
  } });
  const call = name => async args => {
    const reply = replies[at++];
    assert.ok(reply, `unexpected read: ${name}`);
    assert.deepEqual([name, args], reply[0]);
    return reply[1];
  };
  const jarvis = guard({ coordination: guard({ coordinatorBriefing: call('coordinatorBriefing'),
    listWorkItems: call('listWorkItems') }, 'coordination.') }, '');
  return { jarvis, done: () => assert.equal(at, replies.length) };
}

const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
function program(cursor) {
  const source = `const PJ=${JSON.stringify(projectId)};${prefix}${JSON.stringify(cursor)}${suffix}`;
  // Mutation is in memory only; the guard must reject any non-read method.
  return process.env.POLL_MUTATION ? source.replace(/C\.(coordinatorBriefing|listWorkItems)\(/g,
    (call, method) => method === process.env.POLL_MUTATION ? 'C.claimWorkItem(' : call) : source;
}
async function poll(cursor, replies) {
  const stub = gateway(replies);
  const result = await new AsyncFunction('jarvis', program(cursor))(stub.jarvis);
  stub.done();
  return result;
}

test('seed reads the current head and does not replay old outcomes', async () => {
  assert.deepEqual(await poll('seed', [[briefing(Number.MAX_SAFE_INTEGER), page(997)]]), finish(997, 0, 0));
});

test('invalid cursor never reaches the gateway', async () => {
  for (const cursor of ['', 'seed\n', '01:1', '0:-0', '0:0x1', '1: 1', '1:2\n', '1:2:3', '1',
    '9007199254740992:1', '0:9007199254740992', 'Infinity:1']) {
    await assert.rejects(poll(cursor, []), /invalid board cursor/);
  }
});

test('counts both outcomes for an item that was blocked then completed, not edits', async () => {
  const entries = [outcome(9, 'blocked', 'sample-a', 1, 'Waiting for review'),
    outcome(10, 'completed', 'sample-b', 2, 'Delivered'),
    outcome(11, 'blocked', 'sample-c', 3, 'Needs a label'),
    outcome(12, 'completed', 'sample-a', 4, 'Shipped'),
    outcome(13, 'updated', 'sample-b', 6, 'New title only')];
  const result = await poll(input(8), [[briefing(8), page(20, entries)],
    [item('sample-a'), [{ title: 'Sample A' }]]]);
  assert.deepEqual(result, finish(20, 4, 2, 'completed', 'Sample A', 'Shipped'));
  assert.deepEqual(await poll(`${result.q}:${result.m}`, [[briefing(20), page(21, [], { time: 1001 })]]),
    finish(21, 0, 0, '', '', '', 1001));
});

test('walks all five pages without skipping outcomes or looking up older titles', async () => {
  const reads = Array.from({ length: 5 }, (_, p) => {
    const start = 100 + p * 200;
    const batch = Array.from({ length: 200 }, (_, i) => outcome(start + i + 1,
      p === 4 ? 'blocked' : 'completed', `sample-${start + i + 1}`, p * 200 + i + 1, 'Report'));
    return [briefing(start), page(start + 200, batch, { hasMore: p < 4 })];
  });
  reads.push([item('sample-1100'), [{ title: 'Newest' }]]);
  assert.deepEqual(await poll(input(100), reads), finish(1100, 1000, 800, 'blocked', 'Newest', 'Report'));
});

test('retention gap uses terminal timestamps and merges concurrent events once', async () => {
  const overlap = outcome(901, 'blocked', 'sample-b', 60, 'Waiting');
  const concurrent = outcome(902, 'completed', 'sample-c', 860, 'Ready');
  const terminal = [
    { id: 'sample-b', title: 'Overlap', status: 'blocked', blockedAt: stamp(60), blockReason: 'Waiting' },
    { id: 'sample-c', title: 'Concurrent', status: 'completed', completedAt: stamp(860), resultSummary: 'Ready' },
    { id: 'sample-d', title: 'Pruned', status: 'completed', completedAt: stamp(50), resultSummary: 'Recovered' },
    { id: 'sample-e', title: 'Edited', status: 'completed', completedAt: stamp(5), updatedAt: stamp(900) },
    { id: 'sample-f', title: 'No terminal time', status: 'blocked', updatedAt: stamp(910) },
  ];
  assert.deepEqual(await poll(input(10, 7), [
    [briefing(10), page(901, [overlap], { cursorGap: true, time: 800 })], [resync, terminal],
    [briefing(901), page(903, [concurrent])], [item('sample-c'), [{ title: 'Concurrent' }]],
  ]), finish(903, 3, 2, 'completed', 'Concurrent', 'Ready'));
});

test('gap can announce a pruned block using the snapshot title without a lookup', async () => {
  assert.deepEqual(await poll(input(10), [
    [briefing(10), page(900, [], { cursorGap: true })],
    [resync, [{ id: 'sample-a', title: 'Recovered block', status: 'blocked', blockedAt: stamp(8),
      blockReason: 'Waiting for a decision' }]],
    [briefing(900), page(900)],
  ]), finish(900, 1, 0, 'blocked', 'Recovered block', 'Waiting for a decision'));
});

test('rejects a cursor page that would skip entries', async () => {
  await assert.rejects(poll(input(10), [[briefing(10), page(900,
    [outcome(11, 'completed', 'sample-a', 17, 'Finished')], { hasMore: true })]]), /invalid board briefing/);
});

test('keeps whole JSON under the firmware cap even with escaping and multibyte text', async t => {
  let largest = 0;
  for (const unit of ['"', '\\', '\ud800', '畫', '🌳', '\u0001']) {
    const text = unit.repeat(800);
    const result = await poll(input(5), [[briefing(5), page(Number.MAX_SAFE_INTEGER,
      [outcome(6, 'completed', 'sample-a', 28, text)])], [item('sample-a'), [{ title: text }]]]);
    const serialized = JSON.stringify(result);
    largest = Math.max(largest, Buffer.byteLength(serialized));
    assert.deepEqual(JSON.parse(serialized), result);
    assert.ok(result.n.length <= 56);
    assert.ok(result.r.length <= 160);
    assert.doesNotMatch(result.r, /[\uD800-\uDBFF]$/);
  }
  assert.ok(largest < 3072);
  t.diagnostic(`Largest serialized poll answer: ${largest} bytes / 3072`);
  const long = 'Useful opening sentence. ' + 'remaining-word '.repeat(20);
  const result = await poll(input(1), [[briefing(1), page(2, [outcome(2, 'blocked', 'sample-a', 55, long)])],
    [item('sample-a'), [{ title: 'useful-name '.repeat(10) }]]]);
  assert.equal(result.r, 'Useful opening sentence.');
  assert.equal(result.n, 'useful-name useful-name useful-name useful-name');
});
