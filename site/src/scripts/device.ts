// The closer look: a Kindle Paperwhite 4 drawn from its measurements, with the running ereaderOS as its
// screen. Turn it by its body to see every side; touch its screen to use it. Drawn only while something
// moves or the screen changes, and only after the closer look is opened.
import {
  NeutralToneMapping, AdditiveBlending, BufferGeometry, DirectionalLight, RepeatWrapping, CanvasTexture, CapsuleGeometry, Float32BufferAttribute, Group, LinearMipmapLinearFilter, Mesh,
  MeshBasicMaterial, MeshPhysicalMaterial, MeshStandardMaterial, PerspectiveCamera, Plane, PMREMGenerator, Raycaster, Scene,
  Shape, ShapeGeometry, Spherical, SRGBColorSpace, Vector2, Vector3, WebGLRenderer, BoxGeometry, type WebGLRenderTarget,
} from 'three';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { RoomEnvironment } from 'three/examples/jsm/environments/RoomEnvironment.js';

type Spot = { x: number; y: number; t: number };
type Kindle = { canvas: HTMLCanvasElement; bind: (el: HTMLElement, where: (e: PointerEvent, held: boolean) => Spot | null) => void; press: () => void };

// Millimetres, from the published size: 116 x 167 x 8.18. The 6 inch panel is 1072 x 1448 at 300 ppi.
const W = 116, H = 167, T = 8.18, R = 7, PX = 1072, PY = 1448;
const SW = (PX / 300) * 25.4, SH = (PY / 300) * 25.4, TOP = 17.8, SCREEN_Y = H / 2 - TOP - SH / 2;
const BACK_Z = 4.4, BACK_IN = 2.6; // the back curves in from the straight side, as the soft back does

// A rounded rectangle, counter-clockwise from the right, drawn `inset` inside the outline.
const outline = (inset: number, steps = 14) => {
  const r = R - inset, cx = W / 2 - R, cy = H / 2 - R, points: Vector2[] = [];
  for (const [sx, sy, from] of [[1, 1, 0], [-1, 1, 90], [-1, -1, 180], [1, -1, 270]] as const)
    for (let k = 0; k <= steps; k++) {
      const a = ((from + (k / steps) * 90) * Math.PI) / 180;
      points.push(new Vector2(sx * cx + r * Math.cos(a), sy * cy + r * Math.sin(a)));
    }
  return points;
};

// The side, ring by ring from the front edge to the back: a small chamfer, the straight band, then the curve.
const shell = () => {
  const profile: [number, number][] = [[T, 0.55], [T - 0.25, 0.12], [T - 0.6, 0], [BACK_Z, 0]];
  for (let k = 1; k <= 10; k++) { const a = (k / 10) * (Math.PI / 2); profile.push([BACK_Z * (1 - Math.sin(a)), BACK_IN * (1 - Math.cos(a))]); }
  const rings = profile.map(([z, inset]) => outline(inset).map((p) => [p.x, p.y, z]));
  const n = rings[0].length, at: number[] = [], index: number[] = [];
  for (const ring of rings) for (const p of ring) at.push(...p);
  for (let i = 0; i + 1 < rings.length; i++)
    for (let j = 0; j < n; j++) {
      const a = i * n + j, b = i * n + ((j + 1) % n), c = (i + 1) * n + ((j + 1) % n), d = (i + 1) * n + j;
      index.push(a, d, b, b, d, c);
    }
  // The grain runs round the side by distance and across it by depth, at the scale it has on the faces.
  const round = [0];
  for (let j = 1; j < n; j++) round.push(round[j - 1] + Math.hypot(rings[0][j][0] - rings[0][j - 1][0], rings[0][j][1] - rings[0][j - 1][1]));
  const g = new BufferGeometry();
  g.setAttribute('position', new Float32BufferAttribute(at, 3));
  g.setAttribute('uv', new Float32BufferAttribute(rings.flatMap((ring) => ring.flatMap(([, , z], j) => [round[j] / W, z / H])), 2));
  g.setIndex(index);
  g.computeVertexNormals();
  return g;
};
// A rounded rectangle, centred. The panel's corners round as the page's picture of it rounds them (1.573%
// of its width); the frame round it keeps the same centres, so its corners stay concentric.
const PANEL_R = SW * 0.01573;
const outlineOf = (w: number, h: number, r: number) => {
  const x = w / 2 - r, y = h / 2 - r, s = new Shape();
  s.moveTo(-x, -h / 2).lineTo(x, -h / 2).absarc(x, -y, r, -Math.PI / 2, 0, false).lineTo(w / 2, y).absarc(x, y, r, 0, Math.PI / 2, false)
    .lineTo(-x, h / 2).absarc(-x, y, r, Math.PI / 2, Math.PI, false).lineTo(-w / 2, -y).absarc(-x, -y, r, Math.PI, Math.PI * 1.5, false);
  return s;
};
const rounded = (w: number, h: number, r: number) => new ShapeGeometry(outlineOf(w, h, r), 6);
// The panel's frame: a ring round the panel, never under it, so the two never fight for the same depth.
const ring = (w: number, h: number, r: number, inner: Shape) => { const s = outlineOf(w, h, r); s.holes.push(inner); return new ShapeGeometry(s, 6); };
// The panel, its picture spread over it whole.
const panelShape = () => {
  const g = rounded(SW, SH, PANEL_R), at = g.attributes.position, uv = g.attributes.uv;
  for (let i = 0; i < at.count; i++) uv.setXY(i, at.getX(i) / SW + 0.5, at.getY(i) / SH + 0.5);
  return g;
};
// The soft-touch finish is not one flat gray: a fine, fixed grain in its roughness catches light unevenly,
// as the real back does. The same pattern every time, so the model looks the same on every visit.
const grain = () => {
  const c = document.createElement('canvas'), x = c.getContext('2d')!, size = 128, image = x.createImageData(size, size);
  let seed = 0x9e3779b9;
  c.width = c.height = size;
  for (let i = 0; i < image.data.length; i += 4) {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
    image.data[i] = image.data[i + 1] = image.data[i + 2] = 205 + (seed >>> 26), image.data[i + 3] = 255;
  }
  x.putImageData(image, 0, 0);
  const t = new CanvasTexture(c);
  t.wrapS = t.wrapT = RepeatWrapping;
  t.repeat.set(24, 34);
  return t;
};
const cap = (inset: number, z: number, back: boolean) => {
  const g = new ShapeGeometry(new Shape(outline(inset)), 4), at = g.attributes.position, uv = g.attributes.uv;
  for (let i = 0; i < at.count; i++) uv.setXY(i, at.getX(i) / W + 0.5, at.getY(i) / H + 0.5); // the grain at one scale on every face
  if (back) g.rotateY(Math.PI);
  g.translate(0, 0, z);
  return g;
};

