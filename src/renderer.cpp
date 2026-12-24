#include "spline.hpp"
#include "renderer.hpp"
#include <bitgui/canvas.hpp>
#include "skin.hpp"
#include "viewport_camera.hpp"

#include "image_texture.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <stdexcept>

namespace {
// Intersect the XZ plane with the whole view, without a distant edge or a
// camera-dependent mesh. In homogeneous space both depth and XZW interpolate
// linearly across the screen, including for orthographic views.
constexpr char gridVertex[] = R"GLSL(#version 300 es
precision highp float;
uniform mat4 clipFromGrid;
out vec3 plane;
out float depth;
void main() {
    vec2 corner = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    gl_Position = vec4(corner,0,1);
    mat4 unproject = inverse(clipFromGrid);
    vec4 nearPoint = unproject * vec4(corner,-1,1);
    vec4 span = 2.0 * unproject[2];
    depth = abs(span.y) > 1e-10 ? -nearPoint.y / span.y : -1.0;
    plane = (nearPoint + depth * span).xzw;
}
)GLSL";

constexpr char gridFragment[] = R"GLSL(#version 300 es
precision highp float;
in vec3 plane;
in float depth;
uniform vec2 halfExtent;
uniform float spacing;
out vec4 pixel;

float lines(vec2 p, vec2 footprint, float stepSize) {
    vec2 distance = abs(fract(p / stepSize + 0.5) - 0.5) * stepSize / footprint;
    return 1.0 - smoothstep(0.0,1.05,min(distance.x,distance.y));
}
float visibility(float unitsPerPixel, float stepSize) {
    // Both families of lines must fade together as their spacing shrinks.
    return 1.0 - smoothstep(0.08,0.22,unitsPerPixel / stepSize);
}
void main() {
    vec2 p = plane.xy / max(plane.z,1e-8);
    vec2 dx = dFdx(p), dy = dFdy(p);
    vec2 footprint = max(abs(dx) + abs(dy),vec2(1e-7));
    // Measure the whole pixel on the plane, independent of the grid's yaw.
    float unitsPerPixel = sqrt(dot(dx,dx) + dot(dy,dy));
    if (depth < 0.0 || depth >= 1.0 || plane.z <= 0.0) discard;
    vec2 edge = (halfExtent - abs(p)) / footprint;
    bool bounded = halfExtent.x > 0.0;
    if (bounded && min(edge.x,edge.y) < -1.0) discard;
    float fine = lines(p,footprint,spacing) * visibility(unitsPerPixel,spacing);
    float alpha = max(0.22 * fine, 0.45 * lines(p,footprint,1.0));
    vec3 color = vec3(0.42,0.50,0.60);
    vec2 axis = abs(p) / footprint;
    float strength = 1.0 - smoothstep(0.1,1.3,min(axis.x,axis.y));
    color = mix(color,axis.x < axis.y ? vec3(0.29,0.53,0.89) : vec3(0.87,0.33,0.31),strength);
    alpha = max(alpha,0.73 * strength) * visibility(unitsPerPixel,1.0);
    if (bounded) {
        float border = min(edge.x,edge.y);
        alpha = max(alpha,0.86 * (1.0 - smoothstep(0.5,1.6,border))) * smoothstep(-1.0,0.1,border);
    }
    pixel = vec4(color,alpha);
    // Let coplanar floors win the depth test, even with depth quantization.
    gl_FragDepth = min(1.0,depth + 0.000002);
}
)GLSL";

constexpr char phongSource[] = R"GLSL(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
out vec4 pixel;
uniform sampler2D baseTexture;
uniform int textured;
uniform sampler2D normalTexture, specularTexture, opacityTexture;
uniform int hasNormal, hasSpecular, hasOpacity, pickPass;
uniform vec4 drawColor;
uniform float shininess;
uniform int lightCount;
uniform vec4 lightPosition[TOYFIX_LIGHTS];
uniform vec4 lightDirection[TOYFIX_LIGHTS];
uniform vec3 lightColor[TOYFIX_LIGHTS];
uniform vec3 lightRight[TOYFIX_LIGHTS];
uniform vec3 lightUp[TOYFIX_LIGHTS];
uniform mat4 toyfixProjection;
in vec2 meshUV;
in vec3 eyePosition;
in vec3 eyeNormal;
vec3 illuminate(vec3 normal, vec3 view, vec3 light, vec3 base) {
    float diffuse = max(dot(normal, light), 0.0);
    float specular = diffuse > 0.0
        ? pow(max(dot(reflect(-light, normal), view), 0.0), shininess) : 0.0;
    float strength = hasSpecular != 0 ? texture(specularTexture,meshUV).r : 1.0;
    return base * 0.75 * diffuse + 0.25 * strength * specular;
}
void main() {
    vec3 normal = normalize(eyeNormal);
    if (hasOpacity != 0 && texture(opacityTexture,meshUV).r < 0.5) discard;
    if (pickPass == 2) {
        uint z = uint(round(gl_FragCoord.z * 16777215.0));
        pixel = vec4(vec3(uvec3(z >> 16, (z >> 8) & 255u, z & 255u)) / 255.0, 1.0);
        return;
    }
    if (pickPass != 0) { pixel = drawColor; return; }
    if (hasNormal != 0) {
        vec3 dx = dFdx(eyePosition), dy = dFdy(eyePosition);
        vec2 u = dFdx(meshUV), v = dFdy(meshUV);
        float det = u.x*v.y-u.y*v.x;
        vec3 tangent = (dx*v.y-dy*u.y)*sign(det);
        tangent -= normal*dot(normal,tangent);
        if (abs(det)>1e-12 && dot(tangent,tangent)>1e-16) {
            tangent = normalize(tangent);
            vec3 bitangent = cross(normal,tangent);
            bitangent *= sign(dot(bitangent,(dy*u.x-dx*v.x)*sign(det)));
            vec3 mapped = texture(normalTexture,meshUV).rgb*2.0-1.0;
            normal = normalize(mat3(tangent,bitangent,normal)*mapped);
        }
    }
    if (!gl_FrontFacing) normal = -normal;
    vec3 view = toyfixProjection[3][3] == 1.0
        ? vec3(0.0, 0.0, 1.0) : normalize(-eyePosition);
    vec3 base = drawColor.rgb;
    if (textured != 0) base *= texture(baseTexture, meshUV).rgb;
    vec3 color = base * 0.20;
    if (lightCount == 0) color += illuminate(normal, view, normalize(vec3(-0.35, 0.55, 1.0)), base);
    for (int i = 0; i < TOYFIX_LIGHTS; ++i) {
        if (i >= lightCount) break;
        float kind = lightPosition[i].w;
        vec3 direction = lightDirection[i].xyz;
        if (kind == 1.0) {
            color += lightColor[i] * illuminate(normal, view, -direction, base);
        } else {
            int samples = kind == 3.0 ? 4 : 1;
            for (int j = 0; j < 4; ++j) {
                if (j >= samples) break;
                vec3 p = lightPosition[i].xyz;
                if (kind == 3.0) {
                    p += (j < 2 ? -1.0 : 1.0) * lightRight[i];
                    p += (j == 0 || j == 2 ? -1.0 : 1.0) * lightUp[i];
                }
                vec3 offset = p - eyePosition;
                float squaredDistance = dot(offset, offset);
                vec3 light = offset * inversesqrt(max(squaredDistance, 0.00001));
                float weight = 1.0 / (1.0 + squaredDistance);
                if (kind == 2.0) {
                    float edge = lightDirection[i].w;
                    weight *= smoothstep(edge, mix(edge, 1.0, 0.15), dot(-light, direction));
                }
                if (kind == 3.0) weight *= max(dot(-light, direction), 0.0) * 0.25;
                color += weight * lightColor[i] * illuminate(normal, view, light, base);
            }
        }
    }
    pixel = vec4(color, 1.0);
}
)GLSL";

