// The Kindle on the page runs ereaderOS's own interface, compiled to
// WebAssembly. It loads when the reader comes into view, draws only what a touch
// changed, and does nothing in between.
import wasm from '../assets/live/ereaderos.wasm?url';

const pictures = import.meta.glob<string>('../assets/live/pages/*.avif', { eager: true, query: '?url', import: 'default' });
const names = ['montecristo', 'dracula', 'mobydick', 'mrsdalloway', 'pride', 'sherlock', 'gatsby', 'dorian', 'timemachine', 'treasure'];
export const titles = ['The Count of Monte Cristo', 'Dracula', 'Moby Dick', 'Mrs Dalloway', 'Pride and Prejudice', 'The Adventures of Sherlock Holmes', 'The Great Gatsby', 'The Picture of Dorian Gray', 'The Time Machine', 'Treasure Island'];
// Each picture is named by its page, so a book can hold the pages around where its reader stands.
const pagesOf = (name: string) => {
  const at = new Map<number, string>();
  for (const p of Object.keys(pictures)) { const n = p.match(new RegExp(`/${name}-(\\d+)\\.avif$`)); if (n) at.set(Number(n[1]), pictures[p]); }
  return at;
};
const pages = names.map(pagesOf);
const menu = pictures['../assets/live/pages/menu.avif'], terminal = pictures['../assets/live/pages/terminal.avif'];
const W = 1072, H = 1448, LINE = 1396;
export const places = ['Home', 'Library', 'Files', 'Apps', 'Settings', 'Search']; // the shell's own order of places
const CUE = 'This one is running. Try it.';

type Live = Record<'live_start' | 'live_shelve' | 'live_home' | 'live_reset' | 'live_books' | 'live_touch' | 'live_lift' | 'live_book' | 'live_open' | 'live_says' | 'live_page' | 'live_place' | 'live_line' | 'live_pages' | 'live_back' | 'live_power' | 'live_asleep' | 'live_wish' | 'live_off' | 'live_tick' | 'live_light' | 'live_dark' | 'live_size' | 'live_whole' | 'live_changed' | 'live_pixels' | 'live_boxes' | '_initialize', (...n: number[]) => number> & { memory: WebAssembly.Memory };

