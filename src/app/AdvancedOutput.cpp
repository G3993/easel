#include "app/AdvancedOutput.h"
#include "compositing/MaskPath.h"
#include <algorithm>
#include <cmath>
#include <iostream>

// ── Shaders ────────────────────────────────────────────────────────────

// Mask / pixel-sample passes: full-screen Mesh quad (NDC position + GL uv).
static const char* kQuadVert = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTexCoord;
out vec2 vTC;
void main() {
    gl_Position = vec4(aPos, 0.0, 1.0);
    vTC = aTexCoord;
}
)";

// Slices: our own vertex stream — output position (top-left normalized),
// slice uv, and (mesh mode) the matching input point.
static const char* kSliceVert = R"(#version 330 core
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec2 aInN;
out vec2 vOut;
out vec2 vUV;
out vec2 vInN;
void main() {
    gl_Position = vec4(aPos.x * 2.0 - 1.0, 1.0 - aPos.y * 2.0, 0.0, 1.0);
    vOut = aPos;
    vUV  = aUV;
    vInN = aInN;
}
)";

static const char* kSliceFrag = R"(#version 330 core
in vec2 vOut;
in vec2 vUV;
in vec2 vInN;
out vec4 fragColor;
uniform sampler2D uInput;
uniform sampler2D uInVis;
uniform bool  uHasInVis;
uniform bool  uMesh;        // true: uv / input point come from the vertices
uniform mat3  uInvH;        // perspective: output -> slice unit square
uniform vec4  uInRect;      // x, y, w, h (top-left normalized)
uniform float uInRot;       // radians
uniform vec2  uInSize;      // input pixel size
uniform bool  uFlipH;
uniform bool  uFlipV;
uniform float uOpacity;
uniform float uBrightness;
uniform float uContrast;
uniform vec3  uRGB;
uniform vec4  uSoft;        // L, R, T, B
uniform float uSoftGamma;
uniform bool  uTestCard;
uniform vec3  uSliceColor;

float lineAA(float d, float fw, float halfW) {
    return 1.0 - clamp(d / max(fw, 1e-6) - halfW, 0.0, 1.0);
}

vec2 inputPoint(vec2 s) {
    if (uFlipH) s.x = 1.0 - s.x;
    if (uFlipV) s.y = 1.0 - s.y;
    vec2 c = uInRect.xy + 0.5 * uInRect.zw;
    vec2 l = (s - 0.5) * uInRect.zw * uInSize;
    float sn = sin(uInRot), cs = cos(uInRot);
    l = vec2(cs * l.x - sn * l.y, sn * l.x + cs * l.y);
    return c + l / uInSize;
}

void main() {
    vec2 uv;
    float pz = 1.0;
    if (uMesh) {
        uv = vUV;
    } else {
        vec3 p = uInvH * vec3(vOut, 1.0);
        pz = p.z;
        uv = p.xy / p.z;
    }
    // Derivatives before any discard so they stay well-defined.
    vec2 fw = fwidth(uv);
    if (!uMesh && (pz <= 0.0 || uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0)) discard;

    vec2 inN = uMesh ? vInN : inputPoint(uv);
    bool outside = inN.x < 0.0 || inN.y < 0.0 || inN.x > 1.0 || inN.y > 1.0;
    vec2 tc = vec2(inN.x, 1.0 - inN.y);

    vec3 col;
    if (uTestCard) {
        vec2 g8 = abs(fract(uv * 8.0 + 0.5) - 0.5);
        float grid = max(lineAA(g8.x, fw.x * 8.0, 0.5), lineAA(g8.y, fw.y * 8.0, 0.5));
        float border = max(lineAA(min(uv.x, 1.0 - uv.x), fw.x, 2.0),
                           lineAA(min(uv.y, 1.0 - uv.y), fw.y, 2.0));
        float fd = max(fw.x, fw.y);
        float diag = max(lineAA(abs(uv.x - uv.y), fd * 1.5, 0.6),
                         lineAA(abs(uv.x + uv.y - 1.0), fd * 1.5, 0.6));
        float circ = lineAA(abs(length(uv - 0.5) - 0.35), fd, 0.8);
        float checker = mod(floor(uv.x * 8.0) + floor(uv.y * 8.0), 2.0);
        col = uSliceColor * (0.22 + 0.08 * checker);
        col = mix(col, vec3(0.75), grid * 0.7);
        col = mix(col, vec3(1.0), max(diag, circ) * 0.8);
        col = mix(col, uSliceColor, border);
    } else {
        col = outside ? vec3(0.0) : texture(uInput, tc).rgb;
        col = max(((col - 0.5) * uContrast + 0.5) * uRGB * uBrightness, 0.0);
    }

    float a = uOpacity;
    if (uHasInVis && !outside) a *= texture(uInVis, tc).r;
    float e = 1.0;
    if (uSoft.x > 0.0) e *= pow(clamp(uv.x / uSoft.x, 0.0, 1.0), uSoftGamma);
    if (uSoft.y > 0.0) e *= pow(clamp((1.0 - uv.x) / uSoft.y, 0.0, 1.0), uSoftGamma);
    if (uSoft.z > 0.0) e *= pow(clamp(uv.y / uSoft.z, 0.0, 1.0), uSoftGamma);
    if (uSoft.w > 0.0) e *= pow(clamp((1.0 - uv.y) / uSoft.w, 0.0, 1.0), uSoftGamma);
    a *= e;
    // Premultiplied — blended with (ONE, ONE_MINUS_SRC_ALPHA).
    fragColor = vec4(col * a, a);
}
)";