constexpr char flatSource[] = R"GLSL(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
out vec4 pixel;
uniform vec4 drawColor;
void main() { pixel = drawColor; }
)GLSL";

constexpr char focusSource[] = R"GLSL(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
out vec4 pixel;
in vec3 eyeNormal;
void main() {
    vec3 n = normalize(eyeNormal);
    float shade = 0.45 + 0.55 * max(dot(n, normalize(vec3(-.4, .65, 1.0))), 0.0);
    pixel = vec4(vec3(.76, .52, 1.0) * shade, .62);
}
)GLSL";

GLuint loadTexture(const fs::path& path) {
    Texture image;
    uploadImage(image,path,true,true);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    return image.id;
}

float gizmoPixels(Viewport view) {
    return .1f * std::min(view.width, view.height);
}

void drawAxes(const Shaders& gl, const GlBuffer& buffer, GLuint program,
                   const Matrix& view, int width, int height, float cx, float cy, float arm) {
    constexpr float colors[3][3] = {{1, .29f, .31f}, {.32f, .88f, .38f}, {.34f, .61f, 1}};
    constexpr float letters[3][8] = {
        {-2,-3, 2,3, -2,3, 2,-3},
        {-2,3, 0,0, 2,3, 0,0},
        {-2,3, 2,3, -2,-3, 2,-3}
    };
    std::array<int, 3> order{0, 1, 2};
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return view[4*a+2] < view[4*b+2];
    });
    glDisable(GL_DEPTH_TEST);
    glViewport(0, 0, width, height);
    gl.use(program);
    Matrix projection = identityMatrix;
    projection[0] = 2.0f / width;
    projection[5] = 2.0f / height;
    projection[12] = projection[13] = -1;
    Shaders::Transform(gl, program).set(gl, identityMatrix.data(), projection.data());
    const GLint color = gl.uniform(program, "drawColor");
    auto draw = [&](GLenum mode, const auto& points) {
        buffer.upload(points.data(), sizeof(points), GL_STREAM_DRAW);
        gl.attribute(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        gl.enableAttribute(0);
        glDrawArrays(mode, 0, static_cast<GLsizei>(points.size() / 2));
    };
    glLineWidth(2);
    gl.setFloat(gl.uniform(program, "toyfixPointSize"), 5);
    for (int axis : order) {
        const float dx = view[4*axis], dy = view[4*axis+1];
        const float x = cx + arm * dx, y = cy + arm * dy;
        gl.setVec4(color, colors[axis][0], colors[axis][1], colors[axis][2], 1);
        draw(GL_LINES, std::array<float, 4>{cx, cy, x, y});
        draw(GL_POINTS, std::array<float, 2>{x, y});
        const bool endOn = std::hypot(dx, dy) < .1f;
        const float lx = endOn ? x + 8 : x + 10 * dx;
        const float ly = endOn ? y + 8 : y + 10 * dy;
        std::array<float, 12> glyph{};
        for (int i = 0; i < 8; i += 2) {
            glyph[i] = lx + letters[axis][i];
            glyph[i + 1] = ly + letters[axis][i + 1];
        }
        if (axis == 0) {
            draw(GL_LINES, std::array<float, 8>{glyph[0], glyph[1], glyph[2], glyph[3],
                                               glyph[4], glyph[5], glyph[6], glyph[7]});
        } else {
            glyph[8] = axis == 1 ? lx : lx + 2;
            glyph[9] = axis == 1 ? ly : ly + 3;
            glyph[10] = axis == 1 ? lx : lx - 2;
            glyph[11] = ly - 3;
            draw(GL_LINES, glyph);
        }
    }
    glLineWidth(1);
    gl.setFloat(gl.uniform(program, "toyfixPointSize"), 1);
    gl.clearLayout();
    glEnable(GL_DEPTH_TEST);
}

