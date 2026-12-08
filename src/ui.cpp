#include "ui.h"

#include "gfx.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>

#define STB_TRUETYPE_IMPLEMENTATION
#include <stb/stb_truetype.h>

namespace {
constexpr int ATLAS_SIZE = 1024;
constexpr float BAKE_PX = 48.0f;   // glyph height the SDF is baked at
constexpr int SDF_PAD = 10;        // distance field reach, in bake px
constexpr float SDF_EDGE = 128.0f; // stbtt onedge value
constexpr float SDF_SCALE = SDF_EDGE / SDF_PAD;

const char* shapeVS = R"(
#version 460 core
layout(location=0) in vec2 corner;
uniform vec2 screen, center, extent;
out vec2 Local;
void main(){
    Local=corner*extent;
    vec2 p=center+Local;
    gl_Position=vec4(p.x/screen.x*2.0-1.0,1.0-p.y/screen.y*2.0,0.0,1.0);
}
)";

const char* shapeFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform int shape;
uniform vec2 halfSize; uniform float radius, thickness;
uniform vec4 colorA, colorB, border; uniform float borderWidth;
uniform vec4 glowColor; uniform float glowRadius, shadowAlpha;
uniform float arcStart, arcAmount, time;
uniform vec2 lineA, lineB;
const float TAU=6.28318530718;
float sdRoundBox(vec2 p,vec2 b,float r){
    r=min(r,min(b.x,b.y));
    vec2 q=abs(p)-b+r;
    return length(max(q,0.0))+min(max(q.x,q.y),0.0)-r;
}
float sdSeg(vec2 p,vec2 a,vec2 b){
    vec2 pa=p-a, ba=b-a;
    float h=clamp(dot(pa,ba)/max(dot(ba,ba),1e-6),0.0,1.0);
    return length(pa-ba*h);
}
vec4 over(vec4 dst,vec4 src){ return src+dst*(1.0-src.a); }
vec4 pm(vec4 c,float a){ return vec4(c.rgb*c.a*a,c.a*a); }
float cover(float d){ return clamp(0.5-d,0.0,1.0); }      // d in px, negative inside
vec4 glowOf(float d){
    if(glowRadius<=0.0||glowColor.a<=0.0) return vec4(0.0);
    float g=exp(-max(d,0.0)/glowRadius*2.4);
    return vec4(glowColor.rgb*glowColor.a*g,0.0);           // additive
}
// Icons in units of the icon radius (y down).
float iconDist(int kind,vec2 p){
    if(kind==5){                                              // arrow up
        float d=sdSeg(p,vec2(0.0,0.66),vec2(0.0,-0.52));
        d=min(d,sdSeg(p,vec2(0.0,-0.64),vec2(-0.52,-0.10)));
        d=min(d,sdSeg(p,vec2(0.0,-0.64),vec2(0.52,-0.10)));
        return d-0.13;
    }
    if(kind==6){                                              // lock
        float body=sdRoundBox(p-vec2(0.0,0.30),vec2(0.58,0.44),0.14);
        vec2 q=p-vec2(0.0,-0.12);
        float shackle=max(abs(length(q)-0.34)-0.09,q.y);
        float legs=min(sdSeg(p,vec2(-0.34,-0.12),vec2(-0.34,0.05)),
                       sdSeg(p,vec2(0.34,-0.12),vec2(0.34,0.05)))-0.09;
        float d=min(body,min(shackle,legs));
        float hole=min(length(p-vec2(0.0,0.24))-0.11,sdSeg(p,vec2(0.0,0.24),vec2(0.0,0.48))-0.05);
        return max(d,-hole);
    }
    if(kind==7) return min(sdSeg(p,vec2(-0.56,0.02),vec2(-0.18,0.42)),
                           sdSeg(p,vec2(-0.18,0.42),vec2(0.60,-0.44)))-0.13;   // check
    if(kind==8) return min(sdSeg(p,vec2(-0.48,-0.48),vec2(0.48,0.48)),
                           sdSeg(p,vec2(-0.48,0.48),vec2(0.48,-0.48)))-0.13;   // cross
    if(kind==10){                                             // open hand
        float d=sdRoundBox(p-vec2(0.02,0.30),vec2(0.38,0.36),0.18);
        d=min(d,sdSeg(p,vec2(-0.27,0.0),vec2(-0.30,-0.66))-0.11);
        d=min(d,sdSeg(p,vec2(-0.08,0.0),vec2(-0.08,-0.82))-0.11);
        d=min(d,sdSeg(p,vec2(0.12,0.0),vec2(0.14,-0.76))-0.11);
        d=min(d,sdSeg(p,vec2(0.31,0.06),vec2(0.38,-0.54))-0.10);
        d=min(d,sdSeg(p,vec2(-0.32,0.42),vec2(-0.74,0.02))-0.11);
        return d;
    }
    return 1.0;
}
void main(){
    vec2 p=Local;
    vec4 col=vec4(0.0);
    if(shape==0){                                             // panel
        float d=sdRoundBox(p,halfSize,radius);
        if(shadowAlpha>0.0){
            float ds=sdRoundBox(p-vec2(0.0,7.0),halfSize,radius);
            col=vec4(0.0,0.0,0.0,(1.0-smoothstep(-10.0,18.0,ds))*shadowAlpha);
        }
        col+=glowOf(d);
        float t=clamp(p.y/max(halfSize.y,1.0)*0.5+0.5,0.0,1.0);
        vec4 fill=mix(colorA,colorB,t);
        fill.rgb+=vec3(0.10)*pow(1.0-t,6.0);                 // soft top highlight
        col=over(col,pm(fill,cover(d)));
        if(borderWidth>0.0){
            float bd=abs(d+borderWidth*0.5)-borderWidth*0.5;
            vec4 b=border; b.rgb*=0.85+0.3*(1.0-t);            // border catches light at the top
            col=over(col,pm(b,cover(bd)));
        }
    }else if(shape==1){                                       // ring / progress arc
        if(arcAmount<=0.0) discard;
        float R=radius, len=length(p);
        float a=fract(atan(p.x,-p.y)/TAU-arcStart);
        float dist;
        if(arcAmount>=0.999||a<=arcAmount) dist=abs(len-R);
        else{
            float a0=arcStart*TAU, a1=(arcStart+arcAmount)*TAU;
            dist=min(length(p-R*vec2(sin(a0),-cos(a0))),length(p-R*vec2(sin(a1),-cos(a1))));
        }
        float d=dist-thickness*0.5;
        col=glowOf(d);
        col=over(col,pm(colorA,cover(d)));
    }else if(shape==2){                                       // soft additive light
        float r=length(p)/max(radius,1.0);
        float g=exp(-r*r*3.2)*(1.0-smoothstep(0.8,1.0,r));
        col=vec4(colorA.rgb*colorA.a*g,0.0);
    }else if(shape==3){                                       // disc
        float d=length(p)-radius;
        vec4 fill=mix(colorA,colorB,clamp(length(p)/max(radius,1.0),0.0,1.0));
        col=glowOf(d);
        col=over(col,pm(fill,cover(d)));
        if(borderWidth>0.0) col=over(col,pm(border,cover(abs(d+borderWidth*0.5)-borderWidth*0.5)));
    }else if(shape==4){                                       // line
        float d=sdSeg(p,lineA,lineB)-thickness*0.5;
        col=glowOf(d);
        col=over(col,pm(colorA,cover(d)));
    }else if(shape==9){                                       // four-point sparkle
        vec2 q=abs(p/max(radius,1.0));
        float f=pow(q.x,0.55)+pow(q.y,0.55)-1.0;
        float a=clamp(0.5-f/max(fwidth(f),1e-4),0.0,1.0);
        col=vec4(colorA.rgb*colorA.a*exp(-length(q)*2.0)*0.8,0.0);
        col=over(col,pm(colorA,a));
    }else if(shape==11){                                      // full-screen veil
        float t=clamp(p.y/max(halfSize.y,1.0)*0.5+0.5,0.0,1.0);
        col=mix(colorA,colorB,t);
    }else{                                                    // icons
        float d=iconDist(shape,p/max(radius,1.0))*radius;
        col=glowOf(d);
        col=over(col,pm(colorA,cover(d)));
    }
    if(col.a<=0.0&&dot(col.rgb,vec3(1.0))<=0.0) discard;
    Frag=col;
}
)";

