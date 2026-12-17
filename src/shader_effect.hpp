#pragma once

#include "gl_shaders.hpp"
#include "shader_source.hpp"

class ShaderEffect {
public:
    ShaderEffect(const Shaders& gl, const Scene& scene, const fs::path& path, bool postprocess = false);
    ~ShaderEffect();
    static void resizeMovieBuffers(const Scene& scene, int width, int height);
    void prepare(int frame, const Material* material = nullptr);
    const MaterialProperties& defaults() const;
    int propertyComponents(const std::string& name) const;
    bool usesFeedback() const;
    bool hasBufferPasses() const;
    struct ChannelInfo {
        int index;
        ShaderChannel source;
        std::string slot;
        bool previousFrame;
    };
    struct PassInfo {
        std::string name;
        std::vector<ChannelInfo> channels;
    };
    std::vector<PassInfo> passInfo() const;
    void applyPostprocess(int frame, int x, int y, int width, int height);
    void bindImage(int frame, const Matrix& view, const Matrix& projection,
                   const MaterialProperties* properties = nullptr) const;

private:
    struct State;
    std::unique_ptr<State> state;
};
