// Polished 2D interface layer: signed-distance-field text from TrueType fonts
// and anti-aliased SDF shapes (panels, rings, progress arcs, glows, icons).
//
// Coordinates are framebuffer pixels with the origin at the top-left (y down).
// Everything is drawn with premultiplied alpha.
#pragma once

#include <glad/glad.h>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

enum class Font { Title = 0, Bold = 1, Body = 2 };
enum class Align { Left, Center, Right };
enum class Icon { ArrowUp = 0, Lock = 1, Check = 2, Cross = 3, Star = 4, Hand = 5 };

struct TextStyle {
    glm::vec4 color{1.0f};
    glm::vec4 outline{0.0f};      // outline colour (alpha 0 = none)
    float outlineWidth = 0.0f;    // px
    glm::vec4 glow{0.0f};         // additive glow colour (alpha = strength)
    float glowWidth = 0.0f;       // px
    glm::vec4 shadow{0.0f, 0.0f, 0.0f, 0.55f};
    glm::vec2 shadowOffset{0.0f, 2.0f};
    float shadowBlur = 2.5f;      // px
    float tracking = 0.0f;        // extra letter spacing, in em
};

struct PanelStyle {
    glm::vec4 top{0.10f, 0.07f, 0.16f, 0.82f};
    glm::vec4 bottom{0.04f, 0.03f, 0.08f, 0.86f};
    glm::vec4 border{1.0f, 0.86f, 0.50f, 0.55f};
    float borderWidth = 1.5f;
    glm::vec4 glow{1.0f, 0.75f, 0.30f, 0.0f};   // outer glow (alpha = strength)
    float glowRadius = 18.0f;
    float shadow = 0.45f;                        // drop shadow opacity
};

class Ui {
public:
    bool init();
    void destroy();
    // Call once per frame before drawing UI (sets blending, disables depth).
    void begin(int fbWidth, int fbHeight, float timeSeconds);
    glm::vec2 size() const { return screen_; }
    // Pixel scale relative to a 720 px tall reference layout.
    float scale() const { return screen_.y / 720.0f; }
    glm::vec2 uvToPx(glm::vec2 uv) const { return uv * screen_; }

    // Text; pos.y is the vertical centre of the capital letters.
    float text(Font font, const std::string& s, glm::vec2 pos, float px, Align align,
               const TextStyle& style);
    float measure(Font font, const std::string& s, float px, float tracking = 0.0f) const;

    void panel(glm::vec2 center, glm::vec2 halfSize, float radius, const PanelStyle& style);
    // Arc from arcStart (turns, 0 = top, clockwise) covering arcAmount turns.
    void ring(glm::vec2 center, float radius, float thickness, glm::vec4 color,
              float glowRadius = 0.0f, float arcStart = 0.0f, float arcAmount = 1.0f);
    void disc(glm::vec2 center, float radius, glm::vec4 inner, glm::vec4 outer,
              glm::vec4 border = glm::vec4(0.0f), float borderWidth = 0.0f,
              float glowRadius = 0.0f, glm::vec4 glow = glm::vec4(0.0f));
    // Soft additive light blob.
    void glow(glm::vec2 center, float radius, glm::vec4 color);
    void line(glm::vec2 a, glm::vec2 b, float width, glm::vec4 color, float glowRadius = 0.0f);
    void icon(Icon icon, glm::vec2 center, float size, glm::vec4 color, float glowRadius = 0.0f);
    // Full-screen vertical gradient veil (premultiplied colours).
    void veil(glm::vec4 top, glm::vec4 bottom);

private:
    struct Glyph {
        float advance = 0, xoff = 0, yoff = 0, w = 0, h = 0;
        float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
        bool hasBitmap = false;
    };
    struct FontData {
        std::vector<unsigned char> ttf;
        std::unordered_map<uint32_t, Glyph> glyphs;
        GLuint atlas = 0;
        float capHeight = 0.7f;  // in bake px
        float bakeScale = 1.0f;  // stbtt scale for the bake size
        void* info = nullptr;    // stbtt_fontinfo
        bool loaded = false;
    };
    bool loadFont(FontData& font, const std::vector<std::string>& candidates);
    const Glyph* glyph(const FontData& f, uint32_t cp) const;
    float kern(const FontData& f, uint32_t a, uint32_t b) const;
    void shape(int kind, glm::vec2 center, glm::vec2 extent);
    void drawTextPass(const FontData& f, const std::string& s, glm::vec2 origin, float px,
                      float tracking, glm::vec4 color, glm::vec4 outline, float outlineWidth,
                      glm::vec4 glowColor, float glowWidth, float blur);

    std::array<FontData, 3> fonts_;
    GLuint shapeProgram_ = 0, textProgram_ = 0;
    GLuint quadVao_ = 0, quadVbo_ = 0, textVao_ = 0, textVbo_ = 0;
    std::vector<float> textVerts_;
    glm::vec2 screen_{1280.0f, 720.0f};
    float time_ = 0.0f;
    // Uniform locations for the shape program.
    struct {
        GLint screen, center, extent, shape, halfSize, radius, thickness, colorA, colorB, border,
            borderWidth, glowColor, glowRadius, shadowAlpha, arcStart, arcAmount, lineA, lineB, time;
    } su_{};
    struct {
        GLint screen, atlas, color, outline, outlineWidth, glow, glowWidth, distScale, blur;
    } tu_{};
};

// Decodes the next UTF-8 code point and advances i.
uint32_t nextCodepoint(const std::string& s, size_t& i);