const char* textVS = R"(
#version 460 core
layout(location=0) in vec4 v;   // pixel position, atlas uv
uniform vec2 screen;
out vec2 UV;
void main(){
    UV=v.zw;
    gl_Position=vec4(v.x/screen.x*2.0-1.0,1.0-v.y/screen.y*2.0,0.0,1.0);
}
)";
const char* textFS = R"(
#version 460 core
in vec2 UV; out vec4 Frag;
uniform sampler2D atlas;
uniform vec4 color, outline, glow;
uniform float outlineWidth, glowWidth, distScale, blur;
const float EDGE=128.0/255.0;
vec4 over(vec4 dst,vec4 src){ return src+dst*(1.0-src.a); }
void main(){
    float sd=(texture(atlas,UV).r-EDGE)*distScale;            // screen px, positive inside
    float aa=0.55+blur;
    vec4 col=vec4(0.0);
    if(glowWidth>0.0&&glow.a>0.0){
        float g=clamp(1.0+sd/glowWidth,0.0,1.0);
        col=vec4(glow.rgb*glow.a*g*g,0.0);
    }
    if(outlineWidth>0.0&&outline.a>0.0)
        col=over(col,vec4(outline.rgb,1.0)*outline.a*smoothstep(-aa,aa,sd+outlineWidth));
    col=over(col,vec4(color.rgb,1.0)*color.a*smoothstep(-aa,aa,sd));
    if(col.a<=0.001&&dot(col.rgb,vec3(1.0))<=0.001) discard;
    Frag=col;
}
)";

