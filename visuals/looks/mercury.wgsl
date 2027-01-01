// @shader name("Mercury")
// @about("A drop of liquid metal. Every kick throws its spikes out, beads step round it with the beat, and a drop makes it boil.")
struct Params {
  // @color default(var(--cover-1, #ff1f3d)) label("Colour 1")
  one: vec3f,
  // @color default(var(--cover-2, #5b3bff)) label("Colour 2")
  two: vec3f,
  // @range(0.3, 1.5) step(0.05) default(1) label("Spikes")
  spikes: f32,
  // @range(0.3, 2) step(0.05) default(1) label("Speed")
  speed: f32,
  // @range(0, 1) step(0.05) default(0.5) label("Grain")
  film: f32,
}

// Nothing of it is further from the middle.
const REACH = 1.95;

// A hit falls to a third in half a second; this falls in `seconds`.
fn short(signal: f32, seconds: f32) -> f32 { return pow(clamp(signal, 0.0001, 1.0), 0.5 / seconds) * sound.alive; }

// Vivid, and never black.
fn lamp(c: vec3f) -> vec3f {
  let l = srgb_to_linear(c);
  let v = l / max(max(l.x, l.y), max(l.z, 0.02));
  return max(mix(vec3f(min(min(v.x, v.y), v.z)), v, 1.2), vec3f(0.012));
}

// Steps on every beat, quickly at first.
fn stepped(b: f32) -> f32 {
  let left = 1.0 - fract(b);
  return floor(b) + 1.0 - left * left * left * left;
}

fn melt(a: f32, b: f32, k: f32) -> f32 {
  let h = max(k - abs(a - b), 0.0) / k;
  return min(a, b) - h * h * k * 0.25;
}

// Two beads across from each other are one, folded.
fn bead(p: vec3f, at: vec2f, high: f32, size: f32) -> f32 {
  let side = select(-1.0, 1.0, dot(p.xz, at) >= 0.0);
  return length(vec3f(p.x - at.x * side, p.y - high, p.z - at.y * side)) - size;
}

// The metal at a place. Worked out once for each pixel: `turned` is how it is turned, `tall` how high both kinds of spikes are,
// how large the drop is and the time; `beads` where they are, their size and how much the skin shakes.
fn field(p: vec3f, turned: vec4f, tall: vec4f, beads: vec4f) -> f32 {
  let d = length(p);
  var n = p / max(d, 0.001);
  n = vec3f(n.x * turned.x - n.z * turned.y, n.y, n.x * turned.y + n.z * turned.x);
  n = vec3f(n.x * turned.z - n.y * turned.w, n.x * turned.w + n.y * turned.z, n.z);
  // 32 even spikes: the 12 corners and the 20 faces of an icosahedron, which take turns with the beats.
  let a = abs(n);
  let c = a * 0.52573 + a.yzx * 0.85065;
  let g = a * 0.93417 + a.yzx * 0.35682;
  let corner = max(max(c.x, c.y), c.z);
  let face = max(max(max(g.x, g.y), g.z), (a.x + a.y + a.z) * 0.57735);
  let one = pow(max(1.0 - acos(min(corner, 0.9999)) / 0.36, 0.0), 2.2);
  let two = pow(max(1.0 - acos(min(face, 0.9999)) / 0.33, 0.0), 2.2);
  var body = d - tall.z - one * tall.x - two * tall.y;
  body -= 0.018 * sin(n.y * 9.0 + tall.w * 2.0) * sin(n.x * 8.0 - tall.w * 1.6) * beads.w;
  // The beads: their height is the same across, and the opposite a quarter further.
  let high = 0.28 * sin(tall.w) * 0.7;
  body = melt(body, bead(p, beads.xy, 0.1 + high, beads.z), 0.38);
  return melt(body, bead(p, vec2f(-beads.y, beads.x), 0.1 - high, beads.z), 0.38);
}

