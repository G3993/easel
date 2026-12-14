// Easel SHOW deck blend (colorburn) — hidden from the transition menu.
// progress 0 = A alone, 0.5 = A and B blended at full strength, 1 = B alone.
vec4 transition(vec2 uv) {
  vec4 ca = getFromColor(uv), cb = getToColor(uv);
  vec3 a = clamp(ca.rgb, 0.0, 1.0), b = clamp(cb.rgb, 0.0, 1.0);
  vec3 m = 1.0-min((1.0-a)/max(b, vec3(1e-3)), vec3(1.0));
  vec4 mixed = vec4(m, max(ca.a, cb.a));
  return progress < 0.5 ? mix(ca, mixed, progress * 2.0) : mix(mixed, cb, progress * 2.0 - 1.0);
}