const uint32_t EXTRA_CODEPOINTS[] = {0x2022, 0x2192, 0x2191, 0x2713, 0x2605, 0x00D7,
                                     0x2014, 0x00B7, 0x2026, 0x00A3};
}  // namespace

uint32_t nextCodepoint(const std::string& s, size_t& i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    auto cont = [&](size_t k) {
        return k < s.size() ? static_cast<unsigned char>(s[k]) & 0x3Fu : 0u;
    };
    if (c < 0x80) { i += 1; return c; }
    if ((c >> 5) == 0x6) { const uint32_t cp = ((c & 0x1Fu) << 6) | cont(i + 1); i += 2; return cp; }
    if ((c >> 4) == 0xE) {
        const uint32_t cp = ((c & 0x0Fu) << 12) | (cont(i + 1) << 6) | cont(i + 2);
        i += 3;
        return cp;
    }
    if ((c >> 3) == 0x1E) {
        const uint32_t cp = ((c & 0x07u) << 18) | (cont(i + 1) << 12) | (cont(i + 2) << 6) | cont(i + 3);
        i += 4;
        return cp;
    }
    i += 1;
    return '?';
}

bool Ui::loadFont(FontData& font, const std::vector<std::string>& candidates) {
    for (const auto& path : candidates) {
        std::ifstream in(path, std::ios::binary);
        if (!in) continue;
        font.ttf.assign(std::istreambuf_iterator<char>(in), {});
        if (font.ttf.empty()) continue;
        auto* info = new stbtt_fontinfo();
        if (!stbtt_InitFont(info, font.ttf.data(), stbtt_GetFontOffsetForIndex(font.ttf.data(), 0))) {
            delete info;
            continue;
        }
        font.info = info;
        font.bakeScale = stbtt_ScaleForPixelHeight(info, BAKE_PX);
        std::vector<unsigned char> atlas(ATLAS_SIZE * ATLAS_SIZE, 0);
        int penX = 1, penY = 1, rowH = 0;
        auto bake = [&](uint32_t cp) {
            const int index = stbtt_FindGlyphIndex(info, static_cast<int>(cp));
            if (index == 0 && cp != ' ') return;
            Glyph g;
            int adv = 0, lsb = 0;
            stbtt_GetGlyphHMetrics(info, index, &adv, &lsb);
            g.advance = adv * font.bakeScale;
            int w = 0, h = 0, xo = 0, yo = 0;
            unsigned char* sdf = stbtt_GetGlyphSDF(info, font.bakeScale, index, SDF_PAD,
                                                   static_cast<unsigned char>(SDF_EDGE), SDF_SCALE,
                                                   &w, &h, &xo, &yo);
            if (sdf && w > 0 && h > 0) {
                if (penX + w + 1 >= ATLAS_SIZE) { penX = 1; penY += rowH + 1; rowH = 0; }
                if (penY + h + 1 < ATLAS_SIZE) {
                    for (int y = 0; y < h; ++y)
                        std::copy(sdf + y * w, sdf + y * w + w, atlas.begin() + (penY + y) * ATLAS_SIZE + penX);
                    g.hasBitmap = true;
                    g.xoff = float(xo); g.yoff = float(yo); g.w = float(w); g.h = float(h);
                    g.u0 = float(penX) / ATLAS_SIZE; g.v0 = float(penY) / ATLAS_SIZE;
                    g.u1 = float(penX + w) / ATLAS_SIZE; g.v1 = float(penY + h) / ATLAS_SIZE;
                    penX += w + 1;
                    rowH = std::max(rowH, h);
                }
            }
            if (sdf) stbtt_FreeSDF(sdf, nullptr);
            font.glyphs[cp] = g;
        };
        for (uint32_t cp = 32; cp < 127; ++cp) bake(cp);
        for (uint32_t cp : EXTRA_CODEPOINTS) bake(cp);
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (stbtt_GetCodepointBox(info, 'H', &x0, &y0, &x1, &y1)) font.capHeight = y1 * font.bakeScale;
        glGenTextures(1, &font.atlas);
        glBindTexture(GL_TEXTURE_2D, font.atlas);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, ATLAS_SIZE, ATLAS_SIZE, 0, GL_RED, GL_UNSIGNED_BYTE, atlas.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        font.loaded = true;
        std::cout << "Loaded font " << path << " (" << font.glyphs.size() << " SDF glyphs)\n";
        return true;
    }
    std::cerr << "Could not load font " << (candidates.empty() ? "" : candidates.front()) << "\n";
    return false;
}

