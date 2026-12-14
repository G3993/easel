#include "ui/ZoneEditor.h"
#include "ui/FixtureProps.h"
#include "app/OutputZone.h"
#include "app/AdvancedOutput.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

// LED fixtures (pixel-mapping to DMX) need Dane's DmxEngine, which this
// build doesn't include, so their UI stays hidden.
#ifndef ZONE_EDITOR_LED_FIXTURES
#define ZONE_EDITOR_LED_FIXTURES 0
#endif

namespace fs = std::filesystem;

namespace {

const ImU32 kSliceCols[] = {
    IM_COL32(255, 90, 90, 255),  IM_COL32(90, 215, 255, 255), IM_COL32(115, 255, 115, 255),
    IM_COL32(255, 205, 75, 255), IM_COL32(205, 115, 255, 255), IM_COL32(255, 128, 215, 255),
};
ImU32 sliceCol(int i, int alpha) {
    ImU32 c = kSliceCols[i % 6];
    return (c & 0x00FFFFFF) | ((ImU32)alpha << 24);
}
ImU32 withAlpha(ImU32 c, int a) { return (c & 0x00FFFFFF) | ((ImU32)a << 24); }
const ImU32 kMaskCol    = IM_COL32(255, 70, 70, 255);
const ImU32 kFixCol     = IM_COL32(120, 255, 200, 255);
const ImU32 kTextDim    = IM_COL32(140, 148, 165, 255);
const char* kPresetDir  = "presets/outputs";

ImVec2 iv(glm::vec2 v) { return ImVec2(v.x, v.y); }
glm::vec2 gv(ImVec2 v) { return glm::vec2(v.x, v.y); }

bool pointInPoly(glm::vec2 p, const std::vector<glm::vec2>& poly) {
    bool in = false;
    size_t n = poly.size();
    if (n < 3) return false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const glm::vec2& a = poly[i];
        const glm::vec2& b = poly[j];
        if (((a.y > p.y) != (b.y > p.y)) &&
            (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y + 1e-12f) + a.x))
            in = !in;
    }
    return in;
}

float distToSeg(glm::vec2 p, glm::vec2 a, glm::vec2 b, float* tOut = nullptr) {
    glm::vec2 ab = b - a;
    float len2 = glm::dot(ab, ab);
    float t = len2 > 0 ? glm::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    if (tOut) *tOut = t;
    return glm::length(p - (a + ab * t));
}

void sectionHeader(const char* label) {
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
}

void dimWrapped(const char* s) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
    ImGui::TextWrapped("%s", s);
    ImGui::PopStyleColor();
}

std::string upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

// Point of a rotated rect (x, y, w, h + degrees) at local uv, in a W x H space.
glm::vec2 rrPoint(const glm::vec4& r, float rotDeg, glm::vec2 uv, float W, float H) {
    glm::vec2 c(r.x + r.z * 0.5f, r.y + r.w * 0.5f);
    glm::vec2 l = (uv - 0.5f) * glm::vec2(r.z * W, r.w * H);
    float a = glm::radians(rotDeg), sn = std::sin(a), cs = std::cos(a);
    l = {cs * l.x - sn * l.y, sn * l.x + cs * l.y};
    return c + l / glm::vec2(W, H);
}

const glm::vec2 kHandleUV[8] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}, {0.5f, 0}, {1, 0.5f}, {0.5f, 1}, {0, 0.5f}};

// Output-side outline of a slice (dense border samples, or polygon points).
std::vector<glm::vec2> outputOutline(const OutputSlice& s) {
    if (s.shape == SliceShape::Polygon) return s.polyOut;
    std::vector<glm::vec2> o;
    const int n = (s.warp == SliceWarp::Grid) ? 16 : 1;
    const glm::vec2 c[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int e = 0; e < 4; e++)
        for (int k = 0; k < n; k++)
            o.push_back(s.outputPoint(glm::mix(c[e], c[(e + 1) % 4], (float)k / n)));
    return o;
}

std::vector<glm::vec2> inputOutline(const OutputSlice& s, float W, float H) {
    if (s.shape == SliceShape::Polygon) return s.polyIn;
    glm::vec2 c[4];
    s.inputCorners(c, W, H);
    return {c[0], c[1], c[2], c[3]};
}

std::vector<glm::vec2> fixtureOutline(const PixelFixture& f, float W, float H) {
    glm::vec2 c[4];
    f.outlineCorners(c, W, H);
    return {c[0], c[1], c[2], c[3]};
}

void transformPoints(std::vector<glm::vec2*>& pts, glm::vec2 move, float scale, float rotDeg, float W, float H) {
    if (pts.empty()) return;
    glm::vec2 mn(1e9f), mx(-1e9f);
    for (auto* p : pts) { mn = glm::min(mn, *p); mx = glm::max(mx, *p); }
    glm::vec2 c = (mn + mx) * 0.5f;
    float a = glm::radians(rotDeg), sn = std::sin(a), cs = std::cos(a);
    for (auto* p : pts) {
        glm::vec2 l = (*p - c) * glm::vec2(W, H) * scale;
        l = {cs * l.x - sn * l.y, sn * l.x + cs * l.y};
        *p = c + l / glm::vec2(W, H) + move;
    }
}

} // namespace

void ZoneEditor::open(int zoneIndex) {
    if (!m_open || m_zone != zoneIndex) {
        m_zoom = 1.0f;
        m_pan = {0, 0};
        select(Sel::None, -1);
    }
    m_open = true;
    m_zone = zoneIndex;
    m_focusNext = true;
    cancelInteraction();
}

void ZoneEditor::openFixture(int zoneIndex, int fixtureIndex) {
    open(zoneIndex);
    m_tab = Tab::Input;
    select(Sel::Fixture, fixtureIndex);
}

void ZoneEditor::cancelInteraction() {
    m_drag = Drag::None;
    m_dragHandle = -1;
    m_drawing = false;
    m_drawPts.clear();
}

// ── Selection helpers ──────────────────────────────────────────────────

bool ZoneEditor::selectedRect(AdvancedOutputConfig& a, glm::vec4*& rect, float*& rot) {
    if (m_tab != Tab::Input) return false;
    if (m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size() &&
        a.slices[m_selIndex].shape == SliceShape::Quad) {
        rect = &a.slices[m_selIndex].input;
        rot = &a.slices[m_selIndex].inputRotation;
        return true;
    }
    if (m_sel == Sel::Fixture && m_selIndex >= 0 && m_selIndex < (int)a.fixtures.size()) {
        rect = &a.fixtures[m_selIndex].rect;
        rot = &a.fixtures[m_selIndex].rotation;
        return true;
    }
    return false;
}

std::vector<glm::vec2*> ZoneEditor::selectedPoints(AdvancedOutputConfig& a) {
    std::vector<glm::vec2*> v;
    if (m_sel == Sel::Mask && m_selIndex >= 0 && m_selIndex < (int)a.masks.size()) {
        auto& m = a.masks[m_selIndex];
        if ((m.space == MaskSpace::Input) == (m_tab == Tab::Input))
            for (auto& p : m.points) v.push_back(&p);
    } else if (m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size()) {
        auto& s = a.slices[m_selIndex];
        if (m_tab == Tab::Output) v = s.outputPoints();
        else if (s.shape == SliceShape::Polygon) for (auto& p : s.polyIn) v.push_back(&p);
    }
    return v;
}

bool ZoneEditor::selectedLocked(AdvancedOutputConfig& a) {
    return m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size() &&
           a.slices[m_selIndex].locked;
}

// ── Item operations ────────────────────────────────────────────────────

void ZoneEditor::addSlice(AdvancedOutputConfig& a) {
    OutputSlice s;
    s.name = "Slice " + std::to_string(a.slices.size() + 1);
    if (!a.slices.empty()) {
        // New slices start smaller and centred so they don't hide the others.
        s.input = {0.25f, 0.25f, 0.5f, 0.5f};
        s.corners[0] = {0.25f, 0.25f}; s.corners[1] = {0.75f, 0.25f};
        s.corners[2] = {0.75f, 0.75f}; s.corners[3] = {0.25f, 0.75f};
    }
    a.slices.push_back(s);
    a.enabled = true;
    select(Sel::Slice, (int)a.slices.size() - 1);
}

void ZoneEditor::addMask(AdvancedOutputConfig& a, int shape) {
    OutputMask m;
    m.name = "Mask " + std::to_string(a.masks.size() + 1);
    m.space = (m_tab == Tab::Input) ? MaskSpace::Input : MaskSpace::Output;
    glm::vec2 c(0.5f, 0.5f), sz(0.3f, 0.3f);
    if (shape == 1) m.makeEllipse(c, sz);
    else if (shape == 2) m.makeTriangle(c, sz);
    else if (shape == 3) {
        // Even on screen: same pixel width and height.
        float aspect = (float)std::max(m_spaceW, 1) / (float)std::max(m_spaceH, 1);
        m.makeOctagon(c, glm::vec2(sz.y / aspect, sz.y));
    }
    else m.makeRect(c, sz);
    if (!a.masks.empty()) m.invert = a.masks.back().invert;
    a.masks.push_back(std::move(m));
    a.enabled = true;
    if (a.slices.empty()) a.ensureDefault();
    select(Sel::Mask, (int)a.masks.size() - 1);
}

void ZoneEditor::addFixture(std::vector<std::unique_ptr<OutputZone>>& zones, AdvancedOutputConfig& a,
                            int cols, int rows, const char* label) {
    PixelFixture f;
    f.cols = cols;
    f.rows = rows;
    f.name = std::string(label) + " " + std::to_string(a.fixtures.size() + 1);
    // Patch after everything already in use, across every output.
    int nextU = 0;
    for (auto& zp : zones) {
        if (!zp) continue;
        for (auto& o : zp->adv.fixtures) {
            int fu, lu, lc;
            o.footprint(fu, lu, lc);
            nextU = std::max(nextU, lu + 1);
        }
    }
    f.universe = nextU;
    // Default placement keeps the LED aspect (square pixels on screen).
    float W = (float)m_spaceW, H = (float)m_spaceH;
    float pw = std::min(0.6f * W / cols, 0.6f * H / rows);
    f.rect.z = pw * cols / W;
    f.rect.w = pw * rows / H;
    f.rect.x = 0.5f - f.rect.z * 0.5f;
    f.rect.y = 0.5f - f.rect.w * 0.5f;
    a.fixtures.push_back(f);
    m_tab = Tab::Input;
    select(Sel::Fixture, (int)a.fixtures.size() - 1);
}