// Multiplies the bound target by the mask's visibility (blend DST_COLOR, ZERO).
static const char* kMaskFrag = R"(#version 330 core
in vec2 vTC;
out vec4 fragColor;
uniform sampler2D uMask;
uniform vec2  uFeather;     // radius in texcoord units (x, y)
uniform bool  uInvert;
const vec2 kTaps[16] = vec2[](
    vec2( 1.0, 0.0), vec2( 0.707, 0.707), vec2(0.0, 1.0), vec2(-0.707, 0.707),
    vec2(-1.0, 0.0), vec2(-0.707,-0.707), vec2(0.0,-1.0), vec2( 0.707,-0.707),
    vec2( 0.5, 0.0), vec2( 0.354, 0.354), vec2(0.0, 0.5), vec2(-0.354, 0.354),
    vec2(-0.5, 0.0), vec2(-0.354,-0.354), vec2(0.0,-0.5), vec2( 0.354,-0.354));
void main() {
    float m = texture(uMask, vTC).r;
    if (uFeather.x > 0.0) {
        float acc = m;
        for (int i = 0; i < 16; i++) acc += texture(uMask, vTC + kTaps[i] * uFeather).r;
        m = acc / 17.0;
    }
    float vis = uInvert ? m : 1.0 - m;
    fragColor = vec4(vis);
}
)";

// One texel per LED pixel: uPos holds (x, y, halfW, halfH) in top-left
// normalized input space; halfH < 0 means point sampling.
static const char* kSampleFrag = R"(#version 330 core
in vec2 vTC;
out vec4 fragColor;
uniform sampler2D uInput;
uniform sampler2D uPos;
void main() {
    vec4 P = texelFetch(uPos, ivec2(gl_FragCoord.xy), 0);
    vec2 c = vec2(P.x, 1.0 - P.y);
    vec3 col;
    if (P.w < 0.0) {
        col = texture(uInput, c).rgb;
    } else {
        col = vec3(0.0);
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) {
                vec2 o = (vec2(float(x), float(y)) + 0.5) / 4.0 * 2.0 - 1.0;
                col += texture(uInput, c + o * vec2(P.z, P.w)).rgb;
            }
        col /= 16.0;
    }
    fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
)";

// ── Geometry helpers ───────────────────────────────────────────────────

static glm::vec2 rotatedRectPoint(const glm::vec4& r, float rotDeg, glm::vec2 uv, float W, float H) {
    glm::vec2 c(r.x + r.z * 0.5f, r.y + r.w * 0.5f);
    glm::vec2 l = (uv - 0.5f) * glm::vec2(r.z * W, r.w * H);
    float a = glm::radians(rotDeg);
    float sn = std::sin(a), cs = std::cos(a);
    l = {cs * l.x - sn * l.y, sn * l.x + cs * l.y};
    return c + l / glm::vec2(W, H);
}

glm::mat3 squareToQuad(const glm::vec2 c[4]) {
    // Heckbert's square-to-quad: (0,0)->c0 TL, (1,0)->c1 TR, (1,1)->c2 BR, (0,1)->c3 BL.
    float x0 = c[0].x, y0 = c[0].y, x1 = c[1].x, y1 = c[1].y;
    float x2 = c[2].x, y2 = c[2].y, x3 = c[3].x, y3 = c[3].y;
    float dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
    float dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
    float g = 0.0f, h = 0.0f;
    float den = dx1 * dy2 - dx2 * dy1;
    if (std::fabs(den) > 1e-12f) {
        g = (dx3 * dy2 - dx2 * dy3) / den;
        h = (dx1 * dy3 - dx3 * dy1) / den;
    }
    float a = x1 - x0 + g * x1, b = x3 - x0 + h * x3;
    float d = y1 - y0 + g * y1, e = y3 - y0 + h * y3;
    return glm::mat3(a, d, g,
                     b, e, h,
                     x0, y0, 1.0f);
}

static glm::vec2 gridAt(const std::vector<glm::vec2>& g, int nx, int ny, int i, int j) {
    // Linear extrapolation past the edges keeps the Catmull-Rom spline
    // well-behaved at the border control points.
    if (i < 0)       return 2.0f * gridAt(g, nx, ny, 0, j) - gridAt(g, nx, ny, 1, j);
    if (i > nx - 1)  return 2.0f * gridAt(g, nx, ny, nx - 1, j) - gridAt(g, nx, ny, nx - 2, j);
    if (j < 0)       return 2.0f * gridAt(g, nx, ny, i, 0) - gridAt(g, nx, ny, i, 1);
    if (j > ny - 1)  return 2.0f * gridAt(g, nx, ny, i, ny - 1) - gridAt(g, nx, ny, i, ny - 2);
    return g[j * nx + i];
}

