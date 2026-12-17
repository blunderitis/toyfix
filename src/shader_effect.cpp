#include <set>
#include "shader_effect.hpp"
#include "shader_source.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>

#include <fstream>
#include <iterator>
#include <limits>

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_PNM
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "image_texture.hpp"

namespace {
void sampling(ShaderChannel::Filter filter, bool repeat) {
    const GLint mag = filter == ShaderChannel::Filter::nearest ? GL_NEAREST : GL_LINEAR;
    const GLint min = filter == ShaderChannel::Filter::mipmap ? GL_LINEAR_MIPMAP_LINEAR : mag;
    const GLint wrap = repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
}


}

struct ShaderEffect::State {
    struct Input {
        GLint sampler = -1;
        GLint resolution = -1;
        ShaderChannel channel;
        bool declared = false;
        bool previousFrame = false;
        Texture image;
        std::string slot;
        std::map<fs::path,Texture> overrides;
    };
    struct Pass {
        GLuint program = 0;
        std::optional<Shaders::Transform> transform;
        GLint time, delta, rate, frame, resolution;
        std::array<Input, 4> inputs;
    };
    struct Buffer {
        std::array<Texture, 2> textures;
        std::array<GLuint, 2> targets{};
        int front = 0;
        bool mipmaps = false;
    };

    struct BufferSet {
        std::array<Buffer, 4> passes{};
        BufferSet() = default;
        BufferSet(const BufferSet&) = delete;
        BufferSet& operator=(const BufferSet&) = delete;
        ~BufferSet() {
            for (const auto& buffer : passes) {
                if (!buffer.targets[0]) continue;
                glDeleteFramebuffers(2, buffer.targets.data());
                for (const auto& texture : buffer.textures) glDeleteTextures(1, &texture.id);
            }
        }
    };

    const Shaders& gl;
    const ImageCatalog& catalog;
    GlBuffer fullscreen{gl};
    int width, height;
    const double& fps;
    double preparedFps = 0;
    std::array<Pass, 5> passes{};
    BufferSet buffers;
    GLuint black = 0;
    Texture sceneFrame;
    bool hasBuffers = false;
    PFNGLACTIVETEXTUREPROC active = glProc<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
    bool frameMipmaps = false;
    bool feedback = false;
    int prepared = -1;
    MaterialProperties preparedProperties;
    MaterialKeys preparedKeys;
    decltype(Material::placedValues) preparedValues;
    std::optional<RecordedMaterialDriver> preparedDriver;
    std::multimap<int,std::shared_ptr<const RecordedMaterialDriver>> preparedPlacements;

    MaterialProperties defaults;

    void discoverProperties() {
        std::set<std::string> incompatible;
        for (const auto& pass : passes) {
            if (!pass.program) continue;
            GLint count = 0, length = 0;
            gl.programStatus(pass.program, GL_ACTIVE_UNIFORMS, &count);
            gl.programStatus(pass.program, GL_ACTIVE_UNIFORM_MAX_LENGTH, &length);
            std::string buffer(std::max(1,length),'\0');
            for (GLint i=0;i<count;++i) {
                GLsizei written;
                GLint size;
                GLenum type;
                gl.activeUniform(pass.program,i,length,&written,&size,&type,buffer.data());
                std::string name(buffer.data(),written);
                if (name.rfind("toyfix",0)==0 || name=="iTime" || name=="iTimeDelta" || name=="iFrame" ||
                    name=="iFrameRate" || name=="iResolution" || name.rfind("iChannel",0)==0) continue;
                const int components = type==GL_FLOAT ? 1 : type==GL_FLOAT_VEC2 ? 2 :
                                       type==GL_FLOAT_VEC3 ? 3 : type==GL_FLOAT_VEC4 ? 4 : 0;
                if (size!=1 || !components || (defaults.count(name) && defaults.at(name).components!=components)) {
                    incompatible.insert(name);
                    continue;
                }
                auto& value = defaults[name];
                value.components = components;
                gl.getUniform(pass.program,gl.uniform(pass.program,name.c_str()),value.values.data());
            }
        }
        for (const auto& name : incompatible) defaults.erase(name);
    }

