// @shader name("Night city")
// @about("A town by the water. Its houses are the spectrum, the beat runs through the windows from the middle outwards, and a drop lights them all.")
struct Params {
  // @color default(var(--cover-1, #ff1f3d)) label("Colour 1")
  one: vec3f,
  // @color default(var(--cover-2, #5b3bff)) label("Colour 2")
  two: vec3f,
  // @range(0.3, 1.6) step(0.05) default(1) label("Houses")
  tall: f32,
  // @range(0, 2) step(0.05) default(1) label("Windows")
  lights: f32,
  // @range(0, 2) step(0.05) default(1) label("Waves")
  waves_: f32,
  // @range(0, 1) step(0.05) default(0.5) label("Grain")
  film: f32,
}

const WATER = -0.2;

fn short(signal: f32, seconds: f32) -> f32 { return pow(clamp(signal, 0.0001, 1.0), 0.5 / seconds) * sound.alive; }

fn lamp(c: vec3f) -> vec3f {
  let l = srgb_to_linear(c);
  let v = l / max(max(l.x, l.y), max(l.z, 0.02));
  return max(mix(vec3f(min(min(v.x, v.y), v.z)), v, 1.2), vec3f(0.012));
}

// Beats since the last one: without a clear beat, since the last kick.
fn age() -> f32 { return select(-log(max(sound.kick, 0.0001)), fract(sound.beats), sound.sure > 0.3); }

// 1 between `a` and `b`, with soft edges.
fn pane(x: f32, a: f32, b: f32) -> f32 { return smoothstep(a, a + 0.09, x) * (1.0 - smoothstep(b - 0.09, b, x)); }

