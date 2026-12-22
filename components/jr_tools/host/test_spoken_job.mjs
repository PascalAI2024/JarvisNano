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
  const build = (text, tags = "") => new AsyncFunction("jarvis", execFileSync(executable,
    [projectId, text, id, tags], { encoding: "utf8" }));

  const calls = [];
  const items = new Map();
  const active = [{ id: projectId, archivedAt: null, lifecycleState: "active" }];
  function gateway(createWorkItem, listProjects = () => active) {
    return { coordination: { createWorkItem, listProjects } };
  }
  const jarvis = gateway(async input => {
    calls.push(structuredClone(input));
    const { requestId, workItemId, title, description } = input;
    assert.equal(requestId, id);
    assert.equal(workItemId, id);
    assert.equal(input.projectId, projectId);
    assert.equal(title, Array.from(goal).slice(0, 80).join(""));
    assert.equal(description, goal + footer);
    assert.equal(Object.hasOwn(input, "skills"), false);
    if (items.has(workItemId)) return items.get(workItemId);
    const item = { id: workItemId, status: "open" };
    items.set(workItemId, item);
    return item;
  });
  const approved = build(goal);
  const requestWithLostResponse = async () => {
    await approved(jarvis);
    throw new Error("timed out after committing");
  };
  await assert.rejects(requestWithLostResponse(), /timed out after committing/);
  assert.deepEqual(await approved(jarvis), { id, status: "queued" });
  assert.equal(calls.length, 2);
  assert.deepEqual(calls[0], calls[1]);
  assert.equal(items.size, 1);

  assert.deepEqual(await build(goal, "tag-one,tag-two")(gateway(input => {
    assert.deepEqual(input.skills, ["tag-one", "tag-two"]);
    return { id };
  })), { id, status: "queued" });

  // An HTTP 200 with a gateway error or no matching id cannot confirm a job.
  for (const bad of [undefined, { error: "rejected" }, { status: "open" }, { id: "other" }]) {
    const response = await approved(gateway(() => bad));
    assert.equal(response.status, undefined);
    assert.equal(response.id, undefined);
  }

  for (const [state, projects] of [
    ["unknown_project", [{ id: "other-fixture" }]],
    ["archived_project", [{ id: projectId, archivedAt: "2026-01-01T00:00:00Z" }]],
    ["unreachable", null],
  ]) {
    let writes = 0;
    const noWrite = gateway(() => { ++writes; }, () => projects);
    assert.deepEqual(await approved(noWrite), { state });
    assert.equal(writes, 0, "no create on an unavailable project");
  }

  // The project could be removed or archived between checking and creating.
  // Cover both a gateway exception and an error-shaped return using stubs only.
  let states = 0;
  const disappeared = gateway(() => { throw new Error("project does not exist"); },
    () => states++ === 0 ? active : []);
  assert.deepEqual(await approved(disappeared), { state: "unknown_project" });
  states = 0;
  const archived = gateway(() => ({ error: { code: "project_archived" } }),
    () => states++ === 0 ? active : [{ id: projectId, lifecycleState: "archived" }]);
  assert.deepEqual(await approved(archived), { state: "archived_project" });

  // The builder's first-80 operation is by code point, not UTF-16 unit.
  // The glass independently rejects unsupported (including astral) glyphs.
  const astral = "x".repeat(79) + "😀" + "trailing";
  await build(astral)(gateway(input => {
    assert.equal(input.title, "x".repeat(79) + "😀");
    return { id };
  }));
  console.log("spoken job program preserves the approved text and retry input");
} finally {
  rmSync(scratch, { recursive: true, force: true });
}
