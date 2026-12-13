import assert from "node:assert/strict";
import { runInNewContext } from "node:vm";

// Exercise the firmware's actual inline script, including event bindings. Only
// the DOM and the HTTP peer are simulated. Timers never advance on their own.
const noop = () => {};
class Path2D {
  constructor(d) { this.d = d; }
  ellipse(...args) { this.d = args; }
}
function element() {
  let context;
  return {
    children: [], dataset: {}, style: { setProperty(k, v) { this[k] = v; } }, className: "", textContent: "",
    classList: { add: noop, remove: noop, toggle: noop },
    append(...nodes) { this.children.push(...nodes); },
    replaceChildren(...nodes) { this.children = nodes; },
    addEventListener(name, fn) { this["on" + name] = fn; },
    setAttribute(k, v) { this[k] = v; },
    setPointerCapture: noop, focus: noop,
    click() { return this.onclick(); },
    getBoundingClientRect: () => ({ left: 20, top: 10, width: 200, height: 200 }),
    getContext: () => context ||= ({
      save: noop, restore: noop, fillRect: noop, beginPath: noop, clip: noop,
      arc: noop, moveTo: noop, lineTo: noop, fillText: noop, resetTransform: noop,
      getTransform: noop, setTransform: noop,
      ink: [], stroke(p) { this.ink.push(["stroke", p?.d]); }, fill(p) { this.ink.push(["fill", p?.d]); },
      createRadialGradient: () => ({ addColorStop: noop }), createLinearGradient: () => ({ addColorStop: noop }),
      createImageData: (w, h) => ({ data: new Uint8ClampedArray(w * h * 4) }),
      getImageData: () => {
        const data = new Uint8ClampedArray(466 * 466 * 4);
        data.set([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255]);
        return { data };
      },
      translate(x, y) { this.origin = [x, y]; },
      rotate(r) { this.turn = r; }, scale: noop,
      drawImage(...args) { this.draw = args; },
      measureText: s => ({ width: s.length * 15 }), rect: noop,
      putImageData: noop,
    }),
  };
}

