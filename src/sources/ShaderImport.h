#pragma once
#include <string>

// Turn pasted shader code into an ISF .fs Easel can load.
//   ISF          (has a /*{ ... }*/ header)      → kept as is
//   Shadertoy    (void mainImage(out vec4, in vec2)) → wrapped: iTime/iResolution/
//                iMouse/iFrame/iDate/iChannel0-3 mapped onto ISF built-ins/inputs
//   GLSL Sandbox (uniform float time; uniform vec2 resolution/mouse) → uniforms
//                mapped onto TIME / RENDERSIZE
//   plain GLSL   (void main + gl_FragCoord)      → given an ISF header
// `kind` reports which one was detected (for the UI). `title` (may be empty)
// becomes the header DESCRIPTION when one is generated.
std::string normalizeShaderCode(const std::string& code, const std::string& title, std::string& kind);