static glm::vec2 catmull(glm::vec2 p0, glm::vec2 p1, glm::vec2 p2, glm::vec2 p3, float t) {
    float t2 = t * t, t3 = t2 * t;
    return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

glm::vec2 evalGrid(const std::vector<glm::vec2>& g, int nx, int ny, glm::vec2 uv) {
    if (nx < 2 || ny < 2 || (int)g.size() != nx * ny) return uv;
    float fx = glm::clamp(uv.x, 0.0f, 1.0f) * (nx - 1);
    float fy = glm::clamp(uv.y, 0.0f, 1.0f) * (ny - 1);
    int ix = std::min((int)std::floor(fx), nx - 2);
    int iy = std::min((int)std::floor(fy), ny - 2);
    float tx = fx - ix, ty = fy - iy;
    glm::vec2 r[4];
    for (int k = 0; k < 4; k++) {
        int j = iy - 1 + k;
        r[k] = catmull(gridAt(g, nx, ny, ix - 1, j), gridAt(g, nx, ny, ix, j),
                       gridAt(g, nx, ny, ix + 1, j), gridAt(g, nx, ny, ix + 2, j), tx);
    }
    return catmull(r[0], r[1], r[2], r[3], ty);
}

std::vector<int> triangulatePolygon(const std::vector<glm::vec2>& poly) {
    std::vector<int> tris;
    int n = (int)poly.size();
    if (n < 3) return tris;
    float area = 0.0f;
    for (int i = 0, j = n - 1; i < n; j = i++) area += poly[j].x * poly[i].y - poly[i].x * poly[j].y;
    std::vector<int> idx(n);
    for (int i = 0; i < n; i++) idx[i] = area > 0 ? i : n - 1 - i;   // make CCW (in y-down: positive area)
    auto cross = [](glm::vec2 a, glm::vec2 b, glm::vec2 c) {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    };
    auto inside = [&](glm::vec2 p, glm::vec2 a, glm::vec2 b, glm::vec2 c) {
        return cross(a, b, p) >= 0 && cross(b, c, p) >= 0 && cross(c, a, p) >= 0;
    };
    int guard = 0;
    while ((int)idx.size() > 3 && guard++ < 10000) {
        bool clipped = false;
        int m = (int)idx.size();
        for (int i = 0; i < m; i++) {
            int a = idx[(i + m - 1) % m], b = idx[i], c = idx[(i + 1) % m];
            if (cross(poly[a], poly[b], poly[c]) <= 0) continue;   // reflex
            bool ear = true;
            for (int k = 0; k < m && ear; k++) {
                int p = idx[k];
                if (p == a || p == b || p == c) continue;
                if (inside(poly[p], poly[a], poly[b], poly[c])) ear = false;
            }
            if (!ear) continue;
            tris.insert(tris.end(), {a, b, c});
            idx.erase(idx.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped) break;   // degenerate / self-intersecting: give up on the rest
    }
    if (idx.size() == 3) tris.insert(tris.end(), {idx[0], idx[1], idx[2]});
    return tris;
}

// ── OutputSlice ────────────────────────────────────────────────────────

glm::vec2 OutputSlice::inputPoint(glm::vec2 uv, float W, float H) const {
    if (flipH) uv.x = 1.0f - uv.x;
    if (flipV) uv.y = 1.0f - uv.y;
    return rotatedRectPoint(input, inputRotation, uv, W, H);
}

void OutputSlice::inputCorners(glm::vec2 out[4], float W, float H) const {
    const glm::vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; i++) out[i] = rotatedRectPoint(input, inputRotation, uv[i], W, H);
}

glm::vec2 OutputSlice::outputPoint(glm::vec2 uv) const {
    if (warp == SliceWarp::Grid && (int)grid.size() == gridX * gridY && gridX >= 2 && gridY >= 2)
        return evalGrid(grid, gridX, gridY, uv);
    glm::vec3 p = squareToQuad(corners) * glm::vec3(uv, 1.0f);
    return glm::vec2(p) / (std::fabs(p.z) > 1e-9f ? p.z : 1e-9f);
}

void OutputSlice::rebuildGrid(int nx, int ny) {
    nx = std::max(2, std::min(nx, 16));
    ny = std::max(2, std::min(ny, 16));
    std::vector<glm::vec2> g(nx * ny);
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++)
            g[j * nx + i] = outputPoint(glm::vec2((float)i / (nx - 1), (float)j / (ny - 1)));
    grid = std::move(g);
    gridX = nx;
    gridY = ny;
}

void OutputSlice::toPolygon(float W, float H) {
    glm::vec2 ic[4];
    inputCorners(ic, W, H);
    polyIn.assign(ic, ic + 4);
    const glm::vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    polyOut.clear();
    for (auto u : uv) polyOut.push_back(outputPoint(u));
    shape = SliceShape::Polygon;
}

std::vector<glm::vec2*> OutputSlice::outputPoints() {
    std::vector<glm::vec2*> v;
    if (shape == SliceShape::Polygon) {
        for (auto& p : polyOut) v.push_back(&p);
    } else if (warp == SliceWarp::Grid && (int)grid.size() == gridX * gridY) {
        for (auto& p : grid) v.push_back(&p);
    } else {
        for (auto& c : corners) v.push_back(&c);
    }
    return v;
}

// ── OutputMask ─────────────────────────────────────────────────────────

void OutputMask::makeRect(glm::vec2 c, glm::vec2 s) {
    glm::vec2 h = s * 0.5f;
    points = {{c.x - h.x, c.y - h.y}, {c.x + h.x, c.y - h.y},
              {c.x + h.x, c.y + h.y}, {c.x - h.x, c.y + h.y}};
    dirty = true;
}

void OutputMask::makeEllipse(glm::vec2 c, glm::vec2 s, int segments) {
    points.clear();
    for (int i = 0; i < segments; i++) {
        float a = (float)i / segments * 6.2831853f;
        points.push_back({c.x + std::cos(a) * s.x * 0.5f, c.y + std::sin(a) * s.y * 0.5f});
    }
    dirty = true;
}

void OutputMask::makeTriangle(glm::vec2 c, glm::vec2 s) {
    glm::vec2 h = s * 0.5f;
    points = {{c.x, c.y - h.y}, {c.x + h.x, c.y + h.y}, {c.x - h.x, c.y + h.y}};
    dirty = true;
}

// Regular octagon with flat sides top/bottom/left/right, stretched to
// exactly fill the size box.
void OutputMask::makeOctagon(glm::vec2 c, glm::vec2 s) {
    points.clear();
    const float k = 0.5f / std::cos(0.39269908f);  // fit flat sides to the box
    for (int i = 0; i < 8; i++) {
        float a = 0.39269908f + i * 0.78539816f;   // 22.5 deg + i * 45 deg
        points.push_back({c.x + std::cos(a) * s.x * k, c.y + std::sin(a) * s.y * k});
    }
    dirty = true;
}

