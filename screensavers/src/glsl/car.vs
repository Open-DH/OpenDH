// "You are here": one point sprite with a slow glow.
attribute vec2 a_p;
uniform float u_t;
uniform float u_bright;
varying vec3 v_c;
varying float v_a;
void main() {
  gl_Position = vec4(a_p, 0.0, 1.0);
  gl_PointSize = 34.0;
  v_c = vec3(0.85, 0.95, 1.0);
  v_a = u_bright * (0.85 + 0.15 * sin(u_t * 1.6));
}
