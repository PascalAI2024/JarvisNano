// Public preview. Only bundled media is loaded. The full simulator has its own page.
const byId = id => document.getElementById(id);
const reduced = matchMedia('(prefers-reduced-motion: reduce)');
const hero = byId('face');
const film = byId('film');
const reel = film.querySelector('video');
const clip = byId('feature');
const clipButton = byId('clip');
const pause = byId('motion');
const gallery = [
  ['Cyber','cyber.webp','cyber.mp4'],
  ['Iris','iris.webp','iris.mp4'],
  ['Orrery','orrery.png'],
  ['Nano Reef','reef.png'],
  ['Codex','codex-progress.png']
];
let screenIndex = 0;
let paused = reduced.matches;
let clipChoice = null;
const onScreen = new Set();

function updateVideos() {
  const visible = !document.hidden && !film.open;
  const file = gallery[screenIndex][2];
  if (file && !paused && visible && onScreen.has(hero)) {
    if (hero.getAttribute('src') !== 'media/' + file) hero.src = 'media/' + file;
    hero.play().catch(() => {});
  } else {
    hero.pause();
  }
  if (visible && onScreen.has(clip) && (clipChoice ?? !paused)) {
    if (!clip.getAttribute('src')) clip.src = clip.poster.replace(/\.webp$/, '.mp4');
    clip.play().catch(() => {});
  } else {
    clip.pause();
  }
  pause.setAttribute('aria-pressed', String(paused));
  pause.title = paused ? 'Resume animations' : 'Pause animations';
  pause.setAttribute('aria-label', pause.title);
  pause.querySelector('svg').innerHTML = paused ? '<use href="#play"/>' : '<path d="M8 6v12m8-12v12"/>';
}
function changeScreen(step) {
  screenIndex = (screenIndex + gallery.length + step) % gallery.length;
  const [label, image] = gallery[screenIndex];
  byId('screen').src = 'media/' + image;
  byId('screen').alt = label;
  hero.style.visibility = 'hidden';
  hero.pause();
  byId('name').textContent = label;
  byId('dots').replaceChildren(...gallery.map((_, i) => {
    const dot = document.createElement('span');
    if (i === screenIndex) dot.className = 'active';
    return dot;
  }));
  updateVideos();
}
hero.onplaying = () => { if (gallery[screenIndex][2]) hero.style.visibility = 'visible'; };
byId('back').onclick = () => changeScreen(-1);
byId('device').onclick = byId('next').onclick = () => changeScreen(1);
document.querySelector('.gallery').onkeydown = e => {
  if (e.key === 'ArrowRight' || e.key === 'ArrowLeft') {
    e.preventDefault();
    changeScreen(e.key === 'ArrowRight' ? 1 : -1);
  }
};
function setMotion(stop) {
  paused = stop;
  clipChoice = null;
  updateVideos();
}
pause.onclick = () => setMotion(!paused);
reduced.onchange = event => setMotion(event.matches);
clipButton.onclick = () => {
  clipChoice = clip.paused;
  updateVideos();
};
clip.onplay = () => { clipButton.textContent = 'Pause clip'; };
clip.onpause = () => { clipButton.textContent = 'Play clip'; };
for (const item of document.querySelectorAll('details')) {
  item.ontoggle = () => {
    if (!item.open) return;
    document.querySelectorAll('details[open]').forEach(other => {
      if (other !== item) other.open = false;
    });
    clip.pause();
    clip.removeAttribute('src');
    clip.poster = 'media/' + item.dataset.film + '.webp';
    clip.setAttribute('aria-label', item.querySelector('summary').textContent);
    clip.load();
    updateVideos();
  };
}
byId('watch').onclick = () => {
  film.showModal();
  updateVideos();
  reel.play().catch(() => {});
};
film.onclick = e => { if (e.target === film) film.close(); };
film.onclose = () => {
  reel.pause();
  updateVideos();
};
document.addEventListener('visibilitychange', updateVideos);
const observer = new IntersectionObserver(entries => {
  for (const entry of entries) {
    if (entry.isIntersecting) onScreen.add(entry.target);
    else onScreen.delete(entry.target);
  }
  updateVideos();
});
observer.observe(hero);
observer.observe(clip);
changeScreen(0);

