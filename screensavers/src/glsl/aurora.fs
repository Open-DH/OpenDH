// Bright lower edge fading upward, with vertical rays that shimmer with the music.
precision mediump float;
varying vec3 v_r;
uniform float u_time;
uniform float u_music;
uniform float u_bright;
uniform vec3 u_c1;
uniform vec3 u_c2;
void main() {
  float v = v_r.y;
  float edge = smoothstep(0.0, 0.05, v) * (1.0 - v) * (1.0 - v) * (0.6 + 0.4 * (1.0 - v));
  float ray = 0.55 + 0.45 * sin(v_r.x * 38.0 + 3.0 * sin(v_r.x * 7.0 + u_time * 0.21) + u_time * (0.3 + 0.9 * u_music));
  ray = mix(1.0, ray, 0.45 + 0.35 * v);
  float ends = smoothstep(0.0, 0.18, v_r.z) * (1.0 - smoothstep(0.82, 1.0, v_r.z));
  vec3 c = mix(u_c1, u_c2, smoothstep(0.15, 0.95, v));
  gl_FragColor = vec4(c * (edge * ray * ends * u_bright * (0.75 + 0.55 * u_music)), 1.0);
}
