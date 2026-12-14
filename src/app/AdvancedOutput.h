#pragma once
// Advanced Output — Resolume Arena-style slices, masks and LED pixel
// fixtures for one output zone.
//
// Edited in the Zone Editor (right-click an output in the top-right
// Outputs strip → "Zone Editor..."):
//
//   SLICES   Input Selection: a (rotatable) rectangle — or a free polygon —
//            of the zone's composition, or of a single layer's source.
//            Output Transformation: perspective corner pin, a smooth grid
//            warp (Catmull-Rom through N x M points, Resolume's "bezier"
//            warp), or free polygon points. Per slice: flip, opacity,
//            brightness, contrast, RGB, soft edges, solo/bypass/lock.
//   MASKS    Polygons that block the input (before slicing) or the output
//            (after). Like Resolume, a mask blocks what's INSIDE it;
//            Invert blocks everything outside instead.
//   FIXTURES LED matrices / strips (Resolume "Lumiverse"): a grid of pixels
//            placed over the composition; each frame the pixel colours are
//            sampled on the GPU and sent as DMX (Art-Net / sACN / USB) by
//            Application through DmxEngine.
//
// Coordinates are normalized 0..1 with a TOP-LEFT origin so they survive
// resolution changes; the renderer converts to GL's bottom-up space.

#include "render/Framebuffer.h"
#include "render/ShaderProgram.h"
#include "render/Texture.h"
#include "render/Mesh.h"
#include "compositing/MaskRenderer.h"
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

enum class SliceWarp { Perspective = 0, Grid = 1 };
enum class SliceShape { Quad = 0, Polygon = 1 };

struct OutputSlice {
    std::string name = "Slice 1";
    bool enabled = true;
    bool solo = false;
    bool locked = false;
    SliceShape shape = SliceShape::Quad;
    uint32_t sourceLayerId = 0;     // 0 = the zone's composition

    // Input selection (Quad): rect x, y, w, h + rotation about its centre.
    glm::vec4 input = {0.0f, 0.0f, 1.0f, 1.0f};
    float inputRotation = 0.0f;     // degrees, clockwise

    // Output (Quad): perspective corners TL, TR, BR, BL …
    glm::vec2 corners[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    // … or a smooth grid warp (gridX * gridY points, row-major).
    SliceWarp warp = SliceWarp::Perspective;
    int gridX = 3, gridY = 3;
    std::vector<glm::vec2> grid;

    // Polygon slices: matching input / output point lists.
    std::vector<glm::vec2> polyIn, polyOut;

    bool flipH = false, flipV = false;
    float opacity = 1.0f;
    float brightness = 1.0f;
    float contrast = 1.0f;
    glm::vec3 rgb = {1.0f, 1.0f, 1.0f};
    glm::vec4 softEdge = {0.0f, 0.0f, 0.0f, 0.0f};   // L, R, T, B (fraction)
    float softGamma = 2.0f;

    // Slice uv (0..1, top-left, before flips) → input point (normalized).
    // W/H = input pixel size (rotation happens in pixel space).
    glm::vec2 inputPoint(glm::vec2 uv, float W, float H) const;
    // The rotated input rectangle's corners TL, TR, BR, BL.
    void inputCorners(glm::vec2 out[4], float W, float H) const;
    // Slice uv → output point (perspective or grid).
    glm::vec2 outputPoint(glm::vec2 uv) const;
    // (Re)build the warp grid from the current output mapping.
    void rebuildGrid(int nx, int ny);
    // Convert this quad slice into a polygon slice (4 points each side).
    void toPolygon(float W, float H);
    // All editable output points (corners, grid or polygon) for transforms.
    std::vector<glm::vec2*> outputPoints();
};

enum class MaskSpace { Input = 0, Output = 1 };

struct OutputMask {
    std::string name = "Mask 1";
    bool enabled = true;
    MaskSpace space = MaskSpace::Output;
    bool invert = false;          // false = block inside, true = block outside
    float feather = 0.0f;         // softening radius, normalized (fraction of width)
    std::vector<glm::vec2> points;  // closed polygon, normalized top-left

    // Runtime (not saved): rasterized coverage texture.
    std::shared_ptr<Texture> tex;
    bool dirty = true;
    int texW = 0, texH = 0;
    void markDirty() { dirty = true; }

    void makeRect(glm::vec2 c, glm::vec2 size);
    void makeEllipse(glm::vec2 c, glm::vec2 size, int segments = 40);
    void makeTriangle(glm::vec2 c, glm::vec2 size);
    void makeOctagon(glm::vec2 c, glm::vec2 size);
};

// LED matrix / strip (Resolume "Lumiverse" fixture).
struct PixelFixture {
    enum Format { RGB = 0, RBG, GRB, GBR, BRG, BGR, RGBW, GRBW, Mono, FormatCount };
    enum Corner { TopLeft = 0, TopRight, BottomLeft, BottomRight };
    enum Test { TestOff = 0, TestRed, TestGreen, TestBlue, TestWhite, TestChase, TestOrder, TestCount };