export async function checkDeck(html, offline) {
  const nodes = {};
  for (const [, id, attrs] of html.matchAll(/\sid="([^"]+)"([^>]*)>/g)) {
    assert.ok(!nodes[id], "Duplicate ID " + id);
    nodes[id] = element();
    nodes[id].checked = /\bchecked\b/.test(attrs);
  }
  const timers = new Set(), observers = new Map(), documentEvents = {};
  function schedule(fn, ms, repeat = false) {
    const id = { fn, ms, repeat };
    timers.add(id);
    return id;
  }
  const count = (ms, repeat = false) => [...timers].filter(t => t.ms === ms && t.repeat === repeat).length;
  const document = {
    hidden: true, body: element(), getElementById: id => nodes[id],
    createElement: element, createElementNS: element, createTextNode: String,
    querySelectorAll: selector => nodes[selector.match(/^#(\w+) button/)?.[1]]?.children || [],
    addEventListener: (name, fn) => { documentEvents[name] = fn; },
  };
  const calls = [];
  let reply = () => { throw new Error("Unexpected HTTP request"); };
  const fetch = async (url, options) => {
    calls.push({ url, ...options });
    return reply(url);
  };
  const json = (data, status = 200) => ({
    ok: status >= 200 && status < 300, status, text: async () => JSON.stringify(data),
  });
  let confirm = false;
  const bitmaps = [];
  let decode = () => {
    const bitmap = { width: 932, height: 466, close() { this.closed = true; } };
    bitmaps.push(bitmap);
    return bitmap;
  };
  const script = html.match(/<script>([\s\S]+?)<\/script>/)[1];
  const deck = runInNewContext(script +
    "\n;({S, nextScreen, refLv, poll, mirror, unpack565, update, setTok, hdr, selectTab, CX_FACES, cxKey, cxFace, cxPayload, cxCheck, c565, cvValidate})", {
    document, Path2D, window: { scrollTo: noop, confirm: () => confirm }, fetch, performance,
    createImageBitmap: async file => decode(file),
    setTimeout: schedule, setInterval: (fn, ms) => schedule(fn, ms, true),
    clearTimeout: id => timers.delete(id), clearInterval: id => timers.delete(id),
    IntersectionObserver: class {
      constructor(fn) { this.report = fn; }
      observe(target) { observers.set(target, isIntersecting => this.report([{ target, isIntersecting }])); }
    },
  });
  assert.equal(timers.size, 0, "a hidden dashboard starts no timers");
  document.hidden = false;
  assert.match(nodes.cxGuide.textContent, /^Hello\b/, "image setup must preserve the expression guide");

  assert.equal(deck.nextScreen("jarvis", -1, false), "activity");
  assert.equal(deck.nextScreen("activity", 1, false), "jarvis");
  assert.equal(deck.nextScreen("activity", -1, false), "status");
  assert.equal(deck.nextScreen("status", 1, true), "desk");

  nodes.tok.value = "unsubmitted";
  assert.deepEqual(Object.keys(deck.hdr()), []);
  deck.setTok("fixture");
  assert.match(nodes.cxGuide.textContent, /^Hello\b/, "resetting a draft must preserve the expression guide");
  assert.equal(document.body.dataset.locked, "true");
  const display = { space: "jarvis", watch_style: "dress", character: "cyber", aquarium_active: false, holo: true };
  const state = {
    display, voice: { privacy_paused: true }, notes: { items: [] }, operator: { active: false },
  };
  const frame = () => ({
    ok: true, headers: { get: noop }, arrayBuffer: async () => new ArrayBuffer(466 * 466 * 2),
  });
  reply = url => url === "/api/cockpit" ? json(state)
    : url === "/api/display/snapshot.rgb565?rle=1" ? frame() : json({});
  await deck.poll();
  await new Promise(setImmediate);
  assert.equal(document.body.dataset.locked, "false");
  assert.equal(nodes.kBtn.textContent, "PAIRED");
  assert.equal(nodes.holB.textContent, "Voice wave · ON");

  {
    const visible = async show => {
      document.hidden = !show;
      await documentEvents.visibilitychange();
    };
    const panel = observers.get(nodes.scr), clock = observers.get(nodes.swCk);
    assert.equal(count(100, true) + count(1000, true), 0, "idle clocks never tick");
    const running = { ...state, stopwatch: { active: true, running: true, elapsed_ms: 4372 },
      operator: { active: true, mode: "codex", ttl_ms: 15000 } };
    deck.update(running);
    deck.update(running);
    assert.equal(count(1000, true), 1);
    assert.equal(count(100, true), 1, "one timer even after a second status read");
    clock(false);
    assert.equal(count(100, true), 0, "offscreen stopwatch sleeps");
    clock(true);
    assert.equal(count(100, true), 1);

    nodes.strBtn.click();
    await new Promise(setImmediate);
    assert.equal(count(670), 1);
    panel(false);
    assert.equal(count(670), 0, "offscreen stream sleeps");
    const before = calls.length;
    await deck.mirror(1);
    assert.equal(calls.length, before, "offscreen automatic refresh makes no request");
    panel(true);
    await new Promise(setImmediate);
    assert.equal(calls.length, before + 1, "scrolling back requests a fresh frame");
    assert.equal(count(670), 1);
    await visible(false);
    assert.equal(timers.size, 0, "no hidden stream, interval or poll");
    await deck.poll();
    assert.equal(calls.length, before + 1);
    // Rapid switches while a cockpit read is still outstanding must not fork the loop.
    const resume = visible(true);
    await visible(false);
    await Promise.all([resume, visible(true)]);
    await new Promise(setImmediate);
    assert.equal(count(670), 1);
    assert.equal(count(1000), 1);
    assert.equal(count(100, true) + count(1000, true), 0, "resume uses fresh device state");
    nodes.strBtn.click();
    assert.equal(count(670), 0);
    panel(false);
    await deck.mirror(1);
    const deferred = calls.length;
    panel(true);
    await new Promise(setImmediate);
    assert.equal(calls.length, deferred + 1, "deferred single shots also resume with streaming off");
  }
  reply = () => json({ ok: true, holo: false });
  await nodes.holB.click();
  assert.equal(calls.at(-1).url, "/api/display/holo?on=0");
  assert.equal(nodes.holB.textContent, "Voice wave · OFF");
  calls.length = 0;
  const previousNotes = nodes.dkNl.children;
  let finish;
  reply = () => new Promise(resolve => { finish = resolve; });
  const pending = deck.poll();
  const concurrent = deck.poll();
  assert.equal(calls.length, 1, "only one status read may be in flight");

  const dial = nodes.wPills.children.find(b => b.dataset.sty === "orrery");
  reply = () => json({ ok: true, screen: "watch", watch_style: "orrery" });
  await dial.click();
  assert.equal(calls.at(-1).url, "/api/glass?screen=watch&style=orrery");
  assert.equal(calls.at(-1).headers["X-JarvisNano-Control"], "1");
  assert.equal(calls.at(-1).headers["X-JarvisNano-Token"], "fixture");
  assert.equal(calls.at(-1).method, "POST");
  finish(json(state));
  await Promise.all([pending, concurrent]);
  assert.equal(deck.S.screen, "watch", "a late poll must not revert a selection");
  assert.equal(dial["aria-pressed"], "true");
  assert.equal(nodes.dkNl.children, previousNotes, "steady notes must retain keyboard focus");
  assert.equal(nodes.raw.textContent, "", "hidden diagnostics must not be rewritten");
  assert.match(nodes.pBg.textContent, /MUTED/);

  assert.equal(nodes.characterBox.hidden, true, "hide the picker on older firmware");
  reply = url => url === "/api/cockpit" ? json(state) : json({});
  await deck.poll();
  assert.equal(nodes.characterBox.hidden, false);
  const skins = nodes.characterPills.children;
  assert.deepEqual([...skins].map(b => b.dataset.skin), ["cyber", "vintage", "clay", "nova", "ruby", "vega", "iris"]);
  assert.equal(skins[0]["aria-pressed"], "true");
  const beforeSkin = calls.length;
  await skins[0].click();
  assert.equal(calls.length, beforeSkin, "the saved skin needs no write");
  reply = () => json({ ok: true, screen: "jarvis", watch_style: "dress", character: "cyber" });
  await skins[6].click();
  assert.match(nodes.dkMg.textContent, /not confirmed/);
  assert.equal(skins[0]["aria-pressed"], "true");
  reply = () => json({ ok: true, screen: "jarvis", watch_style: "dress", character: "iris" });
  await skins[6].click();
  assert.equal(calls.at(-1).url, "/api/glass?character=iris");
  assert.equal(calls.at(-1).method, "POST");
  assert.equal(calls.at(-1).headers["X-JarvisNano-Control"], "1");
  assert.equal(skins[6]["aria-pressed"], "true");
  assert.equal(skins[0]["aria-pressed"], "false");
  assert.equal(nodes.characterName.textContent, "Iris");
  assert.equal(deck.S.style, "dress", "a skin must leave the dial alone");
  reply = () => json({ ok: true, screen: "watch", watch_style: "orrery", character: "iris" });
  nodes.openWatch.checked = false;
  await dial.click();
  assert.equal(calls.at(-1).url, "/api/glass?style=orrery");
  reply = () => json({ ok: false, reason: "declined" }, 409);
  await nodes.sPills.children[0].click();
  assert.equal(deck.S.screen, "watch");
  assert.match(nodes.dkMg.textContent, /declined/);

  reply = () => new Promise(resolve => { finish = resolve; });
  const levels = deck.refLv();
  nodes.vRng.value = "65";
  nodes.vRng.oninput();
  reply = () => json({ ok: true, volume: 65 });
  await nodes.vRng.onchange();
  finish(json({ volume: 40 }));
  await levels;
  assert.equal(calls.at(-1).url, "/api/device/levels?volume=65");
  assert.equal(nodes.vOut.textContent, "65%", "a prior read must not undo the user's change");

  const scr = nodes.scr;
  // Two literal pixels, followed by runs of 128 pixels and a short final run.
  const packets = [1, 248, 0, 7, 224];
  for (let left = 466 * 466 - 2; left > 0; left -= 128)
    packets.push(128 | (Math.min(left, 128) - 1), 0, 31);
  const packed = Uint8Array.from(packets).buffer;
  const unpacked = new Uint8Array(deck.unpack565(packed));
  assert.equal(unpacked.length, 434312);
  assert.deepEqual([...unpacked.slice(0, 6)], [248, 0, 7, 224, 0, 31]);
  assert.deepEqual([...unpacked.slice(-2)], [0, 31]);
  for (const invalid of [
    [], [0, 1], [128, 0], packets.slice(0, -1), packets.slice(0, -3),
    [...packets, 0, 0, 0], [...packets.slice(0, -3), 255, 0, 31],
  ]) assert.throws(() => deck.unpack565(Uint8Array.from(invalid).buffer), /RLE/);
  reply = () => ({
    ok: true, headers: { get: k => k === "X-Jarvis-RGB565-Packing" ? "rle1" : null },
    arrayBuffer: async () => packed,
  });
  await deck.mirror();
  assert.equal(calls.at(-1).url, "/api/display/snapshot.rgb565?rle=1");
  assert.deepEqual([...deck.S.img.data.slice(0, 12)], [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255]);
  function gesture(x, y, endX = x) {
    const e = { pointerId: 3, button: 0, isPrimary: true, clientX: x, clientY: y };
    scr.onpointerdown(e);
    scr.onpointerup({ ...e, clientX: endX });
  }
  reply = frame;
  await deck.mirror();
  reply = () => json({ ok: true, screen: "weather", watch_style: "orrery" });
  gesture(140, 110, 80);
  assert.equal(calls.at(-1).url, "/api/glass?screen=weather");
  await new Promise(setImmediate);
  reply = () => json({ ok: true, screen: "watch", watch_style: "orrery" });
  scr.onkeydown({ key: "ArrowLeft", preventDefault: noop });
  assert.equal(calls.at(-1).url, "/api/glass?screen=watch");
  await new Promise(setImmediate);

  const reef = { ...state, display: { ...display, aquarium_active: true, aquarium_visible: true } };
  deck.S.tab = "reef";
  deck.S.aq = { ...deck.S.aq, active: true };
  deck.S.aqPrevAct = true;
  deck.update(reef);
  const requests = calls.length;
  gesture(120, 110);
  assert.equal(calls.length, requests, "no feeding before the first tank frame");
  reply = frame;
  await deck.mirror();
  assert.equal(scr.dataset.action, "feed");
  reply = () => json({ active: true });
  gesture(20, 10);
  gesture(220, 110);
  gesture(120, 110, 184);
  assert.equal(calls.length, requests + 1, "ignore corners, outside pixels and drags");
  gesture(120, 110);
  assert.equal(calls.at(-1).url, "/api/aquarium?action=feed&x=233&y=233");
  // Mirror feedback follows the central pellet. The device still gets the raw tap.
  assert.equal(nodes.drop.style.left, "50%");
  assert.equal(nodes.drop.style.top, "50%");
  gesture(92, 20);
  assert.equal(calls.at(-1).url, "/api/aquarium?action=feed&x=167&y=23");
  assert.equal(nodes.drop.style.left, (181 * 100 / 466) + "%");
  assert.equal(nodes.drop.style.top, (72 * 100 / 466) + "%");
  gesture(120, 207);
  assert.equal(calls.at(-1).url, "/api/aquarium?action=feed&x=233&y=459");
  assert.equal(nodes.drop.style.top, (365 * 100 / 466) + "%");
  scr.onkeydown({ key: "Enter", preventDefault: noop });
  assert.equal(calls.at(-1).url, "/api/aquarium?action=feed");
  await new Promise(setImmediate);
  const fed = calls.length;
  for (const blocked of [
    { display: { ...reef.display, aquarium_visible: false } },
    { display: { ...reef.display, choices_active: true } },
    { display: { ...reef.display, gist_active: true } },
    { desk: { mode: "focus" } }, { touch: { shade_open: true } },
    { brain: { surface_active: true } },
  ]) {
    deck.update({ ...reef, ...blocked });
    gesture(120, 110);
  }
  deck.selectTab("focus");
  gesture(120, 110);
  await deck.mirror();
  assert.equal(calls.length, fed, "covered or hidden tank cannot be targeted");
  assert.ok(calls.every(call => !call.url.includes("/voice/")));

  const clear = { surface_active: false, event_cursor: 0 };
  deck.update({ ...state, brain: clear });
  reply = frame;
  nodes.cxBtn.click();
  await new Promise(setImmediate);
  assert.equal(deck.S.tab, "studio");
  calls.length = 0;
  const [choice, consent, progress, notice, passed, failed] = nodes.cxPre.children;
  for (const b of [choice, consent, notice, passed, failed, progress]) {
    b.click();
    assert.equal(b["aria-pressed"], "true");
  }
  for (const pct of [0, 100, 73]) {
    nodes.cxRange.value = String(pct);
    nodes.cxRange.oninput();
    assert.match(nodes.cxDial.className, /\bcxprogress\b/);
    assert.equal(nodes.cxDial.className.includes("cxpartial"), pct > 0 && pct < 100);
    assert.equal(nodes.cxDial.style["--sweep"], pct / 100 + "turn");
    assert.equal(nodes.cxDigits.textContent, String(pct));
    assert.equal(nodes.cxPct.textContent, pct + "%");
    assert.equal(nodes.cxBodyView.textContent, "Linking the application");
  }
  assert.equal(nodes.cxOpts.hidden, true);
  await nodes.opRen.click();
  assert.equal(calls.length, 0, "drafting and cancelling a lease never contact the device");

  let surface = { active: false }, seq = 1, events = [];
  reply = url => {
    if (url.startsWith("/api/brain/outbox?"))
      return json({ next_inbox_seq: seq, surface, next_after: events.length, events });
    if (url === "/api/brain/inbox") {
      const p = JSON.parse(calls.at(-1).body);
      assert.equal(p.seq, seq);
      assert.equal(calls.at(-1).headers["X-JarvisNano-Control"], "1");
      assert.equal(calls.at(-1).headers["X-JarvisNano-Token"], "fixture");
      surface = { ...p, active: p.type !== "surface.dismiss" };
      return json({ ok: true, accepted: true, next_inbox_seq: ++seq }, 202);
    }
    if (url.startsWith("/api/operator/lease?"))
      return json({ ok: true, leased: !url.includes("release"), ttl_s: 300 });
    throw new Error("Unexpected Codex request");
  };
  nodes.qcTtl.value = "120";
  await Promise.all([nodes.qcGo.click(), nodes.qcGo.click()]);
  assert.equal(surface.type, "surface.present");
  assert.equal(surface.payload.kind, "progress");
  assert.deepEqual(surface.payload.actions, []);
  assert.equal(surface.payload.body, "73% Linking the application");
  assert.equal(surface.ttl_ms, 120000);
  assert.equal(seq, 2, "double click submits only once");
  const initialId = surface.id;
  notice.click();
  assert.equal(nodes.cxDial.className, "cxdial");
  assert.equal(nodes.cxSpeed.hidden, true);
  assert.equal(nodes.cxBodyView.textContent, nodes.qcBd.value);
  await nodes.qcGo.click();
  assert.equal(surface.type, "surface.update");
  assert.equal(surface.id, initialId);
  assert.equal(surface.payload.kind, "notice");
  await nodes.qcDm.click();
  assert.equal(surface.type, "surface.dismiss");
  assert.equal(nodes.qcDm.disabled, true);
  consent.click();
  await nodes.qcGo.click();
  assert.deepEqual(surface.payload.actions, [{ id: "deny", label: "DENY" }, { id: "allow", label: "ALLOW" }]);
  assert.match(nodes.qcRsT.textContent, /Awaiting/);
  events = [{ seq: 1, type: "surface.action", id: surface.id, session: surface.session,
    payload: { action_id: "deny", ts_ms: 1200 } }];
  surface = { active: false };
  deck.update({ ...state, brain: { ...clear, event_cursor: 1 } });
  await new Promise(setImmediate);
  assert.match(nodes.qcRsT.textContent, /DENY/);
  assert.equal(deck.S.taps.length, 1);
  assert.equal(nodes.qcDm.disabled, true);
  choice.click();
  nodes.qcTl.value = "Bad <text>";
  nodes.qcTl.oninput();
  assert.equal(nodes.qcGo.disabled, true);
  choice.click();
  surface = { active: true, id: "other", session: "elsewhere" };
  await nodes.qcGo.click();
  assert.match(nodes.qcMg.textContent, /panel changed/);
  assert.ok(calls.at(-1).url.startsWith("/api/brain/outbox"));
  assert.ok(calls.every(c => !c.url.includes("/operator/") && !c.url.includes("/voice/")));
  confirm = true;
  deck.update({ ...state, operator: { active: true, mode: "zerochat", ttl_ms: 30000 } });
  assert.equal(nodes.qcGo.disabled, true);
  assert.equal(nodes.opRel.disabled, true);
  deck.update(state);
  await nodes.opRen.click();
  assert.equal(calls.at(-1).url, "/api/operator/lease?ttl=300&mode=codex");
  assert.equal(nodes.opRel.disabled, false);
  await nodes.opRel.click();
  assert.equal(calls.at(-1).url, "/api/operator/lease?release=1&mode=codex");
  assert.equal(nodes.opRel.disabled, true);

  surface = { active: false };
  calls.length = 0;
  nodes.cxExprMode.click();
  const moods = ["hello", "curious", "thinking", "happy", "proud", "oops", "sleepy", "love",
    "listening", "scanning", "wink", "laughing", "alert", "working", "success", "party"];
  const styles = [...nodes.cxStyles.children, ...nodes.cxCharacters.children], pages = nodes.cxPages.children;
  const prefixes = ["", "vintage.", "clay.", "nova.", "ruby.", "vega.", "iris."];
  assert.deepEqual(nodes.cxStyles.children.map(b => b.children[1]), ["Cyber", "Vintage", "Clay"]);
  assert.deepEqual(nodes.cxCharacters.children.map(b => b.children[1]), ["Nova", "Ruby", "Vega", "Iris"]);
  assert.equal(styles[0]["aria-pressed"], "true");
  assert.equal(pages.length, 2);
  assert.equal(pages[0]["aria-pressed"], "true");
  assert.equal(nodes.cxEyes.children.length, 8);
  assert.equal(deck.CX_FACES.size, 112);
  const paths = new Set(), thumbnails = new Set();
  for (const [s, prefix] of prefixes.entries()) {
    styles[s].click();
    assert.equal(styles[s]["aria-pressed"], "true");
    assert.equal(styles.filter(b => b["aria-pressed"] === "true").length, 1);
    for (const [page, toggle] of pages.entries()) {
      toggle.click();
      assert.equal(toggle["aria-pressed"], "true");
      assert.equal(pages[1 - page]["aria-pressed"], "false");
      for (const [i, b] of nodes.cxEyes.children.entries()) {
        const mood = moods[page * 8 + i];
        b.click();
        assert.equal(b["aria-pressed"], "true");
        assert.equal(nodes.cxEyes.children.filter(n => n["aria-pressed"] === "true").length, 1);
        assert.equal(b.children[1].toLowerCase(), mood);
        assert.equal(deck.cxPayload().title, prefix + mood);
        assert.equal(deck.cxCheck(deck.cxPayload()), "");
        const canvas = nodes.cxArt.children[0];
        assert.equal(canvas.width, 466);
        const layers = nodes.cxArt.children;
        const gaze = prefix === "iris." && !["happy", "sleepy", "laughing"].includes(mood);
        assert.equal(layers.length, gaze ? 2 : 1, "only Iris uses a moving optical layer");
        if (gaze) {
          assert.equal(layers[1].className, "cxGaze");
          assert.equal(layers[1].width, 466);
          assert.ok(layers[1].getContext("2d").ink.length);
        }
        paths.add(JSON.stringify(layers.map(layer => layer.getContext("2d").ink)));
        thumbnails.add(JSON.stringify(b.children[0].getContext("2d").ink));
      }
    }
  }
  assert.equal(paths.size, 112, "each style and mood needs distinctive artwork");
  assert.equal(thumbnails.size, 112, "each button needs distinctive artwork");
  for (const title of ["cyber.hello", "vintage.Hello", "clay.love ", "Hello", ".hello", "vintage.clay.happy",
    "glow.hello", "nova.idle", "ruby.Party", "vega.clay.love", "Iris.love", "iris.", "iris.idle", "toString"]) {
    assert.ok(deck.cxCheck({ ...deck.cxPayload(), title }), "reject unknown key " + title);
  }
  styles[0].click();
  pages[0].click();
  assert.equal(nodes.cxEmote.hidden, false);
  assert.equal(nodes.cxCards.hidden, true);
  nodes.cxDuration.value = "5";
  for (const invalid of ["👋", "https://example.org", "a".repeat(33)]) {
    nodes.cxText.value = invalid;
    nodes.cxText.oninput();
    assert.equal(nodes.qcGo.disabled, true);
    await nodes.qcGo.click();
  }
  nodes.cxText.value = "";
  nodes.cxText.oninput();
  nodes.cxDuration.value = "31";
  await nodes.qcGo.click();
  assert.equal(calls.length, 0, "drafts and invalid expressions must stay local");
  nodes.cxDuration.value = "2";
  await nodes.qcGo.click();
  assert.deepEqual(surface.payload, { kind: "expression", title: "love", body: "", actions: [] });
  assert.equal(surface.ttl_ms, 2000);
  nodes.cxEyes.children[1].click();
  nodes.cxText.value = "Any ideas?";
  nodes.cxText.oninput();
  assert.equal(nodes.cxCaption.textContent, "Any ideas?");
  nodes.cxDuration.value = "30";
  await nodes.qcGo.click();
  assert.equal(surface.type, "surface.update");
  assert.deepEqual(surface.payload, { kind: "expression", title: "curious", body: "Any ideas?", actions: [] });
  assert.equal(surface.ttl_ms, 30000);
  const edits = calls.length;
  nodes.cxEyes.children[4].click();
  assert.equal(calls.length, edits, "expression changes only update the draft");
  assert.equal(nodes.cxCaption.textContent, "Any ideas?");
  await nodes.qcGo.click();
  assert.equal(surface.type, "surface.update");
  assert.deepEqual(surface.payload, { kind: "expression", title: "proud", body: "Any ideas?", actions: [] });
  assert.equal(surface.ttl_ms, 30000);
  const draftCalls = calls.length;
  pages[1].click();
  nodes.cxEyes.children[5].click();
  assert.equal(calls.length, draftCalls, "changing pages must stay local");
  for (const [s, prefix] of prefixes.entries()) {
    const count = calls.length;
    styles[s].click();
    assert.equal(calls.length, count, "style changes only update the draft");
    await nodes.qcGo.click();
    const title = prefix + "working";
    assert.equal(surface.type, "surface.update");
    assert.deepEqual(surface.payload, { kind: "expression", title, body: "Any ideas?", actions: [] });
    assert.equal(surface.ttl_ms, 30000);
  }
  nodes.cxImageMode.click();
  assert.match(nodes.cxGuide.textContent, /^Drop an image/);
  assert.equal(nodes.cvPush.disabled, true);
  const before = calls.length;
  await nodes.cvPush.click();
  assert.equal(calls.length, before, "an active expression blocks the image route");
  await nodes.qcDm.click();

  const idle = { ...state, voice: { ...state.voice, phase: "idle" }, brain: clear };
  deck.update(idle);
  calls.length = 0;
  for (const key of ["cvBan", "cvHud", "cvRec"]) {
    nodes[key].click();
    assert.equal(nodes[key]["aria-pressed"], "true");
  }
  const png = (w, h) => {
    const header = new DataView(new ArrayBuffer(24));
    [0x89504e47, 0x0d0a1a0a, 13, 0x49484452, w, h].forEach((v, i) => header.setUint32(4 * i, v));
    return new Blob([header], { type: "image/png" });
  };
  const drop = (...files) => nodes.cvDrop.ondrop({ preventDefault: noop, dataTransfer: { files } });
  const photo = png(932, 466);
  for (const data of [[], [photo, photo], [{ size: 12000001 }],
    [png(8000, 6000)], [new Blob(["<svg/>"], { type: "image/png" })]]) await drop(...data);
  assert.equal(bitmaps.length, 0, "reject unsafe files before decoding");
  const preset = decode;
  decode = () => new Promise(resolve => { finish = resolve; });
  const pendingImage = drop(photo);
  await new Promise(setImmediate);
  assert.equal(nodes.cvPush.disabled, true);
  nodes.cvRec.click();
  finish(preset());
  await pendingImage;
  assert.ok(bitmaps[0].closed, "a late decoder cannot displace a newer draft");
  decode = preset;
  await drop(photo);
  assert.match(nodes.cxGuide.textContent, /^Drag or use arrow keys/);
  assert.equal(nodes.cvAdjust.hidden, false);
  const crop = nodes.cvP.getContext("2d");
  assert.deepEqual(crop.draw.slice(1), [-466, -233, 932, 466]);
  nodes.cvP.onpointerdown({ isPrimary: true, button: 0, pointerId: 1, clientX: 90, clientY: 60 });
  nodes.cvP.onpointermove({ pointerId: 1, clientX: 900, clientY: -450 });
  nodes.cvP.onpointerup({ pointerId: 1 });
  assert.deepEqual(crop.origin, [466, 233], "clamp the crop to cover every pixel");
  nodes.cvZoom.value = "200";
  nodes.cvZoom.oninput();
  assert.deepEqual(crop.draw.slice(1), [-932, -466, 1864, 932]);
  nodes.cvP.onkeydown({ key: "ArrowDown", preventDefault: noop });
  assert.deepEqual(crop.origin, [699, 238]);
  nodes.cvRotate.click();
  assert.equal(crop.turn, Math.PI / 2);
  assert.deepEqual(crop.origin, [228, 699]);
  nodes.cvReset.click();
  assert.equal(crop.turn, 0);
  assert.deepEqual(crop.origin, [233, 233]);
  assert.equal(calls.length, 0, "no preset, image selection or adjustment posts anything");
  const speaking = { ...idle, voice: { phase: "Speaking" } };
  const listening = { ...idle, voice: { phase: "Listening", capturing: true } };
  deck.update(speaking);
  assert.equal(nodes.cvPush.disabled, true);
  await nodes.cvPush.click();
  assert.equal(calls.length, 0);
  deck.update(listening);
  assert.equal(nodes.cvPush.disabled, false, "always-ready listening allows a silent panel upload");
  reply = () => json(speaking);
  await nodes.cvPush.click();
  assert.deepEqual(calls.map(c => c.url), ["/api/cockpit"], "recheck voice before an upload");
  nodes.cvTtl.value = "30";
  reply = url => url === "/api/cockpit" ? json(listening) : json({ error: "panel changed" }, 409);
  await nodes.cvPush.click();
  assert.match(nodes.qcMg.textContent, /panel changed/);
  reply = url => url === "/api/cockpit" ? json(idle) : json({ ok: true, cleared: true });
  calls.length = 0;
  await Promise.all([nodes.cvPush.click(), nodes.cvPush.click()]);
  assert.equal(calls.length, 2, "one status read, one upload");
  const upload = calls.at(-1);
  assert.equal(upload.url, "/api/display/canvas?ttl=30000&idle=1");
  assert.equal(upload.method, "POST");
  assert.equal(upload.redirect, "error");
  assert.equal(upload.headers["X-JarvisNano-Control"], "1");
  assert.equal(upload.headers["X-JarvisNano-Token"], "fixture");
  assert.equal(upload.headers["Content-Type"], "application/octet-stream");
  assert.equal(upload.body.byteLength, 434312);
  assert.deepEqual([...upload.body.slice(0, 6)], [0, 248, 224, 7, 31, 0], "canvas upload is little-endian");
  assert.match(nodes.qcMg.textContent, /Image sent/, "legacy receipts still confirm delivery");
  assert.equal(nodes.cvClr.disabled, true);
  const blankCanvas = { ...idle, display: { ...display, canvas_active: false } };
  const activeCanvas = { ...idle, display: { ...display, canvas_active: true } };
  deck.update(activeCanvas);
  await nodes.cvClr.click();
  assert.equal(calls.length, 2, "an active image alone never grants clear access");
  deck.update(blankCanvas);
  reply = () => new Promise(resolve => { finish = resolve; });
  const imagePoll = deck.poll();
  reply = url => url === "/api/cockpit" ? json(blankCanvas) : json({ ok: true, canvas_id: 4294967295, cleared: true });
  await nodes.cvPush.click();
  finish(json(blankCanvas));
  await imagePoll;
  assert.equal(nodes.cvClr.disabled, false, "a poll started before upload cannot revoke the receipt");
  await nodes.cvClr.click();
  assert.equal(calls.at(-1).url, "/api/display/canvas?clear=1&canvas_id=4294967295");
  assert.equal(nodes.cvClr.disabled, true);
  await nodes.cvPush.click();
  deck.update(blankCanvas);
  deck.update(activeCanvas);
  assert.equal(nodes.cvClr.disabled, true, "expiry revokes access even when a new image appears");
  deck.update(blankCanvas);
  reply = url => url === "/api/cockpit" ? json(blankCanvas) : json({ ok: true, canvas_id: 73 });
  await nodes.cvPush.click();
  reply = () => json({ error: "image changed" }, 409);
  await nodes.cvClr.click();
  assert.equal(calls.at(-1).url, "/api/display/canvas?clear=1&canvas_id=73");
  assert.match(nodes.qcMg.textContent, /expired or was replaced/);
  deck.update(activeCanvas);
  assert.equal(nodes.cvClr.disabled, true);
  const afterConflict = calls.length;
  await nodes.cvClr.click();
  assert.equal(calls.length, afterConflict, "no unscoped retry on conflict");
  deck.update(blankCanvas);
  nodes.cvForget.click();
  assert.ok(bitmaps.at(-1).closed);
  assert.equal(nodes.cvAdjust.hidden, true);
  if (offline) await checkOffline(offline, deck, upload);

  deck.S.tab = "deck";
  calls.length = 0;
  assert.equal(nodes.depthBox.hidden, true, "older firmware has no depth control");
  await nodes.depthAuto.click();
  assert.equal(calls.length, 0);
  const consult = { auto: true, busy: false, attempts: 3, successes: 2, failures: 1,
    latency_ms: 1523, wait_ms: 4200 };
  const voiceState = { ...state, voice: { ...state.voice, model: "models/gemini-4-live", consult } };
  deck.update({ ...state, voice: { ...state.voice, model: "models/other", consult: { ...consult, auto: false } } });
  assert.equal(nodes.depthAuto.disabled, true);
  assert.match(nodes.depthInfo.textContent, /Auto requires Gemini 4 Live/);
  await nodes.depthAuto.click();
  assert.equal(calls.length, 0, "other models cannot enable Auto");
  deck.update(voiceState);
  assert.equal(nodes.depthBox.hidden, false);
  assert.equal(nodes.depthAuto.disabled, false);
  assert.match(nodes.depthInfo.textContent, /extra Gemini API call/);
  assert.match(nodes.depthInfo.textContent, /Restarting restores Auto/);
  assert.equal(nodes.depthAuto["aria-pressed"], "true");
  assert.equal(nodes.depthState.textContent, "Cooling down");
  await nodes.depthAuto.click();
  assert.equal(calls.length, 0, "selecting the active mode performs no write");

  reply = () => new Promise(resolve => { finish = resolve; });
  const oldRead = deck.poll();
  let save;
  reply = () => new Promise(resolve => { save = resolve; });
  const change = nodes.depthFast.click();
  assert.equal(nodes.depthAuto.disabled, true);
  await nodes.depthFast.click();
  assert.equal(calls.length, 2, "one read and one write despite repeated clicks");
  assert.equal(calls.at(-1).url, "/api/voice/depth?mode=fast");
  assert.equal(calls.at(-1).method, "POST");
  assert.equal(calls.at(-1).headers["X-JarvisNano-Control"], "1");
  assert.equal(calls.at(-1).headers["X-JarvisNano-Token"], "fixture");
  save(json({ ok: true, auto: false }));
  await change;
  finish(json(voiceState));
  await oldRead;
  assert.equal(nodes.depthFast["aria-pressed"], "true", "late telemetry cannot undo Fast");
  assert.equal(nodes.depthState.textContent, "");
  assert.equal(nodes.depthAuto.disabled, false);
  assert.match(nodes.pBg.textContent, /MUTED/);
  reply = () => json({ ok: false, reason: "Unsupported model" }, 400);
  await nodes.depthAuto.click();
  assert.equal(calls.at(-1).url, "/api/voice/depth?mode=auto");
  assert.equal(nodes.depthFast["aria-pressed"], "true");
  assert.match(nodes.tst.textContent, /Unsupported model/);
  reply = () => json({ ok: true, auto: false });
  await nodes.depthAuto.click();
  assert.equal(nodes.depthFast["aria-pressed"], "true", "a refused change stays Fast");
  reply = () => json({ ok: true, auto: true });
  await nodes.depthAuto.click();
  assert.equal(nodes.depthAuto["aria-pressed"], "true");
  assert.ok(calls.every(c => !c.url.includes("/voice/control")));
  deck.S.tab = "diag";
  deck.update(voiceState);
  const metrics = () => Object.fromEntries(nodes.vKvs.children.map(k =>
    k.children.map(v => v.textContent)));
  assert.equal(metrics()["Consult cooldown"], "5 s");
  assert.equal(metrics()["Last consult"], "1523 ms");
  deck.update({ ...voiceState, voice: { ...state.voice,
    consult: { ...consult, busy: true, wait_ms: 0xffffffff } } });
  assert.equal(metrics()["Consult cooldown"], "In progress");
  assert.match(nodes.depthState.textContent, /Consulting/);
  reply = () => ({ ...json({}), headers: { get: noop } });
  nodes.lTg.click();
  assert.equal(count(2200, true), 1);
  deck.selectTab("focus");
  assert.equal(count(2200, true), 0, "log tail sleeps outside diagnostics");
  nodes.lTg.click();
  deck.S.tab = "deck";

  assert.match(html, /jarvis-desk\.py --host HOST pair --code NNNNNN/);
  reply = () => json({ error: "authentication required" }, 401);
  await deck.poll();
  assert.equal(nodes.depthAuto.disabled, true);
  assert.equal(nodes.kBtn.textContent, "PAIR");
  assert.equal(document.body.dataset.locked, "true");
  assert.equal(nodes.kBtn["aria-expanded"], "true");
  assert.equal(deck.S.reefFrame, false);
  assert.equal(deck.S.ok, 0);
  console.log("Command Deck interactions passed");
}

async function checkOffline(offline, deck, upload) {
  const script = offline.match(/<script>([\s\S]+?)<\/script>/)[1];
  const window = {};
  const buttons = [...offline.matchAll(/data-tour="(\w+)"[^>]*>([^<]+)</g)]
    .map(([, tour, textContent]) => ({ ...element(), dataset: { tour }, textContent }));
  const reel = { ...element(), removeAttribute(name) { delete this[name]; } };
  const close = element();
  const tour = {
    ...element(), querySelector: selector => selector === "img" ? reel : close,
    showModal() { this.open = true; }, close() { this.open = false; this.onclose(); },
  };
  tour.classList.toggle = (name, value) => { tour[name] = value; };
  const nodes = { tour, tourTitle: element(), tourTime: element(), tourSummary: element(), practice: element(),
    cxExpressions: element(), scr: element() };
  const document = {
    querySelectorAll: selector => selector === "#sample [data-tour]" ? buttons : [],
    getElementById: id => nodes[id], createElement: element,
    addEventListener: (name, fn) => {
      if (name === "DOMContentLoaded") fn();
      else document["on" + name] = fn;
    },
  };
  let now = 100;
  const cues = Object.fromEntries([...deck.CX_FACES.keys()].map((key, i) => [key, "fixture-" + i]));
  const raf = new Map();
  let playing, panel, paints = 0, sequence = 0;
  const demo = {
    IntersectionObserver: class {
      constructor(fn) { panel = isIntersecting => fn([{ isIntersecting }]); }
      observe(target) { assert.equal(target, nodes.scr); }
    },
    requestAnimationFrame(fn) { raf.set(sequence, fn); return sequence++; },
    cancelAnimationFrame(id) { raf.delete(id); },
    WebAssembly: { Module: class {}, Instance: class {
      exports = { step: () => 0, memory: { buffer: new ArrayBuffer(434312) } };
    } },
    atob: () => "", paint565: data => { assert.equal(data.byteLength, 434312); paints++; },
    document, window, Response, URL, Path2D: class {}, performance: { now: () => now },
    Audio: class { async play() { playing = this.src; this.onended(); } },
    __SHOTS__: {}, __CUES__: cues, cxKey: deck.cxKey, CX_FACES: deck.CX_FACES,
    cxFace: deck.cxFace, cxCheck: deck.cxCheck, c565: deck.c565,
  };
  runInNewContext(script, demo);
  const listen = nodes.cxExpressions.children[0];
  assert.equal(playing, undefined, "preview starts silently");
  const aquarium = action => window.fetch("/api/aquarium?action=" + action, { method: "POST" });
  const paint = () => {
    assert.equal(raf.size, 1);
    const [id, fn] = raf.entries().next().value;
    raf.delete(id);
    fn(now += 50);
  };
  assert.equal(raf.size, 0);
  await aquarium("open");
  paint();
  panel(false);
  assert.equal(raf.size, 0, "do not animate the reef offscreen");
  panel(true);
  paint();
  document.hidden = true;
  document.onvisibilitychange();
  assert.equal(raf.size, 0);
  document.hidden = false;
  document.onvisibilitychange();
  document.onvisibilitychange();
  paint();
  assert.equal(paints, 3, "exactly one paint on each resume");
  await window.fetch("/api/ui/shade?action=open");
  assert.equal(raf.size, 0);
  await window.fetch("/api/ui/shade?action=close");
  assert.equal(raf.size, 1);
  const clips = { voice: "PRESENCE", apps: "APPS", update: "UPDATE", reactions: "REACTIONS" };
  assert.deepEqual(buttons.map(button => button.dataset.tour).sort(), Object.keys(clips).sort());
  for (const button of buttons) {
    const id = button.dataset.tour;
    button.click();
    assert.equal(tour.open, true);
    assert.equal(raf.size, 0, "modal tours suspend the background renderer");
    assert.equal(tour.wide, id === "reactions");
    assert.equal(tour.apps, id === "apps", "only the launcher shows gesture instructions");
    assert.equal(nodes.tourTitle.textContent, button.textContent);
    assert.equal(reel.src, "data:image/gif;base64,__" + clips[id] + "__");
    if (id === "apps") {
      assert.match(nodes.tourTime.textContent, /7 s loop/);
      assert.match(nodes.tourSummary.textContent, /tap APPS/i);
    } else if (id === "reactions") {
      assert.match(nodes.tourTime.textContent, /21 s loop/);
      assert.match(nodes.tourSummary.textContent, /Cyber, Vintage, Clay, Nova, Ruby, Vega and Iris/);
    }
    close.click();
    assert.equal(tour.open, false);
    assert.equal(raf.size, 1, "closing the tour resumes the reef");
    assert.equal(reel.src, undefined, "closing a tour releases its animation");
  }
  const read = async () => (await window.fetch("/api/cockpit")).json();
  assert.equal((await read()).display.holo, true, "the offline home scene has the voice wave enabled");
  const frame = async () => new Uint8Array(await (await window.fetch("/api/display/snapshot.rgb565?rle=1")).arrayBuffer());
  const send = () => window.fetch(upload.url, upload);
  const post = (title, seq = 1) => window.fetch("/api/brain/inbox", { method: "POST", body: JSON.stringify({
    seq, type: seq === 1 ? "surface.present" : "surface.update", session: "command-deck", id: "mood", ttl_ms: 5000,
    payload: { kind: "expression", title, body: "One moment", actions: [] },
  }) });
  assert.equal((await post("cyber.thinking")).status, 409);
  for (const [i, title] of [...deck.CX_FACES.keys()].entries()) {
    const { s, m } = deck.CX_FACES.get(title);
    demo.cxStyle = s;
    demo.cxMood = m;
    await listen.click();
    assert.equal(playing, "data:audio/wav;base64," + cues[title]);
    assert.equal(listen.disabled, false);
    assert.ok((await post(title, i + 1)).ok);
    assert.equal((await read()).brain.surface_title, title);
    assert.equal((await frame()).length, 434312);
  }
  assert.equal(raf.size, 0, "expression owns the glass");
  assert.equal((await send()).status, 409, "an image cannot overwrite the expression");
  now += 5001;
  assert.equal((await read()).brain.surface_active, false);
  assert.equal(raf.size, 1, "the aquarium resumes when a card expires");
  const firstId = (await (await send()).json()).canvas_id;
  assert.ok(firstId > 0);
  assert.equal(raf.size, 0, "image owns the glass");
  assert.equal((await send()).status, 409, "an idle-only upload cannot replace an active image");
  assert.equal((await read()).display.canvas_active, true);
  assert.deepEqual([...(await frame()).slice(0, 6)], [248, 0, 7, 224, 0, 31], "mirror uses high byte first");
  now += 30001;
  assert.equal((await read()).display.canvas_active, false, "sample canvas expires");
  const secondId = (await (await send()).json()).canvas_id;
  const clearImage = id => window.fetch("/api/display/canvas?clear=1&canvas_id=" + id, { method: "POST" });
  assert.notEqual(firstId, secondId);
  assert.equal((await clearImage(firstId)).status, 409);
  assert.equal((await read()).display.canvas_active, true, "stale receipt leaves the new image intact");
  assert.ok((await clearImage(secondId)).ok);
  assert.equal(raf.size, 1);
  await aquarium("close");
  assert.equal(raf.size, 0, "closing the reef releases its animation");
  assert.equal((await read()).display.canvas_active, false);
}
