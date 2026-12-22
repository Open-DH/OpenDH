// Soft round point sprite, additive.
precision mediump float;
varying vec3 v_c;
varying float v_a;
void main() {
  vec2 p = gl_PointCoord * 2.0 - 1.0;
  float r2 = dot(p, p);
  float g = exp(-r2 * 5.0) * (1.0 - smoothstep(0.7, 1.0, r2));
  gl_FragColor = vec4(v_c * (g * v_a), 1.0);
}
