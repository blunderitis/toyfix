#pragma once
#include "bitgui/number_pad.hpp"
#include "viewport_edit.hpp"
#include "bitgui/property_selection.hpp"

struct BodyDraft {
    BodyDraft(int index, const Object& node, const BodySettings* inherited);
    int index;
    std::string name;
    BodySettings draft, applied;
    BodySettings::Vector fitted;
    bool parented;
    void fitShape();
};

class BodyEditor {
  public:
    enum class Action { stay, close, clearParent, applyScale, toggleMultiple, viewport };
    using Selection = bitgui::PropertySelection<BodyDraft>;
    BodyEditor(std::vector<BodyDraft> targets, bool supportsLocks);
    Selection selection;
    std::string title() const { return selection.title(selection.active().name,"objects"); }
    bool resume(const BodyEditor& previous);
    bool changed() const;
    void commit(bool detached);
    bool canSwitch() const;
    bool overMenu(int x, int y) const;
    bool dragging() const { return dragPush || dragAxis >= 0; }
    void revert();
    void offerScaleFix(bool detach);
    bool retryDetach = false;
    std::string error;
    bitgui::CalloutRow menuSource{};
    void layout(int width, int height, const Matrix &world, const Camera &camera);
    void draw(bitgui::Canvas &canvas, int bottom, bitgui::CalloutRow badge, bool multiSelect);
    std::optional<Action> handleInput(const SDL_Event& event, const bitgui::DisplaySpace& space);

  private:
    std::optional<std::pair<SDL_TouchID, SDL_FingerID>> finger;
    Action key(SDL_Keycode key);
    void cancelPointer() {
        if (dragging()) restore();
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
        bool mixed = false;
    };
    bool supportsLocks;
    void restore();
    const char* unavailable(Page next) const;
    bool available(Page next) const { return !unavailable(next); }
    std::optional<float> commonValue(Field f) const;
    size_t pendingBody = 0;
    BodySettings retryBody;
    Page page = Page::main;
    size_t cursor = 0;
    std::optional<bitgui::NumberPad> pad;
    Matrix world{}, clip{}, worldClip{};
    Viewport view{};
    Matrix pushView{}, projection{};
    std::optional<ProjectedPoint> pushTip;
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
    static float value(const BodySettings& draft, Field f);
    void set(Field f, float number);
    Action activate();
    void finishNumber(bitgui::NumberPad::Action a);
    bitgui::CalloutRow layoutMenu(int bottom, bitgui::CalloutRow badge, int count);
    bitgui::CalloutRow rowBox(int index) const;
    bitgui::CalloutRow closeBox() const;
    bitgui::CalloutRow multiBox() const;
};
