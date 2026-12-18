#pragma once

#include <SDL3/SDL.h>
#include <GLES3/gl3.h>

#include <algorithm>
#include <stdexcept>
#include <string>

template<class T>
T glProc(const char* name) {
    auto proc = SDL_GL_GetProcAddress(name);
    if (!proc) throw std::runtime_error(std::string("Missing OpenGL function: ") + name);
    return reinterpret_cast<T>(proc);
}

struct Shaders {
    PFNGLCREATESHADERPROC createShader = glProc<PFNGLCREATESHADERPROC>("glCreateShader");
    PFNGLSHADERSOURCEPROC source = glProc<PFNGLSHADERSOURCEPROC>("glShaderSource");
    PFNGLCOMPILESHADERPROC compile = glProc<PFNGLCOMPILESHADERPROC>("glCompileShader");
    PFNGLGETSHADERIVPROC shaderStatus = glProc<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    PFNGLGETSHADERINFOLOGPROC shaderLog = glProc<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    PFNGLDELETESHADERPROC deleteShader = glProc<PFNGLDELETESHADERPROC>("glDeleteShader");
    PFNGLCREATEPROGRAMPROC createProgram = glProc<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    PFNGLATTACHSHADERPROC attach = glProc<PFNGLATTACHSHADERPROC>("glAttachShader");
    PFNGLLINKPROGRAMPROC link = glProc<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    PFNGLGETPROGRAMIVPROC programStatus = glProc<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    PFNGLGETPROGRAMINFOLOGPROC programLog = glProc<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    PFNGLDELETEPROGRAMPROC deleteProgram = glProc<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    PFNGLUSEPROGRAMPROC use = glProc<PFNGLUSEPROGRAMPROC>("glUseProgram");
    PFNGLGETUNIFORMLOCATIONPROC uniform = glProc<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    PFNGLUNIFORM1FPROC setFloat = glProc<PFNGLUNIFORM1FPROC>("glUniform1f");
    PFNGLGETUNIFORMFVPROC getUniform = glProc<PFNGLGETUNIFORMFVPROC>("glGetUniformfv");
    PFNGLGETACTIVEUNIFORMPROC activeUniform = glProc<PFNGLGETACTIVEUNIFORMPROC>("glGetActiveUniform");
    PFNGLUNIFORM2FPROC setVec2 = glProc<PFNGLUNIFORM2FPROC>("glUniform2f");
    PFNGLUNIFORM3FPROC setVec3 = glProc<PFNGLUNIFORM3FPROC>("glUniform3f");
    PFNGLUNIFORM1IPROC setInt = glProc<PFNGLUNIFORM1IPROC>("glUniform1i");

    PFNGLUNIFORM4FPROC setVec4 = glProc<PFNGLUNIFORM4FPROC>("glUniform4f");
    PFNGLUNIFORMMATRIX4FVPROC setMatrix = glProc<PFNGLUNIFORMMATRIX4FVPROC>("glUniformMatrix4fv");
    PFNGLBINDATTRIBLOCATIONPROC bindAttribute = glProc<PFNGLBINDATTRIBLOCATIONPROC>("glBindAttribLocation");
    PFNGLGENBUFFERSPROC genBuffers = glProc<PFNGLGENBUFFERSPROC>("glGenBuffers");
    PFNGLDELETEBUFFERSPROC deleteBuffers = glProc<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    PFNGLBINDBUFFERPROC bindBuffer = glProc<PFNGLBINDBUFFERPROC>("glBindBuffer");
    PFNGLBUFFERDATAPROC bufferData = glProc<PFNGLBUFFERDATAPROC>("glBufferData");
    PFNGLVERTEXATTRIBPOINTERPROC attribute = glProc<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    PFNGLENABLEVERTEXATTRIBARRAYPROC enableAttribute = glProc<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    PFNGLDISABLEVERTEXATTRIBARRAYPROC disableAttribute = glProc<PFNGLDISABLEVERTEXATTRIBARRAYPROC>("glDisableVertexAttribArray");

    void layout(GLsizei stride, const void* normal, const void* uv) const {
        attribute(0, 3, GL_FLOAT, GL_FALSE, stride, nullptr);
        attribute(1, 3, GL_FLOAT, GL_FALSE, stride, normal);
        attribute(2, 2, GL_FLOAT, GL_FALSE, stride, uv);
        for (GLuint i = 0; i < 3; ++i) enableAttribute(i);
    }

    void clearLayout() const {
        for (GLuint i = 0; i < 3; ++i) disableAttribute(i);
        bindBuffer(GL_ARRAY_BUFFER, 0);
    }

