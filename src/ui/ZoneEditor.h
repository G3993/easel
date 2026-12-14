#pragma once
// Zone Editor — Resolume Arena "Advanced Output"-style editor for one output.
//
// Opened from the top-right Outputs strip (right-click an output →
// "Zone Editor...") or from the DMX window's fixture list. Three columns:
//   left   — output picker, presets, output toggles, slice / mask / LED
//            fixture lists
//   centre — canvas with two tabs:
//              Input Selection        slice rectangles (rotatable) or
//                                     polygons over the composition, input
//                                     masks, LED fixtures
//              Output Transformation  perspective corner pin, smooth grid
//                                     warp, polygon points; output masks
//   right  — properties of the selected item (pixel-exact fields)
// Undo / redo (Ctrl+Z / Ctrl+Y) snapshot the whole output setup.
//
// Data lives on OutputZone::adv (see app/AdvancedOutput.h); rendering is
// done by AdvancedOutputRenderer in Application. This class is UI only.

#include <glad/glad.h>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct OutputZone;
struct OutputSlice;
struct OutputMask;
struct PixelFixture;
struct AdvancedOutputConfig;

class ZoneEditor {
public:
    using LayerList = std::vector<std::pair<uint32_t, std::string>>;

    void open(int zoneIndex);
    void openFixture(int zoneIndex, int fixtureIndex);
    void close() { m_open = false; }
    bool isOpen() const { return m_open; }
    int zoneIndex() const { return m_zone; }

    // Things only the application can do (set once by Application).
    struct Host {
        std::function<int()> addOutput;                       // -> new output's index
        std::function<void(int)> removeOutput;
        std::function<std::vector<std::string>()> displays;   // connected displays (keys)
        std::function<void(int, const std::string&)> sendToDisplay;
    } host;
    // What the Input Selection tab shows: "CANVAS" while the SHOW canvas
    // feeds this output, else the output's own "COMPOSITION".
    const char* inputLabel = "COMPOSITION";

    // finalOutputTex renders (if needed) and returns the zone's final output.
    void render(std::vector<std::unique_ptr<OutputZone>>& zones,
                const std::function<GLuint(OutputZone&)>& finalOutputTex,
                const LayerList& layers);

private:
    enum class Tab { Input, Output };
    enum class Sel { None, Slice, Mask, Fixture };
    enum class Drag {
        None, Pan,
        RectMove, RectHandle, RectRotate,   // slice input rect / fixture
        Points, Point,                      // move all points / one point
    };

    bool m_open = false;
    bool m_focusNext = false;
    int  m_zone = -1;
    Tab  m_tab = Tab::Input;
    Sel  m_sel = Sel::None;
    int  m_selIndex = -1;
    int  m_selPoint = -1;          // selected vertex (-1 = none)

    // View
    float m_zoom = 1.0f;
    glm::vec2 m_pan = {0, 0};

    // Drag state
    Drag m_drag = Drag::None;
    int  m_dragHandle = -1;
    glm::vec2 m_dragStartN = {0, 0};
    glm::vec2 m_dragStartMouse = {0, 0};
    glm::vec4 m_startRect = {0, 0, 1, 1};
    float m_startRot = 0.0f;
    std::vector<glm::vec2> m_startPoints;

    // Polygon pen tool (masks)
    bool m_drawing = false;
    std::vector<glm::vec2> m_drawPts;

    // Context menu target
    Sel m_ctxSel = Sel::None;
    int m_ctxIndex = -1;

    // Transform tool (accumulated values while a drag field is held)
    float m_tfMove[2] = {0, 0};
    float m_tfScale = 100.0f;
    float m_tfRotate = 0.0f;

    // Undo
    std::vector<std::string> m_undo, m_redo;
    std::string m_stable;
    int m_stableZone = -1;

    // Presets
    char m_presetName[96] = "";
    std::string m_presetMsg;

    // Per-frame canvas mapping
    glm::vec2 m_origin = {0, 0};
    glm::vec2 m_imgSize = {1, 1};
    int m_spaceW = 1920, m_spaceH = 1080;   // the current tab's space
    int m_inW = 1920, m_inH = 1080;         // input (canvas / composition) size
    // OUTPUT section text fields
    char m_nameBuf[96] = "";
    bool m_nameActive = false;
    int  m_resEdit[2] = {1920, 1080};
    bool m_resActive = false;

    glm::vec2 toScreen(glm::vec2 n) const { return m_origin + n * m_imgSize; }
    glm::vec2 toNorm(glm::vec2 s) const { return (s - m_origin) / m_imgSize; }

    void select(Sel s, int idx) { m_sel = s; m_selIndex = idx; m_selPoint = -1; }
    void cancelInteraction();

    void drawLeftPanel(std::vector<std::unique_ptr<OutputZone>>& zones, OutputZone& z);
    void drawRightPanel(OutputZone& z, const LayerList& layers);
    void drawCanvas(std::vector<std::unique_ptr<OutputZone>>& zones, OutputZone& z,
                    GLuint inputTex, GLuint outputTex);
    void handleKeys(OutputZone& z);
    void trackUndo(OutputZone& z);
    void undo(OutputZone& z);
    void redo(OutputZone& z);

    void addSlice(AdvancedOutputConfig& a);
    void addMask(AdvancedOutputConfig& a, int shape);   // 0 rect 1 ellipse 2 triangle
    void addFixture(std::vector<std::unique_ptr<OutputZone>>& zones, AdvancedOutputConfig& a,
                    int cols, int rows, const char* label);
    void duplicateSelected(AdvancedOutputConfig& a);
    void deleteSelected(AdvancedOutputConfig& a);
    void moveSelected(AdvancedOutputConfig& a, int dir);
    void nudgeSelected(AdvancedOutputConfig& a, glm::vec2 deltaN);

    // The selected item's rect (slice input quad / fixture) if editable here.
    bool selectedRect(AdvancedOutputConfig& a, glm::vec4*& rect, float*& rot);
    // The selected item's editable point list in the current tab.
    std::vector<glm::vec2*> selectedPoints(AdvancedOutputConfig& a);
    bool selectedLocked(AdvancedOutputConfig& a);

    glm::vec2 snapPoint(glm::vec2 p, const std::vector<glm::vec2>& pts,
                        const std::vector<float>& xs, const std::vector<float>& ys) const;
};