// ── PixelFixture ───────────────────────────────────────────────────────

const char* PixelFixture::formatName(int f) {
    static const char* n[] = {"RGB", "RBG", "GRB", "GBR", "BRG", "BGR", "RGBW", "GRBW", "Mono / W"};
    return (f >= 0 && f < FormatCount) ? n[f] : "?";
}

glm::vec2 PixelFixture::pixelCenter(int col, int row, float W, float H) const {
    glm::vec2 uv((col + 0.5f) / std::max(cols, 1), (row + 0.5f) / std::max(rows, 1));
    return rotatedRectPoint(rect, rotation, uv, W, H);
}

void PixelFixture::outlineCorners(glm::vec2 out[4], float W, float H) const {
    const glm::vec2 uv[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; i++) out[i] = rotatedRectPoint(rect, rotation, uv[i], W, H);
}

void PixelFixture::wiringToGrid(int k, int& col, int& row) const {
    int major = vertical ? rows : cols;
    major = std::max(major, 1);
    int run = k / major, pos = k % major;
    if (snake && (run & 1)) pos = major - 1 - pos;
    if (!vertical) { col = pos; row = run; }
    else           { row = pos; col = run; }
    if (startCorner == TopRight || startCorner == BottomRight) col = cols - 1 - col;
    if (startCorner == BottomLeft || startCorner == BottomRight) row = rows - 1 - row;
}

void PixelFixture::footprint(int& firstU, int& lastU, int& lastCh) const {
    int u = universe, ch = std::max(0, startChannel - 1);
    int bpp = bytesPerPixel();
    firstU = u;
    for (int k = 0; k < pixelCount(); k++) {
        if (noSplit && ch + bpp > 512) { u++; ch = 0; }
        ch += bpp;
        while (ch > 512) { u++; ch -= 512; }
    }
    lastU = u;
    lastCh = ch;
}

// ── Config ─────────────────────────────────────────────────────────────

AdvancedOutputConfig::~AdvancedOutputConfig() {
    if (samplePosTex) glDeleteTextures(1, &samplePosTex);
    if (samplePbo[0]) glDeleteBuffers(2, samplePbo);
}

void AdvancedOutputConfig::ensureDefault() {
    if (slices.empty()) slices.push_back(OutputSlice{});
    enabled = true;
}

void AdvancedOutputConfig::copySettingsFrom(const AdvancedOutputConfig& o) {
    enabled = o.enabled;
    testCard = false;
    slices = o.slices;
    fixtures = o.fixtures;
    masks.clear();
    for (const auto& m : o.masks) {
        OutputMask c = m;
        c.tex.reset();
        c.dirty = true;
        masks.push_back(std::move(c));
    }
}

using json = nlohmann::json;

static json vec2J(glm::vec2 v) { return json::array({v.x, v.y}); }
static glm::vec2 jVec2(const json& j, glm::vec2 def) {
    if (!j.is_array() || j.size() < 2) return def;
    return {j[0].get<float>(), j[1].get<float>()};
}
static json vec3J(glm::vec3 v) { return json::array({v.x, v.y, v.z}); }
static glm::vec3 jVec3(const json& j, glm::vec3 def) {
    if (!j.is_array() || j.size() < 3) return def;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()};
}
static json vec4J(glm::vec4 v) { return json::array({v.x, v.y, v.z, v.w}); }
static glm::vec4 jVec4(const json& j, glm::vec4 def) {
    if (!j.is_array() || j.size() < 4) return def;
    return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>()};
}
static json ptsJ(const std::vector<glm::vec2>& v) {
    json a = json::array();
    for (auto p : v) a.push_back(vec2J(p));
    return a;
}
static std::vector<glm::vec2> jPts(const json& j) {
    std::vector<glm::vec2> v;
    if (j.is_array()) for (auto& p : j) v.push_back(jVec2(p, {0, 0}));
    return v;
}

json AdvancedOutputConfig::toJson() const {
    json j;
    j["enabled"] = enabled;
    json sj = json::array();
    for (const auto& s : slices) {
        json o;
        o["name"] = s.name;
        o["enabled"] = s.enabled;
        o["solo"] = s.solo;
        o["locked"] = s.locked;
        o["shape"] = (int)s.shape;
        o["sourceLayerId"] = s.sourceLayerId;
        o["input"] = vec4J(s.input);
        o["inputRotation"] = s.inputRotation;
        json c = json::array();
        for (int i = 0; i < 4; i++) c.push_back(vec2J(s.corners[i]));
        o["corners"] = c;
        o["warp"] = (int)s.warp;
        o["gridX"] = s.gridX;
        o["gridY"] = s.gridY;
        o["grid"] = ptsJ(s.grid);
        o["polyIn"] = ptsJ(s.polyIn);
        o["polyOut"] = ptsJ(s.polyOut);
        o["flipH"] = s.flipH;
        o["flipV"] = s.flipV;
        o["opacity"] = s.opacity;
        o["brightness"] = s.brightness;
        o["contrast"] = s.contrast;
        o["rgb"] = vec3J(s.rgb);
        o["softEdge"] = vec4J(s.softEdge);
        o["softGamma"] = s.softGamma;
        sj.push_back(o);
    }
    j["slices"] = sj;
    json mj = json::array();
    for (const auto& m : masks) {
        json o;
        o["name"] = m.name;
        o["enabled"] = m.enabled;
        o["space"] = (int)m.space;
        o["invert"] = m.invert;
        o["feather"] = m.feather;
        o["points"] = ptsJ(m.points);
        mj.push_back(o);
    }
    j["masks"] = mj;
    json fj = json::array();
    for (const auto& f : fixtures) {
        json o;
        o["name"] = f.name;
        o["enabled"] = f.enabled;
        o["rect"] = vec4J(f.rect);
        o["rotation"] = f.rotation;
        o["cols"] = f.cols;
        o["rows"] = f.rows;
        o["format"] = f.format;
        o["startCorner"] = f.startCorner;
        o["vertical"] = f.vertical;
        o["snake"] = f.snake;
        o["universe"] = f.universe;
        o["startChannel"] = f.startChannel;
        o["noSplit"] = f.noSplit;
        o["brightness"] = f.brightness;
        o["gamma"] = f.gamma;
        o["areaSample"] = f.areaSample;
        fj.push_back(o);
    }
    j["fixtures"] = fj;
    return j;
}

