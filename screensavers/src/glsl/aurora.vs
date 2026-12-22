// Aurora ribbon: a 180-column strip; a_r.x runs along it, a_r.y from the lower
// edge (0) to the top (1). Folds sway the curtain; the top leans into turns.
attribute vec2 a_r;
uniform float u_drift;
uniform float u_ph;
uniform float u_base;
uniform float u_h;
uniform float u_sway;
uniform float u_energy;
varying vec3 v_r;
void main() {
  float x = a_r.x * 2.7 - 1.35;
  float w = u_drift + u_ph;
  float fold = 0.10 * sin(x * 2.3 + w * 0.9) + 0.05 * sin(x * 5.1 - w * 1.3 + u_ph);
  float yb = u_base + 0.10 * sin(x * 1.4 + w * 0.5 + u_ph * 2.0) + 0.04 * sin(x * 3.7 + w);
  float h = u_h * (0.72 + 0.28 * sin(x * 2.0 + w * 0.7 + u_ph)) * (1.0 + 0.25 * u_energy);
  gl_Position = vec4(x + fold * (0.4 + a_r.y) + u_sway * a_r.y, yb + a_r.y * h, 0.0, 1.0);
  v_r = vec3(x, a_r.y, a_r.x);
}
