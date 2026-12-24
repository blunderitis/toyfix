#include "primitive.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

Batch primitiveGeometry(std::string_view kind, const std::array<float,3>& size) {
    if (std::find(primitiveNames.begin(), primitiveNames.end(), kind) == primitiveNames.end())
        throw std::runtime_error("Unknown primitive");
    for (float v : size) if (!std::isfinite(v) || v < .0001f || v > 10000)
        throw std::runtime_error("Primitive dimensions must be between 0.0001 and 10000");
    Batch batch{};
    batch.color = {.8f,.8f,.8f};
    std::vector<std::array<float,3>> points;
    auto point = [&](float x,float y,float z) {
        points.push_back({x*size[0],y*size[1],z*size[2]});
        return static_cast<unsigned>(points.size()-1);
    };
    auto face = [&](std::initializer_list<unsigned> ids) {
        const auto& a=points[*ids.begin()];
        const auto& b=points[ids.begin()[1]];
        const auto& c=points[ids.begin()[2]];
        std::array<float,3> n;
        for (int i=0;i<3;++i) {
            const int j=(i+1)%3,k=(i+2)%3;
            n[i]=(b[j]-a[j])*(c[k]-a[k])-(b[k]-a[k])*(c[j]-a[j]);
        }
        const float length = std::hypot(n[0], n[1], n[2]);
        if (!(length > 0) || !std::isfinite(length))
            throw std::runtime_error("Degenerate primitive face");
        batch.faceSizes.push_back(static_cast<unsigned char>(ids.size()));
        int corner=0;
        for (auto id : ids) {
            Vertex v{};
            v.point=id;
            for(int i=0;i<3;++i) { v.position[i]=points[id][i]; v.normal[i]=n[i]/length; }
            v.uv[0]=corner==1 || corner==2;
            v.uv[1]=corner>=2;
            ++corner;
            batch.vertices.push_back(v);
        }
    };
    constexpr unsigned sides=32, tube=12;
    constexpr float turn=6.28318530718f;
    if (kind=="Plane" || kind=="Box") {
        auto layer=[&](float y) {
            point(-.5f,y,-.5f); point(-.5f,y,.5f); point(.5f,y,.5f); point(.5f,y,-.5f);
        };
        if (kind=="Plane") { layer(0); face({0,1,2,3}); }
        else {
            layer(-.5f); layer(.5f);
            face({3,2,1,0}); face({4,5,6,7});
            for(unsigned i=0;i<4;++i) { unsigned j=(i+1)%4; face({i,j,j+4,i+4}); }
        }
    } else if (kind=="Torus") {
        for(unsigned i=0;i<sides;++i) for(unsigned j=0;j<tube;++j) {
            float a=turn*i/sides,b=turn*j/tube,r=.35f+.15f*std::cos(b);
            point(r*std::cos(a),.5f*std::sin(b),r*std::sin(a));
        }
        for(unsigned i=0;i<sides;++i) for(unsigned j=0;j<tube;++j) {
            unsigned k=(i+1)%sides,l=(j+1)%tube;
            face({i*tube+j,i*tube+l,k*tube+l,k*tube+j});
        }
    } else {
        const bool solid=kind=="Cylinder";
        for(unsigned layer=0;layer<(solid?2u:1u);++layer)
            for(unsigned i=0;i<sides;++i)
                point(.5f*std::cos(turn*i/sides),solid?float(layer)-.5f:0,.5f*std::sin(turn*i/sides));
        const auto center=point(0,solid?-.5f:0,0);
        const auto top=solid?point(0,.5f,0):center;
        for(unsigned i=0;i<sides;++i) {
            unsigned j=(i+1)%sides;
            if(solid) { face({center,i,j}); face({top,j+sides,i+sides}); face({i,i+sides,j+sides,j}); }
            else face({center,j,i});
        }
    }
    return batch;
}

Object makePrimitive(const Scene& scene, std::string_view kind, int parent, const std::array<float,3>& size) {
    Object object;
    object.parent = parent;
    object.name = kind;
    for (int i = 2; std::any_of(scene.objects.begin(), scene.objects.end(),
         [&](const Object& node) { return node.matchesSidecarName(object.name); }); ++i)
        object.name = std::string(kind) + "_" + std::to_string(i);
    object.poses.push_back(identityMatrix);
    object.batches.push_back(primitiveGeometry(kind, size));
    return object;
}