export function live(screen: HTMLElement, power: HTMLButtonElement, hint: HTMLElement) {
  const canvas = screen.querySelector('canvas')!;
  const ctx = canvas.getContext('2d', { alpha: false })!;
  let os: Live | null = null, module: Promise<WebAssembly.Module> | null = null, ready: Promise<void> | null = null;
  let image: ImageData | null = null, off = false, light = -1, pictured = false;
  let reading: { book: number; page: number; menu: boolean } | null = null;
  // The cue invites a try on the page; in the closer look it would only cover the device.
  const tell = (text: string) => { hint.textContent = text; hint.toggleAttribute('data-cue', text === CUE); };
  const idle = () => new Promise<void>((r) => ('requestIdleCallback' in window ? requestIdleCallback(() => r(), { timeout: 300 }) : setTimeout(r, 16)));

  // ---- drawing ----
  let native = false; // the panel's own pixels, while the device is looked at closely
  const drawn = () => screen.dispatchEvent(new Event('drawn'));
  const size = () => {
    if (native) return [W, H];
    const w = Math.max(1, Math.round(screen.clientWidth * devicePixelRatio));
    const at = Math.min(w, W * 1.5); // drawn at the page's own pixels
    return [at, Math.round((at * H) / W)];
  };
  const flush = () => {
    if (!os) return;
    if (pictured) { pictured = false; os.live_whole(); } // a picture covered the panel
    const n = os.live_changed(os.live_boxes());
    if (n) {
      const boxes = new Int32Array(os.memory.buffer, os.live_boxes(), n * 4), at = os.live_pixels();
      if (image?.data.buffer !== os.memory.buffer || image.data.byteOffset !== at || image.width !== canvas.width || image.height !== canvas.height)
        image = new ImageData(new Uint8ClampedArray(os.memory.buffer, at, canvas.width * canvas.height * 4) as Uint8ClampedArray<ArrayBuffer>, canvas.width, canvas.height);
      for (let i = 0; i < n * 4; i += 4) ctx.putImageData(image, 0, 0, boxes[i], boxes[i + 1], boxes[i + 2] - boxes[i], boxes[i + 3] - boxes[i + 1]);
    }
    const level = os.live_light(), lit = level !== light;
    if (lit) { light = level; screen.style.setProperty('--dim', ((1 - level / 24) * 0.16).toFixed(3)); }
    if (n || lit) drawn();
    say();
  };
  const loaded = new Map<string, HTMLImageElement>();
  const fetchPicture = (url: string) => {
    let img = loaded.get(url);
    if (!img) { img = new Image(); img.decoding = 'async'; img.src = url; loaded.set(url, img); }
    return img;
  };
  const paint = (img: HTMLImageElement) => {
    pictured = true;
    ctx.imageSmoothingQuality = 'high';
    ctx.drawImage(img, 0, 0, canvas.width, canvas.height);
    queueMicrotask(drawn);
    if (os!.live_dark()) { // as the panel does it
      ctx.globalCompositeOperation = 'difference';
      ctx.fillStyle = '#fff';
      ctx.fillRect(0, 0, canvas.width, canvas.height);
      ctx.globalCompositeOperation = 'source-over';
    }
  };
  let serial = 0; // a picture that comes late is for a page that has gone
  const turn = async (to: number) => {
    const r = reading!, mine = ++serial;
    const list = r.book < 0 ? new Map([[0, terminal]]) : pages[r.book];
    const first = Math.min(...list.keys()), last = Math.max(...list.keys());
    const page = Math.max(first, Math.min(last, to));
    tell(page !== to && r.book >= 0 ? 'These are the pages this demo holds. Your own device opens the whole book.' : CUE);
    r.page = page;
    const img = fetchPicture(list.get(page)!);
    for (const next of [page + 1, page + 2]) if (list.has(next)) fetchPicture(list.get(next)!);
    if (!img.complete) await img.decode().catch(() => {});
    if (reading !== r || serial !== mine || os!.live_asleep() || !img.naturalWidth) return;
    r.menu = false;
    paint(img);
    say();
  };

  // ---- the device ----
  const boot = async () => {
    off = false; reading = null;
    module ??= WebAssembly.compileStreaming(fetch(wasm));
    const made = await WebAssembly.instantiate(await module, { live: { now: () => Date.now() } });
    const next = made.exports as unknown as Live;
    const [w, h] = size();
    next._initialize();
    next.live_start(w, h, -new Date().getTimezoneOffset());
    for (let i = 0; i < next.live_books(); i++) { await idle(); next.live_shelve(i); }
    await idle();
    next.live_home();
    canvas.width = w; canvas.height = h;
    os = next; image = null; light = -1; pictured = false;
    flush();
    fit(); // the look may have opened or closed while it started: its size is the one asked for now
    screen.classList.add('on');
    tell(CUE);
    tick();
  };
  // The picture stays, and says the next touch tries again.
  const start = () => (ready ??= boot().catch(() => { ready = module = null; tell('The running Kindle could not start here. Touch it to try again.'); }));
  const fit = () => {
    const [w, h] = size();
    if (!os || (!screen.clientWidth && !native) || (canvas.width === w && canvas.height === h)) return;
    canvas.width = w; canvas.height = h;
    image = null;
    os.live_size(w, h);
    flush();
    if (reading && !os.live_asleep()) reading.menu ? openMenu(reading) : void turn(reading.page);
  };
  new ResizeObserver(() => fit()).observe(screen);
  const leave = () => {
    const r = reading!;
    ++serial;
    reading = null; tell(CUE);
    os!.live_back(r.book, r.page);
    flush();
  };
  let said = '';
  const say = () => {
    const awake = os && !off && !os.live_asleep();
    const now = !os || off ? 'Off' : !awake ? words(os.live_says()) : reading ? (reading.book < 0 ? 'Terminal' : `Page ${reading.page + 1} of ${titles[reading.book]}`) : words(os.live_says());
    if (said !== now) said = now, screen.dispatchEvent(new CustomEvent('says', { detail: now }));
    screen.classList.toggle('sheet', now.startsWith('Quick controls')); // the slides on quick controls are the device's, not the page's
    screen.classList.toggle('reading', !!reading && !!awake); // so is the swipe up from a book's bottom edge, while a book shows
  };
  const words = (at: number) => { const m = new Uint8Array(os!.memory.buffer, at); return new TextDecoder().decode(m.subarray(0, m.indexOf(0))); };
  const after = () => {
    flush();
    const wish = os!.live_wish();
    if (wish === 1) setTimeout(restart, 900);
    if (wish === 2) setTimeout(() => { os!.live_off(); flush(); off = true; }, 900);
  };
  // A restart keeps the books, the places in them and the settings, as on the device.
  const restart = () => { off = false; reading = null; ++serial; os!.live_reset(); flush(); };
  const again = () => { os = null; ready = null; void start(); };
  const press = () => {
    cancel();
    if (!os) return;
    if (off) { restart(); return; }
    ++serial;
    os.live_power();
    if (reading && !os.live_asleep()) { os.live_changed(os.live_boxes()); void turn(reading.page); } else flush();
  };
  let timer = 0;
  const tick = () => {
    clearTimeout(timer);
    if (os && !off && !reading && !document.hidden) { os.live_tick(); flush(); }
    timer = window.setTimeout(tick, 60050 - (Date.now() % 60000));
  };
  document.addEventListener('visibilitychange', () => { if (!document.hidden && os) tick(); });

  // ---- touch ----
  // A touch reaches the program as it lands and with every move, as the panel sends it; held means it was lifted to drag.
  let down: { x: number; y: number; t: number } | null = null, id = -1, sent = false, held = false, lift = 0, holder: HTMLElement | null = null;
  // A touch that stops short, as a second finger, the browser taking it, the device changing under it or the closer look closing does.
  const cancel = () => {
    clearTimeout(lift);
    if (sent && os) { os.live_touch(3, 0, 0, performance.now()); flush(); }
    if (holder?.hasPointerCapture(id)) holder.releasePointerCapture(id);
    down = null; id = -1; sent = held = false;
  };
  // Where on the panel a pointer is: on the page's screen, its rectangle; the closer look brings its own.
  type Spot = { x: number; y: number; t: number };
  const at = (e: PointerEvent): Spot | null => {
    const r = screen.getBoundingClientRect();
    return { x: Math.round(Math.max(0, Math.min(W - 1, ((e.clientX - r.left) / r.width) * W))), y: Math.round(Math.max(0, Math.min(H - 1, ((e.clientY - r.top) / r.height) * H))), t: e.timeStamp };
  };
  const openMenu = (r: NonNullable<typeof reading>) => {
    const img = fetchPicture(menu), mine = ++serial;
    void img.decode().then(() => { if (reading === r && serial === mine && !os!.live_asleep()) { r.menu = true; paint(img); } }).catch(() => {});
  };
  const read = (a: { x: number; y: number }, b: { x: number; y: number }) => {
    const r = reading!, dx = b.x - a.x, dy = b.y - a.y;
    if (a.y >= (H * 15) / 16 && -dy > 60 && -dy > Math.abs(dx)) leave(); // up from the bottom edge: Home, as on the device
    else if (Math.abs(dx) > 60 && Math.abs(dx) > Math.abs(dy)) {
      if (dx > 0 && a.x < 64) leave(); else if (r.book >= 0) void turn(r.page + (dx < 0 ? 1 : -1));
    } else if (r.book < 0) {
      if (a.x >= 950 && a.y >= 790 && a.y < 878) leave(); // the close button on Terminal's extra row
    } else if (r.menu) {
      if (a.y > H * 0.07 && a.y < H * 0.13) leave(); else void turn(r.page); // the menu's own row for Home
    } else if (a.y < H * 0.12 || dy > 120) {
      openMenu(r);
    } else if (r.book >= 0) void turn(r.page + (a.x < W * 0.25 ? -1 : 1));
  };
  const tap = (x: number, y: number, t = performance.now(), from = { x, y }, since = t - 60) => {
    const fresh = !sent;
    sent = held = false;
    if (!os || off) return;
    if (os.live_asleep()) { press(); return; }
    if (reading) { read(from, { x, y }); return; }
    if (fresh) os.live_touch(0, from.x, from.y, since);
    const started = os.live_touch(2, x, y, t);
    after();
    if (started) opened();
  };
  const opened = () => {
    const book = os!.live_book();
    if (book === -2) { os!.live_back(-1, 0); flush(); tell('The reader opens on its files here. Open a book to read.'); return; }
    reading = { book, page: 0, menu: false };
    void turn(book < 0 ? 0 : os!.live_page(book));
  };
  const bind = (el: HTMLElement, where: (e: PointerEvent, held: boolean) => Spot | null) => {
    el.addEventListener('pointerdown', (e) => {
      if (e.button) return;
      if (down) { cancel(); return; } // a second finger ends the touch, as on the panel
      const spot = e.isPrimary ? where(e, false) : null;
      if (!spot) return; // not on the panel: the surface's own, as turning the device is
      e.stopPropagation();
      void start();
      const from = down = spot;
      id = e.pointerId;
      (holder = el).setPointerCapture(e.pointerId);
      clearTimeout(lift);
      sent = !!os && !off && !reading && !os.live_asleep();
      if (sent) { os!.live_touch(0, from.x, from.y, from.t); flush(); } // the light's slider answers at once
      lift = window.setTimeout(() => { // still for half a second: lifted, to be dragged
        if (!os || off || reading || down !== from || os.live_asleep()) return;
        held = true;
        if (!sent) sent = true, os.live_touch(0, from.x, from.y, from.t);
        os.live_lift(from.t + 510);
        flush();
      }, 500);
    }, { capture: true });
    el.addEventListener('pointermove', (e) => {
      if (!down || e.pointerId !== id) return;
      const to = where(e, true)!;
      if (sent) { os!.live_touch(1, to.x, to.y, to.t); flush(); }
      if (!held && (Math.abs(to.x - down.x) >= 40 || Math.abs(to.y - down.y) >= 40)) clearTimeout(lift); // as the device reads a still finger
    });
    el.addEventListener('touchmove', (e) => { if (held) e.preventDefault(); }, { passive: false });
    el.addEventListener('contextmenu', (e) => e.preventDefault());
    el.addEventListener('pointerup', async (e) => {
      if (e.pointerId !== id) return;
      const from = down;
      clearTimeout(lift);
      down = null; id = -1;
      if (!from) return;
      const to = where(e, true)!;
      if (!os) await start(); // the first touch may come before the program
      try { tap(to.x, to.y, to.t, from, from.t); } catch { again(); } // a program that failed starts over
    });
    el.addEventListener('pointercancel', (e) => { if (e.pointerId === id) cancel(); });
    el.addEventListener('lostpointercapture', (e) => { if (e.pointerId === id) cancel(); }); // the surface moved, as a closer look closing does
    el.addEventListener('keydown', async (e) => {
      const n = Number(e.key);
      const keys: Record<string, () => void> = {
        ArrowRight: () => tap(300, 700, undefined, { x: 760, y: 700 }), ArrowLeft: () => tap(760, 700, undefined, { x: 300, y: 700 }),
        ArrowDown: () => tap(536, 40), ArrowUp: () => tap(536, 1000), h: () => demo.show('Home'), p: press,
      };
      const act = n >= 1 && n <= places.length ? () => demo.show(places[n - 1]) : keys[e.key];
      if (!act) return;
      e.preventDefault();
      cancel();
      await start();
      act();
    });
  };
  bind(screen, at);
  power.addEventListener('click', async () => { if (!os) await start(); press(); });

  const data = (navigator as { connection?: { saveData?: boolean } }).connection;
  if (!data?.saveData) {
    const visible = new IntersectionObserver(([entry]) => {
      if (!entry.isIntersecting) return;
      visible.disconnect();
      void start();
    });
    visible.observe(screen);
  }

  // Takes the running Kindle to one of its screens, the way a finger would.
  // Places are found where they stand now, so a reordered bar still leads to the right page.
  // A strip raises the bar with a first tap, and its places stand higher.
  const onBar = (x: number) => (os && os.live_line() >= 2 ? [[536, LINE], [x, 1368]] : [[x, LINE]]);
  const place = (name: string) => onBar(os ? os.live_place(places.indexOf(name)) : 536);
  const ways: Record<string, () => number[][]> = {
    Library: () => place('Library'), List: () => [...place('Library'), [1000, 160]], Show: () => [...place('Library'), [113, 160]],
    Search: () => onBar(60), Book: () => [...place('Library'), [129, 350, 700]], Reading: () => [[215, 380]], 'Quick controls': () => [[536, 40]],
    'Reading time': () => [[200, 1110]], Files: () => place('Files'), Apps: () => place('Apps'),
    Settings: () => place('Settings'), LocalSend: () => [...place('Settings'), [322, 345]],
  };
  const demo = {
    canvas, bind, press, cancel, start,
    /** Draws at the panel's own pixels while the device is looked at closely. */
    crisp(on: boolean) { native = on; if (os) fit(); },
    async open(book: number) {
      cancel();
      await start();
      if (!os) return;
      if (off) restart();
      if (os.live_asleep()) press();
      if (reading) leave();
      const started = os.live_open(book);
      flush();
      if (started) opened();
    },
    async show(name: string) {
      cancel();
      await start();
      if (!os) return;
      if (off) restart();
      const r = reading; // the page being read is kept, as leaving the book keeps it
      reading = null;
      if (r) os.live_back(r.book, r.page);
      os!.live_reset();
      flush();
      let t = performance.now();
      for (const [x, y, hold = 60] of ways[name]?.() ?? []) { t += 1000; tap(x, y, t, { x, y }, t - hold); }
      if (name === 'Sleep') press();
    },
  };
  return demo;
}