int sceneLightLimit() {
    GLint vectors = 0;
    glGetIntegerv(GL_MAX_FRAGMENT_UNIFORM_VECTORS, &vectors);
    return std::clamp((vectors - 12) / 5, 1, maxSceneLights);
}

GLuint compilePhong(const Shaders& gl, int lights) {
    std::string source(phongSource);
    source.insert(source.find('\n') + 1, "#define TOYFIX_LIGHTS " + std::to_string(lights) + "\n");
    return gl.program(source);
}
} // namespace

Renderer::Renderer(Scene loaded)
    : gridProgram(gl.linkProgram(gridVertex,gridFragment)),
      focusProgram(gl.program(focusSource)), focusTransform(gl, focusProgram),
      flat(gl.program(flatSource, true)), flatTransform(gl, flat), flatColor(gl.uniform(flat, "drawColor")),
      supportedLights(sceneLightLimit()), phong(compilePhong(gl, supportedLights)), phongTransform(gl, phong),
      phongColor(gl.uniform(phong, "drawColor")),
      gloss(gl.uniform(phong, "shininess")), lightCount(gl.uniform(phong, "lightCount")),
      scene(std::move(loaded)) {
    if (std::count_if(scene.objects.begin(), scene.objects.end(),
                     [](const Object& node) { return node.light.has_value(); }) > supportedLights)
        throw std::runtime_error("This OpenGL driver supports " + std::to_string(supportedLights) +
                                 " scene lights");
    glEnable(GL_DEPTH_TEST);
    constexpr const char* samplers[]{"baseTexture","normalTexture","specularTexture","opacityTexture"};
    constexpr const char* enabled[]{"textured","hasNormal","hasSpecular","hasOpacity"};
    gl.use(phong);
    pickPass = gl.uniform(phong,"pickPass");
    for (int i=0;i<4;++i) {
        mapEnabled[i]=gl.uniform(phong,enabled[i]);
        gl.setInt(gl.uniform(phong,samplers[i]),i);
    }
    for (const auto& [id,path] : scene.images) prepareTexture(path);
    glDisable(GL_DITHER);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    std::vector<MeshPoint> sphere;
    constexpr float pi = 3.141592654f;
    auto point = [&](int ring, int side) -> MeshPoint {
        const float theta = pi * ring / sphereRings;
        const float phi = 2 * pi * side / sphereSides;
        return {std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)};
    };
    for (int ring = 0; ring < sphereRings; ++ring)
        for (int side = 0; side < sphereSides; ++side) {
            const auto a = point(ring, side), b = point(ring + 1, side);
            const auto c = point(ring + 1, side + 1), d = point(ring, side + 1);
            sphere.insert(sphere.end(), {a, c, b, a, d, c});
        }
    focusSphere.upload(sphere.data(), sphere.size() * sizeof(MeshPoint), GL_STATIC_DRAW);
    gl.bindBuffer(GL_ARRAY_BUFFER, 0);
    for (auto& object : scene.objects) prepareMesh(object);
    for (auto& entry : scene.materials) {
        auto& material = entry.second;
        if (!material.shaderPath.empty()) {
            material.shader = loadEffect(material.shaderPath);
            const auto& defaults = material.shader->defaults();
            material.properties.insert(defaults.begin(),defaults.end());
        }
        for (const auto& [name, value] : material.properties) {
            const int count = material.propertyComponents(name);
            if (count != value.components)
                throw std::runtime_error("Material property type mismatch: " + name);
        }
    }
}

Renderer::~Renderer() {
    for (const auto& entry : textures) glDeleteTextures(1, &entry.second);
    gl.deleteProgram(phong);
    gl.deleteProgram(flat);
    gl.deleteProgram(focusProgram);
    gl.deleteProgram(gridProgram);
}

GLuint Renderer::prepareTexture(const fs::path& path) {
    auto found = textures.find(path);
    if (found != textures.end()) return found->second;
    return textures.emplace(path,loadTexture(path)).first->second;
}

void Renderer::relocateTextures(const std::map<fs::path,fs::path>& paths) {
    // Packing changes filenames, but the live scene still uses the same pixels.
    for (const auto& [source,destination] : paths) {
        auto texture = textures.extract(source);
        if (texture.empty()) continue;
        texture.key() = destination;
        textures.insert(std::move(texture));
    }
}

void Renderer::prepareMesh(Object& object) {
    const auto smooth = object.smoothShading.value_or(false) ? averagedNormals(object) :
                                                           NormalContributions{};
    for (auto& batch : object.batches) {
        if (!batch.vertices.empty()) {
            const bool needsTriangles = !batch.faceSizes.empty() || object.smoothShading.has_value();
            const auto triangles = needsTriangles ? triangulate(batch, object.smoothShading, smooth) :
                                                   std::vector<Vertex>{};
            const auto& renderVertices = needsTriangles ? triangles : batch.vertices;
            batch.drawCount = renderVertices.size();
            if (object.skin) batch.skinVertices = std::make_shared<const std::vector<Vertex>>(renderVertices);
            batch.gpuVertices = std::make_shared<GlBuffer>(gl);
            batch.gpuVertices->upload(renderVertices.data(), renderVertices.size() * sizeof(Vertex),
                                      GL_STATIC_DRAW);
            gl.bindBuffer(GL_ARRAY_BUFFER, 0);
        }
        if (batch.texturePath.empty()) continue;
        batch.texture = prepareTexture(batch.texturePath);
    }
}

void Renderer::assign(Object& object, fs::path path) const {
    auto next = path.empty() ? nullptr : std::make_shared<ShaderEffect>(gl, scene, path);
    object.shaderPath = std::move(path);
    object.shader = std::move(next);
}

std::shared_ptr<ShaderEffect> Renderer::loadEffect(const fs::path& path) const {
    return std::make_shared<ShaderEffect>(gl, scene, path);
}

void Renderer::setPostprocess(const fs::path& path) {
    postprocess = path.empty() ? nullptr : std::make_unique<ShaderEffect>(gl, scene, path, true);
}