    GLuint stage(GLenum type, const char* code) const {
        const GLuint shader = createShader(type);
        source(shader, 1, &code, nullptr);
        compile(shader);
        GLint ok, size;
        shaderStatus(shader, GL_COMPILE_STATUS, &ok);
        if (ok) return shader;
        shaderStatus(shader, GL_INFO_LOG_LENGTH, &size);
        std::string log(std::max(1, size), '\0');
        shaderLog(shader, size, nullptr, log.data());
        deleteShader(shader);
        throw std::runtime_error(log.c_str());
    }

    struct Transform {
        GLint toyfixModelView, toyfixProjection;
        Transform(const Shaders& gl, GLuint program)
            : toyfixModelView(gl.uniform(program, "toyfixModelView")), toyfixProjection(gl.uniform(program, "toyfixProjection")) {}
        void set(const Shaders& gl, const float* view, const float* project) const {
            gl.setMatrix(toyfixModelView, 1, GL_FALSE, view);
            gl.setMatrix(toyfixProjection, 1, GL_FALSE, project);
        }
    };

    GLuint program(const std::string& fragment, bool editorMarks = false) const {
        static const char vertex[] = R"GLSL(#version 300 es
precision highp float;
#ifdef TOYFIX_EDITOR_MARKS
uniform float toyfixPointSize;
uniform vec2 toyfixOutlineStep;
#endif
in vec3 position;
in vec3 normal;
in vec2 uv;
uniform mat4 toyfixModelView;
uniform mat4 toyfixProjection;
out vec2 meshUV;
out vec3 eyePosition;
out vec3 eyeNormal;
void main() {
    vec4 eye = toyfixModelView * vec4(position, 1.0);
    eyePosition = eye.xyz;
    vec3 a = toyfixModelView[0].xyz;
    vec3 b = toyfixModelView[1].xyz;
    vec3 c = toyfixModelView[2].xyz;
    vec3 cofactor = cross(b, c);
    eyeNormal = mat3(cofactor, cross(c, a), cross(a, b)) * normal;
    if (dot(a, cofactor) < 0.0) eyeNormal = -eyeNormal;
    meshUV = uv;
    gl_Position = toyfixProjection * eye;
#ifdef TOYFIX_EDITOR_MARKS
    gl_PointSize = toyfixPointSize;
    const vec2 ring[8] = vec2[8](vec2(1,0),vec2(.707,.707),vec2(0,1),vec2(-.707,.707),
                                vec2(-1,0),vec2(-.707,-.707),vec2(0,-1),vec2(.707,-.707));
    gl_Position.xy += ring[gl_InstanceID % 8] * toyfixOutlineStep * gl_Position.w;
#endif
}
)GLSL";
        std::string source(vertex);
        if (editorMarks) source.insert(source.find('\n') + 1, "#define TOYFIX_EDITOR_MARKS\n");
        return linkProgram(source.c_str(),fragment.c_str());
    }

    GLuint linkProgram(const char* vertexSource, const char* fragmentSource) const {
        const GLuint fs = stage(GL_FRAGMENT_SHADER, fragmentSource);
        GLuint vs;
        try { vs = stage(GL_VERTEX_SHADER, vertexSource); }
        catch (...) { deleteShader(fs); throw; }
        const GLuint result = createProgram();
        attach(result, vs);
        attach(result, fs);
        bindAttribute(result, 0, "position");
        bindAttribute(result, 1, "normal");
        bindAttribute(result, 2, "uv");
        link(result);
        deleteShader(vs);
        deleteShader(fs);
        GLint ok, size;
        programStatus(result, GL_LINK_STATUS, &ok);
        if (ok) return result;
        programStatus(result, GL_INFO_LOG_LENGTH, &size);
        std::string log(std::max(1, size), '\0');
        programLog(result, size, nullptr, log.data());
        deleteProgram(result);
        throw std::runtime_error(log.c_str());
    }
};


struct GlBuffer {
    const Shaders& gl;
    GLuint id = 0;
    explicit GlBuffer(const Shaders& gl) : gl(gl) { gl.genBuffers(1, &id); }
    ~GlBuffer() { gl.deleteBuffers(1, &id); }
    GlBuffer(const GlBuffer&) = delete;
    GlBuffer& operator=(const GlBuffer&) = delete;

    void upload(const void* data, GLsizeiptr size, GLenum usage) const {
        bind();
        gl.bufferData(GL_ARRAY_BUFFER, size, data, usage);
    }

    void bind() const { gl.bindBuffer(GL_ARRAY_BUFFER, id); }
};