    void bindProperties(const Pass& pass, const MaterialProperties* properties) const {
        if (!properties) return;
        for (const auto& [name, value] : *properties) {
            const auto location = gl.uniform(pass.program, name.c_str());
            const auto& v = value.values;
            switch (value.components) {
            case 1: gl.setFloat(location, v[0]); break;
            case 2: gl.setVec2(location, v[0], v[1]); break;
            case 3: gl.setVec3(location, v[0], v[1], v[2]); break;
            case 4: gl.setVec4(location, v[0], v[1], v[2], v[3]); break;
            }
        }
    }

    State(const Shaders& gl, const Scene& scene)
        : gl(gl), catalog(scene.images), width(scene.width), height(scene.height), fps(scene.fps) {
        static const Vertex triangle[] = {
            {{-1,-1,0}, {}, {0,0}}, {{3,-1,0}, {}, {2,0}}, {{-1,3,0}, {}, {0,2}}
        };
        fullscreen.upload(triangle, sizeof(triangle), GL_STATIC_DRAW);
        gl.bindBuffer(GL_ARRAY_BUFFER, 0);
    }

    ~State() {
        for (const auto& pass : passes) {
            if (pass.program) gl.deleteProgram(pass.program);
            for (const auto& input : pass.inputs) {
                glDeleteTextures(1,&input.image.id);
                for (const auto& entry : input.overrides) glDeleteTextures(1,&entry.second.id);
            }
        }
        glDeleteTextures(1, &sceneFrame.id);
        glDeleteTextures(1, &black);
    }

    void load(const ShaderPasses& sources, bool postprocess) {
        bool hasSceneFrame = false;
        for (int i = 0; i < 5; ++i) {
            if (!sources[i]) continue;
            if (postprocess && i < 4)
                throw std::runtime_error("Postprocessing requires an Image-only shader");
            for (const auto& slot : sources[i]->channels) {
                if (!slot || !slot->sceneFrame) continue;
                if (!postprocess)
                    throw std::runtime_error("The frame input requires a postprocessing shader");
                if (hasSceneFrame || slot->flip)
                    throw std::runtime_error("Use one frame input with vflip=no");
                hasSceneFrame = true;
                if (slot->filter == ShaderChannel::Filter::mipmap) frameMipmaps = true;
            }
        }
        if (postprocess && !hasSceneFrame)
            throw std::runtime_error("Postprocessing requires an iChannel input declared as frame");
        active(GL_TEXTURE0);
        const unsigned char zero[4]{};
        glGenTextures(1, &black);
        glBindTexture(GL_TEXTURE_2D, black);
        sampling(ShaderChannel::Filter::nearest, false);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
        for (int i = 0; i < 5; ++i) {
            if (!sources[i]) continue;
            auto& pass = passes[i];
            try {
                pass.program = gl.program(sources[i]->source);
            } catch (const std::exception& error) {
                const std::string name = i == 4 ? "Image" : std::string("Buffer ") + char('A' + i);
                throw std::runtime_error(name + ": " + error.what());
            }
            pass.transform.emplace(gl, pass.program);
            pass.time = gl.uniform(pass.program, "iTime");
            pass.delta = gl.uniform(pass.program, "iTimeDelta");
            pass.rate = gl.uniform(pass.program, "iFrameRate");
            pass.frame = gl.uniform(pass.program, "iFrame");
            pass.resolution = gl.uniform(pass.program, "iResolution");
            for (int j = 0; j < 4; ++j) {
                auto& input = pass.inputs[j];
                const auto number = std::to_string(j);
                input.sampler = gl.uniform(pass.program, ("iChannel" + number).c_str());
                input.resolution = gl.uniform(pass.program, ("iChannelResolution[" + number + "]").c_str());
                const auto& source=sources[i]->channels[j];
                if (!postprocess && input.sampler>=0 && (!source || (source->buffer<0 && !source->sceneFrame))) {
                    input.slot="toyfixImage_"+(i==4 ? std::string("Image") : std::string("Buffer")+char('A'+i))+"_"+number;
                    defaults[input.slot]={1,{0},true};
                }
                if (!source) { input.channel.filter=ShaderChannel::Filter::linear; continue; }
                input.declared = true;
                input.channel = *source;
                const auto& channel = input.channel;
                const bool wantsMipmaps = channel.filter == ShaderChannel::Filter::mipmap;
                if (!channel.image.empty()) {
                    uploadImage(input.image,channel.image,channel.flip,false);
                    sampling(channel.filter,channel.repeat);
                    if (wantsMipmaps) {
                        glGenerateMipmap(GL_TEXTURE_2D);
                    }
                } else if (channel.buffer >= 0) {
                    if (input.sampler >= 0 && channel.filter != ShaderChannel::Filter::nearest &&
                        !SDL_GL_ExtensionSupported("GL_OES_texture_float_linear"))
                        throw std::runtime_error("Linear filtering of floating-point ToyFX buffers is unavailable");
                    input.previousFrame = channel.buffer >= i;
                    feedback |= input.previousFrame;
                    buffers.passes[channel.buffer].mipmaps |= wantsMipmaps;
                    for (int prior = 0; prior < j; ++prior) {
                        const auto& other = pass.inputs[prior].channel;
                        if (other.buffer == channel.buffer &&
                            (other.filter != channel.filter || other.repeat != channel.repeat))
                            throw std::runtime_error("Each buffer needs consistent sampling within a pass");
                    }
                }
            }
        }
        if (std::any_of(passes.begin(), passes.begin() + 4, [](const Pass& pass) { return pass.program != 0; })) {
            hasBuffers = true;
            allocatePasses(buffers.passes, width, height);
            clearBuffers();
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
    }

    void allocatePasses(std::array<Buffer, 4>& targets, int w, int h) const {
        try {
            for (size_t i = 0; i < targets.size(); ++i) {
                if (!passes[i].program) continue;
                targets[i].mipmaps = buffers.passes[i].mipmaps;
                allocate(targets[i], w, h);
            }
        } catch (...) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            throw;
        }
    }

