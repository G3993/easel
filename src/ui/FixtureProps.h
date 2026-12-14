#pragma once
// Shared property editor for an LED pixel fixture (PixelFixture) — used by
// the Zone Editor's right panel and the DMX / Art-Net window.

#include "app/AdvancedOutput.h"
#include <imgui.h>
#include <algorithm>
#include <cstdio>

namespace FixtureUI {

// Common LED layouts offered by the "+" menus.
struct Preset { const char* label; int cols, rows; };
inline const Preset* presets(int& count) {
    static const Preset p[] = {
        {"8 x 8 Matrix", 8, 8},     {"16 x 16 Matrix", 16, 16}, {"32 x 8 Matrix", 32, 8},
        {"32 x 32 Matrix", 32, 32}, {"Strip 1 x 60", 60, 1},    {"Strip 1 x 144", 144, 1},
        {"Single RGB Light (1 x 1)", 1, 1},
    };
    count = (int)(sizeof(p) / sizeof(p[0]));
    return p;
}

inline void dimText(const char* s) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.58f, 0.65f, 1.0f));
    ImGui::TextUnformatted(s);
    ImGui::PopStyleColor();
}

// Returns true if anything changed. W/H = composition pixel size.
inline bool drawProps(PixelFixture& f, float W, float H) {
    bool ch = false;
    char nameBuf[128];
    snprintf(nameBuf, sizeof(nameBuf), "%s", f.name.c_str());
    if (ImGui::InputText("Name", nameBuf, sizeof(nameBuf))) { f.name = nameBuf; ch = true; }
    ch |= ImGui::Checkbox("Enabled", &f.enabled);

    ImGui::Dummy(ImVec2(0, 2));
    dimText("PIXELS");
    int cr[2] = {f.cols, f.rows};
    if (ImGui::InputInt2("Columns x Rows", cr)) {
        f.cols = std::max(1, std::min(cr[0], 1024));
        f.rows = std::max(1, std::min(cr[1], 1024));
        ch = true;
    }
    ch |= ImGui::Combo("Pixel Format", &f.format,
                       "RGB\0RBG\0GRB\0GBR\0BRG\0BGR\0RGBW\0GRBW\0Mono / W\0");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Channel order your LEDs expect. WS2812 strips are usually GRB.");

    ImGui::Dummy(ImVec2(0, 2));
    dimText("WIRING");
    ch |= ImGui::Combo("Starts At", &f.startCorner, "Top Left\0Top Right\0Bottom Left\0Bottom Right\0");
    int dir = f.vertical ? 1 : 0;
    if (ImGui::Combo("Runs", &dir, "Horizontally (rows)\0Vertically (columns)\0")) { f.vertical = dir == 1; ch = true; }
    ch |= ImGui::Checkbox("Snake / zig-zag", &f.snake);

    ImGui::Dummy(ImVec2(0, 2));
    dimText("DMX PATCH");
    int u = f.universe;
    if (ImGui::InputInt("Universe", &u)) { f.universe = std::max(0, std::min(u, 32767)); ch = true; }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Art-Net universe (0-based). sACN sends this as universe %d.", f.universe + 1);
    int sc = f.startChannel;
    if (ImGui::InputInt("Start Channel", &sc)) { f.startChannel = std::max(1, std::min(sc, 512)); ch = true; }
    ch |= ImGui::Checkbox("Don't split pixels across universes", &f.noSplit);
    {
        int fu, lu, lc;
        f.footprint(fu, lu, lc);
        char buf[160];
        snprintf(buf, sizeof(buf), "%d px x %d ch = %d channels\nUniverse %d ch %d  ->  universe %d ch %d",
                 f.pixelCount(), f.bytesPerPixel(), f.pixelCount() * f.bytesPerPixel(),
                 fu, f.startChannel, lu, lc);
        dimText(buf);
    }

    ImGui::Dummy(ImVec2(0, 2));
    dimText("COLOR");
    ch |= ImGui::SliderFloat("Brightness", &f.brightness, 0.0f, 1.0f, "%.2f");
    ch |= ImGui::SliderFloat("Gamma", &f.gamma, 0.5f, 3.0f, "%.2f");
    ch |= ImGui::Checkbox("Average each pixel's area", &f.areaSample);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("On: each LED shows the average of its cell (smooth).\nOff: the colour under its centre (sharp).");

    ImGui::Dummy(ImVec2(0, 2));
    dimText("PLACEMENT (composition px)");
    float r[4] = {f.rect.x * W, f.rect.y * H, f.rect.z * W, f.rect.w * H};
    bool rc = false;
    rc |= ImGui::DragFloat("X##fx", &r[0], 1.0f, -W, 2 * W, "%.0f");
    rc |= ImGui::DragFloat("Y##fx", &r[1], 1.0f, -H, 2 * H, "%.0f");
    rc |= ImGui::DragFloat("Width##fx", &r[2], 1.0f, 1.0f, 4 * W, "%.0f");
    rc |= ImGui::DragFloat("Height##fx", &r[3], 1.0f, 1.0f, 4 * H, "%.0f");
    if (rc) { f.rect = {r[0] / W, r[1] / H, std::max(1.0f, r[2]) / W, std::max(1.0f, r[3]) / H}; ch = true; }
    ch |= ImGui::DragFloat("Rotation##fx", &f.rotation, 0.25f, -360.0f, 360.0f, "%.1f deg");
    if (ImGui::Button("Fill Composition")) { f.rect = {0, 0, 1, 1}; f.rotation = 0; ch = true; }

    ImGui::Dummy(ImVec2(0, 2));
    dimText("TEST");
    ch |= ImGui::Combo("Test Pattern", &f.test,
                       "Off (live content)\0All Red\0All Green\0All Blue\0All White\0Chase (wiring order)\0Rainbow (wiring order)\0");
    return ch;
}

} // namespace FixtureUI
