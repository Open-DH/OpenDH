// Thin trail line, additive; the tail vertex carries v_a = 0 so it fades out.
precision mediump float;
varying vec3 v_c;
varying float v_a;
uniform float u_streak;
void main() {
  gl_FragColor = vec4(v_c * (v_a * u_streak), 1.0);
}