    static void allocate(Buffer& buffer, int width, int height) {
        glGenFramebuffers(2, buffer.targets.data());
        for (int side = 0; side < 2; ++side) {
            auto& texture = buffer.textures[side];
            glGenTextures(1, &texture.id);
            texture.width = width;
            texture.height = height;
            glBindTexture(GL_TEXTURE_2D, texture.id);
            sampling(ShaderChannel::Filter::linear, false);
            // Buffer passes can store values outside [0,1] in intermediate passes.
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
            glBindFramebuffer(GL_FRAMEBUFFER, buffer.targets[side]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture.id, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError() != GL_NO_ERROR)
                throw std::runtime_error("OpenGL driver cannot create a floating-point shader buffer");
        }
    }

    void clearBuffers() {
        glClearColor(0, 0, 0, 0);
        for (auto& buffer : buffers.passes) {
            for (int side = 0; side < 2 && buffer.targets[side]; ++side) {
                glBindFramebuffer(GL_FRAMEBUFFER, buffer.targets[side]);
                glClear(GL_COLOR_BUFFER_BIT);
                if (buffer.mipmaps) {
                    glBindTexture(GL_TEXTURE_2D, buffer.textures[side].id);
                    glGenerateMipmap(GL_TEXTURE_2D);
                }
            }
            buffer.front = 0;
        }
        preparedFps = fps;
        prepared = -1;
    }

    const Texture& overrideTexture(Input& input,int id) {
        const auto& file=catalog.at(id);
        auto found=input.overrides.find(file);
        if (found!=input.overrides.end()) return found->second;
        Texture texture;
        uploadImage(texture,file,input.channel.flip,false);
        sampling(input.channel.filter,input.channel.repeat);
        if (input.channel.filter==ShaderChannel::Filter::mipmap) glGenerateMipmap(GL_TEXTURE_2D);
        return input.overrides.emplace(file,texture).first->second;
    }