void AdvancedOutputConfig::fromJson(const json& j) {
    if (!j.is_object()) return;
    enabled = j.value("enabled", false);
    slices.clear();
    masks.clear();
    fixtures.clear();
    if (j.contains("slices")) {
        for (const auto& o : j["slices"]) {
            OutputSlice s;
            s.name = o.value("name", std::string("Slice"));
            s.enabled = o.value("enabled", true);
            s.solo = o.value("solo", false);
            s.locked = o.value("locked", false);
            s.shape = (SliceShape)o.value("shape", 0);
            s.sourceLayerId = o.value("sourceLayerId", 0u);
            if (o.contains("input")) s.input = jVec4(o["input"], s.input);
            s.inputRotation = o.value("inputRotation", 0.0f);
            if (o.contains("corners") && o["corners"].is_array() && o["corners"].size() == 4) {
                for (int i = 0; i < 4; i++) s.corners[i] = jVec2(o["corners"][i], s.corners[i]);
            }
            s.warp = (SliceWarp)o.value("warp", 0);
            s.gridX = o.value("gridX", 3);
            s.gridY = o.value("gridY", 3);
            if (o.contains("grid")) s.grid = jPts(o["grid"]);
            if ((int)s.grid.size() != s.gridX * s.gridY) {
                s.warp = SliceWarp::Perspective;
                s.grid.clear();
            }
            if (o.contains("polyIn")) s.polyIn = jPts(o["polyIn"]);
            if (o.contains("polyOut")) s.polyOut = jPts(o["polyOut"]);
            if (s.shape == SliceShape::Polygon && (s.polyIn.size() < 3 || s.polyIn.size() != s.polyOut.size()))
                s.shape = SliceShape::Quad;
            s.flipH = o.value("flipH", false);
            s.flipV = o.value("flipV", false);
            s.opacity = o.value("opacity", 1.0f);
            s.brightness = o.value("brightness", 1.0f);
            s.contrast = o.value("contrast", 1.0f);
            if (o.contains("rgb")) s.rgb = jVec3(o["rgb"], s.rgb);
            if (o.contains("softEdge")) s.softEdge = jVec4(o["softEdge"], s.softEdge);
            s.softGamma = o.value("softGamma", 2.0f);
            slices.push_back(s);
        }
    }
    if (j.contains("masks")) {
        for (const auto& o : j["masks"]) {
            OutputMask m;
            m.name = o.value("name", std::string("Mask"));
            m.enabled = o.value("enabled", true);
            m.space = (MaskSpace)o.value("space", 1);
            m.invert = o.value("invert", false);
            m.feather = o.value("feather", 0.0f);
            if (o.contains("points")) m.points = jPts(o["points"]);
            masks.push_back(std::move(m));
        }
    }
    if (j.contains("fixtures")) {
        for (const auto& o : j["fixtures"]) {
            PixelFixture f;
            f.name = o.value("name", std::string("LED"));
            f.enabled = o.value("enabled", true);
            if (o.contains("rect")) f.rect = jVec4(o["rect"], f.rect);
            f.rotation = o.value("rotation", 0.0f);
            f.cols = std::max(1, o.value("cols", 16));
            f.rows = std::max(1, o.value("rows", 16));
            f.format = o.value("format", 0);
            f.startCorner = o.value("startCorner", 0);
            f.vertical = o.value("vertical", false);
            f.snake = o.value("snake", true);
            f.universe = o.value("universe", 0);
            f.startChannel = o.value("startChannel", 1);
            f.noSplit = o.value("noSplit", true);
            f.brightness = o.value("brightness", 1.0f);
            f.gamma = o.value("gamma", 1.0f);
            f.areaSample = o.value("areaSample", true);
            fixtures.push_back(f);
        }
    }
}

// ── DMX from fixtures ──────────────────────────────────────────────────

static glm::vec3 hsv2rgb(float h, float s, float v) {
    glm::vec3 k = glm::clamp(glm::abs(glm::mod(glm::vec3(h * 6.0f) + glm::vec3(0, 4, 2), 6.0f) - 3.0f) - 1.0f,
                             0.0f, 1.0f);
    return v * glm::mix(glm::vec3(1.0f), k, s);
}

