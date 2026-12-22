// Route line: a strip built on the CPU in screen space. a_q: side (-1..1), alpha.
attribute vec2 a_p;
attribute vec2 a_q;
varying vec2 v_q;
void main() {
  v_q = a_q;
  gl_Position = vec4(a_p, 0.0, 1.0);
}