void ZoneEditor::duplicateSelected(AdvancedOutputConfig& a) {
    const glm::vec2 off(0.02f, 0.02f);
    if (m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size()) {
        OutputSlice s = a.slices[m_selIndex];
        s.name += " Copy";
        s.solo = false;
        for (auto* p : s.outputPoints()) *p += off;
        a.slices.insert(a.slices.begin() + m_selIndex + 1, s);
        select(Sel::Slice, m_selIndex + 1);
    } else if (m_sel == Sel::Mask && m_selIndex >= 0 && m_selIndex < (int)a.masks.size()) {
        OutputMask m = a.masks[m_selIndex];
        m.name += " Copy";
        m.tex.reset();
        for (auto& p : m.points) p += off;
        m.dirty = true;
        a.masks.insert(a.masks.begin() + m_selIndex + 1, std::move(m));
        select(Sel::Mask, m_selIndex + 1);
    } else if (m_sel == Sel::Fixture && m_selIndex >= 0 && m_selIndex < (int)a.fixtures.size()) {
        PixelFixture f = a.fixtures[m_selIndex];
        f.name += " Copy";
        f.rect.x += off.x;
        f.rect.y += off.y;
        int fu, lu, lc;
        f.footprint(fu, lu, lc);
        f.universe = lu + 1;
        a.fixtures.insert(a.fixtures.begin() + m_selIndex + 1, f);
        select(Sel::Fixture, m_selIndex + 1);
    }
}

void ZoneEditor::deleteSelected(AdvancedOutputConfig& a) {
    if (m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size()) {
        auto& s = a.slices[m_selIndex];
        if (s.shape == SliceShape::Polygon && m_selPoint >= 0 && s.polyIn.size() > 3 &&
            m_selPoint < (int)s.polyIn.size()) {
            s.polyIn.erase(s.polyIn.begin() + m_selPoint);
            s.polyOut.erase(s.polyOut.begin() + m_selPoint);
            m_selPoint = -1;
            return;
        }
        a.slices.erase(a.slices.begin() + m_selIndex);
    } else if (m_sel == Sel::Mask && m_selIndex >= 0 && m_selIndex < (int)a.masks.size()) {
        auto& m = a.masks[m_selIndex];
        if (m_selPoint >= 0 && m.points.size() > 3 && m_selPoint < (int)m.points.size()) {
            m.points.erase(m.points.begin() + m_selPoint);
            m.dirty = true;
            m_selPoint = -1;
            return;
        }
        a.masks.erase(a.masks.begin() + m_selIndex);
    } else if (m_sel == Sel::Fixture && m_selIndex >= 0 && m_selIndex < (int)a.fixtures.size()) {
        a.fixtures.erase(a.fixtures.begin() + m_selIndex);
    }
    select(Sel::None, -1);
}

void ZoneEditor::moveSelected(AdvancedOutputConfig& a, int dir) {
    int j = m_selIndex + dir;
    if (m_sel == Sel::Slice && m_selIndex >= 0 && j >= 0 && j < (int)a.slices.size()) {
        std::swap(a.slices[m_selIndex], a.slices[j]);
        m_selIndex = j;
    } else if (m_sel == Sel::Mask && m_selIndex >= 0 && j >= 0 && j < (int)a.masks.size()) {
        std::swap(a.masks[m_selIndex], a.masks[j]);
        m_selIndex = j;
    } else if (m_sel == Sel::Fixture && m_selIndex >= 0 && j >= 0 && j < (int)a.fixtures.size()) {
        std::swap(a.fixtures[m_selIndex], a.fixtures[j]);
        m_selIndex = j;
    }
}

void ZoneEditor::nudgeSelected(AdvancedOutputConfig& a, glm::vec2 d) {
    if (selectedLocked(a)) return;
    glm::vec4* rect; float* rot;
    if (selectedRect(a, rect, rot)) {
        rect->x += d.x;
        rect->y += d.y;
        return;
    }
    auto pts = selectedPoints(a);
    if (pts.empty()) return;
    if (m_selPoint >= 0 && m_selPoint < (int)pts.size()) *pts[m_selPoint] += d;
    else for (auto* p : pts) *p += d;
    if (m_sel == Sel::Mask) a.masks[m_selIndex].dirty = true;
}

glm::vec2 ZoneEditor::snapPoint(glm::vec2 p, const std::vector<glm::vec2>& pts,
                                const std::vector<float>& xs, const std::vector<float>& ys) const {
    if (ImGui::GetIO().KeyAlt) return p;   // Alt = free placement
    const float thrPx = 9.0f;
    glm::vec2 thr = thrPx / glm::max(m_imgSize, glm::vec2(1.0f));
    for (auto q : pts) {
        if (std::fabs(q.x - p.x) < thr.x && std::fabs(q.y - p.y) < thr.y) return q;
    }
    glm::vec2 r = p;
    float bx = thr.x, by = thr.y;
    for (float x : xs) if (std::fabs(x - p.x) < bx) { bx = std::fabs(x - p.x); r.x = x; }
    for (float y : ys) if (std::fabs(y - p.y) < by) { by = std::fabs(y - p.y); r.y = y; }
    return r;
}

// ── Undo ───────────────────────────────────────────────────────────────

void ZoneEditor::trackUndo(OutputZone& z) {
    if (m_stableZone != m_zone) {
        m_undo.clear();
        m_redo.clear();
        m_stable = z.adv.toJson().dump();
        m_stableZone = m_zone;
        return;
    }
    // Snapshot only between gestures (no button held, no widget active).
    if (ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive() || m_drag != Drag::None) return;
    std::string cur = z.adv.toJson().dump();
    if (cur == m_stable) return;
    m_undo.push_back(m_stable);
    if (m_undo.size() > 100) m_undo.erase(m_undo.begin());
    m_redo.clear();
    m_stable = cur;
}

void ZoneEditor::undo(OutputZone& z) {
    if (m_undo.empty()) return;
    m_redo.push_back(m_stable);
    m_stable = m_undo.back();
    m_undo.pop_back();
    bool tc = z.adv.testCard;
    z.adv.fromJson(nlohmann::json::parse(m_stable));
    z.adv.testCard = tc;
    select(Sel::None, -1);
}

void ZoneEditor::redo(OutputZone& z) {
    if (m_redo.empty()) return;
    m_undo.push_back(m_stable);
    m_stable = m_redo.back();
    m_redo.pop_back();
    bool tc = z.adv.testCard;
    z.adv.fromJson(nlohmann::json::parse(m_stable));
    z.adv.testCard = tc;
    select(Sel::None, -1);
}

// ── Main entry ─────────────────────────────────────────────────────────

void ZoneEditor::render(std::vector<std::unique_ptr<OutputZone>>& zones,
                        const std::function<GLuint(OutputZone&)>& finalOutputTex,
                        const LayerList& layers) {
    if (!m_open) return;
    if (m_zone < 0 || m_zone >= (int)zones.size() || !zones[m_zone]) {
        m_open = false;
        return;
    }
    OutputZone& z = *zones[m_zone];
    auto& a = z.adv;
    // Keep selection valid if the lists changed underneath us.
    if (m_sel == Sel::Slice && m_selIndex >= (int)a.slices.size()) select(Sel::None, -1);
    if (m_sel == Sel::Mask && m_selIndex >= (int)a.masks.size()) select(Sel::None, -1);
    if (m_sel == Sel::Fixture && m_selIndex >= (int)a.fixtures.size()) select(Sel::None, -1);

    ImGuiViewport* vp = ImGui::GetMainViewport();
    if (m_focusNext) {
        ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.88f, vp->WorkSize.y * 0.86f), ImGuiCond_Appearing);
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f,
                                       vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                                ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowFocus();
        m_focusNext = false;
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(1000, 560), ImVec2(FLT_MAX, FLT_MAX));
    ImGui::SetNextWindowViewport(vp->ID);

    char title[256];
    snprintf(title, sizeof(title), "Advanced Output  \xE2\x80\x94  %s###EaselZoneEditor", upper(z.name).c_str());
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(16, 17, 21, 255));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(22, 23, 28, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
    bool visible = ImGui::Begin(title, &m_open,
                                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
                                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!visible) {
        ImGui::End();
        ImGui::PopStyleColor(2);
        return;
    }

    // Input space = what the slices take from (the canvas, at its own
    // size); output space = this output's pixels.
    const bool inReady = z.gpuReady && z.warpFBO.width() > 0 && z.warpFBO.height() > 0;
    m_inW = inReady ? z.warpFBO.width() : std::max(z.width, 1);
    m_inH = inReady ? z.warpFBO.height() : std::max(z.height, 1);
    m_spaceW = (m_tab == Tab::Input) ? m_inW : std::max(z.width, 1);
    m_spaceH = (m_tab == Tab::Input) ? m_inH : std::max(z.height, 1);
    GLuint inputTex = z.gpuReady ? z.warpFBO.textureId() : 0;
    GLuint outputTex = finalOutputTex ? finalOutputTex(z) : inputTex;

    const float leftW = 260.0f, rightW = 320.0f;
    ImVec2 avail = ImGui::GetContentRegionAvail();

    ImGui::BeginChild("##zeLeft", ImVec2(leftW, avail.y), ImGuiChildFlags_None);
    drawLeftPanel(zones, z);
    ImGui::EndChild();

    // The left panel may have switched outputs.
    if (m_zone < 0 || m_zone >= (int)zones.size()) {
        ImGui::End();
        ImGui::PopStyleColor(2);
        return;
    }
    OutputZone& zz = *zones[m_zone];

    ImGui::SameLine();
    float centerW = std::max(200.0f, avail.x - leftW - rightW - ImGui::GetStyle().ItemSpacing.x * 2);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(10, 11, 14, 255));
    ImGui::BeginChild("##zeCenter", ImVec2(centerW, avail.y), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawCanvas(zones, zz, inputTex, outputTex);
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::SameLine();
    ImGui::BeginChild("##zeRight", ImVec2(0, avail.y), ImGuiChildFlags_None);
    drawRightPanel(zz, layers);
    ImGui::EndChild();

    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) handleKeys(zz);
    trackUndo(zz);

    ImGui::End();
    ImGui::PopStyleColor(2);
    if (!m_open) cancelInteraction();
}

// ── Left panel ─────────────────────────────────────────────────────────