void writeFixturesToDmx(const AdvancedOutputConfig& cfg,
                        std::map<int, std::array<uint8_t, 512>>& universes, double timeSec) {
    size_t base = 0;   // pixel offset of this fixture inside cfg.pixelRGBA
    for (const auto& f : cfg.fixtures) {
        if (!f.enabled) continue;
        const int count = f.pixelCount();
        const int bpp = f.bytesPerPixel();
        int u = f.universe, ch = std::max(0, std::min(511, f.startChannel - 1));
        int chaseK = (int)(timeSec * 12.0) % std::max(count, 1);
        auto put = [&](uint8_t v) {
            if (ch >= 512) { u++; ch = 0; }
            universes[u][ch++] = v;
        };
        for (int k = 0; k < count; k++) {
            int col, row;
            f.wiringToGrid(k, col, row);
            glm::vec3 c(0.0f);
            switch (f.test) {
            case PixelFixture::TestRed:   c = {1, 0, 0}; break;
            case PixelFixture::TestGreen: c = {0, 1, 0}; break;
            case PixelFixture::TestBlue:  c = {0, 0, 1}; break;
            case PixelFixture::TestWhite: c = {1, 1, 1}; break;
            case PixelFixture::TestChase: c = (k == chaseK) ? glm::vec3(1) : glm::vec3(0); break;
            case PixelFixture::TestOrder: c = hsv2rgb((float)k / std::max(count, 1) * 0.83f, 1.0f, 1.0f); break;
            default: {
                size_t idx = (base + (size_t)row * f.cols + col) * 4;
                if (idx + 2 < cfg.pixelRGBA.size())
                    c = glm::vec3(cfg.pixelRGBA[idx], cfg.pixelRGBA[idx + 1], cfg.pixelRGBA[idx + 2]) / 255.0f;
            }
            }
            if (f.gamma != 1.0f) c = glm::pow(glm::max(c, 0.0f), glm::vec3(f.gamma));
            c = glm::clamp(c * f.brightness, 0.0f, 1.0f);
            uint8_t r = (uint8_t)std::lround(c.r * 255), g = (uint8_t)std::lround(c.g * 255),
                    b = (uint8_t)std::lround(c.b * 255);
            if (f.noSplit && ch + bpp > 512) { u++; ch = 0; }
            switch (f.format) {
            case PixelFixture::RGB: put(r); put(g); put(b); break;
            case PixelFixture::RBG: put(r); put(b); put(g); break;
            case PixelFixture::GRB: put(g); put(r); put(b); break;
            case PixelFixture::GBR: put(g); put(b); put(r); break;
            case PixelFixture::BRG: put(b); put(r); put(g); break;
            case PixelFixture::BGR: put(b); put(g); put(r); break;
            case PixelFixture::RGBW:
            case PixelFixture::GRBW: {
                uint8_t w = std::min(r, std::min(g, b));
                uint8_t rr = r - w, gg = g - w, bb = b - w;
                if (f.format == PixelFixture::RGBW) { put(rr); put(gg); put(bb); }
                else                                { put(gg); put(rr); put(bb); }
                put(w);
                break;
            }
            case PixelFixture::Mono:
                put((uint8_t)std::lround((0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b) * 255));
                break;
            }
        }
        base += count;
    }
}

// ── Renderer ───────────────────────────────────────────────────────────

bool AdvancedOutputRenderer::init() {
    if (m_ready) return true;
    if (!m_sliceShader.loadFromSource(kSliceVert, kSliceFrag)) {
        std::cerr << "[AdvancedOutput] slice shader: " << m_sliceShader.lastError() << "\n";
        return false;
    }
    if (!m_maskShader.loadFromSource(kQuadVert, kMaskFrag)) {
        std::cerr << "[AdvancedOutput] mask shader: " << m_maskShader.lastError() << "\n";
        return false;
    }
    if (!m_sampleShader.loadFromSource(kQuadVert, kSampleFrag)) {
        std::cerr << "[AdvancedOutput] sample shader: " << m_sampleShader.lastError() << "\n";
        return false;
    }
    if (!m_maskRenderer.init()) return false;
    m_quad.createQuad();
    glGenVertexArrays(1, &m_vao);
    glGenBuffers(1, &m_vbo);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    for (int a = 0; a < 3; a++) {
        glVertexAttribPointer(a, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(a * 2 * sizeof(float)));
        glEnableVertexAttribArray(a);
    }
    glBindVertexArray(0);
    m_ready = true;
    return true;
}

void AdvancedOutputRenderer::drawVerts(const std::vector<float>& v) {
    if (v.empty()) return;
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(v.size() / 6));
    glBindVertexArray(0);
}

void AdvancedOutputRenderer::updateMaskTexture(OutputMask& m, int w, int h) {
    if (m.points.size() < 3) return;
    if (!m.tex) m.tex = std::make_shared<Texture>();
    if (!m.dirty && m.texW == w && m.texH == h && m.tex->id()) return;
    // MaskRenderer works in GL's bottom-up UV space; our points are top-left.
    MaskPath path;
    for (auto p : m.points) {
        MaskPoint mp;
        mp.position = {p.x, 1.0f - p.y};
        mp.handleIn = {0, 0};
        mp.handleOut = {0, 0};
        mp.smooth = false;
        path.points().push_back(mp);
    }
    path.setClosed(true);
    m_maskRenderer.render(path, w, h, *m.tex);
    m.texW = w;
    m.texH = h;
    m.dirty = false;
}

void AdvancedOutputRenderer::applyMasks(AdvancedOutputConfig& cfg, MaskSpace space, int w, int h) {
    // "Show inside" masks (invert) combine as a union: the picture shows
    // through ANY of them. "Block inside" masks each cut their hole.
    auto usable = [&](const OutputMask& m) {
        return m.enabled && m.space == space && m.points.size() >= 3 && m.tex && m.tex->id();
    };
    auto drawMask = [&](GLuint tex, float feather, bool invert) {
        float fy = feather * (float)w / (float)std::max(h, 1);
        m_maskShader.setVec2("uFeather", glm::vec2(feather, fy));
        m_maskShader.setBool("uInvert", invert);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        m_quad.draw();
    };

    m_maskShader.use();
    m_maskShader.setInt("uMask", 0);
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_ZERO);

    bool anyKeep = false;
    for (auto& m : cfg.masks) if (usable(m) && m.invert) anyKeep = true;
    if (anyKeep) {
        GLint target = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
        if (m_keepFBO.width() != w || m_keepFBO.height() != h) m_keepFBO.create(w, h);
        // Scratch = product of (1 - coverage) = how hidden each pixel is.
        m_keepFBO.bind();
        glViewport(0, 0, w, h);
        glClearColor(1, 1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        for (auto& m : cfg.masks)
            if (usable(m) && m.invert) drawMask(m.tex->id(), m.feather, false);
        // Target *= 1 - hidden  (= union of all show-inside shapes).
        glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)target);
        glViewport(0, 0, w, h);
        drawMask(m_keepFBO.textureId(), 0.0f, false);
    }
    for (auto& m : cfg.masks)
        if (usable(m) && !m.invert) drawMask(m.tex->id(), m.feather, false);
}

