#pragma once
#include "bitgui/number_pad.hpp"
#include "viewport_edit.hpp"

class BodyEditor {
  public:
    enum class Action { stay, close, clearParent, applyScale };
    BodyEditor(const Object &node, const BodySettings *inherited, bool supportsLocks);
    const std::string name;
    BodySettings draft, applied;
    bool dragging() const { return dragPush || dragAxis >= 0; }
    void revert();
    void fitShape();
    void offerScaleFix(bool detach);
    bool retryDetach = false;
    void parentCleared() { parented = false; }
    std::string error;
    bitgui::CalloutRow menuSource{};
    void layout(int width, int height, const Matrix &world, const Camera &camera);
    void draw(bitgui::Canvas &canvas, int bottom, bitgui::CalloutRow badge);
    std::optional<Action> handleInput(const SDL_Event& event, const bitgui::DisplaySpace& space);

  private:
    std::optional<std::pair<SDL_TouchID, SDL_FingerID>> finger;
    Action key(SDL_Keycode key);
    void cancelPointer() {
        if (dragging()) draft = applied;
        dragAxis = pressed = -1;
        dragPush = false;
    }
    Action pointer(int x, int y, bool down, bool up);

    enum class Page { main, body, detach, scaleFix, shape, size, properties, push, motion, locks, extraSize, extraOffset };
    enum class Field { sizeX, sizeY, sizeZ, friction, bounce, density, pushX, pushY, pushZ, velocityX, velocityY, velocityZ, spinX, spinY, spinZ,
                       boxX, boxY, boxZ, offsetX, offsetY, offsetZ };
    bool editingBox() const { return page == Page::extraSize || page == Page::extraOffset; }
    Field handleField(int axis) const;
    struct Row {
        std::string label;
        std::optional<Field> field;
        bool sensorToggle = false;
        bool editPush = false;
    };
    bool supportsLocks, parented;
    size_t pendingBody = 0;
    BodySettings retryBody;
    Page page = Page::main;
    size_t cursor = 0;
    std::optional<bitgui::NumberPad> pad;
    BodySettings::Vector fitted;
    Matrix world{}, clip{}, worldClip{};
    Viewport view{};
    Matrix pushView{}, projection{};
    std::optional<ProjectedPoint> pushTip;
    BodySettings::Vector initialPush{};
    float pushDepth = 0;
    bool dragPush = false;
    struct Edge { ProjectedPoint a, b; Page target; };
    std::vector<Edge> outline;
    bitgui::CalloutRow panel{}, keypad{}, notice{};
    int rowHeight = 32, pressed = -1, dragAxis = -1;
    float startValue = 0, startX = 0, startY = 0, dx = 0, dy = 0;
    std::array<std::array<float, 2>, 3> handleSlope{};
    std::array<std::optional<ProjectedPoint>, 3> handles{};
    std::vector<Row> rows() const;
    void show(Page next);
    float value(Field f) const;
    void set(Field f, float number);
    Action activate();
    void finishNumber(bitgui::NumberPad::Action a);
    bitgui::CalloutRow layoutMenu(int bottom, bitgui::CalloutRow badge, int count);
    bitgui::CalloutRow rowBox(int index) const;
    bitgui::CalloutRow closeBox() const;
};