    std::string name = "LED Matrix 1";
    bool enabled = true;
    glm::vec4 rect = {0.3f, 0.3f, 0.4f, 0.4f};   // placement on the composition
    float rotation = 0.0f;                        // degrees
    int cols = 16, rows = 16;
    int format = RGB;
    int startCorner = TopLeft;
    bool vertical = false;      // wiring runs down columns instead of along rows
    bool snake = true;          // zig-zag wiring
    int universe = 0;           // first universe (0-based internal index)
    int startChannel = 1;       // 1-512
    bool noSplit = true;        // don't split a pixel across two universes
    float brightness = 1.0f;
    float gamma = 1.0f;
    bool areaSample = true;     // average the pixel's cell instead of its centre
    int test = TestOff;

    int bytesPerPixel() const { return format >= RGBW && format <= GRBW ? 4 : (format == Mono ? 1 : 3); }
    int pixelCount() const { return cols * rows; }
    // Pixel (col,row) centre on the composition (normalized top-left).
    glm::vec2 pixelCenter(int col, int row, float W, float H) const;
    // Rotated outline corners TL, TR, BR, BL.
    void outlineCorners(glm::vec2 out[4], float W, float H) const;
    // Wiring index → (col,row).
    void wiringToGrid(int k, int& col, int& row) const;
    // Universes / channel footprint: [firstU, lastU], last channel used (1-based).
    void footprint(int& firstU, int& lastU, int& lastCh) const;

    static const char* formatName(int f);
};

struct AdvancedOutputConfig {
    bool enabled = false;     // slices drive the zone's final output
    bool testCard = false;    // show an alignment grid instead of content
    std::vector<OutputSlice> slices;
    std::vector<OutputMask> masks;
    std::vector<PixelFixture> fixtures;

    // Runtime GPU state.
    Framebuffer outFBO;
    Framebuffer inVisFBO;
    uint64_t renderedFrame = 0;
    // Pixel sampling (fixtures).
    Framebuffer sampleFBO;
    GLuint samplePosTex = 0;
    GLuint samplePbo[2] = {0, 0};
    int samplePboIdx = 0;
    bool samplePboReady[2] = {false, false};
    int sampleW = 0, sampleH = 0;
    std::vector<uint8_t> pixelRGBA;   // latest readback, fixtures in order (enabled ones)
    uint64_t sampledFrame = 0;

    ~AdvancedOutputConfig();

    bool active() const { return enabled && !slices.empty(); }
    bool hasFixtures() const {
        for (auto& f : fixtures) if (f.enabled) return true;
        return false;
    }
    void ensureDefault();
    void copySettingsFrom(const AdvancedOutputConfig& o);

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
};

// Perspective mapping from the unit square onto a quad (TL, TR, BR, BL).
glm::mat3 squareToQuad(const glm::vec2 corners[4]);
// Catmull-Rom surface through a gridX * gridY point grid.
glm::vec2 evalGrid(const std::vector<glm::vec2>& g, int nx, int ny, glm::vec2 uv);
// Ear-clipping triangulation of a simple polygon; returns index triples.
std::vector<int> triangulatePolygon(const std::vector<glm::vec2>& poly);

// Write every enabled fixture's sampled pixels into DMX universes.
void writeFixturesToDmx(const AdvancedOutputConfig& cfg,
                        std::map<int, std::array<uint8_t, 512>>& universes,
                        double timeSec);

class AdvancedOutputRenderer {
public:
    // Resolves a layer id to its source texture (for per-slice layer input).
    using LayerLookup = std::function<bool(uint32_t layerId, GLuint& tex, int& w, int& h)>;

    bool init();
    // Render cfg's slices + masks from inputTex (inW x inH) into cfg.outFBO
    // (outW x outH). Returns the output texture, or inputTex if nothing to do.
    GLuint render(AdvancedOutputConfig& cfg, GLuint inputTex, int inW, int inH,
                  int outW, int outH, const LayerLookup& layers = nullptr);
    // Sample every enabled fixture's pixels from inputTex into cfg.pixelRGBA
    // (asynchronous readback, one frame of latency).
    void samplePixels(AdvancedOutputConfig& cfg, GLuint inputTex, int inW, int inH);

private:
    bool m_ready = false;
    ShaderProgram m_sliceShader;
    ShaderProgram m_maskShader;
    ShaderProgram m_sampleShader;
    Mesh m_quad;
    MaskRenderer m_maskRenderer;
    Framebuffer m_keepFBO;   // scratch: union of all show-inside masks
    GLuint m_vao = 0, m_vbo = 0;

    void updateMaskTexture(OutputMask& m, int w, int h);
    void applyMasks(AdvancedOutputConfig& cfg, MaskSpace space, int w, int h);
    void drawVerts(const std::vector<float>& v);   // x,y, u,v, inX,inY per vertex (triangles)
};
