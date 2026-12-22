// Full-screen quad (or any 2D mesh already in clip space).
attribute vec2 a_p;
varying vec2 v_p;
void main() {
  v_p = a_p;
  gl_Position = vec4(a_p, 0.0, 1.0);
}
