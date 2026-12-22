// Fixed stars over the aurora. a_p: x, y, size, brightness.
attribute vec4 a_p;
uniform float u_t;
uniform float u_bright;
varying vec3 v_c;
varying float v_a;
void main() {
  gl_Position = vec4(a_p.xy, 0.0, 1.0);
  gl_PointSize = a_p.z;
  v_c = vec3(0.85, 0.9, 1.0);
  v_a = a_p.w * u_bright * (0.7 + 0.3 * sin(u_t * (0.5 + a_p.w * 2.0) + a_p.x * 40.0));
}
