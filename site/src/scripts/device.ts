// The closer look: a Kindle Paperwhite 4 drawn from its measurements, with the running ereaderOS as its
// screen. Turn it by its body to see every side; touch its screen to use it. Drawn only while something
// moves or the screen changes, and only after the closer look is opened.
import {
  NeutralToneMapping, BufferGeometry, CanvasTexture, CapsuleGeometry, Float32BufferAttribute, Group, LinearMipmapLinearFilter, Mesh,
  MeshBasicMaterial, MeshPhysicalMaterial, MeshStandardMaterial, PerspectiveCamera, Plane, PMREMGenerator, PlaneGeometry, Raycaster, Scene,
  Shape, ShapeGeometry, Spherical, SRGBColorSpace, Vector2, Vector3, WebGLRenderer, BoxGeometry,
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
  const g = new BufferGeometry();
  g.setAttribute('position', new Float32BufferAttribute(at, 3));
  g.setIndex(index);
  g.computeVertexNormals();
  return g;
};
const cap = (inset: number, z: number, back: boolean) => {
  const g = new ShapeGeometry(new Shape(outline(inset)), 4);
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

  const scene = new Scene(), pmrem = new PMREMGenerator(renderer);
  scene.environment = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
  scene.environmentIntensity = 0.55; // a dim room: black stays black, edges still catch the light
  pmrem.dispose();

  const body = new MeshStandardMaterial({ color: 0x131315, roughness: 0.82, metalness: 0 }); // soft-touch back
  const glass = new MeshPhysicalMaterial({ color: 0x08080a, roughness: 0.5, metalness: 0, clearcoat: 0.5, clearcoatRoughness: 0.4 }); // the flush, anti-glare front
  const texture = new CanvasTexture(kindle.canvas);
  texture.colorSpace = SRGBColorSpace;
  texture.anisotropy = renderer.capabilities.getMaxAnisotropy();
  texture.minFilter = LinearMipmapLinearFilter;
  const panel = new MeshBasicMaterial({ map: texture, toneMapped: false });

  const kindleModel = new Group();
  const screen = new Mesh(new PlaneGeometry(SW, SH), panel);
  screen.position.set(0, SCREEN_Y, T + 0.02);
  // On the bottom edge, left of the middle as seen from the front: the power button, then the micro-USB port.
  const power = new Mesh(new CapsuleGeometry(1.05, 6.2, 4, 12), new MeshStandardMaterial({ color: 0x222224, roughness: 0.55 }));
  power.rotation.z = Math.PI / 2;
  power.position.set(-20, -H / 2 + 0.55, (BACK_Z + T - 0.6) / 2);
  const port = new Mesh(new BoxGeometry(7.4, 0.3, 2.4), new MeshStandardMaterial({ color: 0x050505, roughness: 0.9 }));
  port.position.set(-6, -H / 2 + 0.1, power.position.z);
  kindleModel.add(new Mesh(shell(), body), new Mesh(cap(0.55, T, false), glass), new Mesh(cap(BACK_IN, 0, true), body), screen, power, port);
  kindleModel.position.z = -T / 2;
  scene.add(kindleModel);

  const camera = new PerspectiveCamera(26, 1, 10, 3000);
  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enablePan = false;
  controls.rotateSpeed = 0.85;
  controls.minPolarAngle = 0.08;
  controls.maxPolarAngle = Math.PI - 0.08;

  let frame = 0, open = false;
  const draw = () => {
    frame = 0;
    const moving = controls.update();
    renderer.render(scene, camera);
    if (moving && open) frame = requestAnimationFrame(draw);
  };
  const ask = () => { if (open) frame ||= requestAnimationFrame(draw); };
  controls.addEventListener('change', ask);
  controls.addEventListener('start', ask);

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
    if (was) camera.position.multiplyScalar(fit / was);
    camera.updateProjectionMatrix();
    ask();
  };
  new ResizeObserver(resize).observe(host);

  // The screen changes as the program draws; the front light dims it as the panel's own light does.
  const face = kindle.canvas.closest<HTMLElement>('[data-screen]')!;
  face.addEventListener('drawn', () => {
    texture.needsUpdate = true;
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
  kindle.bind(host, (e, held) => {
    aim(e);
    if (!held) {
      const [first] = ray.intersectObjects(kindleModel.children, false);
      return first?.object === screen ? spot(kindleModel.worldToLocal(first.point.clone()), e.timeStamp) : null;
    }
    // A finger that slides off the panel keeps its place on the panel's edge.
    surface.setFromNormalAndCoplanarPoint(new Vector3(0, 0, 1).transformDirection(screen.matrixWorld), screen.getWorldPosition(new Vector3()));
    return ray.ray.intersectPlane(surface, hit) ? spot(kindleModel.worldToLocal(hit.clone()), e.timeStamp) : { x: 0, y: 0, t: e.timeStamp };
  });

  // The power button presses; the pointer says what is under it.
  let pressed: { x: number; y: number } | null = null;
  const under = (e: PointerEvent) => { aim(e); return ray.intersectObjects(kindleModel.children, false)[0]?.object; };
  host.addEventListener('pointerdown', (e) => { pressed = { x: e.clientX, y: e.clientY }; });
  host.addEventListener('pointerup', (e) => {
    if (pressed && Math.hypot(e.clientX - pressed.x, e.clientY - pressed.y) < 6 && under(e) === power) kindle.press();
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
      controls.enableDamping = !still.matches;
      controls.target.set(0, 0, 0);
      resize();
      camera.position.setFromSpherical(new Spherical(fit, Math.PI / 2 - 0.1, 0.32));
      texture.needsUpdate = true;
      ask();
    },
    hide() { open = false; cancelAnimationFrame(frame); frame = 0; },
  };
}