// Same row order and cue numbers as the Android Studio atlas. One audio fetch,
// and no audio context at all until a visitor explicitly asks for sound.
const styles = ['Cyber', 'Vintage', 'Clay', 'Nova', 'Ruby', 'Vega', 'Iris'];
const moods = ['Hello','Curious','Thinking','Happy','Proud','Oops','Sleepy','Love',
               'Listening','Scanning','Wink','Laughing','Alert','Working','Success','Party'];
let style = 0, mood = 0;
let audio, samples, playing, sound = false, request = 0;
async function preview() {
  const ticket = ++request;
  playing?.stop();
  if (!sound) return;
  try {
    audio ??= new AudioContext();
    await audio.resume();
    samples ??= fetch('media/cues.wav').then(r => r.arrayBuffer()).then(buf => audio.decodeAudioData(buf));
    const buffer = await samples;
    if (ticket !== request || document.hidden) return;
    playing = audio.createBufferSource();
    playing.buffer = buffer;
    playing.connect(audio.destination);
    playing.start(0, (style * moods.length + mood) * .3, .3);
  } catch {
    if (request !== ticket) return;
    samples = null;
    setSound(false);
    byId('sound-error').hidden = false;
  }
}
function setSound(enabled) {
  sound = enabled;
  byId('sound').setAttribute('aria-pressed', String(sound));
  byId('sound').querySelector('span').textContent = sound ? 'Sound on' : 'Sound off';
  byId('sound-error').hidden = true;
  if (!sound) audio?.suspend().catch(() => {});
  preview();
}
byId('sound').onclick = () => setSound(!sound);
function controls(root, names, select) {
  return names.map((label, index) => {
    const button = document.createElement('button');
    button.textContent = label;
    button.onclick = () => { select(index); renderStudio(); preview(); };
    if (root === 'cast') {
      button.className = 'pose';
      button.prepend(document.createElement('span'));
    }
    byId(root).append(button);
    return button;
  });
}
const faces = controls('cast', styles, i => { style = i; });
const emotions = controls('moods', moods, i => { mood = i; });
function renderStudio() {
  faces.forEach((button, i) => {
    const index = i * moods.length + mood;
    button.firstChild.style.backgroundPosition = index % 8 * 100 / 7 + '% ' + Math.floor(index / 8) * 100 / 13 + '%';
    button.setAttribute('aria-pressed', String(i === style));
    button.setAttribute('aria-label', styles[i] + ' · ' + moods[mood]);
  });
  emotions.forEach((button,i) => button.setAttribute('aria-pressed', String(i === mood)));
  byId('ask-face').textContent = 'Jarvis, show me ' + moods[mood] + ' in ' + styles[style] + ' style.';
  byId('example').textContent = 'python3 scripts/jarvisctl.py codex express ' + moods[mood].toLowerCase()
    + (style ? ' --style ' + styles[style].toLowerCase() : '');
  byId('copy').textContent = 'Copy CLI';
}
byId('copy').onclick = async () => {
  try {
    await navigator.clipboard.writeText(byId('example').textContent);
    byId('copy').textContent = 'Copied';
  } catch {
    const range = document.createRange();
    range.selectNodeContents(byId('example'));
    window.getSelection().removeAllRanges();
    window.getSelection().addRange(range);
    byId('copy').textContent = 'Text selected';
  }
};
renderStudio();
function currentLink() {
  document.querySelectorAll('nav a').forEach(a => {
    if (a.hash === (location.hash || '#overview')) a.setAttribute('aria-current','location');
    else a.removeAttribute('aria-current');
  });
}
window.addEventListener('hashchange', currentLink);
currentLink();