void Renderer::setLights(const std::vector<Matrix>& poses, const Matrix& view, int selected, const Light* lightPreview) const {
    gl.use(phong);
    int count = 0;
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        if (!scene.objects[i].light) continue;
        const auto& light = lightPreview && int(i) == selected ? *lightPreview : *scene.objects[i].light;
        const auto eye = compose(view, poses[i]);
        auto location = [&](const char* name) {
            return gl.uniform(phong, (std::string(name) + "[" + std::to_string(count) + "]").c_str());
        };
        const auto length = std::max(.00001f, std::hypot(eye[8], eye[9], eye[10]));
        gl.setVec4(location("lightPosition"), eye[12], eye[13], eye[14], static_cast<int>(light.kind));
        gl.setVec4(location("lightDirection"), -eye[8]/length, -eye[9]/length, -eye[10]/length,
                   std::cos(light.spotDegrees * .00872664626f));
        gl.setVec3(location("lightColor"), light.color[0]*light.intensity,
                   light.color[1]*light.intensity, light.color[2]*light.intensity);
        const float w = light.areaSize[0] * .25f, h = light.areaSize[1] * .25f;
        gl.setVec3(location("lightRight"), eye[0]*w, eye[1]*w, eye[2]*w);
        gl.setVec3(location("lightUp"), eye[4]*h, eye[5]*h, eye[6]*h);
        ++count;
    }
    gl.setInt(lightCount, count);
}

void Renderer::drawGrid(const Camera& camera) const {
    const auto& grid = scene.settings.grid;
    auto model = identityMatrix;
    std::copy(grid.center.begin(),grid.center.end(),model.begin()+12);
    const auto clip = compose(camera.projection,compose(camera.view,model));
    gl.use(gridProgram);
    gl.setMatrix(gl.uniform(gridProgram,"clipFromGrid"),1,GL_FALSE,clip.data());
    gl.setVec2(gl.uniform(gridProgram,"halfExtent"),grid.layout().halfWidth,grid.layout().halfDepth);
    gl.setFloat(gl.uniform(gridProgram,"spacing"),EditorGrid::spacing);
    glDepthMask(GL_FALSE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES,0,3);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
}

void Renderer::drawFocusSphere(const ViewFocus& focus, const Camera& camera, Viewport view) const {
    auto model = identityMatrix;
    for (int i = 0; i < 3; ++i) model[12 + i] = focus.point[i];
    const auto origin = compose(camera.view, model);
    const auto clip = compose(camera.projection, origin);
    const float w = clip[15];
    const float scale = std::abs(camera.projection[5]) * view.height;
    if (!(w > 0) || !(scale > 0) || std::abs(clip[14]) > w) return;
    model[0] = model[5] = model[10] = 16 * w / scale;
    const auto modelView = compose(camera.view, model);
    gl.use(focusProgram);
    focusTransform.set(gl, modelView.data(), camera.projection.data());
    focusSphere.bind();
    for (GLuint attribute : {0u, 1u}) {
        gl.attribute(attribute, 3, GL_FLOAT, GL_FALSE, sizeof(MeshPoint), nullptr);
        gl.enableAttribute(attribute);
    }
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, sphereRings * sphereSides * 6);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    gl.clearLayout();
}

void Renderer::drawMeshOverlay(const Object& object, const VertexEditOverlay& edit,
                     const Matrix& view, const Matrix& projection) const {
    std::vector<MeshPoint> edges, points, activePoints;
    for (const auto& batch : object.batches)
        batch.eachFace([&](size_t first, int count) {
            for (int i = 0; i < count; ++i) {
                const auto& a = batch.vertices[first + i].position;
                const auto& b = batch.vertices[first + (i + 1) % count].position;
                edges.push_back({a[0], a[1], a[2]});
                edges.push_back({b[0], b[1], b[2]});
            }
        });
    std::optional<MeshPoint> cursorPoint;
    for (const auto& [id, point] : meshPoints(object)) {
        (edit.selection.count(id) ? activePoints : points).push_back(point);
        if (edit.cursor == id) cursorPoint = point;
    }
    gl.use(flat);
    flatTransform.set(gl, view.data(), projection.data());
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);
    glDepthRangef(0, .99998);
    auto draw = [&](GLenum mode, const auto& vertices, float r, float g, float b) {
        if (vertices.empty()) return;
        overlayVertices.upload(vertices.data(), vertices.size() * sizeof(MeshPoint), GL_STREAM_DRAW);
        gl.attribute(0, 3, GL_FLOAT, GL_FALSE, sizeof(MeshPoint), nullptr);
        gl.enableAttribute(0);
        gl.setVec4(flatColor, r, g, b, 1);
        glDrawArrays(mode, 0, static_cast<GLsizei>(vertices.size()));
    };
    draw(GL_LINES, edges, .12f, .66f, .76f);
    gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 5);
    draw(GL_POINTS, points, .34f, .88f, .94f);
    gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 8);
    draw(GL_POINTS, activePoints, 1, .65f, .20f);
    if (cursorPoint) {
        // Keyboard traversal also reaches vertices on the far side of the mesh.
        const std::array<MeshPoint,1> marker{*cursorPoint};
        glDepthFunc(GL_ALWAYS);
        gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 12);
        draw(GL_POINTS, marker, 1, 1, 1);
        gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 8);
        if (edit.selection.count(*edit.cursor)) draw(GL_POINTS, marker, 1, .65f, .20f);
        else draw(GL_POINTS, marker, .34f, .88f, .94f);
    }
    gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 1);
    glDepthRangef(0, 1);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    gl.clearLayout();
}

