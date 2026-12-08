// Small OpenGL helpers shared by the renderer modules.
#pragma once

#include <glad/glad.h>

#include <string>
#include <unordered_map>

namespace gfx {

GLuint compileShader(GLenum type, const char* src);
// Compiles and links a program; errors are printed and counted.
GLuint makeProgram(const std::string& vs, const std::string& fs);
// Number of shader compile/link failures so far (0 means every shader is fine).
int shaderErrorCount();

// Program with a uniform-location cache.
struct Prog {
    GLuint id = 0;
    std::unordered_map<std::string, GLint> cache;
    GLint operator()(const char* name) {
        auto it = cache.find(name);
        if (it != cache.end()) return it->second;
        const GLint l = glGetUniformLocation(id, name);
        cache.emplace(name, l);
        return l;
    }
    void destroy() {
        if (id) glDeleteProgram(id);
        id = 0;
        cache.clear();
    }
};

// Premultiplied-alpha "over" blending: shaders output rgb*a, a. Writing
// alpha 0 with non-zero rgb gives pure additive light in the same pass.
inline void blendPremultiplied() {
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

}  // namespace gfx
