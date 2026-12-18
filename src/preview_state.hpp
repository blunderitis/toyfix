#pragma once

#include "scene.hpp"

class InteractiveRun;

std::string previewState(const Scene& scene, const fs::path& path, int frame, bool playing,
                         int selected, const Navigation& nav, bool groupSelected, bool dirty, bool packed,
                         const InteractiveRun* run = nullptr,
                         const std::vector<std::pair<int, bool>>& secondarySelection = {});