void Renderer::drawUvFace(int width,int height,Viewport tile,const Batch& batch,size_t corner) {
    glViewport(tile.x,tile.y,tile.width,tile.height);
    glDisable(GL_DEPTH_TEST);
    gl.use(flat);
    flatTransform.set(gl,identityMatrix.data(),identityMatrix.data());
    auto points=[&](GLenum mode,const MeshPoint* data,size_t count) {
        overlayVertices.upload(data,count*sizeof(MeshPoint),GL_STREAM_DRAW);
        gl.attribute(0,3,GL_FLOAT,GL_FALSE,sizeof(MeshPoint),nullptr);
        gl.enableAttribute(0);
        glDrawArrays(mode,0,static_cast<GLsizei>(count));
    };
    // UV 0..1 occupies the inner 90% so boundary corners are visible and pickable.
    const MeshPoint bounds[]={{-.9f,-.9f,0},{.9f,-.9f,0},{.9f,.9f,0},{-.9f,.9f,0}};
    gl.setVec4(flatColor,.35f,.4f,.46f,1);
    points(GL_LINE_LOOP,bounds,4);
    batch.eachFace([&](size_t first,int count) {
        if (corner<first || corner>=first+count) return;
        std::vector<MeshPoint> face;
        for (int i=0;i<count;++i) {
            const auto& uv=batch.vertices[first+i].uv;
            face.push_back({1.8f*uv[0]-.9f,1.8f*uv[1]-.9f,0});
        }
        gl.setVec4(flatColor,.22f,.93f,1,1);
        points(GL_LINE_LOOP,face.data(),face.size());
        gl.setVec4(flatColor,1,.85f,.35f,1);
        gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 5);
        points(GL_POINTS,&face[corner-first],1);
        gl.setFloat(gl.uniform(flat, "toyfixPointSize"), 1);
    });
    gl.clearLayout();
    gl.use(0);
    glEnable(GL_DEPTH_TEST);
    glViewport(0,0,width,height);
}


void Renderer::flushHud(bitgui::Canvas& canvas, const bitgui::DisplaySpace& space) {
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    canvas.flush(space);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
}


void Renderer::setObjectId(GLint uniform, size_t node) const {
    // Zero is the background. Store node + 1 in RGB, low byte first.
    const auto id = node + 1;
    gl.setVec4(uniform, (id & 255) / 255.f, ((id >> 8) & 255) / 255.f,
               ((id >> 16) & 255) / 255.f, 1);
}

int Renderer::readObjectId(int x, int y) {
    unsigned char rgba[4]{};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return (rgba[0] | rgba[1] << 8 | rgba[2] << 16) - 1;
}

