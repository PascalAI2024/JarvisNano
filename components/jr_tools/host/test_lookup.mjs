// Run the exact generated C template with a stub gateway and a real timer.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { performance } from "node:perf_hooks";

const source = readFileSync(new URL("../src/jr_tools_templates.c", import.meta.url), "utf8");
const header = readFileSync(new URL("../include/jr_tools/jr_tools.h", import.meta.url), "utf8");
const cap = Number(header.match(/JR_TOOLS_RESPONSE_CAP\s+(\d+)U/)[1]);
const template = source.slice(source.indexOf("/* BEGIN LOOK_UP GENERATED"), source.indexOf("/* END LOOK_UP GENERATED"));
const [prefix, suffix] = Array.from(template.matchAll(/"(?:[^"\\]|\\.)*"/g), m => JSON.parse(m[0])).slice(2);
const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
const day = "Tuesday, December 22, 2026";
class EasternDate extends Date {
  constructor() { super("2026-12-23T01:00:00Z"); }
}

const question = 'Who said "on air"? \\ 🎙\nAnd when?';
const program = new AsyncFunction("jarvis", "Date", prefix + JSON.stringify(question) + suffix);
const hit = (id, extra = {}) => ({ link: `result-${id}`, title: `Title ${id}`, snippet: `Snippet ${id}`, ...extra });
const rows = (...results) => ({ results });
const failed = () => { throw new Error("search unavailable"); };
async function run(name, first, second) {
  const calls = [];
  const result = await program({ websearch: query => {
    calls.push(query);
    return calls.length === 1 ? first() : second();
  } }, EasternDate);
  assert.deepEqual(calls, [question, `${question} December 22, 2026`]);
  const body = JSON.stringify({ result });
  const size = Buffer.byteLength(body, "utf8");
  assert.ok(size + 1 <= cap, `needs ${size + 1} bytes in the result slot`);
  assert.deepEqual(JSON.parse(body).result, result);
  console.log(`${name}: ${size} bytes/${cap} (NUL excluded)`);
  return result;
}

{
  let finishFirst;
  const result = await run("normal / parallel", () => new Promise(resolve => { finishFirst = resolve; }), () => {
    finishFirst(rows(hit(1, { snippet: " **A**\n result ", date: "9 hours ago" }), hit(2)));
    return rows(hit(3), hit(4, { snippet: "" }));
  });
  assert.equal(result.today, day);
  assert.deepEqual(result.results.map(row => row.title), ["Title 1", "Title 3", "Title 2"]);
  assert.equal(result.results[0].text, "A result");
  assert.equal(result.results[0].date, "9 hours ago");
}

{
  const result = await run("duplicate links", () => rows(hit(1), hit(2)), () => rows(hit(1, { title: "duplicate" }), hit(3)));
  assert.deepEqual(result.results.map(row => row.title), ["Title 1", "Title 2", "Title 3"]);
}

{
  const result = await run("one search failed", failed, () => rows(hit(2)));
  assert.deepEqual(result.results.map(row => row.title), ["Title 2"]);
}

{
  const start = performance.now();
  const result = await run("slow search capped", () => rows(hit(1)), () => new Promise(() => {}));
  const ms = performance.now() - start;
  assert.ok(ms >= 7950 && ms < 12000, `8 s timeout took ${ms} ms`);
  assert.deepEqual(result.results.map(row => row.title), ["Title 1"]);
  console.log(`timeout elapsed: ${Math.round(ms)} ms`);
}

{
  const result = await run("both failed", failed, () => Promise.reject(new Error("unavailable")));
  assert.deepEqual(result, { error: "nothing found; say so, do not guess" });
}

{
  const glyphs = "日".repeat(350);
  const first = [41, 42, 43, 44].map(i => hit(i, { title: `${i} ${glyphs}`, snippet: glyphs, date: glyphs }));
  const second = [51, 52, 53, 54].map(i => hit(i, { title: `${i} ${glyphs}`, snippet: glyphs, date: glyphs }));
  const result = await run("large UTF-8 body", () => rows(...first), () => rows(...second));
  assert.deepEqual(result.results.map(row => row.title.slice(0, 2)), ["41", "51"]);
  assert.equal(result.results[0].text.length, 300);
}