void ZoneEditor::drawLeftPanel(std::vector<std::unique_ptr<OutputZone>>& zones, OutputZone& z) {
    auto& a = z.adv;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 5));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 6));

    sectionHeader("OUTPUT");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##zeOutput", upper(z.name).c_str())) {
        for (int i = 0; i < (int)zones.size(); i++) {
            auto& oz = *zones[i];
            std::string lbl = upper(oz.name);
            if (i == 0) lbl += "  (main)";
            if (ImGui::Selectable(lbl.c_str(), i == m_zone) && i != m_zone) {
                m_zone = i;
                select(Sel::None, -1);
                cancelInteraction();
            }
        }
        ImGui::EndCombo();
    }
    // New / delete
    {
        const float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button("+ New Output", ImVec2(bw, 0)) && host.addOutput) {
            const int ni = host.addOutput();
            if (ni >= 0 && ni < (int)zones.size()) {
                m_zone = ni;
                select(Sel::None, -1);
                cancelInteraction();
                ImGui::PopStyleVar(2);
                return;
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Adds a virtual output showing the full canvas.\nPick where it goes under Destination.");
        ImGui::SameLine();
        const bool canDelete = m_zone > 0 && zones.size() > 1 && (bool)host.removeOutput;
        if (!canDelete) ImGui::BeginDisabled();
        if (ImGui::Button("Delete", ImVec2(bw, 0))) ImGui::OpenPopup("##zeDelOutput");
        if (!canDelete) ImGui::EndDisabled();
        if (ImGui::BeginPopup("##zeDelOutput")) {
            ImGui::Text("Delete output \"%s\"?", z.name.c_str());
            if (ImGui::Button("Delete output")) {
                const int gone = m_zone;
                ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
                host.removeOutput(gone);   // z is gone after this
                m_zone = std::clamp(gone - 1, 0, std::max(0, (int)zones.size() - 1));
                select(Sel::None, -1);
                cancelInteraction();
                ImGui::PopStyleVar(2);
                return;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

    // Name
    if (!m_nameActive) snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", z.name.c_str());
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##zeName", "Output name", m_nameBuf, sizeof(m_nameBuf)) && m_nameBuf[0])
        z.name = m_nameBuf;
    m_nameActive = ImGui::IsItemActive();

    // Destination: a display, NDI, Spout, or nothing (virtual).
    {
        std::string cur;
        if (z.outputDest == OutputDest::Fullscreen)
            cur = "Display: " + (z.outputMonitorName.empty() ? std::string("?") : z.outputMonitorName) +
                  ((z.outputMonitorName.empty() || z.outputMonitor >= 0) ? "" : "  (disconnected)");
        else if (z.outputDest == OutputDest::NDI) cur = "NDI";
        else if (z.outputDest == OutputDest::Spout) cur = "Spout";
        else cur = "Virtual (no device)";
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
        ImGui::TextUnformatted("Destination");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##zeDest", cur.c_str(), ImGuiComboFlags_HeightLargest)) {
            if (ImGui::Selectable("Virtual (no device)", z.outputDest == OutputDest::None))
                z.outputDest = OutputDest::None;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A stand-in output: set it up and preview it here\nwithout sending it anywhere. Switch it to a real\ndestination whenever you like.");
            if (host.displays && host.sendToDisplay) {
                for (const std::string& key : host.displays()) {
                    std::string lbl = "Display: " + key;
                    for (int i = 0; i < (int)zones.size(); i++)
                        if (i != m_zone && zones[i] && zones[i]->outputMonitorName == key &&
                            zones[i]->outputDest == OutputDest::Fullscreen)
                            lbl += "   (now: " + zones[i]->name + ")";
                    const bool on = z.outputDest == OutputDest::Fullscreen && z.outputMonitorName == key;
                    if (ImGui::Selectable(lbl.c_str(), on) && !on) host.sendToDisplay(m_zone, key);
                }
            }
#ifdef HAS_NDI
            if (ImGui::Selectable("NDI", z.outputDest == OutputDest::NDI)) z.outputDest = OutputDest::NDI;
#endif
#ifdef HAS_SPOUT
            if (ImGui::Selectable("Spout", z.outputDest == OutputDest::Spout)) z.outputDest = OutputDest::Spout;
#endif
            ImGui::EndCombo();
        }
    }

    // Size
    {
        if (!m_resActive) { m_resEdit[0] = z.width; m_resEdit[1] = z.height; }
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(kTextDim));
        ImGui::TextUnformatted("Size (px)");
        ImGui::PopStyleColor();
        ImGui::SetNextItemWidth(-1);
        ImGui::InputInt2("##zeRes", m_resEdit);
        m_resActive = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const int w = std::clamp(m_resEdit[0], 64, 8192), h = std::clamp(m_resEdit[1], 64, 8192);
            if (w != z.width || h != z.height) z.resize(w, h);
        }
    }
    bool useAdv = a.enabled;
    if (ImGui::Checkbox("Use slices & masks", &useAdv)) {
        if (useAdv) a.ensureDefault(); else a.enabled = false;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Off = the output shows the zone's composition untouched.");
    ImGui::Checkbox("Test card", &a.testCard);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Replace content with an alignment grid per slice.");

    // ── Presets ──
    if (ImGui::Button("Presets...", ImVec2(-1, 0))) {
        m_presetMsg.clear();
        ImGui::OpenPopup("##zePresets");
    }
    if (ImGui::BeginPopup("##zePresets")) {
        ImGui::TextDisabled("Save this output's slices and masks");
        ImGui::SetNextItemWidth(200);
        ImGui::InputTextWithHint("##pname", "preset name", m_presetName, sizeof(m_presetName));
        ImGui::SameLine();
        if (ImGui::Button("Save") && m_presetName[0]) {
            std::error_code ec;
            fs::create_directories(kPresetDir, ec);
            std::ofstream f(fs::path(kPresetDir) / (std::string(m_presetName) + ".json"));
            if (f) { f << a.toJson().dump(2); m_presetMsg = "Saved."; }
            else m_presetMsg = "Couldn't write the preset file.";
        }
        ImGui::Separator();
        ImGui::TextDisabled("Load");
        std::error_code ec;
        bool any = false;
        if (fs::exists(kPresetDir, ec)) {
            for (auto& e : fs::directory_iterator(kPresetDir, ec)) {
                if (e.path().extension() != ".json") continue;
                any = true;
                std::string nm = e.path().stem().string();
                ImGui::PushID(nm.c_str());
                if (ImGui::Selectable(nm.c_str(), false, ImGuiSelectableFlags_DontClosePopups,
                                      ImVec2(200, 0))) {
                    std::ifstream f(e.path());
                    try {
                        nlohmann::json j;
                        f >> j;
                        a.fromJson(j);
                        a.enabled = true;
                        select(Sel::None, -1);
                        m_presetMsg = "Loaded " + nm + ".";
                    } catch (...) {
                        m_presetMsg = "That preset file is damaged.";
                    }
                }
                ImGui::SameLine(214);
                if (ImGui::SmallButton("x")) {
                    fs::remove(e.path(), ec);
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
        }
        if (!any) ImGui::TextDisabled("  (no presets yet)");
        if (!m_presetMsg.empty()) ImGui::TextUnformatted(m_presetMsg.c_str());
        ImGui::EndPopup();
    }

    ImGui::Separator();

    // ── Slices ──
    {
        sectionHeader("SLICES");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 22);
        if (ImGui::SmallButton("+##addSlice")) addSlice(a);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add slice");
        for (int i = 0; i < (int)a.slices.size(); i++) {
            auto& s = a.slices[i];
            ImGui::PushID(i);
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + 6), ImVec2(p.x + 4, p.y + 20),
                                                      sliceCol(i, 255), 2.0f);
            ImGui::Dummy(ImVec2(6, 0));
            ImGui::SameLine();
            ImGui::Checkbox("##en", &s.enabled);
            ImGui::SameLine();
            bool sel = (m_sel == Sel::Slice && m_selIndex == i);
            std::string lbl = s.name;
            if (s.shape == SliceShape::Polygon) lbl += "  [poly]";
            else if (s.warp == SliceWarp::Grid) lbl += "  [grid]";
            if (s.solo) lbl += "  S";
            if (s.locked) lbl += "  L";
            if (ImGui::Selectable(lbl.c_str(), sel, 0, ImVec2(0, 22))) select(Sel::Slice, i);
            ImGui::PopID();
        }
        if (a.slices.empty()) dimWrapped("No slices - output shows the whole composition.");
    }

    // ── Masks ──
    {
        sectionHeader("MASKS");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 22);
        if (ImGui::SmallButton("+##addMask")) ImGui::OpenPopup("##zeAddMask");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add mask");
        if (ImGui::BeginPopup("##zeAddMask")) {
            ImGui::TextDisabled(m_tab == Tab::Input ? "on Input" : "on Output");
            if (ImGui::MenuItem("Rectangle")) addMask(a, 0);
            if (ImGui::MenuItem("Ellipse"))   addMask(a, 1);
            if (ImGui::MenuItem("Triangle"))  addMask(a, 2);
            if (ImGui::MenuItem("Octagon"))   addMask(a, 3);
            if (ImGui::MenuItem("Draw Polygon...")) { cancelInteraction(); m_drawing = true; }
            ImGui::EndPopup();
        }
        for (int i = 0; i < (int)a.masks.size(); i++) {
            auto& m = a.masks[i];
            ImGui::PushID(1000 + i);
            ImGui::Dummy(ImVec2(6, 0));
            ImGui::SameLine();
            if (ImGui::Checkbox("##en", &m.enabled)) m.dirty = true;
            ImGui::SameLine();
            bool sel = (m_sel == Sel::Mask && m_selIndex == i);
            char lbl[160];
            snprintf(lbl, sizeof(lbl), "%s  %s", m.name.c_str(),
                     m.space == MaskSpace::Input ? "[IN]" : "[OUT]");
            if (ImGui::Selectable(lbl, sel, 0, ImVec2(0, 22))) {
                select(Sel::Mask, i);
                m_tab = (m.space == MaskSpace::Input) ? Tab::Input : Tab::Output;
            }
            ImGui::PopID();
        }
    }

#if ZONE_EDITOR_LED_FIXTURES
    // ── LED fixtures ──
    {
        sectionHeader("LED FIXTURES");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 22);
        if (ImGui::SmallButton("+##addFix")) ImGui::OpenPopup("##zeAddFix");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add an LED matrix / strip (sent as DMX)");
        if (ImGui::BeginPopup("##zeAddFix")) {
            int n;
            const FixtureUI::Preset* pr = FixtureUI::presets(n);
            for (int i = 0; i < n; i++)
                if (ImGui::MenuItem(pr[i].label))
                    addFixture(zones, a, pr[i].cols, pr[i].rows, pr[i].rows == 1 ? (pr[i].cols == 1 ? "Light" : "Strip") : "Matrix");
            ImGui::EndPopup();
        }
        for (int i = 0; i < (int)a.fixtures.size(); i++) {
            auto& f = a.fixtures[i];
            ImGui::PushID(2000 + i);
            ImGui::Dummy(ImVec2(6, 0));
            ImGui::SameLine();
            ImGui::Checkbox("##en", &f.enabled);
            ImGui::SameLine();
            bool sel = (m_sel == Sel::Fixture && m_selIndex == i);
            char lbl[200];
            snprintf(lbl, sizeof(lbl), "%s  %dx%d  U%d", f.name.c_str(), f.cols, f.rows, f.universe);
            if (ImGui::Selectable(lbl, sel, 0, ImVec2(0, 22))) {
                select(Sel::Fixture, i);
                m_tab = Tab::Input;
            }
            ImGui::PopID();
        }
        if (a.fixtures.empty()) dimWrapped("Pixel-map the composition onto LEDs. Turn on output in hamburger > DMX / Art-Net.");
    }