void Renderer::drawStageNodes(int frame, const std::vector<Matrix>& poses, const Camera& camera, Viewport view, bool picking,
                    int selected, const std::vector<std::pair<int, bool>>* secondary) const {
    gl.use(flat);
    const int inspected = scene.inspectionCameraNode();
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        if (static_cast<int>(i) == inspected) continue;
        const auto& node = scene.objects[i];
        const bool control=isSplinePoint(scene,int(i));
        if (!node.isCamera() && !node.light && !node.spline && !control) continue;
        auto modelView = compose(camera.view, poses[i]);
        // A camera created from this view is initially at the viewer's eye.
        if (node.isCamera() && std::hypot(modelView[12], modelView[13], modelView[14]) < .01f) continue;
        std::vector<MeshPoint> lines;
        const MeshPoint origin{};
        auto rectangle = [&](float width, float height, float z, bool rays) {
            const std::array<MeshPoint, 4> corners{{
                {-width, -height, z}, {width, -height, z}, {width, height, z}, {-width, height, z}
            }};
            for (int j = 0; j < 4; ++j) {
                lines.insert(lines.end(), {corners[j], corners[(j + 1)%4]});
                if (rays) lines.insert(lines.end(), {origin, corners[j]});
            }
        };
        if (node.spline) {
            const auto path=splinePath(scene,int(i),poses);
            modelView=camera.view;
            for(size_t j=1;j<path.size();++j) lines.insert(lines.end(),{path[j-1],path[j]});
        } else if(control) {
            lines={{{-.1f,0,0}},{{.1f,0,0}},{{0,-.1f,0}},{{0,.1f,0}},{{0,0,-.1f}},{{0,0,.1f}}};
        } else if (node.isCamera()) {
            const auto& lens = node.projectionAt(frame);
            const float aspect = std::abs(lens[0]) > .0001f ? std::abs(lens[5] / lens[0]) : 1;
            const float w = .28f * std::min(1.f, aspect);
            const float h = .28f / std::max(1.f, aspect);
            constexpr float frontZ = -.14f;
            rectangle(w, h, 0, false);
            rectangle(w, h, frontZ, false);
            for (float x : {-w, w})
                for (float y : {-h, h}) lines.insert(lines.end(), {{x,y,0}, {x,y,frontZ}});
            const MeshPoint tabTop{0, h + .08f, frontZ};
            const MeshPoint arrowTip{0, 0, -.55f};
            lines.insert(lines.end(), {{-w*.4f,h,frontZ}, tabTop, tabTop, {w*.4f,h,frontZ},
                                       {0,0,frontZ}, arrowTip, {-.09f,0,-.43f}, arrowTip,
                                       {.09f,0,-.43f}, arrowTip, {0,.09f,-.43f}, arrowTip});
        } else if (node.light->kind == LightKind::area) {
            rectangle(node.light->areaSize[0]*.5f, node.light->areaSize[1]*.5f, 0, false);
            lines.insert(lines.end(), {origin, {0,0,-.55f}});
        } else if (node.light->kind == LightKind::spot) {
            const float radius = std::min(1.5f, .65f * std::tan(node.light->spotDegrees * .00872664626f));
            rectangle(radius, radius, -.65f, true);
        } else {
            lines = {{-.18f,0,0}, {.18f,0,0}, {0,-.18f,0}, {0,.18f,0},
                     {0,0,.18f}, {0,0,node.light->kind == LightKind::directional ? -.65f : -.18f}};
            if (node.light->kind == LightKind::directional)
                lines.insert(lines.end(), {{0,0,-.65f}, {-.13f,0,-.48f},
                                           {0,0,-.65f}, {.13f,0,-.48f}});
        }
        // Measure the oriented symbol at the anchor depth in framebuffer pixels.
        // Node and parent scale must not change the size of an editor handle.
        const auto anchor = compose(camera.projection, modelView);
        auto projected=anchor;
        if(!node.spline) {
            if (anchor[15] <= 0 || std::abs(anchor[14]) > anchor[15]) continue;
            for (int axis = 0; axis < 3; ++axis) {
                float* col = modelView.data() + 4 * axis;
                const float length = std::hypot(col[0], col[1], col[2]);
                if (length > 0) for (int j = 0; j < 3; ++j) col[j] /= length;
            }
            projected = compose(camera.projection, modelView);
            float left = 0, right = 0, bottom = 0, top = 0;
            for (const auto& p : lines) {
                const float x = projected[0]*p[0] + projected[4]*p[1] + projected[8]*p[2];
                const float y = projected[1]*p[0] + projected[5]*p[1] + projected[9]*p[2];
                left = std::min(left, x); right = std::max(right, x);
                bottom = std::min(bottom, y); top = std::max(top, y);
            }
            const float span = std::max((right-left)*view.width, (top-bottom)*view.height);
            if (!(span > 0)) continue;
            const float factor = 2 * anchor[15] * (control ? 12.f : gizmoPixels(view)) / span;
            // Project the whole icon at its anchor's W, like an orthographic
            // miniature. Retain the local depth gradient for scene occlusion.
            for (int axis = 0; axis < 3; ++axis) {
                float* column = projected.data() + axis*4;
                column[0] *= factor;
                column[1] *= factor;
                column[2] = factor * (column[2] - anchor[14]/anchor[15] * column[3]);
                column[3] = 0;
            }
        }
        flatTransform.set(gl, identityMatrix.data(), identityMatrix.data());
        if (picking) {
            setObjectId(flatColor, i);
        } else if (selected == static_cast<int>(i) || (secondary &&
                       std::any_of(secondary->begin(), secondary->end(),
                           [i](const auto& entry) { return entry.first == static_cast<int>(i); }))) {
            gl.setVec4(flatColor, .22f, .93f, 1, 1);
        } else if (node.isCamera()) gl.setVec4(flatColor, .82f, .82f, .82f, 1);
        else gl.setVec4(flatColor, 1, .78f, .35f, 1);
        // A GLES implementation may only support one-pixel GL lines. Expand
        // each projected segment in pixel space for matching drawing and picking.
        auto drawLines = [&](float thickness) {
            std::vector<MeshPoint> triangles;
            triangles.reserve(lines.size() * 3);
            auto ndc = [&](const MeshPoint& p) {
                MeshPoint out{};
                float w=projected[3]*p[0]+projected[7]*p[1]+projected[11]*p[2]+projected[15];
                if(w<=.00001f) return MeshPoint{0,0,-2};
                for (int k = 0; k < 3; ++k)
                    out[k] = (projected[k]*p[0] + projected[k+4]*p[1] +
                              projected[k+8]*p[2] + projected[k+12]) / w;
                return out;
            };
            for (size_t j = 0; j < lines.size(); j += 2) {
                const auto a = ndc(lines[j]), b = ndc(lines[j+1]);
                if(node.spline && (a[2]<-1 || b[2]<-1)) continue;
                const float dx = (b[0]-a[0])*view.width, dy = (b[1]-a[1])*view.height;
                const float length = std::hypot(dx, dy);
                if (length < .0001f) continue;
                const float x = -dy/length*thickness/view.width, y = dx/length*thickness/view.height;
                const MeshPoint al{a[0]+x,a[1]+y,a[2]}, ar{a[0]-x,a[1]-y,a[2]};
                const MeshPoint bl{b[0]+x,b[1]+y,b[2]}, br{b[0]-x,b[1]-y,b[2]};
                triangles.insert(triangles.end(), {al, ar, br, al, br, bl});
            }
            if (triangles.empty()) return;
            overlayVertices.upload(triangles.data(), triangles.size()*sizeof(MeshPoint), GL_STREAM_DRAW);
            gl.attribute(0, 3, GL_FLOAT, GL_FALSE, sizeof(MeshPoint), nullptr);
            gl.enableAttribute(0);
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(triangles.size()));
        };
        if (!picking && selected == static_cast<int>(i) && secondary && !secondary->empty()) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            gl.setVec4(flatColor, .12f, .76f, 1, .22f);
            drawLines(17);
            gl.setVec4(flatColor, .22f, .93f, 1, .46f);
            drawLines(9);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
            gl.setVec4(flatColor, .22f, .93f, 1, 1);
        }
        drawLines(picking ? (node.spline || control ? 12 : 5) : 2);
    }
    gl.clearLayout();
}

void Renderer::drawMovieFrame(int frame) const {
    draw(frame,{0,0,scene.width,scene.height},RenderPass::scene,{},-1,0,false,
         nullptr,0,nullptr,{},nullptr,nullptr,true,nullptr,nullptr,true);
}