fn town(p: vec2f, a: vec3f, b: vec3f) -> vec3f {
  let y = p.y - WATER;
  let dot_ = 1.0 / min(frame.resolution.x, frame.resolution.y);
  let kick = short(sound.kick, 0.16);
  let snare = short(sound.snare, 0.15);
  let drums = min(sound.drums, 1.0);
  let gone = age();
  var c = mix(b * 0.16 + a * 0.05 * sound.bass, vec3f(0.003, 0.003, 0.009), smoothstep(0.0, 0.55, y));
  c += a * 0.22 * exp(-y * 7.0) * (0.5 + 0.9 * sound.bass);
  let away = length(vec2f(p.x, y - 0.37));
  let moon = 0.17 + 0.03 * kick;
  // Stars; the hats make some of them twinkle.
  let g = p * 70.0;
  let star = hash12(floor(g) + vec2f(300.0));
  if (star > 0.985 && away > moon) {
    c += vec3f(0.8) * (1.0 - smoothstep(0.1, 0.45, length(fract(g) - 0.5))) * (0.25 + 1.4 * short(sound.hat, 0.08) * step(0.992, star)) * smoothstep(0.1, 0.4, y);
  }
  let face = mix(a, vec3f(1.0, 0.9, 0.8), 0.25 + 0.5 * smoothstep(-0.2, 0.2, y - 0.37));
  c += face * (1.0 - smoothstep(-dot_ * 1.5, dot_ * 1.5, away - moon)) * 1.2;
  c += mix(face, a, 0.7) * 0.30 * exp(-max(away - moon, 0.0) * 9.0) * (0.5 + 1.2 * kick);
  // Searchlights after a drop.
  if (sound.drop > 0.01) {
    for (var i = 0; i < 4; i++) {
      let n = f32(i);
      let q = rot2(vec2f(p.x - (n - 1.5) * 0.4, y), (n - 1.5) * 0.42 + 0.25 * sin(sound.flow * 0.5 + n * 2.0));
      if (q.y > 0.0) { c += mix(a, b, n / 3.0) * sound.drop * 0.5 * (1.0 - smoothstep(0.0, 0.02 + 0.1 * q.y, abs(q.x))) * exp(-q.y * 1.2); }
    }
  }
  // Three rows of houses, the far one first.
  for (var i = 0; i < 3; i++) {
    let f = f32(i);
    let close = f * 0.5;
    let many = mix(15.0, 7.5, close);
    let x = p.x * many + f * 17.3 + 0.5;
    let id = floor(x);
    let u = fract(x);
    let mid = abs(id - f * 17.3) / many;
    let h = hash12(vec2f(id + 200.0, f * 51.0 + 3.0));
    let e = spectrum(clamp(mid * 1.05, 0.0, 1.0));
    let top = (mix(0.13, 0.05, close) + h * mix(0.16, 0.11, close) + e * mix(0.30, 0.20, close) * (0.55 + 0.6 * hash12(vec2f(id + 200.0, f + 11.0)))) * params.tall;
    if (y > top + 0.05) { continue; }
    let gap = 0.04 + 0.10 * hash12(vec2f(id + 200.0, f + 23.0));
    if (u > gap && u < 1.0 - gap && y < top) {
      let cell = vec2f((u - gap) / (1.0 - 2.0 * gap) * floor(3.0 + 3.0 * hash12(vec2f(id + 200.0, 41.0))), (top - y) / mix(0.017, 0.027, close));
      let k = floor(cell);
      let v = fract(cell);
      let on = hash12(k + vec2f(id * 13.0 + 3000.0, f * 77.0));
      let glass = pane(v.x, 0.16, 0.84) * pane(v.y, 0.2, 0.84);
      let off = (mid - gone * 1.25) * 7.0;
      let front = exp(-off * off) * drums * max(1.0 - 0.5 * gone, 0.0);
      var lit = 0.9 * step(0.72, on) + 2.4 * front * step(0.25, on) + 1.7 * sound.drop * step(0.1, on);
      lit += 1.3 * snare * step(0.88, hash12(k + vec2f(id + 200.0, floor(sound.snares % 64.0) * 3.0)));
      let warm = hash12(vec2f(id + 200.0, k.y + 90.0)) < 0.5;
      let ink = select(b * 1.3, mix(a, vec3f(1.0, 0.72, 0.38), 0.55), warm);
      c = mix(b * 0.055, vec3f(0.006, 0.005, 0.011), close) + a * 0.018 * (1.0 - close);
      c += ink * glass * lit * mix(0.45, 1.0, close) * params.lights;
      c += mix(a, b, h) * 0.55 * (1.0 - smoothstep(0.0, 0.007, top - y)) * (0.15 + e);
    } else if (h > 0.72 && abs(u - 0.5) < 0.02 && y >= top) {
      // A mast, with a lamp for the kicks.
      c = mix(b * 0.055, vec3f(0.006, 0.005, 0.011), close) + a * 1.6 * step(top + 0.043, y) * (0.3 + 1.8 * kick);
    }
  }
  return c;
}

fn shade(uv: vec2f, px: vec2f) -> vec4f {
  let p = aspect_uv(px) * (1.0 - 0.014 * short(sound.kick, 0.16));
  let odd = i32(sound.part + 0.5) % 2 != 0;
  let a = lamp(select(params.one, params.two, odd));
  let b = lamp(select(params.two, params.one, odd));
  let deep = WATER - p.y;
  var at = p;
  if (deep > 0.0) {
    let t = sound.flow + frame.time * 0.4;
    let sway = sin(deep * 130.0 / (1.0 + deep * 6.0) - t * 3.0) + 0.5 * sin(deep * 61.0 + p.x * 9.0 + t * 2.0);
    at = vec2f(p.x + sway * 0.011 * (0.35 + deep * 5.0) * (1.0 + 1.3 * sound.bass) * params.waves_, WATER + deep * 1.25);
  }
  var c = town(at, a, b);
  if (deep > 0.0) {
    c *= 0.62 - 0.8 * deep;
    // The beat on the water.
    let gone = age();
    c += a * 0.14 * min(sound.drums, 1.0) * max(1.0 - gone, 0.0) * (1.0 - smoothstep(0.0, 0.05, abs(length(vec2f(p.x, deep * 3.2)) - gone * 1.5)));
    c = max(c, vec3f(0.0)) + b * 0.006;
  }
  c = linear_to_srgb(c / (1.0 + 0.35 * c)) + grain(px, 0.05) * params.film;
  return vec4f(clamp(c, vec3f(0.0), vec3f(1.0)), 1.0);
}
