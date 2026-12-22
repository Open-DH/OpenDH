precision mediump float;
varying vec2 v_p;
uniform float u_bright;
void main() {
  float y = v_p.y * 0.5 + 0.5;
  vec3 c = mix(vec3(0.02, 0.06, 0.07), vec3(0.006, 0.01, 0.03), smoothstep(0.0, 0.9, y));
  gl_FragColor = vec4(c * u_bright, 1.0);
}
