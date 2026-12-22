precision mediump float;
varying vec2 v_p;
varying float v_d;
uniform float u_glow;
uniform float u_bright;
void main() {
  float d2 = v_d * v_d;
  vec3 c = mix(vec3(0.008, 0.014, 0.03), vec3(0.03, 0.045, 0.085), v_p.y * 0.5 + 0.5);
  c += exp(-d2) * vec3(0.03, 0.07, 0.09) * u_glow;
  c += exp(-d2 * 5.0) * vec3(0.03, 0.045, 0.06);
  vec2 q = v_p * vec2(0.7, 1.0);
  c *= 1.0 - 0.35 * dot(q, q);
  gl_FragColor = vec4(c * u_bright, 1.0);
}
