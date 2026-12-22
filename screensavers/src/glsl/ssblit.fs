// One fetch, no arithmetic: the cheap pass Space's nebula proved on the SGX535.
precision mediump float;
varying highp vec2 v_uv;
uniform sampler2D u_tex;
void main() {
  gl_FragColor = texture2D(u_tex, v_uv);
}
