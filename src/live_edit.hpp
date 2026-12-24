#pragma once

#include "mesh_edit.hpp"

namespace live {
std::string meshData(const Object& mesh, bool uvs);
std::string splineData(const Scene& scene, int root, int frame);
int splinePoint(const Scene& scene, int root, int index);
std::string takeData(const Scene& scene, const std::string& name, int sample);
std::string poseKeys(const Scene& scene, const std::string& clip);
int keyIndex(const Scene& scene, const std::string& clip, int frame);
MeshPoint readPoint(std::istream& input);
bool editVertices(Object& mesh, std::istream& input, const std::vector<unsigned>& ids,
                  const MeshSelection& selection, bool absolute);
std::string capture(const fs::path& mailbox, const std::string& id, int x, int y, int width, int height);
}
