// River bed glow: a 64-column strip over the whole screen. The distance to the
// centre line is worked out per vertex, so the fragment shader is two exp()s.
attribute vec2 a_p;
uniform float u_t;
uniform float u_bend;
varying vec2 v_p;
varying float v_d;
float cy(float x) { return 0.20 * sin(1.6 * x + 0.11 * u_t) + 0.09 * sin(3.3 * x - 0.17 * u_t + 1.3) + u_bend * (x * x - 0.45); }
float wd(float x) { return 0.21 + 0.06 * sin(2.1 * x + 0.09 * u_t + 0.7); }
void main() {
  v_p = a_p;
  v_d = (a_p.y - cy(a_p.x)) / (wd(a_p.x) * 1.7);
  gl_Position = vec4(a_p, 0.0, 1.0);
}
