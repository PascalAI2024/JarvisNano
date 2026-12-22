// SPDX-License-Identifier: Apache-2.0
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

const host = fileURLToPath(new URL(".", import.meta.url));
const scratch = mkdtempSync(join(tmpdir(), "jr-spoken-job-"));
const executable = join(scratch, "build-program");
const AsyncFunction = Object.getPrototypeOf(async function () {}).constructor;
const footer = "\n\nAsked by voice on the JarvisNano and started by a tap on the device.";
const projectId = "example-board";
const id = "nano-example-001";
const sample = "Cherche \"l'été\" et vérifie \\ ${prix}. ";
const goal = Array.from(sample.repeat(8)).slice(0, 120).join("");
assert.equal(Array.from(goal).length, 120);
assert.ok(Buffer.byteLength(goal) > goal.length);

try {
  const cjson = "../../jr_transport/vendor/cJSON";
  execFileSync(process.env.CC || "cc", ["-std=gnu11", "-I../include",
    "-I../../jr_core/include", "-Istubs", `-I${cjson}`,
    "spoken_job_program.c", "../src/jr_tools_templates.c", `${cjson}/cJSON.c`,
    "-o", executable], { cwd: host });
  const build = text => new AsyncFunction("jarvis", execFileSync(executable,
    [projectId, text, id], { encoding: "utf8" }));

  const calls = [];
  const items = new Map();
  const jarvis = { coordination: { async createWorkItem(input) {
    calls.push(structuredClone(input));
    const { requestId, workItemId, title, description } = input;
    assert.equal(requestId, id);
    assert.equal(workItemId, id);
    assert.equal(input.projectId, projectId);
    assert.equal(title, Array.from(goal).slice(0, 80).join(""));
    assert.equal(description, goal + footer);
    if (items.has(workItemId)) return items.get(workItemId);
    items.set(workItemId, { id: workItemId, status: "open" });
    throw new Error("timed out after committing");
  } } };
  const approved = build(goal);
  await assert.rejects(approved(jarvis), /timed out after committing/);
  assert.deepEqual(await approved(jarvis), { id, status: "queued" });
  assert.equal(calls.length, 2);
  assert.deepEqual(calls[0], calls[1]);
  assert.equal(items.size, 1);

  // An HTTP 200 with a gateway error or no matching id cannot confirm a job.
  for (const bad of [undefined, { error: "rejected" }, { status: "open" }, { id: "other" }]) {
    const response = await approved({ coordination: { createWorkItem: () => bad } });
    assert.equal(response.status, undefined);
    assert.equal(response.id, undefined);
  }

  // The builder's first-80 operation is by code point, not UTF-16 unit.
  // The glass independently rejects unsupported (including astral) glyphs.
  const astral = "x".repeat(79) + "😀" + "trailing";
  await build(astral)({ coordination: { createWorkItem(input) {
    assert.equal(input.title, "x".repeat(79) + "😀");
    return { id };
  } } });
  console.log("spoken job program preserves the approved text and retry input");
} finally {
  rmSync(scratch, { recursive: true, force: true });
}
