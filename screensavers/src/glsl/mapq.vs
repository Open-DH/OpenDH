// ss_topo map pass into its render target: the target covers u_k times the panel
// (a margin for turning and zooming between rebuilds), so v_p runs -u_k..u_k.
attribute vec2 a_p;
uniform float u_k;
varying vec2 v_p;
void main() {
  v_p = a_p * u_k;
  gl_Position = vec4(a_p, 0.0, 1.0);
}