#endif

    // ── Item actions ──
    ImGui::Dummy(ImVec2(0, 6));
    bool has = m_sel != Sel::None && m_selIndex >= 0;
    if (!has) ImGui::BeginDisabled();
    float bw = (ImGui::GetContentRegionAvail().x - 8 * 3) / 4.0f;
    if (ImGui::Button("Up", ImVec2(bw, 0))) moveSelected(a, -1);
    ImGui::SameLine();
    if (ImGui::Button("Down", ImVec2(bw, 0))) moveSelected(a, +1);
    ImGui::SameLine();
    if (ImGui::Button("Dup", ImVec2(bw, 0))) duplicateSelected(a);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Duplicate (Ctrl+D)");
    ImGui::SameLine();
    if (ImGui::Button("Del", ImVec2(bw, 0))) deleteSelected(a);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete (Del)");
    if (!has) ImGui::EndDisabled();

    float hw = (ImGui::GetContentRegionAvail().x - 8) * 0.5f;
    if (m_undo.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Undo", ImVec2(hw, 0))) undo(z);
    if (m_undo.empty()) ImGui::EndDisabled();
    ImGui::SameLine();
    if (m_redo.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Redo", ImVec2(hw, 0))) redo(z);
    if (m_redo.empty()) ImGui::EndDisabled();

    ImGui::PopStyleVar(2);
}

// ── Right panel ────────────────────────────────────────────────────────

void ZoneEditor::drawRightPanel(OutputZone& z, const LayerList& layers) {
    auto& a = z.adv;
    const float W = (float)std::max(z.width, 1), H = (float)std::max(z.height, 1);
    const float IW = (float)std::max(m_inW, 1), IH = (float)std::max(m_inH, 1);   // input space
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6, 4));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 6));
    ImGui::PushItemWidth(-110);

    if (m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size()) {
        auto& s = a.slices[m_selIndex];
        sectionHeader("SLICE");
        char nameBuf[128];
        snprintf(nameBuf, sizeof(nameBuf), "%s", s.name.c_str());
        if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf))) s.name = nameBuf;
        ImGui::Checkbox("Enabled", &s.enabled);
        ImGui::SameLine();
        ImGui::Checkbox("Solo", &s.solo);
        ImGui::SameLine();
        ImGui::Checkbox("Lock", &s.locked);

        // Source
        std::string srcLabel = "Composition";
        for (auto& l : layers) if (l.first == s.sourceLayerId) srcLabel = "Layer: " + l.second;
        if (ImGui::BeginCombo("Source", srcLabel.c_str())) {
            if (ImGui::Selectable("Composition", s.sourceLayerId == 0)) s.sourceLayerId = 0;
            for (auto& l : layers) {
                ImGui::PushID((int)l.first);
                if (ImGui::Selectable(("Layer: " + l.second).c_str(), s.sourceLayerId == l.first))
                    s.sourceLayerId = l.first;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Composition = the zone's full mix.\nLayer = that layer's own content, before blending.");

        int shape = (int)s.shape;
        if (ImGui::Combo("Shape", &shape, "Rectangle\0Polygon\0")) {
            if (shape == 1 && s.shape == SliceShape::Quad) s.toPolygon(IW, IH);
            else if (shape == 0 && s.shape == SliceShape::Polygon) {
                glm::vec2 mn(1e9f), mx(-1e9f), on(1e9f), ox(-1e9f);
                for (auto p : s.polyIn) { mn = glm::min(mn, p); mx = glm::max(mx, p); }
                for (auto p : s.polyOut) { on = glm::min(on, p); ox = glm::max(ox, p); }
                s.input = {mn.x, mn.y, mx.x - mn.x, mx.y - mn.y};
                s.inputRotation = 0;
                s.corners[0] = {on.x, on.y}; s.corners[1] = {ox.x, on.y};
                s.corners[2] = {ox.x, ox.y}; s.corners[3] = {on.x, ox.y};
                s.warp = SliceWarp::Perspective;
                s.shape = SliceShape::Quad;
            }
            m_selPoint = -1;
        }

        if (s.shape == SliceShape::Quad) {
            sectionHeader("INPUT SELECTION (px)");
            float r[4] = {s.input.x * IW, s.input.y * IH, s.input.z * IW, s.input.w * IH};
            bool ch = false;
            ch |= ImGui::DragFloat("X##in", &r[0], 1.0f, -IW, 2 * IW, "%.0f");
            ch |= ImGui::DragFloat("Y##in", &r[1], 1.0f, -IH, 2 * IH, "%.0f");
            ch |= ImGui::DragFloat("Width##in", &r[2], 1.0f, 1.0f, 4 * IW, "%.0f");
            ch |= ImGui::DragFloat("Height##in", &r[3], 1.0f, 1.0f, 4 * IH, "%.0f");
            if (ch) s.input = {r[0] / IW, r[1] / IH, std::max(1.0f, r[2]) / IW, std::max(1.0f, r[3]) / IH};
            ImGui::DragFloat("Rotation##in", &s.inputRotation, 0.25f, -360.0f, 360.0f, "%.1f deg");
            if (ImGui::Button(std::strcmp(inputLabel, "CANVAS") == 0 ? "Full Canvas" : "Full Composition")) {
                s.input = {0, 0, 1, 1};
                s.inputRotation = 0;
            }
            ImGui::SameLine();
            if (ImGui::Button("Output Shape")) {
                // Same shape as the output, as big as fits, centred: the
                // picture reaches the output without being stretched.
                const float oa = W / H, ia = IW / IH;
                float w = 1.0f, h = 1.0f;
                if (oa > ia) h = ia / oa; else w = oa / ia;
                s.input = {(1.0f - w) * 0.5f, (1.0f - h) * 0.5f, w, h};
                s.inputRotation = 0;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Largest centred rectangle with this output's shape,\nso nothing is stretched.");
        } else {
            sectionHeader("INPUT POLYGON");
            ImGui::Text("%d points", (int)s.polyIn.size());
            if (m_tab == Tab::Input && m_selPoint >= 0 && m_selPoint < (int)s.polyIn.size()) {
                float v[2] = {s.polyIn[m_selPoint].x * IW, s.polyIn[m_selPoint].y * IH};
                if (ImGui::DragFloat2("Point##pin", v, 1.0f, 0, 0, "%.0f"))
                    s.polyIn[m_selPoint] = {v[0] / IW, v[1] / IH};
            }
        }

        sectionHeader("OUTPUT TRANSFORMATION (px)");
        if (s.shape == SliceShape::Quad) {
            int warp = (int)s.warp;
            if (ImGui::Combo("Warping", &warp, "Perspective (4 corners)\0Grid / Bezier\0")) {
                if (warp == 1 && s.warp != SliceWarp::Grid) {
                    s.warp = SliceWarp::Perspective;
                    s.rebuildGrid(s.gridX, s.gridY);
                    s.warp = SliceWarp::Grid;
                } else if (warp == 0) {
                    s.warp = SliceWarp::Perspective;
                }
                m_selPoint = -1;
            }
            if (s.warp == SliceWarp::Grid) {
                int g[2] = {s.gridX, s.gridY};
                if (ImGui::InputInt2("Grid Points", g)) {
                    s.rebuildGrid(g[0], g[1]);   // resamples the current warp
                    m_selPoint = -1;
                }
                if (ImGui::Button("Flatten Grid")) {
                    s.warp = SliceWarp::Perspective;
                    s.rebuildGrid(s.gridX, s.gridY);
                    s.warp = SliceWarp::Grid;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset the grid to the slice's 4-corner perspective.");
            } else {
                const char* cn[4] = {"Top Left", "Top Right", "Bottom Right", "Bottom Left"};
                for (int i = 0; i < 4; i++) {
                    float v[2] = {s.corners[i].x * W, s.corners[i].y * H};
                    if (ImGui::DragFloat2(cn[i], v, 1.0f, 0, 0, "%.0f"))
                        s.corners[i] = {v[0] / W, v[1] / H};
                }
            }
        }
        if (m_tab == Tab::Output && m_selPoint >= 0) {
            auto pts = s.outputPoints();
            if (m_selPoint < (int)pts.size()) {
                float v[2] = {pts[m_selPoint]->x * W, pts[m_selPoint]->y * H};
                if (ImGui::DragFloat2("Selected Point", v, 1.0f, 0, 0, "%.0f"))
                    *pts[m_selPoint] = {v[0] / W, v[1] / H};
            }
        }
        float bw = (ImGui::GetContentRegionAvail().x - 8) * 0.5f;
        if (ImGui::Button("Fill Output", ImVec2(bw, 0))) {
            if (s.shape == SliceShape::Polygon) {
                glm::vec2 mn(1e9f), mx(-1e9f);
                for (auto p : s.polyIn) { mn = glm::min(mn, p); mx = glm::max(mx, p); }
                glm::vec2 sz = glm::max(mx - mn, glm::vec2(1e-6f));
                for (size_t i = 0; i < s.polyOut.size(); i++) s.polyOut[i] = (s.polyIn[i] - mn) / sz;
            } else {
                s.corners[0] = {0, 0}; s.corners[1] = {1, 0}; s.corners[2] = {1, 1}; s.corners[3] = {0, 1};
                if (s.warp == SliceWarp::Grid) {
                    s.warp = SliceWarp::Perspective;
                    s.rebuildGrid(s.gridX, s.gridY);
                    s.warp = SliceWarp::Grid;
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Match Input", ImVec2(bw, 0))) {
            if (s.shape == SliceShape::Polygon) {
                s.polyOut = s.polyIn;
            } else {
                glm::vec2 c[4];
                s.inputCorners(c, IW, IH);
                for (int i = 0; i < 4; i++) s.corners[i] = c[i];
                if (s.warp == SliceWarp::Grid) {
                    s.warp = SliceWarp::Perspective;
                    s.rebuildGrid(s.gridX, s.gridY);
                    s.warp = SliceWarp::Grid;
                }
            }
        }
        if (s.shape == SliceShape::Quad && s.warp == SliceWarp::Perspective) {
            if (ImGui::Button("Rotate 90\xC2\xB0", ImVec2(bw, 0))) {
                glm::vec2 c0 = s.corners[0];
                s.corners[0] = s.corners[1]; s.corners[1] = s.corners[2];
                s.corners[2] = s.corners[3]; s.corners[3] = c0;
            }
            ImGui::SameLine();
            if (ImGui::Button("Make Rectangle", ImVec2(bw, 0))) {
                glm::vec2 mn = s.corners[0], mx = s.corners[0];
                for (auto c : s.corners) { mn = glm::min(mn, c); mx = glm::max(mx, c); }
                s.corners[0] = {mn.x, mn.y}; s.corners[1] = {mx.x, mn.y};
                s.corners[2] = {mx.x, mx.y}; s.corners[3] = {mn.x, mx.y};
            }
        }

        sectionHeader("TRANSFORM OUTPUT");
        {
            auto pts = s.outputPoints();
            float pm[2] = {m_tfMove[0], m_tfMove[1]};
            if (ImGui::DragFloat2("Move", m_tfMove, 1.0f, 0, 0, "%.0f px"))
                transformPoints(pts, glm::vec2(m_tfMove[0] - pm[0], m_tfMove[1] - pm[1]) / glm::vec2(W, H), 1.0f, 0.0f, W, H);
            if (ImGui::IsItemDeactivated()) m_tfMove[0] = m_tfMove[1] = 0;
            float ps = m_tfScale;
            if (ImGui::DragFloat("Scale", &m_tfScale, 0.2f, 1.0f, 1000.0f, "%.1f %%") && ps > 0.0f)
                transformPoints(pts, glm::vec2(0), m_tfScale / ps, 0.0f, W, H);
            if (ImGui::IsItemDeactivated()) m_tfScale = 100.0f;
            float pr = m_tfRotate;
            if (ImGui::DragFloat("Rotate", &m_tfRotate, 0.25f, -360.0f, 360.0f, "%.1f deg"))
                transformPoints(pts, glm::vec2(0), 1.0f, m_tfRotate - pr, W, H);
            if (ImGui::IsItemDeactivated()) m_tfRotate = 0.0f;
        }
        ImGui::Checkbox("Flip H", &s.flipH);
        ImGui::SameLine();
        ImGui::Checkbox("Flip V", &s.flipV);

        sectionHeader("COLOR");
        ImGui::SliderFloat("Opacity", &s.opacity, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Brightness", &s.brightness, 0.0f, 2.0f, "%.2f");
        ImGui::SliderFloat("Contrast", &s.contrast, 0.0f, 2.0f, "%.2f");
        ImGui::DragFloat3("R / G / B", &s.rgb.x, 0.005f, 0.0f, 2.0f, "%.2f");

        if (s.shape == SliceShape::Quad) {
            sectionHeader("SOFT EDGE");
            float se[4] = {s.softEdge.x * 100, s.softEdge.y * 100, s.softEdge.z * 100, s.softEdge.w * 100};
            bool sc = false;
            sc |= ImGui::SliderFloat("Left", &se[0], 0, 50, "%.1f%%");
            sc |= ImGui::SliderFloat("Right", &se[1], 0, 50, "%.1f%%");
            sc |= ImGui::SliderFloat("Top", &se[2], 0, 50, "%.1f%%");
            sc |= ImGui::SliderFloat("Bottom", &se[3], 0, 50, "%.1f%%");
            if (sc) s.softEdge = {se[0] / 100, se[1] / 100, se[2] / 100, se[3] / 100};
            ImGui::SliderFloat("Gamma", &s.softGamma, 0.5f, 4.0f, "%.2f");
        }
    } else if (m_sel == Sel::Mask && m_selIndex >= 0 && m_selIndex < (int)a.masks.size()) {
        auto& m = a.masks[m_selIndex];
        sectionHeader("MASK");
        char nameBuf[128];
        snprintf(nameBuf, sizeof(nameBuf), "%s", m.name.c_str());
        if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf))) m.name = nameBuf;
        if (ImGui::Checkbox("Enabled", &m.enabled)) m.dirty = true;
        int space = (int)m.space;
        if (ImGui::Combo("Applies to", &space, "Input (composition)\0Output (display)\0")) {
            m.space = (MaskSpace)space;
            m.dirty = true;
            m_tab = (m.space == MaskSpace::Input) ? Tab::Input : Tab::Output;
        }
        ImGui::Checkbox("Invert", &m.invert);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Off: blocks what's inside the shape.\nOn: blocks everything outside it.");
        float fpx = m.feather * W;
        if (ImGui::SliderFloat("Feather", &fpx, 0.0f, 100.0f, "%.0f px")) m.feather = fpx / W;

        sectionHeader("SHAPE");
        ImGui::Text("%d points", (int)m.points.size());
        glm::vec2 mn(1e9f), mx(-1e9f);
        for (auto p : m.points) { mn = glm::min(mn, p); mx = glm::max(mx, p); }
        glm::vec2 c = (mn + mx) * 0.5f, sz = glm::max(mx - mn, glm::vec2(0.02f));
        float bw = (ImGui::GetContentRegionAvail().x - 8) / 2.0f;
        if (ImGui::Button("Rect", ImVec2(bw, 0))) { m.makeRect(c, sz); m_selPoint = -1; }
        ImGui::SameLine();
        if (ImGui::Button("Ellipse", ImVec2(bw, 0))) { m.makeEllipse(c, sz); m_selPoint = -1; }
        if (ImGui::Button("Triangle", ImVec2(bw, 0))) { m.makeTriangle(c, sz); m_selPoint = -1; }
        ImGui::SameLine();
        if (ImGui::Button("Octagon", ImVec2(bw, 0))) {
            // Symmetrical in pixels, sized to the smaller side of the box.
            float px = std::min(sz.x * W, sz.y * H);
            m.makeOctagon(c, glm::vec2(px / W, px / H));
            m_selPoint = -1;
        }
        if (m_selPoint >= 0 && m_selPoint < (int)m.points.size()) {
            float v[2] = {m.points[m_selPoint].x * W, m.points[m_selPoint].y * H};
            if (ImGui::DragFloat2("Point", v, 1.0f, 0, 0, "%.0f")) {
                m.points[m_selPoint] = {v[0] / W, v[1] / H};
                m.dirty = true;
            }
        }
        sectionHeader("TRANSFORM");
        {
            std::vector<glm::vec2*> pts;
            for (auto& p : m.points) pts.push_back(&p);
            float pm[2] = {m_tfMove[0], m_tfMove[1]};
            if (ImGui::DragFloat2("Move", m_tfMove, 1.0f, 0, 0, "%.0f px")) {
                transformPoints(pts, glm::vec2(m_tfMove[0] - pm[0], m_tfMove[1] - pm[1]) / glm::vec2(W, H), 1.0f, 0.0f, W, H);
                m.dirty = true;
            }
            if (ImGui::IsItemDeactivated()) m_tfMove[0] = m_tfMove[1] = 0;
            float ps = m_tfScale;
            if (ImGui::DragFloat("Scale", &m_tfScale, 0.2f, 1.0f, 1000.0f, "%.1f %%") && ps > 0.0f) {
                transformPoints(pts, glm::vec2(0), m_tfScale / ps, 0.0f, W, H);
                m.dirty = true;
            }
            if (ImGui::IsItemDeactivated()) m_tfScale = 100.0f;
            float pr = m_tfRotate;
            if (ImGui::DragFloat("Rotate", &m_tfRotate, 0.25f, -360.0f, 360.0f, "%.1f deg")) {
                transformPoints(pts, glm::vec2(0), 1.0f, m_tfRotate - pr, W, H);
                m.dirty = true;
            }
            if (ImGui::IsItemDeactivated()) m_tfRotate = 0.0f;
        }
        ImGui::Dummy(ImVec2(0, 4));
        dimWrapped("Drag points to reshape. Double-click an edge to add a point; "
                   "right-click a point to remove it.");
    } else if (m_sel == Sel::Fixture && m_selIndex >= 0 && m_selIndex < (int)a.fixtures.size()) {
        sectionHeader("LED FIXTURE");
        FixtureUI::drawProps(a.fixtures[m_selIndex], IW, IH);
        ImGui::Dummy(ImVec2(0, 4));
        dimWrapped("Pixels are sampled from this output's composition and sent as DMX. "
                   "Turn on sending in hamburger > DMX / Art-Net.");
    } else {
        sectionHeader("HOW IT WORKS");
        dimWrapped(
            "Input Selection: drag slice rectangles over the composition to choose what each "
            "slice shows (drag the round handle to rotate). Switch a slice to Polygon for any shape.\n\n"
            "Output Transformation: drag a slice's corners to pin it onto the surface. Set Warping "
            "to Grid / Bezier for curved surfaces and drag the grid points.\n\n"
            "Masks block part of the input or the output.\n\n"
            "Shortcuts: arrows nudge (Shift = 10px), Del deletes, Ctrl+D duplicates, Ctrl+Z / "
            "Ctrl+Y undo / redo, Alt disables snapping, Shift snaps rotation, scroll zooms, "
            "middle-drag or Space-drag pans.");
    }

    ImGui::PopItemWidth();
    ImGui::PopStyleVar(2);
}

// ── Canvas ─────────────────────────────────────────────────────────────

void ZoneEditor::drawCanvas(std::vector<std::unique_ptr<OutputZone>>& zones, OutputZone& z,
                            GLuint inputTex, GLuint outputTex) {
    (void)zones;
    auto& a = z.adv;
    ImGuiIO& io = ImGui::GetIO();
    const float W = (float)m_spaceW, H = (float)m_spaceH;

    // Tab bar
    {
        ImGui::SetCursorPos(ImVec2(10, 8));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 4));
        auto tabBtn = [&](const char* label, Tab t) {
            bool on = (m_tab == t);
            ImGui::PushStyleColor(ImGuiCol_Button, on ? IM_COL32(48, 92, 160, 255) : IM_COL32(32, 34, 42, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? IM_COL32(58, 106, 180, 255) : IM_COL32(44, 47, 58, 255));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(64, 116, 196, 255));
            if (ImGui::Button(label, ImVec2(190, 28)) && m_tab != t) {
                m_tab = t;
                m_selPoint = -1;
                cancelInteraction();
            }
            ImGui::PopStyleColor(3);
        };
        tabBtn("Input Selection", Tab::Input);
        ImGui::SameLine(0, 4);
        tabBtn("Output Transformation", Tab::Output);
        ImGui::SameLine(0, 16);
        if (ImGui::Button("Fit", ImVec2(44, 28))) { m_zoom = 1.0f; m_pan = {0, 0}; }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%d%%", (int)std::round(m_zoom * 100));
        ImGui::PopStyleVar();
        if (m_drawing) {
            ImGui::SameLine(0, 16);
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
                               "Drawing mask: click to add points, click the first point or Enter to finish, Esc cancels");
        }
    }

    ImGui::SetCursorPos(ImVec2(0, 44));
    ImVec2 cpos = ImGui::GetCursorScreenPos();
    ImVec2 csize = ImGui::GetContentRegionAvail();
    if (csize.x < 50 || csize.y < 50) return;

    ImGui::InvisibleButton("##zeCanvas", csize,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                           ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool clickedL = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool clickedR = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    const bool dblL = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

    const float pad = 28.0f;
    float fit = std::min((csize.x - pad * 2) / W, (csize.y - pad * 2) / H);
    fit = std::max(fit, 0.01f);
    glm::vec2 cs(csize.x, csize.y), cp(cpos.x, cpos.y);

    // Zoom about the cursor.
    if (hovered && io.MouseWheel != 0.0f) {
        glm::vec2 mouse = gv(io.MousePos);
        glm::vec2 before = toNorm(mouse);
        m_zoom = glm::clamp(m_zoom * std::pow(1.15f, io.MouseWheel), 0.2f, 12.0f);
        glm::vec2 img = glm::vec2(W, H) * fit * m_zoom;
        glm::vec2 origin0 = cp + (cs - img) * 0.5f;
        m_pan = mouse - before * img - origin0;
    }
    m_imgSize = glm::vec2(W, H) * fit * m_zoom;
    m_origin = cp + (cs - m_imgSize) * 0.5f + m_pan;

    // Pan: middle drag, or Space + left drag.
    bool spaceHeld = ImGui::IsKeyDown(ImGuiKey_Space) && !io.WantTextInput;
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (spaceHeld && clickedL))) {
        m_drag = Drag::Pan;
        m_dragStartMouse = gv(io.MousePos) - m_pan;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(cpos, ImVec2(cpos.x + csize.x, cpos.y + csize.y), true);

    // Image
    ImVec2 i0 = iv(m_origin), i1 = iv(m_origin + m_imgSize);
    GLuint tex = (m_tab == Tab::Input) ? inputTex : outputTex;
    dl->AddRectFilled(i0, i1, IM_COL32(0, 0, 0, 255));
    if (tex) dl->AddImage((ImTextureID)(intptr_t)tex, i0, i1, ImVec2(0, 1), ImVec2(1, 0));
    else {
        const char* msg = "No signal yet";
        ImVec2 ts = ImGui::CalcTextSize(msg);
        dl->AddText(ImVec2((i0.x + i1.x - ts.x) * 0.5f, (i0.y + i1.y - ts.y) * 0.5f), kTextDim, msg);
    }
    dl->AddRect(ImVec2(i0.x - 1, i0.y - 1), ImVec2(i1.x + 1, i1.y + 1), IM_COL32(255, 255, 255, 60));
    {
        char dims[96];
        snprintf(dims, sizeof(dims), "%s  %d x %d",
                 m_tab == Tab::Input ? inputLabel : "OUTPUT", m_spaceW, m_spaceH);
        dl->AddText(ImVec2(i0.x, i0.y - 18), kTextDim, dims);
    }

    const bool inTab = (m_tab == Tab::Input);
    const MaskSpace curSpace = inTab ? MaskSpace::Input : MaskSpace::Output;
    glm::vec2 mouseS = gv(io.MousePos);
    glm::vec2 mouseN = toNorm(mouseS);
    const float handleR = 6.0f;

    auto sliceOutline = [&](const OutputSlice& s) { return inTab ? inputOutline(s, W, H) : outputOutline(s); };

    // Snap candidates for the current tab, excluding the selected item.
    auto snapCands = [&](std::vector<glm::vec2>& pts, std::vector<float>& xs, std::vector<float>& ys) {
        xs = {0.0f, 0.5f, 1.0f};
        ys = {0.0f, 0.5f, 1.0f};
        pts = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        auto addPts = [&](const std::vector<glm::vec2>& v, bool dense) {
            if (dense) {
                // grid outlines are dense: use just their 4 corners
                if (v.size() >= 4) {
                    size_t q = v.size() / 4;
                    for (int k = 0; k < 4; k++) { pts.push_back(v[k * q]); xs.push_back(v[k * q].x); ys.push_back(v[k * q].y); }
                }
                return;
            }
            for (auto p : v) { pts.push_back(p); xs.push_back(p.x); ys.push_back(p.y); }
        };
        for (int i = 0; i < (int)a.slices.size(); i++) {
            if (m_sel == Sel::Slice && i == m_selIndex) continue;
            const auto& s = a.slices[i];
            addPts(sliceOutline(s), !inTab && s.shape == SliceShape::Quad && s.warp == SliceWarp::Grid);
        }
        if (inTab)
            for (int i = 0; i < (int)a.fixtures.size(); i++) {
                if (m_sel == Sel::Fixture && i == m_selIndex) continue;
                addPts(fixtureOutline(a.fixtures[i], W, H), false);
            }
    };

    // Selected rect geometry (screen) for handles.
    glm::vec4* selRect = nullptr;
    float* selRot = nullptr;
    bool hasRect = selectedRect(a, selRect, selRot) && !selectedLocked(a);
    auto rotHandlePos = [&](const glm::vec4& r, float rot) {
        glm::vec2 c = toScreen(rrPoint(r, rot, {0.5f, 0.5f}, W, H));
        glm::vec2 t = toScreen(rrPoint(r, rot, {0.5f, 0.0f}, W, H));
        glm::vec2 d = t - c;
        float len = glm::length(d);
        return t + (len > 1e-3f ? d / len : glm::vec2(0, -1)) * 26.0f;
    };
    auto selPts = selectedLocked(a) ? std::vector<glm::vec2*>{} : selectedPoints(a);
    const bool polyEditable = (m_sel == Sel::Mask) ||
        (m_sel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size() &&
         a.slices[m_selIndex].shape == SliceShape::Polygon);

    // ── Input handling ──
    if (m_drawing) {
        if (clickedL && !spaceHeld) {
            bool closeIt = m_drawPts.size() >= 3 &&
                           glm::length(toScreen(m_drawPts[0]) - mouseS) < 10.0f;
            if (closeIt) {
                OutputMask m;
                m.name = "Mask " + std::to_string(a.masks.size() + 1);
                m.space = curSpace;
                m.points = m_drawPts;
                // New shapes match the last mask's mode, so drawing a
                // second "show inside" shape adds another window.
                if (!a.masks.empty()) m.invert = a.masks.back().invert;
                a.masks.push_back(std::move(m));
                a.enabled = true;
                if (a.slices.empty()) a.ensureDefault();
                select(Sel::Mask, (int)a.masks.size() - 1);
                m_drawing = false;
                m_drawPts.clear();
            } else {
                std::vector<glm::vec2> pts; std::vector<float> xs, ys;
                snapCands(pts, xs, ys);
                m_drawPts.push_back(snapPoint(mouseN, pts, xs, ys));
            }
        }
        if (clickedR && !m_drawPts.empty()) m_drawPts.pop_back();
    } else if (clickedL && !spaceHeld) {
        bool consumed = false;
        // 1) Rect handles of the selected slice input / fixture.
        if (hasRect) {
            if (glm::length(rotHandlePos(*selRect, *selRot) - mouseS) <= handleR + 3) {
                m_drag = Drag::RectRotate;
                consumed = true;
            } else {
                for (int h = 0; h < 8; h++) {
                    if (glm::length(toScreen(rrPoint(*selRect, *selRot, kHandleUV[h], W, H)) - mouseS) <= handleR + 3) {
                        m_drag = Drag::RectHandle;
                        m_dragHandle = h;
                        consumed = true;
                        break;
                    }
                }
            }
            if (consumed) {
                m_dragStartN = mouseN;
                m_dragStartMouse = mouseS;
                m_startRect = *selRect;
                m_startRot = *selRot;
            }
        }
        // 2) Points of the selected item (mask / polygon / corners / grid).
        if (!consumed && !selPts.empty()) {
            for (int i = (int)selPts.size() - 1; i >= 0; i--) {
                if (glm::length(toScreen(*selPts[i]) - mouseS) <= handleR + 3) {
                    m_selPoint = i;
                    m_drag = Drag::Point;
                    m_dragHandle = i;
                    m_dragStartN = mouseN;
                    m_startPoints.clear();
                    for (auto* p : selPts) m_startPoints.push_back(*p);
                    consumed = true;
                    break;
                }
            }
            // Double-click an edge inserts a point (masks, polygon slices).
            if (!consumed && dblL && polyEditable) {
                size_t n = selPts.size();
                for (size_t i = 0; i < n; i++) {
                    size_t j = (i + 1) % n;
                    float t;
                    if (distToSeg(mouseS, toScreen(*selPts[i]), toScreen(*selPts[j]), &t) < 6.0f) {
                        if (m_sel == Sel::Mask) {
                            auto& m = a.masks[m_selIndex];
                            m.points.insert(m.points.begin() + j, mouseN);
                            m.dirty = true;
                        } else {
                            auto& s = a.slices[m_selIndex];
                            auto& mine = inTab ? s.polyIn : s.polyOut;
                            auto& other = inTab ? s.polyOut : s.polyIn;
                            glm::vec2 o = glm::mix(other[i], other[j], t);
                            mine.insert(mine.begin() + j, mouseN);
                            other.insert(other.begin() + j, o);
                        }
                        m_selPoint = (int)j;
                        consumed = true;
                        break;
                    }
                }
            }
        }
        // 3) Pick the topmost item under the cursor: masks, fixtures, slices.
        if (!consumed) {
            for (int i = (int)a.masks.size() - 1; i >= 0 && !consumed; i--) {
                auto& m = a.masks[i];
                if (m.space != curSpace || m.points.size() < 3) continue;
                if (pointInPoly(mouseN, m.points)) {
                    select(Sel::Mask, i);
                    m_drag = Drag::Points;
                    m_dragStartN = mouseN;
                    m_startPoints = m.points;
                    consumed = true;
                }
            }
            if (inTab) {
                for (int i = (int)a.fixtures.size() - 1; i >= 0 && !consumed; i--) {
                    if (pointInPoly(mouseN, fixtureOutline(a.fixtures[i], W, H))) {
                        select(Sel::Fixture, i);
                        m_drag = Drag::RectMove;
                        m_dragStartN = mouseN;
                        m_startRect = a.fixtures[i].rect;
                        consumed = true;
                    }
                }
            }
            for (int i = (int)a.slices.size() - 1; i >= 0 && !consumed; i--) {
                auto& s = a.slices[i];
                if (!pointInPoly(mouseN, sliceOutline(s))) continue;
                select(Sel::Slice, i);
                consumed = true;
                if (s.locked) break;
                m_dragStartN = mouseN;
                if (inTab && s.shape == SliceShape::Quad) {
                    m_drag = Drag::RectMove;
                    m_startRect = s.input;
                } else {
                    m_drag = Drag::Points;
                    m_startPoints.clear();
                    auto pts = inTab ? std::vector<glm::vec2*>{} : s.outputPoints();
                    if (inTab) for (auto& p : s.polyIn) pts.push_back(&p);
                    for (auto* p : pts) m_startPoints.push_back(*p);
                }
            }
        }
        if (!consumed) select(Sel::None, -1);
    } else if (clickedR) {
        // Right-click a mask / polygon vertex removes it; otherwise open the item menu.
        bool done = false;
        if (polyEditable && selPts.size() > 3) {
            for (int i = (int)selPts.size() - 1; i >= 0; i--) {
                if (glm::length(toScreen(*selPts[i]) - mouseS) <= handleR + 2) {
                    if (m_sel == Sel::Mask) {
                        auto& m = a.masks[m_selIndex];
                        m.points.erase(m.points.begin() + i);
                        m.dirty = true;
                    } else {
                        auto& s = a.slices[m_selIndex];
                        s.polyIn.erase(s.polyIn.begin() + i);
                        s.polyOut.erase(s.polyOut.begin() + i);
                    }
                    m_selPoint = -1;
                    done = true;
                    break;
                }
            }
        }
        if (!done) {
            m_ctxSel = Sel::None;
            m_ctxIndex = -1;
            for (int i = (int)a.masks.size() - 1; i >= 0 && m_ctxSel == Sel::None; i--)
                if (a.masks[i].space == curSpace && pointInPoly(mouseN, a.masks[i].points)) { m_ctxSel = Sel::Mask; m_ctxIndex = i; }
            if (inTab)
                for (int i = (int)a.fixtures.size() - 1; i >= 0 && m_ctxSel == Sel::None; i--)
                    if (pointInPoly(mouseN, fixtureOutline(a.fixtures[i], W, H))) { m_ctxSel = Sel::Fixture; m_ctxIndex = i; }
            for (int i = (int)a.slices.size() - 1; i >= 0 && m_ctxSel == Sel::None; i--)
                if (pointInPoly(mouseN, sliceOutline(a.slices[i]))) { m_ctxSel = Sel::Slice; m_ctxIndex = i; }
            if (m_ctxSel != Sel::None) select(m_ctxSel, m_ctxIndex);
            ImGui::OpenPopup("##zeCanvasCtx");
        }
    }

    // ── Drag update ──
    if (m_drag != Drag::None) {
        bool down = (m_drag == Drag::Pan)
            ? (ImGui::IsMouseDown(ImGuiMouseButton_Middle) || ImGui::IsMouseDown(ImGuiMouseButton_Left))
            : ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (!down) {
            m_drag = Drag::None;
            m_dragHandle = -1;
        } else {
            glm::vec2 d = mouseN - m_dragStartN;
            std::vector<glm::vec2> pts; std::vector<float> xs, ys;
            snapCands(pts, xs, ys);
            glm::vec4* rect = nullptr;
            float* rot = nullptr;
            bool rectOk = selectedRect(a, rect, rot);
            switch (m_drag) {
            case Drag::Pan:
                m_pan = mouseS - m_dragStartMouse;
                break;
            case Drag::RectMove:
                if (rectOk) {
                    glm::vec2 tl = glm::vec2(m_startRect.x, m_startRect.y) + d;
                    glm::vec2 sz(m_startRect.z, m_startRect.w);
                    if (*rot == 0.0f) {
                        // Snap the top-left, else the bottom-right, to neighbours.
                        glm::vec2 st = snapPoint(tl, pts, xs, ys);
                        glm::vec2 sb = snapPoint(tl + sz, pts, xs, ys) - sz;
                        tl.x = (st.x != tl.x) ? st.x : sb.x;
                        tl.y = (st.y != tl.y) ? st.y : sb.y;
                    }
                    rect->x = tl.x;
                    rect->y = tl.y;
                }
                break;
            case Drag::RectHandle:
                if (rectOk && m_dragHandle >= 0 && m_dragHandle < 8) {
                    int h = m_dragHandle;
                    glm::vec2 hs = rrPoint(m_startRect, m_startRot, kHandleUV[h], W, H);
                    glm::vec2 target = hs + d;
                    if (m_startRot == 0.0f) target = snapPoint(target, pts, xs, ys);
                    glm::vec2 dpx = (target - hs) * glm::vec2(W, H);
                    float ar = glm::radians(m_startRot), sn = std::sin(ar), cs2 = std::cos(ar);
                    glm::vec2 loc(cs2 * dpx.x + sn * dpx.y, -sn * dpx.x + cs2 * dpx.y);   // R(-rot)
                    float hw = m_startRect.z * W * 0.5f, hh = m_startRect.w * H * 0.5f;
                    float l = -hw, r = hw, t = -hh, b = hh;
                    bool mvL = (h == 0 || h == 3 || h == 7), mvR = (h == 1 || h == 2 || h == 5);
                    bool mvT = (h == 0 || h == 1 || h == 4), mvB = (h == 2 || h == 3 || h == 6);
                    if (mvL) l = std::min(l + loc.x, r - 4.0f);
                    if (mvR) r = std::max(r + loc.x, l + 4.0f);
                    if (mvT) t = std::min(t + loc.y, b - 4.0f);
                    if (mvB) b = std::max(b + loc.y, t + 4.0f);
                    glm::vec2 cl((l + r) * 0.5f, (t + b) * 0.5f);
                    glm::vec2 cw(cs2 * cl.x - sn * cl.y, sn * cl.x + cs2 * cl.y);   // R(rot)
                    glm::vec2 c0(m_startRect.x + m_startRect.z * 0.5f, m_startRect.y + m_startRect.w * 0.5f);
                    glm::vec2 c = c0 + cw / glm::vec2(W, H);
                    glm::vec2 sz((r - l) / W, (b - t) / H);
                    *rect = {c.x - sz.x * 0.5f, c.y - sz.y * 0.5f, sz.x, sz.y};
                }
                break;
            case Drag::RectRotate:
                if (rectOk) {
                    glm::vec2 c = toScreen(rrPoint(m_startRect, m_startRot, {0.5f, 0.5f}, W, H));
                    float a0 = std::atan2(m_dragStartMouse.y - c.y, m_dragStartMouse.x - c.x);
                    float a1 = std::atan2(mouseS.y - c.y, mouseS.x - c.x);
                    float deg = m_startRot + glm::degrees(a1 - a0);
                    if (io.KeyShift) deg = std::round(deg / 15.0f) * 15.0f;
                    while (deg > 180.0f) deg -= 360.0f;
                    while (deg < -180.0f) deg += 360.0f;
                    *rot = deg;
                }
                break;
            case Drag::Points: {
                auto sp = selectedPoints(a);
                if (sp.size() == m_startPoints.size() && !sp.empty()) {
                    // Snap whichever point lands closest to a target.
                    glm::vec2 best = d;
                    float bestDist = 1e9f;
                    if (sp.size() <= 16) {
                        for (size_t k = 0; k < sp.size(); k++) {
                            glm::vec2 c = m_startPoints[k] + d;
                            glm::vec2 sc = snapPoint(c, pts, xs, ys);
                            float dist = glm::length(sc - c);
                            if (sc != c && dist < bestDist) { bestDist = dist; best = d + (sc - c); }
                        }
                    }
                    for (size_t k = 0; k < sp.size(); k++) *sp[k] = m_startPoints[k] + best;
                    if (m_sel == Sel::Mask) a.masks[m_selIndex].dirty = true;
                }
                break;
            }
            case Drag::Point: {
                auto sp = selectedPoints(a);
                if (m_dragHandle >= 0 && m_dragHandle < (int)sp.size() &&
                    sp.size() == m_startPoints.size()) {
                    for (size_t k = 0; k < sp.size(); k++)
                        if ((int)k != m_dragHandle) pts.push_back(*sp[k]);
                    *sp[m_dragHandle] = snapPoint(m_startPoints[m_dragHandle] + d, pts, xs, ys);
                    if (m_sel == Sel::Mask) a.masks[m_selIndex].dirty = true;
                }
                break;
            }
            default: break;
            }
        }
    }

    // ── Context menu ──
    if (ImGui::BeginPopup("##zeCanvasCtx")) {
        if (m_ctxSel != Sel::None) {
            if (ImGui::MenuItem("Duplicate", "Ctrl+D")) duplicateSelected(a);
            if (ImGui::MenuItem("Delete", "Del")) deleteSelected(a);
            if (ImGui::MenuItem("Bring Forward")) moveSelected(a, +1);
            if (ImGui::MenuItem("Send Backward")) moveSelected(a, -1);
            if (m_ctxSel == Sel::Slice && m_selIndex >= 0 && m_selIndex < (int)a.slices.size()) {
                auto& s = a.slices[m_selIndex];
                ImGui::MenuItem("Lock", nullptr, &s.locked);
                ImGui::MenuItem("Solo", nullptr, &s.solo);
                if (s.shape == SliceShape::Quad && ImGui::MenuItem("Convert to Polygon"))
                    s.toPolygon((float)m_inW, (float)m_inH);
            }
            ImGui::Separator();
        }
        if (ImGui::MenuItem("Add Slice")) addSlice(a);
        if (ImGui::BeginMenu("Add Mask")) {
            if (ImGui::MenuItem("Rectangle")) addMask(a, 0);
            if (ImGui::MenuItem("Ellipse"))   addMask(a, 1);
            if (ImGui::MenuItem("Triangle"))  addMask(a, 2);
            if (ImGui::MenuItem("Octagon"))   addMask(a, 3);
            if (ImGui::MenuItem("Draw Polygon...")) { cancelInteraction(); m_drawing = true; }
            ImGui::EndMenu();
        }
#if ZONE_EDITOR_LED_FIXTURES
        if (ImGui::BeginMenu("Add LED Fixture")) {
            int n;
            const FixtureUI::Preset* pr = FixtureUI::presets(n);
            for (int i = 0; i < n; i++)
                if (ImGui::MenuItem(pr[i].label))
                    addFixture(zones, a, pr[i].cols, pr[i].rows, pr[i].rows == 1 ? (pr[i].cols == 1 ? "Light" : "Strip") : "Matrix");
            ImGui::EndMenu();
        }
#endif
        ImGui::EndPopup();
    }

    // ── Overlays ──
    auto drawPolyline = [&](const std::vector<glm::vec2>& n, ImU32 col, float th, bool closed) {
        std::vector<ImVec2> ps;
        ps.reserve(n.size());
        for (auto p : n) ps.push_back(iv(toScreen(p)));
        if (ps.size() >= 2) dl->AddPolyline(ps.data(), (int)ps.size(), col, closed ? ImDrawFlags_Closed : 0, th);
        return ps;
    };
    auto label = [&](ImVec2 at, ImU32 col, const char* txt) {
        ImVec2 ts = ImGui::CalcTextSize(txt);
        ImVec2 lp(at.x + 4, at.y + 4);
        dl->AddRectFilled(ImVec2(lp.x - 3, lp.y - 1), ImVec2(lp.x + ts.x + 3, lp.y + ts.y + 1),
                          IM_COL32(0, 0, 0, 160), 3.0f);
        dl->AddText(lp, col, txt);
    };

    // Slices
    for (int i = 0; i < (int)a.slices.size(); i++) {
        const auto& s = a.slices[i];
        bool sel = (m_sel == Sel::Slice && m_selIndex == i);
        auto outline = sliceOutline(s);
        std::vector<ImVec2> ps;
        for (auto p : outline) ps.push_back(iv(toScreen(p)));
        int fillA = !s.enabled ? 10 : (sel ? 46 : (inTab ? 26 : 0));
        if (fillA > 0 && ps.size() >= 3) dl->AddConcavePolyFilled(ps.data(), (int)ps.size(), sliceCol(i, fillA));
        if (ps.size() >= 2)
            dl->AddPolyline(ps.data(), (int)ps.size(), sliceCol(i, s.enabled ? (sel ? 255 : 190) : 90),
                            ImDrawFlags_Closed, sel ? 2.5f : 1.5f);
        if (!inTab && s.shape == SliceShape::Quad) {
            if (s.warp == SliceWarp::Grid) {
                // interior grid curves
                for (int j = 1; j < s.gridY - 1; j++) {
                    std::vector<glm::vec2> l;
                    for (int k = 0; k <= 24; k++) l.push_back(s.outputPoint({k / 24.0f, (float)j / (s.gridY - 1)}));
                    drawPolyline(l, sliceCol(i, sel ? 120 : 50), 1.0f, false);
                }
                for (int j = 1; j < s.gridX - 1; j++) {
                    std::vector<glm::vec2> l;
                    for (int k = 0; k <= 24; k++) l.push_back(s.outputPoint({(float)j / (s.gridX - 1), k / 24.0f}));
                    drawPolyline(l, sliceCol(i, sel ? 120 : 50), 1.0f, false);
                }
            } else {
                ImVec2 c[4];
                for (int k = 0; k < 4; k++) c[k] = iv(toScreen(s.corners[k]));
                dl->AddLine(c[0], c[2], sliceCol(i, sel ? 90 : 40), 1.0f);
                dl->AddLine(c[1], c[3], sliceCol(i, sel ? 90 : 40), 1.0f);
            }
        }
        if (!ps.empty()) {
            std::string nm = s.name + (s.locked ? "  (locked)" : "");
            label(ps[0], sliceCol(i, 255), nm.c_str());
        }
    }

    // LED fixtures (input tab): outline, live pixel dots, wiring start
    if (inTab) {
        size_t base = 0;
        for (int i = 0; i < (int)a.fixtures.size(); i++) {
            const auto& f = a.fixtures[i];
            bool sel = (m_sel == Sel::Fixture && m_selIndex == i);
            auto outline = fixtureOutline(f, W, H);
            auto ps = drawPolyline(outline, withAlpha(kFixCol, f.enabled ? (sel ? 255 : 170) : 70), sel ? 2.2f : 1.3f, true);
            int count = f.pixelCount();
            if (count <= 4096) {
                float cellPx = std::min(m_imgSize.x * f.rect.z / f.cols, m_imgSize.y * f.rect.w / f.rows);
                float r = glm::clamp(cellPx * 0.3f, 1.0f, 6.0f);
                for (int row = 0; row < f.rows; row++)
                    for (int col = 0; col < f.cols; col++) {
                        ImVec2 c = iv(toScreen(f.pixelCenter(col, row, W, H)));
                        ImU32 pc = IM_COL32(120, 255, 200, 120);
                        size_t idx = (base + (size_t)row * f.cols + col) * 4;
                        if (f.enabled && idx + 2 < a.pixelRGBA.size())
                            pc = IM_COL32(a.pixelRGBA[idx], a.pixelRGBA[idx + 1], a.pixelRGBA[idx + 2], 255);
                        dl->AddCircleFilled(c, r, pc, 8);
                        if (cellPx > 7) dl->AddCircle(c, r, IM_COL32(0, 0, 0, 140), 8, 1.0f);
                    }
            }
            // Wiring: first pixel + direction of the first run.
            int c0, r0, c1, r1;
            f.wiringToGrid(0, c0, r0);
            f.wiringToGrid(std::min(1, count - 1), c1, r1);
            ImVec2 p0 = iv(toScreen(f.pixelCenter(c0, r0, W, H)));
            ImVec2 p1 = iv(toScreen(f.pixelCenter(c1, r1, W, H)));
            dl->AddCircle(p0, 8.0f, IM_COL32(255, 255, 255, 230), 12, 2.0f);
            if (count > 1) dl->AddLine(p0, p1, IM_COL32(255, 255, 255, 200), 2.0f);
            char lbl[200];
            snprintf(lbl, sizeof(lbl), "%s  U%d.%d", f.name.c_str(), f.universe, f.startChannel);
            if (!ps.empty()) label(ps[0], kFixCol, lbl);
            if (f.enabled) base += count;
        }
    }

    // Masks for this space
    for (int i = 0; i < (int)a.masks.size(); i++) {
        const auto& m = a.masks[i];
        if (m.space != curSpace || m.points.empty()) continue;
        bool sel = (m_sel == Sel::Mask && m_selIndex == i);
        std::vector<ImVec2> ps;
        for (auto p : m.points) ps.push_back(iv(toScreen(p)));
        if (m.points.size() >= 3 && m.enabled && !m.invert)
            dl->AddConcavePolyFilled(ps.data(), (int)ps.size(), IM_COL32(255, 60, 60, sel ? 70 : 40));
        ImU32 oc = m.enabled ? kMaskCol : IM_COL32(150, 90, 90, 160);
        dl->AddPolyline(ps.data(), (int)ps.size(), withAlpha(oc, sel ? 255 : 180),
                        ImDrawFlags_Closed, sel ? 2.0f : 1.2f);
        char lbl[160];
        snprintf(lbl, sizeof(lbl), "%s%s", m.name.c_str(), m.invert ? " (inverted)" : "");
        glm::vec2 mn(1e9f);
        for (auto p : ps) mn = glm::min(mn, gv(p));
        dl->AddText(ImVec2(mn.x + 2, mn.y - 16), oc, lbl);
    }

    // Handles of the selected item
    if (hasRect) {
        ImU32 hc = (m_sel == Sel::Fixture) ? kFixCol : sliceCol(m_selIndex, 255);
        for (int h = 0; h < 8; h++) {
            ImVec2 c = iv(toScreen(rrPoint(*selRect, *selRot, kHandleUV[h], W, H)));
            bool hot = (m_drag == Drag::RectHandle && m_dragHandle == h);
            dl->AddRectFilled(ImVec2(c.x - 5, c.y - 5), ImVec2(c.x + 5, c.y + 5), hot ? IM_COL32(255, 255, 255, 255) : hc);
            dl->AddRect(ImVec2(c.x - 5, c.y - 5), ImVec2(c.x + 5, c.y + 5), IM_COL32(0, 0, 0, 200));
        }
        glm::vec2 rh = rotHandlePos(*selRect, *selRot);
        ImVec2 tc = iv(toScreen(rrPoint(*selRect, *selRot, {0.5f, 0.0f}, W, H)));
        dl->AddLine(tc, iv(rh), withAlpha(hc, 160), 1.5f);
        bool hotR = m_drag == Drag::RectRotate || glm::length(rh - mouseS) <= handleR + 3;
        dl->AddCircleFilled(iv(rh), handleR, hotR ? IM_COL32(255, 255, 255, 255) : hc, 16);
        dl->AddCircle(iv(rh), handleR, IM_COL32(0, 0, 0, 200), 16, 1.2f);
        if (m_drag == Drag::RectRotate) {
            char buf[32];
            snprintf(buf, sizeof(buf), "%.1f\xC2\xB0", *selRot);
            dl->AddText(ImVec2(rh.x + 12, rh.y - 8), IM_COL32(255, 255, 255, 255), buf);
        }
    }
    if (!selPts.empty()) {
        ImU32 hc = (m_sel == Sel::Mask) ? kMaskCol : sliceCol(m_selIndex, 255);
        float r = selPts.size() > 30 ? 4.0f : 5.5f;
        for (int k = 0; k < (int)selPts.size(); k++) {
            ImVec2 p = iv(toScreen(*selPts[k]));
            bool hot = (k == m_selPoint) || glm::length(gv(p) - mouseS) <= handleR + 2;
            dl->AddCircleFilled(p, r + 1, IM_COL32(0, 0, 0, 200));
            dl->AddCircleFilled(p, r, hot ? IM_COL32(255, 255, 255, 255) : hc);
        }
        if (m_drag == Drag::Point && m_dragHandle >= 0 && m_dragHandle < (int)selPts.size()) {
            char buf[48];
            glm::vec2 c = *selPts[m_dragHandle];
            snprintf(buf, sizeof(buf), "%.0f, %.0f", c.x * W, c.y * H);
            ImVec2 p = iv(toScreen(c));
            dl->AddRectFilled(ImVec2(p.x + 10, p.y + 8), ImVec2(p.x + 14 + ImGui::CalcTextSize(buf).x, p.y + 26),
                              IM_COL32(0, 0, 0, 200), 3.0f);
            dl->AddText(ImVec2(p.x + 12, p.y + 9), IM_COL32(255, 255, 255, 255), buf);
        }
    }

    // Pen tool preview
    if (m_drawing) {
        for (size_t k = 0; k + 1 < m_drawPts.size(); k++)
            dl->AddLine(iv(toScreen(m_drawPts[k])), iv(toScreen(m_drawPts[k + 1])), kMaskCol, 2.0f);
        if (!m_drawPts.empty() && hovered)
            dl->AddLine(iv(toScreen(m_drawPts.back())), io.MousePos, IM_COL32(255, 120, 120, 160), 1.5f);
        for (size_t k = 0; k < m_drawPts.size(); k++) {
            bool first = (k == 0 && m_drawPts.size() >= 3 &&
                          glm::length(toScreen(m_drawPts[0]) - mouseS) < 10.0f);
            dl->AddCircleFilled(iv(toScreen(m_drawPts[k])), first ? 7.0f : 4.5f,
                                first ? IM_COL32(255, 255, 255, 255) : kMaskCol);
        }
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    } else if (m_drag == Drag::Pan || spaceHeld) {
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
    }

    // Cursor readout
    if (hovered) {
        char buf[64];
        snprintf(buf, sizeof(buf), "%.0f, %.0f", mouseN.x * W, mouseN.y * H);
        dl->AddText(ImVec2(cpos.x + 10, cpos.y + csize.y - 22), kTextDim, buf);
    }
    dl->PopClipRect();
}

