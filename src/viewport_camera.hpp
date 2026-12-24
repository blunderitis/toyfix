#pragma once

#include "scene.hpp"

#include <optional>

inline constexpr float minPreviewZoom = .0001f;
inline constexpr float maxPreviewZoom = 1000.0f;

bool focusView(const Scene& scene, int frame, int node, bool frameTarget, Navigation& navigation,
               bool preserveScale = false,
               const std::vector<std::pair<int, bool>>* selection = nullptr, float aspect = 0);
bool frameSceneExtents(const Scene& scene, int frame, Navigation& nav, int width, int height, int bottomInset);
// Replace the orbit center without reframing or changing the lens.
ViewFocus vertexFocus(const Scene& scene, int frame, int node, const std::array<float,3>& local,
                      Navigation& nav, float aspect);
bool orbitView(const Scene& scene, int frame, float yaw, float pitch, Navigation& navigation);
std::optional<std::pair<std::array<float, 3>, std::array<float, 3>>> previewRay(
    const Camera& camera, float ndcX, float ndcY);
void applyCameraNavigation(Scene& scene, int frame, int index, const Navigation& nav, float aspect);
Camera previewCamera(const Scene& scene, int frame,
                     const Navigation& navigation, float aspect = 0, const std::vector<Matrix>* poses = nullptr);
