#pragma once

#include "scene.hpp"

class InteractiveRun;
struct InteractiveSpec;

std::string textureSlotLabel(const Material& material, const std::string& slot);
std::string describeShader(const Scene& scene, const Object& mesh, int frame, const fs::path& directory);
std::string describeLooks(const Scene& scene, const Object& mesh, const InteractiveSpec& spec,
                          const fs::path& directory, const InteractiveRun* run);