// Authenticated cockpit samples in docs/ENERGY_RESEARCH.md, 4 seconds apart.
// Use a common zero baseline per metric. Hover, focus and tap all reveal the pair.
const series = [
  { unit:'MHz', max:240, before:[80,240,240,240,240,240], after:[80,80,80,80,80,80] },
  { unit:'ms', max:320, before:[221.8,114.8,126.1,137.4,107,138.9], after:[235,204,204,313,188,172] }
];
const metrics = document.querySelectorAll('.metrics button');
let selectedPoll = 3;
function graph(metric) {
  metrics.forEach((button, i) => button.setAttribute('aria-pressed', String(i === metric)));
  const {unit, max, before, after} = series[metric];
  byId('unit').textContent = unit;
  const plot = byId('plot');
  plot.replaceChildren();
  function inspect(i) {
    selectedPoll = i;
    for (const b of plot.children) b.setAttribute('aria-pressed', String(b === plot.children[i]));
    byId('reading').textContent = i*4 + 's  ·  ' + before[i] + ' → ' + after[i] + ' ' + unit;
  }
  before.forEach((value, i) => {
    const group = document.createElement('button');
    group.setAttribute('aria-label', i*4 + ' seconds. Before ' + value + ' ' + unit + ', after ' + after[i] + ' ' + unit);
    for (const v of [value, after[i]]) {
      const bar = document.createElement('span');
      bar.style.height = v/max * 100 + '%';
      group.append(bar);
    }
    group.dataset.time = i*4 + 's';
    group.onpointerenter = group.onfocus = group.onclick = () => inspect(i);
    plot.append(group);
  });
  inspect(selectedPoll);
}
metrics.forEach((button, i) => { button.onclick = () => graph(i); });
graph(0);

// Draw the acoustic field once per resize, independent of the video's frame rate.
const canvas = byId('wave');
const field = canvas.getContext('2d');
function paintWave() {
  const scale = Math.min(devicePixelRatio, 2);
  const { width:w, height:h, left, top } = canvas.getBoundingClientRect();
  const box = byId('device').getBoundingClientRect();
  const cx = box.left - left + box.width / 2, cy = box.top - top + box.height / 2;
  canvas.width = Math.round(w * scale);
  canvas.height = Math.round(h * scale);
  field.scale(scale, scale);
  const r = box.width / 2;
  const start = Math.max(0, cx - r * 2.5);
  const color = field.createLinearGradient(start, 0, w, 0);
  color.addColorStop(0, 'rgba(18,167,206,0)');
  color.addColorStop(.25, '#1acde3');
  color.addColorStop(.58, '#37fbe2');
  color.addColorStop(1, '#349aff');
  field.strokeStyle = color;
  field.fillStyle = color;
  for (let i = 0; i < 44; i++) {
    const t = i / 43;
    field.lineWidth = i % 6 ? .65 : 1;
    field.globalAlpha = .07 + .34 * Math.pow(Math.cos(Math.PI * (t - .5)), 4);
    field.beginPath();
    for (let x = start; x <= w + 2; x += 2) {
      const u = (x - cx) / r;
      const y = .23 * Math.sin(4.85*u + 1.2*t) + (.16 + .15*t) * Math.sin(3.1*u - 2.6*t)
              + .16 * Math.sin(7*u + 2*t) + (t - .5) * .23;
      field.lineTo(x, cy + r * y);
    }
    field.stroke();
  }
  for (let x = start; x < w; x += 6) {
    for (let y = cy - r * 1.4; y < cy + r * 1.4; y += 6) {
      const v = Math.abs((y - cy) / r);
      field.globalAlpha = .19 * Math.max(0, 1 - v);
      field.fillRect(x,y,1,1);
    }
  }
}
new ResizeObserver(paintWave).observe(document.querySelector('.hero'));
paintWave();
