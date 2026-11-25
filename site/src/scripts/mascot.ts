// Every mascot on the page: eyes on a spring toward the pointer (drawing only
// while they move), a blink every few seconds, a hop and wave on a tap.
const still = matchMedia('(prefers-reduced-motion: reduce)');
const mascots = [...document.querySelectorAll<SVGSVGElement>('[data-mascot]')];
const W = (2 * Math.PI) / 0.35, Z = 0.8;
const state = mascots.map((m) => ({ m, eyes: m.querySelector<SVGGElement>('.eyes')!, x: 0, y: 0, vx: 0, vy: 0, tx: 0, ty: 0 }));
let frame = 0, last = 0;
const step = (now: number) => {
  const dt = Math.min(0.032, (now - last) / 1000);
  last = now;
  let moving = false;
  for (const s of state) {
    s.vx += (W * W * (s.tx - s.x) - 2 * Z * W * s.vx) * dt; s.x += s.vx * dt;
    s.vy += (W * W * (s.ty - s.y) - 2 * Z * W * s.vy) * dt; s.y += s.vy * dt;
    s.eyes.setAttribute('transform', `translate(${s.x.toFixed(2)} ${s.y.toFixed(2)})`);
    moving ||= Math.abs(s.tx - s.x) + Math.abs(s.ty - s.y) + Math.abs(s.vx) + Math.abs(s.vy) > 0.01;
  }
  frame = moving ? requestAnimationFrame(step) : 0;
};
addEventListener('pointermove', (e) => {
  if (still.matches) return;
  for (const s of state) {
    const r = s.m.getBoundingClientRect();
    if (!r.width) continue;
    const dx = e.clientX - (r.left + r.width / 2), dy = e.clientY - (r.top + r.height * 0.4), d = Math.hypot(dx, dy) || 1;
    const reach = Math.min(1, d / 240) * 1.4;
    s.tx = (dx / d) * reach; s.ty = (dy / d) * reach * 0.8;
  }
  if (!frame) { last = performance.now(); frame = requestAnimationFrame(step); }
}, { passive: true });
const blink = () => {
  if (!document.hidden) for (const s of state) { s.m.classList.remove('blink'); void s.m.getBBox(); s.m.classList.add('blink'); }
  setTimeout(blink, 2600 + Math.random() * 3200);
};
if (mascots.length) setTimeout(blink, 1400);
for (const m of mascots) {
  m.addEventListener('click', () => { m.classList.remove('hop', 'wave'); void m.getBBox(); m.classList.add('hop', 'wave'); });
  m.addEventListener('animationend', (e) => { if (e.animationName === 'wave') m.classList.remove('hop', 'wave'); });
}
