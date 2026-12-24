#pragma once

#include "scene.hpp"
#include <functional>

class InteractiveRun;

std::string previewState(const Scene& scene, const fs::path& path, int frame, bool playing,
                         int selected, const Navigation& nav, bool groupSelected, bool dirty, bool packed,
                         const InteractiveRun* run = nullptr,
                         const std::vector<std::pair<int, bool>>& secondarySelection = {},
                         const ViewFocus* cameraPivot = nullptr,
                         const std::function<void(std::ostream&)>& editorFields = {});