bool Ui::init() {
    shapeProgram_ = gfx::makeProgram(shapeVS, shapeFS);
    textProgram_ = gfx::makeProgram(textVS, textFS);
    auto S = [&](const char* n) { return glGetUniformLocation(shapeProgram_, n); };
    su_ = {S("screen"), S("center"), S("extent"), S("shape"), S("halfSize"), S("radius"),
           S("thickness"), S("colorA"), S("colorB"), S("border"), S("borderWidth"), S("glowColor"),
           S("glowRadius"), S("shadowAlpha"), S("arcStart"), S("arcAmount"), S("lineA"), S("lineB"),
           S("time")};
    auto T = [&](const char* n) { return glGetUniformLocation(textProgram_, n); };
    tu_ = {T("screen"), T("atlas"), T("color"), T("outline"), T("outlineWidth"), T("glow"),
           T("glowWidth"), T("distScale"), T("blur")};

    const float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    glGenVertexArrays(1, &quadVao_);
    glGenBuffers(1, &quadVbo_);
    glBindVertexArray(quadVao_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

    glGenVertexArrays(1, &textVao_);
    glGenBuffers(1, &textVbo_);
    glBindVertexArray(textVao_);
    glBindBuffer(GL_ARRAY_BUFFER, textVbo_);
    glBufferData(GL_ARRAY_BUFFER, 512 * 6 * 4 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glBindVertexArray(0);
    textVerts_.reserve(512 * 6 * 4);

    const std::string sys = "/usr/share/fonts/truetype/dejavu/";
    bool ok = loadFont(fonts_[0], {"assets/fonts/DejaVuSerif-Bold.ttf", sys + "DejaVuSerif-Bold.ttf"});
    ok = loadFont(fonts_[1], {"assets/fonts/DejaVuSans-Bold.ttf", sys + "DejaVuSans-Bold.ttf"}) && ok;
    ok = loadFont(fonts_[2], {"assets/fonts/DejaVuSans.ttf", sys + "DejaVuSans.ttf"}) && ok;
    return ok;
}

void Ui::destroy() {
    for (auto& f : fonts_) {
        if (f.atlas) glDeleteTextures(1, &f.atlas);
        delete static_cast<stbtt_fontinfo*>(f.info);
        f = FontData{};
    }
    if (shapeProgram_) glDeleteProgram(shapeProgram_);
    if (textProgram_) glDeleteProgram(textProgram_);
    glDeleteVertexArrays(1, &quadVao_);
    glDeleteBuffers(1, &quadVbo_);
    glDeleteVertexArrays(1, &textVao_);
    glDeleteBuffers(1, &textVbo_);
    shapeProgram_ = textProgram_ = quadVao_ = quadVbo_ = textVao_ = textVbo_ = 0;
}

void Ui::begin(int fbWidth, int fbHeight, float timeSeconds) {
    screen_ = glm::vec2(std::max(fbWidth, 1), std::max(fbHeight, 1));
    time_ = timeSeconds;
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
}

const Ui::Glyph* Ui::glyph(const FontData& f, uint32_t cp) const {
    auto it = f.glyphs.find(cp);
    if (it != f.glyphs.end()) return &it->second;
    it = f.glyphs.find('?');
    return it != f.glyphs.end() ? &it->second : nullptr;
}

float Ui::kern(const FontData& f, uint32_t a, uint32_t b) const {
    if (!f.info || !a) return 0.0f;
    return stbtt_GetCodepointKernAdvance(static_cast<const stbtt_fontinfo*>(f.info), int(a), int(b)) *
           f.bakeScale;
}

float Ui::measure(Font font, const std::string& s, float px, float tracking) const {
    const FontData& f = fonts_[static_cast<int>(font)];
    if (!f.loaded) return 0.0f;
    const float k = px / BAKE_PX;
    float w = 0.0f;
    uint32_t prev = 0;
    for (size_t i = 0; i < s.size();) {
        const uint32_t cp = nextCodepoint(s, i);
        const Glyph* g = glyph(f, cp);
        if (!g) continue;
        w += (g->advance + kern(f, prev, cp)) * k + tracking * px;
        prev = cp;
    }
    return std::max(0.0f, w - tracking * px);
}

void Ui::drawTextPass(const FontData& f, const std::string& s, glm::vec2 origin, float px,
                      float tracking, glm::vec4 color, glm::vec4 outline, float outlineWidth,
                      glm::vec4 glowColor, float glowWidth, float blur) {
    const float k = px / BAKE_PX;
    textVerts_.clear();
    float penX = origin.x;
    uint32_t prev = 0;
    for (size_t i = 0; i < s.size() && textVerts_.size() < 512 * 24;) {
        const uint32_t cp = nextCodepoint(s, i);
        const Glyph* g = glyph(f, cp);
        if (!g) continue;
        penX += kern(f, prev, cp) * k;
        if (g->hasBitmap) {
            const float x0 = penX + g->xoff * k, y0 = origin.y + g->yoff * k;
            const float x1 = x0 + g->w * k, y1 = y0 + g->h * k;
            const float v[] = {x0, y0, g->u0, g->v0, x1, y0, g->u1, g->v0, x1, y1, g->u1, g->v1,
                               x0, y0, g->u0, g->v0, x1, y1, g->u1, g->v1, x0, y1, g->u0, g->v1};
            textVerts_.insert(textVerts_.end(), std::begin(v), std::end(v));
        }
        penX += g->advance * k + tracking * px;
        prev = cp;
    }
    if (textVerts_.empty()) return;
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glUseProgram(textProgram_);
    glUniform2fv(tu_.screen, 1, glm::value_ptr(screen_));
    glUniform1i(tu_.atlas, 0);
    glUniform4fv(tu_.color, 1, glm::value_ptr(color));
    glUniform4fv(tu_.outline, 1, glm::value_ptr(outline));
    glUniform1f(tu_.outlineWidth, outlineWidth);
    glUniform4fv(tu_.glow, 1, glm::value_ptr(glowColor));
    // The distance field reaches SDF_PAD bake px; keep the glow inside it.
    const float reach = SDF_PAD * k;
    glUniform1f(tu_.glowWidth, std::min(glowWidth, reach * 0.95f));
    glUniform1f(tu_.distScale, 255.0f / SDF_SCALE * k);
    glUniform1f(tu_.blur, blur);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, f.atlas);
    glBindVertexArray(textVao_);
    glBindBuffer(GL_ARRAY_BUFFER, textVbo_);
    glBufferData(GL_ARRAY_BUFFER, 512 * 6 * 4 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(textVerts_.size() * sizeof(float)), textVerts_.data());
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(textVerts_.size() / 4));
    glBindVertexArray(0);
}