GLuint AdvancedOutputRenderer::render(AdvancedOutputConfig& cfg, GLuint inputTex,
                                      int inW, int inH, int outW, int outH,
                                      const LayerLookup& layers) {
    if (!cfg.active() || !inputTex || inW <= 0 || inH <= 0 || outW <= 0 || outH <= 0)
        return inputTex;
    if (!init()) return inputTex;

    // Save the GL state we touch.
    GLint prevFBO = 0, prevViewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFBO);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    GLint prevSrcRGB, prevDstRGB, prevSrcA, prevDstA;
    glGetIntegerv(GL_BLEND_SRC_RGB, &prevSrcRGB);
    glGetIntegerv(GL_BLEND_DST_RGB, &prevDstRGB);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevSrcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prevDstA);
    GLint prevActiveTex;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);

    // Rasterize dirty masks at their space's resolution.
    bool hasInMasks = false, hasOutMasks = false;
    for (auto& m : cfg.masks) {
        if (!m.enabled || m.points.size() < 3) continue;
        if (m.space == MaskSpace::Input) { updateMaskTexture(m, inW, inH); hasInMasks = true; }
        else                             { updateMaskTexture(m, outW, outH); hasOutMasks = true; }
    }

    // 1. Input visibility (white = keep), multiplied down by each input mask.
    if (hasInMasks) {
        if (cfg.inVisFBO.width() != inW || cfg.inVisFBO.height() != inH)
            cfg.inVisFBO.create(inW, inH);
        cfg.inVisFBO.bind();
        glViewport(0, 0, inW, inH);
        glClearColor(1, 1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        applyMasks(cfg, MaskSpace::Input, inW, inH);
    }

    // 2. Slices onto black.
    if (cfg.outFBO.width() != outW || cfg.outFBO.height() != outH)
        cfg.outFBO.create(outW, outH);
    cfg.outFBO.bind();
    glViewport(0, 0, outW, outH);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

    static const glm::vec3 kColors[] = {
        {1.0f, 0.35f, 0.35f}, {0.35f, 0.85f, 1.0f}, {0.45f, 1.0f, 0.45f},
        {1.0f, 0.8f, 0.3f},   {0.8f, 0.45f, 1.0f},  {1.0f, 0.5f, 0.85f},
    };
    bool anySolo = false;
    for (auto& s : cfg.slices) if (s.enabled && s.solo) anySolo = true;

    m_sliceShader.use();
    m_sliceShader.setInt("uInput", 0);
    m_sliceShader.setInt("uInVis", 1);
    m_sliceShader.setBool("uTestCard", cfg.testCard);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, hasInMasks ? cfg.inVisFBO.textureId() : 0);

    std::vector<float> verts;
    auto vert = [&](glm::vec2 pos, glm::vec2 uv, glm::vec2 inN) {
        verts.insert(verts.end(), {pos.x, pos.y, uv.x, uv.y, inN.x, inN.y});
    };

    for (size_t i = 0; i < cfg.slices.size(); i++) {
        const auto& s = cfg.slices[i];
        if (!s.enabled || (anySolo && !s.solo)) continue;

        // Input source: the composition, or one layer's source texture.
        GLuint src = inputTex;
        float sw = (float)inW, sh = (float)inH;
        bool fromComp = true;
        if (s.sourceLayerId != 0 && layers) {
            GLuint lt = 0; int lw = 0, lh = 0;
            if (layers(s.sourceLayerId, lt, lw, lh) && lt && lw > 0 && lh > 0) {
                src = lt; sw = (float)lw; sh = (float)lh; fromComp = false;
            }
        }
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src);

        m_sliceShader.setBool("uHasInVis", hasInMasks && fromComp);
        m_sliceShader.setVec4("uInRect", s.input);
        m_sliceShader.setFloat("uInRot", glm::radians(s.inputRotation));
        m_sliceShader.setVec2("uInSize", glm::vec2(sw, sh));
        m_sliceShader.setBool("uFlipH", s.flipH);
        m_sliceShader.setBool("uFlipV", s.flipV);
        m_sliceShader.setFloat("uOpacity", s.opacity);
        m_sliceShader.setFloat("uBrightness", s.brightness);
        m_sliceShader.setFloat("uContrast", s.contrast);
        m_sliceShader.setVec3("uRGB", s.rgb);
        m_sliceShader.setFloat("uSoftGamma", std::max(0.1f, s.softGamma));
        m_sliceShader.setVec3("uSliceColor", kColors[i % 6]);

        verts.clear();
        if (s.shape == SliceShape::Polygon) {
            if (s.polyIn.size() < 3 || s.polyIn.size() != s.polyOut.size()) continue;
            glm::vec2 mn(1e9f), mx(-1e9f);
            for (auto p : s.polyIn) { mn = glm::min(mn, p); mx = glm::max(mx, p); }
            glm::vec2 sz = glm::max(mx - mn, glm::vec2(1e-6f));
            for (int k : triangulatePolygon(s.polyIn))
                vert(s.polyOut[k], (s.polyIn[k] - mn) / sz, s.polyIn[k]);
            m_sliceShader.setBool("uMesh", true);
            m_sliceShader.setVec4("uSoft", glm::vec4(0.0f));
        } else if (s.warp == SliceWarp::Grid && (int)s.grid.size() == s.gridX * s.gridY) {
            const int tess = 12;
            int rx = std::min(128, (s.gridX - 1) * tess), ry = std::min(128, (s.gridY - 1) * tess);
            std::vector<glm::vec2> P((rx + 1) * (ry + 1)), UV((rx + 1) * (ry + 1)), IN((rx + 1) * (ry + 1));
            for (int y = 0; y <= ry; y++)
                for (int x = 0; x <= rx; x++) {
                    glm::vec2 uv((float)x / rx, (float)y / ry);
                    int k = y * (rx + 1) + x;
                    UV[k] = uv;
                    P[k] = evalGrid(s.grid, s.gridX, s.gridY, uv);
                    IN[k] = s.inputPoint(uv, sw, sh);
                }
            for (int y = 0; y < ry; y++)
                for (int x = 0; x < rx; x++) {
                    int a = y * (rx + 1) + x, b = a + 1, c = a + rx + 1, d = c + 1;
                    for (int k : {a, b, d, a, d, c}) vert(P[k], UV[k], IN[k]);
                }
            m_sliceShader.setBool("uMesh", true);
            m_sliceShader.setVec4("uSoft", s.softEdge);
        } else {
            glm::mat3 H = squareToQuad(s.corners);
            if (std::fabs(glm::determinant(H)) < 1e-12f) continue;
            m_sliceShader.setMat3("uInvH", glm::inverse(H));
            m_sliceShader.setBool("uMesh", false);
            m_sliceShader.setVec4("uSoft", s.softEdge);
            const glm::vec2 q[6] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
            for (auto p : q) vert(p, p, p);
        }
        drawVerts(verts);
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);

    // 3. Output masks multiply the finished frame.
    if (hasOutMasks) applyMasks(cfg, MaskSpace::Output, outW, outH);

    // Restore.
    glBlendFuncSeparate(prevSrcRGB, prevDstRGB, prevSrcA, prevDstA);
    if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFBO);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glActiveTexture(prevActiveTex);

    return cfg.outFBO.textureId();
}