// ── Keyboard ───────────────────────────────────────────────────────────

void ZoneEditor::handleKeys(OutputZone& z) {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    auto& a = z.adv;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) { if (io.KeyShift) redo(z); else undo(z); return; }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) { redo(z); return; }
    if (m_drawing) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) { m_drawing = false; m_drawPts.clear(); }
        if ((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) &&
            m_drawPts.size() >= 3) {
            OutputMask m;
            m.name = "Mask " + std::to_string(a.masks.size() + 1);
            m.space = (m_tab == Tab::Input) ? MaskSpace::Input : MaskSpace::Output;
            m.points = m_drawPts;
            a.masks.push_back(std::move(m));
            a.enabled = true;
            if (a.slices.empty()) a.ensureDefault();
            select(Sel::Mask, (int)a.masks.size() - 1);
            m_drawing = false;
            m_drawPts.clear();
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace) && !m_drawPts.empty()) m_drawPts.pop_back();
        return;
    }
    if (m_sel == Sel::None) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete)) { deleteSelected(a); return; }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D)) { duplicateSelected(a); return; }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) { select(Sel::None, -1); return; }
    float step = io.KeyShift ? 10.0f : 1.0f;
    glm::vec2 px(step / std::max(z.width, 1), step / std::max(z.height, 1));
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))  nudgeSelected(a, {-px.x, 0});
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) nudgeSelected(a, { px.x, 0});
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))    nudgeSelected(a, {0, -px.y});
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))  nudgeSelected(a, {0,  px.y});
}
