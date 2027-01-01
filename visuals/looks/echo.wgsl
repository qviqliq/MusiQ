// @shader name("Echo")
// @about("A sea of lights under a sun with the spectrum for its rays. Every beat runs over it as a wave, the tune ripples it, and a drop makes it rise.")
struct Params {
  // @color default(var(--cover-1, #ff1f3d)) label("Colour 1")
  one: vec3f,
  // @color default(var(--cover-2, #5b3bff)) label("Colour 2")
  two: vec3f,
  // @range(0.2, 1.5) step(0.05) default(1) label("Waves")
  rise: f32,
  // @range(0.3, 2) step(0.05) default(1) label("Glow")
  bloom: f32,
  // @range(0, 2) step(0.05) default(1) label("Speed")
  speed: f32,
  // @range(0, 1) step(0.05) default(0.5) label("Grain")
  film: f32,
}

const EDGE = 0.17;
const EYE = 1.28;
const APART = 0.19;

fn short(signal: f32, seconds: f32) -> f32 { return pow(clamp(signal, 0.0001, 1.0), 0.5 / seconds) * sound.alive; }

fn lamp(c: vec3f) -> vec3f {
  let l = srgb_to_linear(c);
  let v = l / max(max(l.x, l.y), max(l.z, 0.02));
  return max(mix(vec3f(min(min(v.x, v.y), v.z)), v, 1.2), vec3f(0.012));
}

// How high the sea is at a place, and how much of that is the beats.
fn swell(q: vec2f, t: f32) -> vec2f {
  let d = length(q - vec2f(0.0, 4.6));
  let strong = min(sound.drums, 1.0) * 0.85 + 0.5 * sound.drop;
  var crest = 0.0;
  if (sound.sure > 0.3) {
    // The waves are so far apart that only the nearest counts.
    let first = fract(sound.beats);
    let age = first + clamp(floor(d / 1.75 - first + 0.5), 0.0, 3.0);
    let off = (d - age * 1.75) * 2.6;
    crest = strong * exp(-age * 0.62 - off * off);
  } else {
    // Without a clear beat, each kick by itself.
    let age = -log(max(sound.kick, 0.0001));
    let off = (d - age * 1.75) * 2.6;
    crest = strong * exp(-age * 0.62 - off * off);
  }
  let e = spectrum(clamp(d * 0.15, 0.0, 1.0));
  var h = crest * 0.62 + e * 0.34 * (0.5 + 0.5 * sin(q.x * 2.3 + t) * cos(q.y * 1.9 - t * 0.7));
  h += 0.07 * sin(q.x * 0.9 + t * 0.8) * sin(q.y * 0.8 + t * 0.5) + sound.build * 0.056 * sin(q.x * 9.0 + t * 14.0);
  h += sound.drop * 0.25 * sin(d * 3.0 - t * 6.0);
  return vec2f(clamp(h * params.rise, -0.4, 1.05), crest);
}

fn shade(uv: vec2f, px: vec2f) -> vec4f {
  let kick = short(sound.kick, 0.16);
  let t = sound.flow + frame.time * 0.3;
  let p = rot2(aspect_uv(px) * (1.0 - 0.016 * kick), 0.03 * sin(t * 0.3));
  let odd = i32(sound.part + 0.5) % 2 != 0;
  let a = lamp(select(params.one, params.two, odd));
  let b = lamp(select(params.two, params.one, odd));
  let dot_ = 1.0 / min(frame.resolution.x, frame.resolution.y);
  var c = b * 0.05 * exp(-abs(p.y - EDGE) * 5.0) + vec3f(0.002, 0.002, 0.004);

  // The sun, and its rays: lows up, highs down.
  let s = p - vec2f(0.0, EDGE + 0.055 + 0.02 * sound.bass);
  let l = length(s);
  let round_ = 0.055 + 0.018 * kick;
  let ang = abs(atan2(s.x, s.y)) / PI;
  c += mix(a, vec3f(1.0, 0.93, 0.88), 0.55) * 1.4 * (1.0 - smoothstep(-dot_ * 1.5, dot_ * 1.5, l - round_));
  c += a * 0.30 * params.bloom * exp(-max(l - round_, 0.0) * 13.0) * (0.5 + 1.7 * kick + sound.drop);
  if (l > round_ + 0.018 && l < round_ + 0.30) {
    let e = spectrum(ang);
    let ray = 1.0 - smoothstep(0.12, 0.28, abs(fract(ang * 36.0) - 0.5));
    c += mix(a, b, ang) * ray * 0.85 * (1.0 - smoothstep(0.0, 0.004, l - round_ - 0.022 - 0.20 * e * e - 0.03 * short(sound.snare, 0.15)));
  }

  // The lights stand in rows that come nearer. Only the rows that can reach this height are looked at.
  let along = (frame.time * 0.25 + sound.flow * 0.35) * params.speed / APART;
  let spark = short(sound.hat, 0.08);
  if (p.y < EDGE + 0.12) {
    for (var i = 0; i < 46; i++) {
      let z = (f32(i) - fract(along)) * APART + 0.85;
      let up = (p.y - EDGE) * z + EYE;
      if (up > 1.15 || up < -0.5) { continue; }
      let cell = floor(p.x * z / APART) + 0.5;
      let x = cell * APART;
      let h = swell(vec2f(x, z), t);
      let d = length(vec2f(p.x * z - x, up - h.x)) / z;
      let wide = abs(p.x * z - x);
      let r = max(0.016 / z + 0.0011, dot_ * 1.1);
      let fog = exp(-z * 0.13) * smoothstep(0.85, 1.3, z);
      let star = spark * step(0.93, hash12(vec2f(cell + 500.0, (f32(i) + floor(along)) % 512.0)));
      var ink = mix(b, a, clamp(h.y * 1.7, 0.0, 1.0));
      ink = mix(ink, vec3f(1.0, 0.95, 0.92), clamp(clamp(h.y * 0.9 - 0.25, 0.0, 0.7) + star * 0.45, 0.0, 1.0));
      let bright = max(0.34 + 1.7 * h.y + 0.5 * h.x + 0.9 * star, 0.1);
      let halo = 0.16 * params.bloom * exp(-d * d / (r * r * 9.0)) * (1.0 - smoothstep(0.055, 0.094, wide));
      c += ink * bright * fog * (1.0 - smoothstep(r * 0.35, r, d) + halo);
    }
  }
  c = linear_to_srgb(c / (1.0 + 0.35 * c)) + grain(px, 0.05) * params.film;
  return vec4f(clamp(c, vec3f(0.0), vec3f(1.0)), 1.0);
}
