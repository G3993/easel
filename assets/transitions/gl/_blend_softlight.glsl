// Easel SHOW deck blend (softlight) — hidden from the transition menu.
// progress 0 = A alone, 0.5 = A and B blended at full strength, 1 = B alone.
vec4 transition(vec2 uv) {
  vec4 ca = getFromColor(uv), cb = getToColor(uv);
  vec3 a = clamp(ca.rgb, 0.0, 1.0), b = clamp(cb.rgb, 0.0, 1.0);
  vec3 m = mix(2.0*a*b + a*a*(1.0-2.0*b), sqrt(a)*(2.0*b-1.0) + 2.0*a*(1.0-b), step(0.5,b));
  vec4 mixed = vec4(m, max(ca.a, cb.a));
  return progress < 0.5 ? mix(ca, mixed, progress * 2.0) : mix(mixed, cb, progress * 2.0 - 1.0);
}
