precision mediump float;
uniform vec3 u_col;
uniform float u_bright;
void main() {
  gl_FragColor = vec4(u_col * u_bright, 1.0);
}