void AdvancedOutputRenderer::samplePixels(AdvancedOutputConfig& cfg, GLuint inputTex, int inW, int inH) {
    int N = 0;
    for (auto& f : cfg.fixtures) if (f.enabled) N += f.pixelCount();
    if (N <= 0 || !inputTex || inW <= 0 || inH <= 0) return;
    if (!init()) return;
    N = std::min(N, 1024 * 256);
    int w = std::min(N, 1024), h = (N + w - 1) / w;

    GLint prevFBO = 0, prevViewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFBO);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    GLint prevActiveTex;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);

    if (cfg.sampleW != w || cfg.sampleH != h) {
        cfg.sampleFBO.create(w, h);
        if (!cfg.samplePosTex) glGenTextures(1, &cfg.samplePosTex);
        glBindTexture(GL_TEXTURE_2D, cfg.samplePosTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        if (!cfg.samplePbo[0]) glGenBuffers(2, cfg.samplePbo);
        for (int i = 0; i < 2; i++) {
            glBindBuffer(GL_PIXEL_PACK_BUFFER, cfg.samplePbo[i]);
            glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)w * h * 4, nullptr, GL_STREAM_READ);
            cfg.samplePboReady[i] = false;
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        cfg.sampleW = w;
        cfg.sampleH = h;
    }

    // Sample positions, fixture pixels in row-major order.
    std::vector<float> pos((size_t)w * h * 4, 0.0f);
    size_t k = 0;
    for (auto& f : cfg.fixtures) {
        if (!f.enabled) continue;
        float hx = f.rect.z / std::max(f.cols, 1) * 0.5f;
        float hy = f.rect.w / std::max(f.rows, 1) * 0.5f;
        for (int r = 0; r < f.rows; r++)
            for (int c = 0; c < f.cols; c++) {
                if ((int)k >= N) break;
                glm::vec2 p = f.pixelCenter(c, r, (float)inW, (float)inH);
                pos[k * 4 + 0] = p.x;
                pos[k * 4 + 1] = p.y;
                pos[k * 4 + 2] = hx * 0.8f;
                pos[k * 4 + 3] = f.areaSample ? hy * 0.8f : -1.0f;
                k++;
            }
    }
    glBindTexture(GL_TEXTURE_2D, cfg.samplePosTex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_FLOAT, pos.data());

    cfg.sampleFBO.bind();
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    m_sampleShader.use();
    m_sampleShader.setInt("uInput", 0);
    m_sampleShader.setInt("uPos", 1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, inputTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, cfg.samplePosTex);
    m_quad.draw();
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);

    // Async readback: queue this frame into one PBO, read last frame's.
    int cur = cfg.samplePboIdx, prev = 1 - cur;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, cfg.samplePbo[cur]);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    cfg.samplePboReady[cur] = true;
    if (cfg.samplePboReady[prev]) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, cfg.samplePbo[prev]);
        void* ptr = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)w * h * 4, GL_MAP_READ_BIT);
        if (ptr) {
            cfg.pixelRGBA.assign((uint8_t*)ptr, (uint8_t*)ptr + (size_t)N * 4);
            glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        }
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    cfg.samplePboIdx = prev;

    if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFBO);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glActiveTexture(prevActiveTex);
}