float Ui::text(Font font, const std::string& s, glm::vec2 pos, float px, Align align,
               const TextStyle& st) {
    const FontData& f = fonts_[static_cast<int>(font)];
    if (!f.loaded || s.empty() || px < 1.0f) return 0.0f;
    const float width = measure(font, s, px, st.tracking);
    glm::vec2 origin(pos.x, pos.y + f.capHeight * (px / BAKE_PX) * 0.5f);
    if (align == Align::Center) origin.x -= width * 0.5f;
    else if (align == Align::Right) origin.x -= width;
    if (st.shadow.a > 0.0f)
        drawTextPass(f, s, origin + st.shadowOffset, px, st.tracking, st.shadow, glm::vec4(0.0f), 0.0f,
                     glm::vec4(0.0f), 0.0f, st.shadowBlur);
    drawTextPass(f, s, origin, px, st.tracking, st.color, st.outline, st.outlineWidth, st.glow,
                 st.glowWidth, 0.0f);
    return width;
}

void Ui::shape(int kind, glm::vec2 center, glm::vec2 extent) {
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glUniform2fv(su_.screen, 1, glm::value_ptr(screen_));
    glUniform2fv(su_.center, 1, glm::value_ptr(center));
    glUniform2fv(su_.extent, 1, glm::value_ptr(extent));
    glUniform1i(su_.shape, kind);
    glUniform1f(su_.time, time_);
    glBindVertexArray(quadVao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void Ui::panel(glm::vec2 c, glm::vec2 half, float radius, const PanelStyle& s) {
    glUseProgram(shapeProgram_);
    glUniform2fv(su_.halfSize, 1, glm::value_ptr(half));
    glUniform1f(su_.radius, radius);
    glUniform4fv(su_.colorA, 1, glm::value_ptr(s.top));
    glUniform4fv(su_.colorB, 1, glm::value_ptr(s.bottom));
    glUniform4fv(su_.border, 1, glm::value_ptr(s.border));
    glUniform1f(su_.borderWidth, s.borderWidth);
    glUniform4fv(su_.glowColor, 1, glm::value_ptr(s.glow));
    glUniform1f(su_.glowRadius, s.glowRadius);
    glUniform1f(su_.shadowAlpha, s.shadow);
    const float pad = std::max(s.glow.a > 0.0f ? s.glowRadius * 2.5f : 0.0f, s.shadow > 0.0f ? 28.0f : 2.0f);
    shape(0, c, half + glm::vec2(pad));
}

void Ui::ring(glm::vec2 c, float radius, float thickness, glm::vec4 color, float glowRadius,
              float arcStart, float arcAmount) {
    if (arcAmount <= 0.0f || color.a <= 0.0f) return;
    glUseProgram(shapeProgram_);
    glUniform1f(su_.radius, radius);
    glUniform1f(su_.thickness, thickness);
    glUniform4fv(su_.colorA, 1, glm::value_ptr(color));
    glUniform4fv(su_.glowColor, 1, glm::value_ptr(color));
    glUniform1f(su_.glowRadius, glowRadius);
    glUniform1f(su_.arcStart, arcStart);
    glUniform1f(su_.arcAmount, std::min(arcAmount, 1.0f));
    const float e = radius + thickness + glowRadius * 2.5f + 2.0f;
    shape(1, c, glm::vec2(e));
}

void Ui::disc(glm::vec2 c, float radius, glm::vec4 inner, glm::vec4 outer, glm::vec4 border,
              float borderWidth, float glowRadius, glm::vec4 glowColor) {
    glUseProgram(shapeProgram_);
    glUniform1f(su_.radius, radius);
    glUniform4fv(su_.colorA, 1, glm::value_ptr(inner));
    glUniform4fv(su_.colorB, 1, glm::value_ptr(outer));
    glUniform4fv(su_.border, 1, glm::value_ptr(border));
    glUniform1f(su_.borderWidth, borderWidth);
    glUniform4fv(su_.glowColor, 1, glm::value_ptr(glowColor));
    glUniform1f(su_.glowRadius, glowRadius);
    const float e = radius + glowRadius * 2.5f + 2.0f;
    shape(3, c, glm::vec2(e));
}

void Ui::glow(glm::vec2 c, float radius, glm::vec4 color) {
    if (color.a <= 0.0f || radius <= 0.5f) return;
    glUseProgram(shapeProgram_);
    glUniform1f(su_.radius, radius);
    glUniform4fv(su_.colorA, 1, glm::value_ptr(color));
    shape(2, c, glm::vec2(radius));
}

void Ui::line(glm::vec2 a, glm::vec2 b, float width, glm::vec4 color, float glowRadius) {
    if (color.a <= 0.0f) return;
    glUseProgram(shapeProgram_);
    const glm::vec2 c = (a + b) * 0.5f;
    const glm::vec2 la = a - c, lb = b - c;
    glUniform2fv(su_.lineA, 1, glm::value_ptr(la));
    glUniform2fv(su_.lineB, 1, glm::value_ptr(lb));
    glUniform1f(su_.thickness, width);
    glUniform4fv(su_.colorA, 1, glm::value_ptr(color));
    glUniform4fv(su_.glowColor, 1, glm::value_ptr(color));
    glUniform1f(su_.glowRadius, glowRadius);
    const glm::vec2 e = glm::abs(lb) + glm::vec2(width + glowRadius * 2.5f + 2.0f);
    shape(4, c, e);
}

void Ui::icon(Icon icon, glm::vec2 c, float size, glm::vec4 color, float glowRadius) {
    if (color.a <= 0.0f) return;
    glUseProgram(shapeProgram_);
    glUniform1f(su_.radius, size);
    glUniform4fv(su_.colorA, 1, glm::value_ptr(color));
    glUniform4fv(su_.glowColor, 1, glm::value_ptr(color));
    glUniform1f(su_.glowRadius, glowRadius);
    int kind = 5;
    switch (icon) {
        case Icon::ArrowUp: kind = 5; break;
        case Icon::Lock: kind = 6; break;
        case Icon::Check: kind = 7; break;
        case Icon::Cross: kind = 8; break;
        case Icon::Star: kind = 9; break;
        case Icon::Hand: kind = 10; break;
    }
    shape(kind, c, glm::vec2(size * 1.1f + glowRadius * 2.5f + 2.0f));
}

void Ui::veil(glm::vec4 top, glm::vec4 bottom) {
    glUseProgram(shapeProgram_);
    glUniform2fv(su_.halfSize, 1, glm::value_ptr(screen_ * 0.5f));
    glUniform4fv(su_.colorA, 1, glm::value_ptr(top));
    glUniform4fv(su_.colorB, 1, glm::value_ptr(bottom));
    shape(11, screen_ * 0.5f, screen_ * 0.5f);
}