// What the metal mirrors: two coloured lamps, a white one above and a thin line.
fn room(d: vec3f, a: vec3f, b: vec3f) -> vec3f {
  let k = 0.5 + 0.5 * d.y;
  var c = mix(vec3f(0.006, 0.005, 0.008), b * 0.10, k * k);
  c += a * 2.6 * smoothstep(0.55, 0.95, dot(d, normalize(vec3f(-0.8, 0.35, 0.3)))) * (0.6 + 1.1 * short(sound.kick, 0.16));
  c += b * 2.2 * smoothstep(0.60, 0.96, dot(d, normalize(vec3f(0.85, 0.1, 0.25)))) * (0.6 + 1.1 * short(sound.snare, 0.15));
  c += vec3f(1.6, 1.52, 1.48) * smoothstep(0.62, 0.66, d.y) * (1.0 - smoothstep(0.90, 0.98, d.y));
  return c + vec3f(0.30) * (1.0 - smoothstep(0.0, 0.03, abs(d.y + 0.12 + 0.05 * sin(d.x * 4.0))));
}

fn shade(uv: vec2f, px: vec2f) -> vec4f {
  let p = aspect_uv(px);
  let odd = i32(sound.part + 0.5) % 2 != 0;
  let a = lamp(select(params.one, params.two, odd));
  let b = lamp(select(params.two, params.one, odd));
  let kick = short(sound.kick, 0.16);
  let snare = short(sound.snare, 0.15);
  let t_ = (sound.flow * 0.8 + frame.time * 0.25) * params.speed;
  let beat = stepped(sound.beats);
  let spin = t_ * 0.35 + beat * 0.25;
  let lean = 0.5 + t_ * 0.12;
  let orbit = beat * PI * 0.5;
  let turned = vec4f(cos(spin), sin(spin), cos(lean), sin(lean));
  let high = 0.07 + 0.16 * sound.bass + 0.50 * kick + 0.30 * sound.drop;
  let low = 0.07 + 0.16 * sound.mid + 0.16 * kick + 0.28 * snare + 0.30 * sound.drop;
  let other = 0.5 + 0.5 * cos(floor(sound.beats) * PI);
  let tall = vec4f(mix(low, high, other) * params.spikes, mix(high, low, other) * params.spikes, 0.70 + 0.07 * sound.bass, t_);
  let beads = vec4f(vec2f(cos(orbit), sin(orbit)) * (1.12 + 0.35 * snare + 0.25 * sound.drop), 0.11 + 0.05 * short(sound.hat, 0.08) + 0.05 * kick,
    1.0 + 3.0 * sound.build * abs(sin(t_ * 9.0)));
  let l = length(p);
  let tint = mix(a, b, clamp(0.5 + 0.5 * p.x, 0.0, 1.0));
  var c = tint * 0.16 * exp(-l * 2.6) * (0.5 + 1.3 * kick + sound.drop) + vec3f(0.004);
  // The beat leaves as a ring.
  let age = fract(sound.beats);
  c += a * 0.21 * min(sound.drums, 1.0) * sound.sure * (1.0 - age) * (1.0 - smoothstep(0.0, 0.02, abs(l - 0.3 - age * 1.5)));
  let eye = vec3f(0.0, 0.12, 4.1 - 0.2 * kick);
  let way = normalize(vec3f(p * 1.02, -1.55));
  let near = -dot(eye, way);
  let miss = dot(eye, eye) - near * near;
  if (miss < REACH * REACH) {
    let half_ = sqrt(REACH * REACH - miss);
    var t = near - half_;
    var hit = false;
    let most = 84;
    for (var i = 0; i < most; i++) {
      let d = field(eye + way * t, turned, tall, beads);
      // Once there it stays there.
      if (d < 0.003 || t > near + half_) { break; }
      t += d * 0.5;
    }
    hit = t < near + half_;
    if (hit) {
      let q = eye + way * t;
      let e = vec2f(0.004, -0.004);
      let n = normalize(e.xyy * field(q + e.xyy, turned, tall, beads) + e.yyx * field(q + e.yyx, turned, tall, beads) + e.yxy * field(q + e.yxy, turned, tall, beads) + e.xxx * field(q + e.xxx, turned, tall, beads));
      let rim = 1.0 - max(dot(n, -way), 0.0);
      let f = rim * rim * rim * rim;
      c = room(reflect(way, n), a, b) * (0.75 + 0.5 * f) + mix(a, b, 0.5 + 0.5 * n.x) * f * 0.5;
    }
  }
  c = linear_to_srgb(c / (1.0 + 0.35 * c)) + grain(px, 0.05) * params.film;
  return vec4f(clamp(c, vec3f(0.0), vec3f(1.0)), 1.0);
}
