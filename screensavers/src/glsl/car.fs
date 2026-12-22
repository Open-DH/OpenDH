precision mediump float;
varying vec3 v_c;
varying float v_a;
void main() {
  vec2 p = gl_PointCoord * 2.0 - 1.0;
  float r = length(p);
  float g = exp(-r * r * 40.0) * 1.2 + 0.5 * (1.0 - smoothstep(0.03, 0.09, abs(r - 0.55))) + 0.18 * exp(-r * r * 4.0);
  gl_FragColor = vec4(v_c * g * v_a, 1.0);
}