    void bind(Pass& pass, int frameIndex, const Texture* captured = nullptr,
              const MaterialProperties* properties=nullptr) {
        gl.use(pass.program);
        gl.setFloat(pass.time, static_cast<float>(frameIndex / fps));
        gl.setFloat(pass.delta, static_cast<float>(1 / fps));
        gl.setFloat(pass.rate, static_cast<float>(fps));
        gl.setInt(pass.frame, frameIndex);
        gl.setVec3(pass.resolution, static_cast<float>(captured ? captured->width : width),
                   static_cast<float>(captured ? captured->height : height), 1);
        for (int j = 0; j < 4; ++j) {
            auto& input = pass.inputs[j];
            const auto& channel = input.channel;
            const Texture* texture = &input.image;
            if (channel.buffer >= 0) {
                const auto& buffer = buffers.passes[channel.buffer];
                texture = &buffer.textures[buffer.front];
            } else if (channel.sceneFrame && captured) texture = captured;
            static const Texture empty;
            if (properties && !input.slot.empty()) {
                const auto value=properties->find(input.slot);
                if (value!=properties->end()) {
                    float id=value->second.values[0];
                    validateImageId(catalog,id);
                    if (id<0) texture=&empty;
                    else if (id>0) {
                        active(GL_TEXTURE0+j);
                        texture=&overrideTexture(input,static_cast<int>(id));
                    }
                }
            }
            if (input.sampler >= 0) {
                active(GL_TEXTURE0 + j);
                glBindTexture(GL_TEXTURE_2D, texture->id ? texture->id : black);
                if (channel.buffer >= 0 || channel.sceneFrame) sampling(channel.filter, channel.repeat);
                gl.setInt(input.sampler, j);
            }
            gl.setVec3(input.resolution, static_cast<float>(texture->width),
                       static_cast<float>(texture->height), texture->id ? 1.0f : 0.0f);
        }
        active(GL_TEXTURE0);
    }

    void renderBuffers(int frame, const MaterialProperties* properties) {
        fullscreen.bind();
        gl.layout(sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, normal)),
                  reinterpret_cast<const void*>(offsetof(Vertex, uv)));
        for (int i = 0; i < 4; ++i) {
            auto& pass = passes[i];
            if (!pass.program) continue;
            auto& buffer = buffers.passes[i];
            const int back = 1 - buffer.front;
            glBindFramebuffer(GL_FRAMEBUFFER, buffer.targets[back]);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            bind(pass, frame,nullptr,properties);
            bindProperties(pass, properties);
            pass.transform->set(gl, identityMatrix.data(), identityMatrix.data());
            glDrawArrays(GL_TRIANGLES, 0, 3);
            buffer.front = back;
            if (buffer.mipmaps) {
                glBindTexture(GL_TEXTURE_2D, buffer.textures[back].id);
                glGenerateMipmap(GL_TEXTURE_2D);
            }
        }
    }

    void prepare(int frame, const Material* material) {
        if (!hasBuffers) return;
        // A rate change alters shader time even when the playhead stays put.
        if (preparedFps != fps) clearBuffers();
        if (material && (material->properties != preparedProperties || material->keys != preparedKeys ||
                         material->placedValues != preparedValues || material->placedDrivers != preparedPlacements || !(material->recordedDriver == preparedDriver))) {
            clearBuffers();
            preparedProperties = material->properties;
            preparedKeys = material->keys;
            preparedValues = material->placedValues;
            preparedPlacements = material->placedDrivers;
            preparedDriver = material->recordedDriver;
        }
        if (prepared == frame) return;
        if (feedback && frame < prepared) clearBuffers();
        glDisable(GL_DEPTH_TEST);
        glViewport(0, 0, width, height);
        const int first = feedback ? prepared + 1 : frame;
        for (int index = first; index <= frame; ++index) {
            if (material) {
                const auto properties = material->sampleForSceneFrame(index);
                renderBuffers(index, &properties);
            } else renderBuffers(index, nullptr);
        }
        gl.clearLayout();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.use(0);
        glEnable(GL_DEPTH_TEST);
        prepared = frame;
    }
};