export function device(host: HTMLElement, kindle: Kindle, still: MediaQueryList) {
  const renderer = new WebGLRenderer({ antialias: true, alpha: true, powerPreference: 'low-power' });
  renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
  renderer.outputColorSpace = SRGBColorSpace;
  renderer.toneMapping = NeutralToneMapping;
  host.append(renderer.domElement);

  // A dim room: black stays black, edges still catch the light. A lost context comes back without it, so it is lit again.
  const scene = new Scene();
  let room: WebGLRenderTarget | null = null;
  const light = () => {
    const pmrem = new PMREMGenerator(renderer), from = new RoomEnvironment();
    room?.dispose();
    scene.environment = (room = pmrem.fromScene(from, 0.04)).texture;
    from.dispose();
    pmrem.dispose();
  };
  light();
  scene.environmentIntensity = 0.55;

  const body = new MeshStandardMaterial({ color: 0x1c1c1f, roughness: 0.86, metalness: 0, roughnessMap: grain() }); // soft-touch, dark gray as the real one
  const glass = new MeshPhysicalMaterial({ color: 0x08080a, roughness: 0.5, metalness: 0, clearcoat: 0.5, clearcoatRoughness: 0.4 }); // the flush, anti-glare front
  const texture = new CanvasTexture(kindle.canvas);
  texture.colorSpace = SRGBColorSpace;
  texture.anisotropy = renderer.capabilities.getMaxAnisotropy();
  texture.minFilter = LinearMipmapLinearFilter;
  // Until the program draws its first frame, the screen shows the page's own picture of Home, once it has
  // arrived (Save Data may hold it back), and a blank page before that, never black.
  const face = kindle.canvas.closest<HTMLElement>('[data-screen]')!, picture = face.querySelector('img');
  let poster: CanvasTexture | null = null;
  const panel = new MeshBasicMaterial({ map: face.classList.contains('on') ? texture : null, toneMapped: false });

  const kindleModel = new Group();
  const screen = new Mesh(panelShape(), panel);
  screen.position.set(0, SCREEN_Y, T + 0.02);
  // Under the flush glass the panel's own frame shows as a black a shade off the bezel's, about a millimetre round.
  const rim = new Mesh(ring(SW + 2, SH + 2, PANEL_R + 1, outlineOf(SW, SH, PANEL_R)), new MeshStandardMaterial({ color: 0x111114, roughness: 0.9 }));
  rim.position.set(0, SCREEN_Y, T + 0.01);
  // The anti-glare glass over it: only the room's soft reflection, added on top, so the page stays as bright as it is.
  const sheen = new Mesh(panelShape(), new MeshStandardMaterial({ color: 0, roughness: 0.38, metalness: 1, envMapIntensity: 0.35, transparent: true, blending: AdditiveBlending, depthWrite: false, polygonOffset: true, polygonOffsetFactor: -1, polygonOffsetUnits: -4 }));
  sheen.position.set(0, SCREEN_Y, T + 0.04);
  sheen.raycast = () => {}; // a touch goes through the glass to the screen
  // On the bottom edge, right of the middle as seen from the front: the micro-USB port, then the power button.
  const power = new Mesh(new CapsuleGeometry(1.05, 6.2, 4, 12), new MeshStandardMaterial({ color: 0x222224, roughness: 0.55 }));
  power.rotation.z = Math.PI / 2;
  power.position.set(20, -H / 2 + 0.55, (BACK_Z + T - 0.6) / 2);
  const port = new Mesh(new BoxGeometry(7.4, 0.3, 2.4), new MeshStandardMaterial({ color: 0x050505, roughness: 0.9 }));
  port.position.set(6, -H / 2 + 0.1, power.position.z);
  const tongue = new Mesh(new BoxGeometry(5.4, 0.34, 0.5), new MeshStandardMaterial({ color: 0x9a9aa0, metalness: 0.9, roughness: 0.35 })); // the plug's metal tongue, inside
  tongue.position.set(6, -H / 2 + 0.08, power.position.z);
  kindleModel.add(new Mesh(shell(), body), new Mesh(cap(0.55, T, false), glass), new Mesh(cap(BACK_IN, 0, true), body), rim, screen, sheen, power, port, tongue);
  kindleModel.position.z = -T / 2;
  scene.add(kindleModel);

  const camera = new PerspectiveCamera(26, 1, 10, 3000);
  // Lights that go round with the eye: whichever side is turned toward you is lit, the back as much as the face.
  const key = new DirectionalLight(0xffffff, 1.2), fill = new DirectionalLight(0xffffff, 0.45);
  key.position.set(-0.7, 0.9, 1), fill.position.set(0.9, -0.4, 0.6);
  camera.add(key, fill);
  scene.add(camera);
  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enablePan = false;
  controls.rotateSpeed = 0.85;
  controls.minPolarAngle = 0.08;
  controls.maxPolarAngle = Math.PI - 0.08;

  // One frame at a time: whatever asks while one is queued, from the controls or the screen, is drawn by it.
  let frame = 0, open = false;
  const draw = () => {
    frame = 0;
    if (!open) return;
    if (controls.update()) ask();
    renderer.render(scene, camera);
  };
  const ask = () => { if (open) frame ||= requestAnimationFrame(draw); };
  const post = () => { // through a canvas: three.js left the page's own image black here
    if (!picture?.naturalWidth || panel.map === texture) return;
    const copy = document.createElement('canvas');
    copy.width = picture.naturalWidth, copy.height = picture.naturalHeight;
    copy.getContext('2d')!.drawImage(picture, 0, 0);
    poster = new CanvasTexture(copy);
    poster.colorSpace = SRGBColorSpace;
    panel.map = poster, panel.needsUpdate = true;
    ask();
  };
  if (picture?.complete) post(); else picture?.addEventListener('load', post, { once: true });
  controls.addEventListener('change', ask);
  controls.addEventListener('start', ask);
  // Reduced motion turns the coasting off at once, open or not, and what still coasts stops where it is going.
  const settle = () => {
    if (still.matches) { // what still coasts is dropped, so the device stays where it stands
      const coast = controls as unknown as { _sphericalDelta: Spherical; _panOffset: Vector3; _scale: number };
      coast._sphericalDelta.set(0, 0, 0), coast._panOffset.set(0, 0, 0), coast._scale = 1;
    }
    controls.enableDamping = !still.matches;
    ask();
  };
  still.addEventListener('change', settle);
  // A lost context leaves the flat device in its place; the model comes back with the context.
  renderer.domElement.addEventListener('webglcontextlost', () => host.dispatchEvent(new Event('lost')));
  renderer.domElement.addEventListener('webglcontextrestored', () => { light(); host.dispatchEvent(new Event('back')); ask(); });

  // Far enough that the whole device fits with room around it, whatever the window's shape.
  let fit = 0;
  const resize = () => {
    const w = host.clientWidth, h = host.clientHeight;
    if (!w || !h) return;
    renderer.setSize(w, h, false);
    camera.aspect = w / h;
    const tan = Math.tan((camera.fov * Math.PI) / 360);
    const was = fit;
    fit = Math.max((H * 1.14) / 2 / tan, (W * 1.3) / 2 / (tan * camera.aspect));
    controls.minDistance = fit * 0.5;
    controls.maxDistance = fit * 1.6;
    camera.near = Math.max(10, fit * 0.5 - 120), camera.far = fit * 1.6 + 120; // tight round the device: its layers keep their depth apart
    if (was) camera.position.multiplyScalar(fit / was);
    camera.updateProjectionMatrix();
    ask();
  };
  new ResizeObserver(resize).observe(host);

  // The screen changes as the program draws; the front light dims it as the panel's own light does.
  // A canvas that changed size needs new room on the GPU, as the program starting after the look opened does.
  let uploaded = '';
  const fresh = () => {
    const size = `${kindle.canvas.width}x${kindle.canvas.height}`;
    if (size !== uploaded) uploaded = size, texture.dispose();
    texture.needsUpdate = true;
  };
  face.addEventListener('drawn', () => {
    if (panel.map !== texture) panel.map = texture, panel.needsUpdate = true, poster?.dispose(), poster = null; // the program's first frame
    fresh();
    panel.color.setScalar(1 - Number(face.style.getPropertyValue('--dim') || 0));
    ask();
  });

  // A pointer on the screen is a finger on the panel; anywhere else it turns the device.
  const ray = new Raycaster(), pointer = new Vector2(), surface = new Plane(), hit = new Vector3();
  const aim = (e: PointerEvent) => {
    const r = renderer.domElement.getBoundingClientRect();
    pointer.set(((e.clientX - r.left) / r.width) * 2 - 1, -((e.clientY - r.top) / r.height) * 2 + 1);
    ray.setFromCamera(pointer, camera);
  };
  const spot = (local: Vector3, t: number): Spot => ({
    x: Math.round(Math.max(0, Math.min(PX - 1, (local.x / SW + 0.5) * PX))),
    y: Math.round(Math.max(0, Math.min(PY - 1, (0.5 - (local.y - SCREEN_Y) / SH) * PY))),
    t,
  });
  let last: Spot | null = null;
  kindle.bind(host, (e, held) => {
    aim(e);
    if (!held) {
      const [first] = ray.intersectObjects(kindleModel.children, false);
      return (last = first?.object === screen ? spot(kindleModel.worldToLocal(first.point.clone()), e.timeStamp) : null);
    }
    // A finger that slides off the panel keeps its place on the panel's edge; past the panel's plane, its last place.
    surface.setFromNormalAndCoplanarPoint(new Vector3(0, 0, 1).transformDirection(screen.matrixWorld), screen.getWorldPosition(new Vector3()));
    if (ray.ray.intersectPlane(surface, hit)) last = spot(kindleModel.worldToLocal(hit.clone()), e.timeStamp);
    return last && { ...last, t: e.timeStamp };
  });

  // The power button presses under one primary pointer, down and up in place; the pointer says what is under it.
  let pressed: { x: number; y: number; id: number } | null = null;
  const under = (e: PointerEvent) => { aim(e); return ray.intersectObjects(kindleModel.children, false)[0]?.object; };
  host.addEventListener('pointerdown', (e) => { pressed = e.isPrimary && !e.button && under(e) === power ? { x: e.clientX, y: e.clientY, id: e.pointerId } : null; }); // pressed on the button, not slid onto it
  host.addEventListener('pointerup', (e) => {
    if (pressed?.id === e.pointerId && !e.button && Math.hypot(e.clientX - pressed.x, e.clientY - pressed.y) < 6 && under(e) === power) kindle.press();
    pressed = null;
  });
  host.addEventListener('pointermove', (e) => {
    if (e.buttons) return;
    const o = under(e);
    host.style.cursor = o === screen ? 'default' : o === power ? 'pointer' : o ? 'grab' : '';
  });

  // Shift and an arrow turn it from the keyboard, a quarter of a side at a time.
  host.addEventListener('keydown', (e) => {
    const turn = { ArrowLeft: [-1, 0], ArrowRight: [1, 0], ArrowUp: [0, -1], ArrowDown: [0, 1] }[e.key];
    if (!e.shiftKey || !turn) return;
    e.preventDefault();
    e.stopImmediatePropagation();
    const offset = camera.position.clone().sub(controls.target), s = new Spherical().setFromVector3(offset);
    s.theta += (turn[0] * Math.PI) / 4;
    s.phi = Math.max(controls.minPolarAngle, Math.min(controls.maxPolarAngle, s.phi + (turn[1] * Math.PI) / 8));
    camera.position.copy(controls.target).add(new Vector3().setFromSpherical(s));
    ask();
  }, { capture: true });

  return {
    /** Faces the reader, a little turned so its depth shows. */
    show() {
      open = true;
      controls.target.set(0, 0, 0);
      resize();
      camera.position.setFromSpherical(new Spherical(fit, Math.PI / 2 - 0.1, 0.32));
      fresh();
      settle();
    },
    hide() { open = false; cancelAnimationFrame(frame); frame = 0; },
  };
}
