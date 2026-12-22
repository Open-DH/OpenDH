// Stretch a render target over the panel (sshost ss_rt_blit): a_p corner in clip
// space, a_q its texture coordinate (an affine map, so four corners are exact).
attribute vec2 a_p;
attribute vec2 a_q;
varying highp vec2 v_uv;
void main() {
  v_uv = a_q;
  gl_Position = vec4(a_p, 0.0, 1.0);
}