ShaderEffect::ShaderEffect(const Shaders& gl, const Scene& scene, const fs::path& path,
                           bool postprocess)
    : state(std::make_unique<State>(gl, scene)) {
    state->load(loadShader(path), postprocess);
    state->discoverProperties();
}

ShaderEffect::~ShaderEffect() = default;

void ShaderEffect::resizeMovieBuffers(const Scene& scene, int width, int height) {
    // Undo entries share shader programs. Stage only new render targets, so
    // history never pins a separate set of full-size GPU buffers per edit.
    std::map<State*, State::BufferSet> next;
    auto stage = [&](const std::shared_ptr<ShaderEffect>& effect) {
        if (!effect) return;
        auto& state = *effect->state;
        auto [it, added] = next.try_emplace(&state);
        if (added && state.hasBuffers) state.allocatePasses(it->second.passes, width, height);
    };
    for (const auto& object : scene.objects) stage(object.shader);
    for (const auto& entry : scene.materials) stage(entry.second.shader);
    for (auto& [state, replacement] : next) {
        state->width = width;
        state->height = height;
        if (!state->hasBuffers) continue;
        state->buffers.passes.swap(replacement.passes);
        state->clearBuffers();
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// Inspect the linked program, including implicit image slots. The shader
// file on disk may have changed since the successful assignment.
std::vector<ShaderEffect::PassInfo> ShaderEffect::passInfo() const {
    std::vector<PassInfo> result;
    for (size_t i = 0; i < state->passes.size(); ++i) {
        const auto& pass = state->passes[i];
        if (!pass.program) continue;
        PassInfo info{i == 4 ? "Image" : std::string("Buffer ") + char('A' + i), {}};
        for (size_t j = 0; j < pass.inputs.size(); ++j) {
            const auto& input = pass.inputs[j];
            if (input.declared || !input.slot.empty())
                info.channels.push_back({int(j), input.channel, input.slot, input.previousFrame});
        }
        result.push_back(std::move(info));
    }
    return result;
}

bool ShaderEffect::usesFeedback() const { return state->feedback; }
bool ShaderEffect::hasBufferPasses() const {
    return std::any_of(state->passes.begin(), state->passes.begin() + 4,
                       [](const auto& pass) { return pass.program != 0; });
}
void ShaderEffect::prepare(int frame, const Material* material) { state->prepare(frame, material); }
int ShaderEffect::propertyComponents(const std::string& name) const { const auto it=state->defaults.find(name);
    return it==state->defaults.end() ? 0 : it->second.components; }
const MaterialProperties& ShaderEffect::defaults() const { return state->defaults; }
void ShaderEffect::bindImage(int frame, const Matrix& view, const Matrix& projection,
                             const MaterialProperties* properties) const {
    auto& pass = state->passes[4];
    state->bind(pass,frame,nullptr,properties);
    state->bindProperties(pass, properties);
    pass.transform->set(state->gl, view.data(), projection.data());
}

void ShaderEffect::applyPostprocess(int frame, int x, int y, int width, int height) {
    auto& captured = state->sceneFrame;
    state->active(GL_TEXTURE0);
    if (!captured.id) glGenTextures(1, &captured.id);
    glBindTexture(GL_TEXTURE_2D, captured.id);
    if (captured.width != width || captured.height != height) {
        glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, x, y, width, height, 0);
        captured.width = width;
        captured.height = height;
    } else {
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, width, height);
    }
    if (state->frameMipmaps) glGenerateMipmap(GL_TEXTURE_2D);
    auto& pass = state->passes[4];
    state->bind(pass, frame, &captured);
    pass.transform->set(state->gl, identityMatrix.data(), identityMatrix.data());
    state->fullscreen.bind();
    state->gl.layout(sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, normal)),
                     reinterpret_cast<const void*>(offsetof(Vertex, uv)));
    glDisable(GL_DEPTH_TEST);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEnable(GL_DEPTH_TEST);
    state->gl.clearLayout();
    state->gl.use(0);
}