void Renderer::draw(int frame, Viewport view, RenderPass pass, const Navigation& nav,
          int selected, int previewBar, bool groupSelected,
          const std::vector<const InteractiveLook*>* runLooks, int runFrame,
          const std::vector<Matrix>* runLocalOffsets,
          std::array<int, 2> drawableSize,
          const VertexEditOverlay* meshOverlay,
          const std::vector<std::pair<int, bool>>* secondarySelection,
          bool exporting, const SkinPoseOverride* skinOverride,
          const MaterialFrames* runMaterialFrames, bool applyPostprocess, bool renderInspectionView, bool showLocalAxes, const Light* lightPreview) const {
    if (view.width <= 0 || view.height <= 0)
        throw std::runtime_error("Cannot draw an empty viewport");
    if (runLooks && runLooks->size() != scene.objects.size())
        throw std::runtime_error("Interactive looks do not match the scene");
    const bool picking = pass == RenderPass::objectIds || pass == RenderPass::vertexDepth;
    auto visible = [&](size_t i) { return pass != RenderPass::isolatedSkin || (skinOverride && skinOverride->node == i); };
    const bool depthPicking = pass == RenderPass::vertexDepth;
    auto overrideFor = [&](size_t i) { return runLooks ? (*runLooks)[i] : nullptr; };
    auto materialFor = [&](const Object& object) -> const Material* {
        return object.material.empty() ? nullptr : &scene.materials.at(object.material);
    };
    if (!picking) {
        for (size_t i = 0; i < scene.objects.size(); ++i) {
            const auto& object = scene.objects[i];
            if (!visible(i)) continue;
            if (const auto* look = overrideFor(i)) {
                if (look->shader) look->shader->prepare(runFrame, look->material);
            }
            else if (const auto* material = materialFor(object)) {
                if (material->shader) material->shader->prepare(frame, material);
            } else if (object.shader) object.shader->prepare(frame);
        }
    }
    Multisampling::Pass multisample(msaa, drawableSize[0] ? drawableSize[0] : view.width,
                                   drawableSize[1] ? drawableSize[1] : view.height, picking);
    glClearColor(picking ? 0.0f : 0.075f, picking ? 0.0f : 0.082f,
                 picking ? 0.0f : 0.098f, 1.0f);
    if (depthPicking) glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glViewport(view.x, view.y, view.width, view.height);
    const auto poses = scene.worldPoses(frame, runLocalOffsets);
    const auto camera = exporting && !renderInspectionView ? scene.renderCamera(frame, poses) :
        previewCamera(scene, frame, nav, static_cast<float>(view.width) / view.height, &poses);
    if (!picking) setLights(poses, camera.view, selected, lightPreview);
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        const auto& object = scene.objects[i];
        if (!object.skin || !visible(i)) continue;
        // Edit and depth-pick the same bind vertices used by the point overlay.
        if (static_cast<int>(i) == selected && (meshOverlay || depthPicking)) {
            for (const auto& batch : object.batches) {
                if (!batch.skinVertices) continue;
                const auto& vertices = *batch.skinVertices;
                batch.gpuVertices->upload(vertices.data(), vertices.size() * sizeof(Vertex), GL_STREAM_DRAW);
            }
            continue;
        }
        auto palette = skinOverride && skinOverride->node == i ?
            skinOverride->palette : skinPalette(object, frame, scene.fps);
        if (skinOverride && skinOverride->node == i && skinOverride->releaseWorld) {
            const auto toCurrentMesh = compose(inverseAffine(poses[i]), *skinOverride->releaseWorld);
            for (auto& bone : palette) bone = compose(toCurrentMesh, bone);
        }
        applySkinControls(scene, i, poses, palette);
        for (const auto& batch : object.batches) {
            if (!batch.skinVertices) continue;
            auto vertices = *batch.skinVertices;
            deformSkin(*object.skin, palette, vertices);
            batch.gpuVertices->upload(vertices.data(), vertices.size() * sizeof(Vertex), GL_STREAM_DRAW);
        }
    }
    auto drawBatch = [&](const Batch& batch, int instances = 1) {
        batch.gpuVertices->bind();
        gl.layout(sizeof(Vertex), reinterpret_cast<const void*>(offsetof(Vertex, normal)),
                  reinterpret_cast<const void*>(offsetof(Vertex, uv)));
        if (instances == 1) glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(batch.drawCount));
        else glDrawArraysInstanced(GL_TRIANGLES, 0, static_cast<GLsizei>(batch.drawCount), instances);
    };
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        const auto& object = scene.objects[i];
        if (!visible(i)) continue;
        const auto modelView = compose(camera.view, poses[i]);
        const auto* look = overrideFor(i);
        const auto* material = look ? look->material : materialFor(object);
        auto* effect = look ? look->shader.get() : material ? material->shader.get() : object.shader.get();
        const auto drivenFrame = materialFrameOverride(runMaterialFrames, look ? look->name : object.material);
        auto properties = material ?
            material->sampleForSceneFrame(look ? runFrame : frame, drivenFrame) : MaterialProperties{};
        // Custom effects use their unshaded geometry in both picking passes.
        if (depthPicking && effect) {
            properties.clear();
            effect = nullptr;
        }
        if (picking && effect) {
            gl.use(flat);
            flatTransform.set(gl, modelView.data(), camera.projection.data());
            setObjectId(flatColor, i);
        } else if (effect) {
            effect->bindImage(look || drivenFrame ? runFrame : frame, modelView, camera.projection, &properties);
        } else {
            gl.use(phong);
            gl.setInt(pickPass,depthPicking ? 2 : picking);
            phongTransform.set(gl, modelView.data(), camera.projection.data());
            const auto shininess = properties.find("shininess");
            gl.setFloat(gloss, shininess == properties.end() ? 32.0f :
                        std::max(1.0f, shininess->second.values[0]));
        }
        for (const auto& batch : object.batches) {
            if (batch.vertices.empty()) continue;
            if (!effect) {
                const auto base = properties.find("baseColor");
                if (picking) {
                    setObjectId(phongColor, i);
                } else if (base != properties.end()) {
                    const auto& c = base->second.values;
                    gl.setVec4(phongColor, c[0], c[1], c[2], 1);
                } else gl.setVec4(phongColor, batch.color[0], batch.color[1], batch.color[2], 1);
                for (int slot=0;slot<4;++slot) {
                    GLuint texture = slot==0 ? batch.texture : 0;
                    auto value=properties.find(phongMaps[slot]);
                    if (value!=properties.end() && value->second.values[0]!=0) {
                        auto image=scene.images.find(static_cast<int>(value->second.values[0]));
                        if (image == scene.images.end()) texture = 0;
                        else {
                            const auto found = textures.find(image->second);
                            if (found == textures.end())
                                throw std::runtime_error("Missing Phong texture: " + image->second.u8string());
                            texture = found->second;
                        }
                    }
                    activeTexture(GL_TEXTURE0+slot);
                    glBindTexture(GL_TEXTURE_2D,texture);
                    gl.setInt(mapEnabled[slot],texture!=0);
                }
                activeTexture(GL_TEXTURE0);
            }
            drawBatch(batch);
        }
    }
    if (applyPostprocess && !picking && postprocess) {
        multisample.preparePostprocess();
        postprocess->applyPostprocess(frame, view.x, view.y, view.width, view.height);
    }
    if (pass == RenderPass::scene && previewBar > 0 && !runLocalOffsets && !exporting && scene.settings.grid.visible) {
        glEnable(GL_SCISSOR_TEST);
        glScissor(view.x,view.y+previewBar,view.width,std::max(0,view.height-previewBar));
        drawGrid(camera);
        glDisable(GL_SCISSOR_TEST);
    }
    if (!picking && !meshOverlay && selected >= 0 && selected < static_cast<int>(scene.objects.size())) {
        gl.use(flat);
        struct Outline { bool active, group; };
        std::vector<std::optional<Outline>> outlines(scene.objects.size());
        outlines[selected] = Outline{true, groupSelected};
        if (secondarySelection)
            for (const auto& [node, group] : *secondarySelection)
                if (node >= 0 && size_t(node) < outlines.size()) outlines[node] = Outline{false, group};

        std::vector<int> activeNodes, secondaryNodes;
        for (size_t i = 0; i < scene.objects.size(); ++i) {
            const int parent = scene.objects[i].parent;
            if (!outlines[i] && parent >= 0 && outlines[parent] && outlines[parent]->group)
                outlines[i] = outlines[parent];
            if (outlines[i])
                (outlines[i]->active ? activeNodes : secondaryNodes).push_back(static_cast<int>(i));
        }
        glEnable(GL_STENCIL_TEST);
        glStencilMask(0xff);
        glClear(GL_STENCIL_BUFFER_BIT);
        glDepthMask(GL_FALSE);
        glDepthFunc(GL_LEQUAL);
        const GLint outlineStep = gl.uniform(flat, "toyfixOutlineStep");
        auto drawSelection = [&](const std::vector<int>& nodes, float radius = 0) {
            gl.setVec2(outlineStep, 2 * radius / view.width, 2 * radius / view.height);
            for (int node : nodes) {
                const auto modelView = compose(camera.view, poses[node]);
                flatTransform.set(gl, modelView.data(), camera.projection.data());
                for (const auto& batch : scene.objects[node].batches)
                    if (!batch.vertices.empty()) drawBatch(batch, radius ? 8 : 1);
            }
        };

        // Mark the mesh so the outline stays outside its visible surface.
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glStencilFunc(GL_ALWAYS, 1, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        drawSelection(activeNodes);
        drawSelection(secondaryNodes);

        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glStencilFunc(GL_EQUAL, 0, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        // Draw the bright edge first. Stencil prevents overlapping lines
        // from building up opacity and leaves room for the softer halo.
        const bool multiple = secondarySelection && !secondarySelection->empty();
        const bool singleGroup = groupSelected && !multiple;
        if (singleGroup) gl.setVec4(flatColor, 1, .36f, .36f, .93f);
        else gl.setVec4(flatColor, selectionOutlineCyan[0], selectionOutlineCyan[1], selectionOutlineCyan[2], .93f);
        drawSelection(activeNodes, 1.5f);
        drawSelection(secondaryNodes, 1.5f);
        if (multiple) {
            gl.setVec4(flatColor, selectionOutlineCyan[0], selectionOutlineCyan[1], selectionOutlineCyan[2], .58f);
            drawSelection(activeNodes, 4.5f);
        }
        if (singleGroup) gl.setVec4(flatColor, 1, .20f, .20f, .22f);
        else gl.setVec4(flatColor, .12f, .76f, 1, multiple ? .30f : .22f);
        drawSelection(activeNodes, multiple ? 8.5f : 3.5f);

        gl.setVec2(outlineStep, 0, 0);
        glDisable(GL_BLEND);
        glDisable(GL_STENCIL_TEST);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
    }
    gl.clearLayout();
    if (!depthPicking && !exporting && !runLocalOffsets && (picking || previewBar > 0))
        drawStageNodes(frame, poses, camera, view, picking, selected, secondarySelection);
    if (!picking && meshOverlay && selected >= 0)
        drawMeshOverlay(scene.objects[selected], *meshOverlay,
                        compose(camera.view, poses[selected]), camera.projection);
    if (!picking && previewBar > 0) {
        const auto [width, height] = drawableSize;
        const Matrix& wcs = camera.view;
        if (nav.focus && nav.focus->framed) drawFocusSphere(*nav.focus, camera, view);
        const float arm = gizmoPixels(view) * .5f;
        const float inset = arm + 16;
        if (width >= 2*inset && height - previewBar >= 2*inset)
            drawAxes(gl, overlayVertices, flat, wcs, width, height, inset, previewBar + inset, arm);
        if (showLocalAxes && selected >= 0) {
            auto lcs = compose(wcs, poses[selected]);
            const auto clip = compose(camera.projection, lcs);
            const float w = clip[15];
            if (w > 0 && std::abs(clip[12]) <= w && std::abs(clip[13]) <= w &&
                std::abs(clip[14]) <= w) {
                const float x = view.x + (clip[12] / w + 1) * view.width * .5f;
                const float y = view.y + (clip[13] / w + 1) * view.height * .5f;
                for (int axis = 0; axis < 3; ++axis) {
                    auto* col = lcs.data() + 4 * axis;
                    const float length = std::hypot(col[0], col[1], col[2]);
                    if (length > 0)
                        for (int i = 0; i < 3; ++i) col[i] /= length;
                }
                drawAxes(gl, overlayVertices, flat, lcs, width, height, x, y, arm);
            }
        }
    }
    gl.use(0);
}
