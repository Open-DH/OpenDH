// Particle river: 1,800 particles. Each flows along x at its own rate; its lane sets
// how far from the river's centre line it sits. The centre line meanders slowly and
// bends with steering; music sends ripples down the river.
// a_p: lane (-1.35..1.35), phase, rate, size.  a_q: tint, seed, end (0 head, 1 tail).
attribute vec4 a_p;
attribute vec3 a_q;
uniform float u_t;
uniform float u_bend;
uniform float u_energy;
uniform float u_flow;
uniform float u_trail;
uniform float u_bright;
varying vec3 v_c;
varying float v_a;
float cy(float x) { return 0.20 * sin(1.6 * x + 0.11 * u_t) + 0.09 * sin(3.3 * x - 0.17 * u_t + 1.3) + u_bend * (x * x - 0.45); }
float wd(float x) { return 0.21 + 0.06 * sin(2.1 * x + 0.09 * u_t + 0.7); }
void main() {
  float s = a_q.y * 6.2831;
  float x = fract(a_p.y + u_flow * a_p.z) * 2.8 - 1.4;
  x -= u_trail * a_p.z * a_q.z;
  float lane = a_p.x + 0.12 * sin(x * 3.7 + s + u_t * 0.23);
  float rip = sin(x * 7.0 - u_t * 2.6 + s * 0.2);
  float y = cy(x) + lane * wd(x) * (1.0 + 0.22 * u_energy * rip) + 0.006 * sin(u_t * (0.7 + a_q.y) + s);
  gl_Position = vec4(x, y, 0.0, 1.0);
  float kick = u_energy * max(rip, 0.0);
  gl_PointSize = a_p.w * (1.0 + 0.7 * kick);
  float fade = 1.0 - smoothstep(1.05, 1.4, abs(x));
  float e = smoothstep(0.0, 1.0, abs(a_p.x));
  vec3 c = mix(vec3(0.86, 0.93, 1.0), vec3(0.42, 0.80, 0.74), e);
  v_c = mix(c, vec3(0.55, 0.62, 0.95), a_q.x * 0.45);
  float tw = 0.75 + 0.25 * sin(u_t * (1.1 + a_q.y * 1.7) + s * 4.0);
  v_a = 1.5 * u_bright * fade * tw * (0.35 + 0.65 * a_q.x) * (1.0 + 0.8 * kick) * (1.0 - a_q.z) * (1.0 - 0.35 * e);
}
