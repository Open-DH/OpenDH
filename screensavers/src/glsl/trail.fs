precision mediump float;
varying vec2 v_q;
uniform float u_bright;
void main() {
  float e = 1.0 - v_q.x * v_q.x;
  gl_FragColor = vec4(vec3(0.70, 0.88, 1.0) * (e * v_q.y * u_bright), 1.0);
}
