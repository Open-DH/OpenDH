// Topographic map, opaque, one pass. The texture (tools/make_terrain.c) holds height
// (r) and its slope (g, b) so contour lines keep a steady width in pixels. The second
// fetch, at 3x scale and 4 %, only roughens the lines a little.
// World units are km; u_c is the car's position wrapped to the 8 km tile.
precision mediump float;
varying vec2 v_p;
uniform sampler2D u_tex;
uniform vec2 u_c;
uniform vec2 u_rot;
uniform float u_scale;
uniform float u_aspect;
uniform float u_bright;
uniform float u_px;
uniform float u_gk;
void main() {
  vec2 s = vec2(v_p.x * u_aspect, v_p.y + 0.45) * u_scale;
  vec2 w = vec2(s.x * u_rot.x + s.y * u_rot.y, -s.x * u_rot.y + s.y * u_rot.x) + u_c;
  vec3 a = texture2D(u_tex, w * 0.125).rgb;
  vec3 b = texture2D(u_tex, w * 0.375 + vec2(0.31, 0.73)).rgb;
  float h = a.r * 0.96 + b.r * 0.04;
  vec2 gr = (a.gb - 0.5) * 0.96 * 0.125 + (b.gb - 0.5) * 0.04 * 0.375;
  float n = h * 15.0;
  float f = fract(n);
  float d = min(f, 1.0 - f);
  float major = 1.0 - step(0.5, mod(floor(n + 0.5), 5.0));
  float gpx = max(length(gr) * u_gk * u_px, 0.0005);
  float line = 1.0 - smoothstep(0.5 + 0.5 * major, 1.3 + 0.9 * major, d / gpx);
  float shade = clamp(0.5 + dot(gr, vec2(-0.7, 0.7)) * u_gk * 0.02, 0.0, 1.0);
  vec3 c = mix(vec3(0.016, 0.035, 0.045), vec3(0.04, 0.08, 0.072), h) * (0.6 + 0.8 * shade);
  c += mix(vec3(0.12, 0.30, 0.26), vec3(0.45, 0.64, 0.54), major) * line * (0.55 + 0.45 * major);
  vec2 g = 0.5 - abs(fract(w * 2.0) - 0.5);
  float grid = 1.0 - smoothstep(0.0, u_px * 2.6, min(g.x, g.y));
  c += grid * vec3(0.03, 0.045, 0.05);
  vec2 q = v_p * vec2(0.75, 1.0);
  c *= 1.0 - 0.4 * dot(q, q);
  gl_FragColor = vec4(c * u_bright, 1.0);
}
