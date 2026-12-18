#include "body_editor.hpp"
#include "bitgui/display_space.hpp"
#include "bitgui/numeric_hud_menu.hpp"
#include "mesh_edit.hpp"
#include <algorithm>
#include <cmath>

using Shape = BodySettings::Shape;
using V = BodySettings::Vector;
namespace {
constexpr const char *shapes[] = {"Box", "Sphere", "Capsule", "Cylinder", "Plane"};
constexpr const char *bodies[] = {"static", "kinematic", "dynamic", "switchable", "none"};
constexpr bitgui::Color cyan{.18f, .9f, .93f}, orange{1, .65f, .15f};
} // namespace
BodyEditor::BodyEditor(const Object &node, const BodySettings *inherited, bool supportsLocks)
    : name(node.name), supportsLocks(supportsLocks), parented(node.parent >= 0 && !node.skin) {
    fitted = {.01f, .01f, .01f};
    for (const auto &batch : node.batches)
        for (const auto &vertex : batch.vertices)
            for (int i = 0; i < 3; ++i)
                fitted[i] = std::clamp(std::max(fitted[i], 2 * std::abs(vertex.position[i])), .001f, 1000.f);
    if (inherited)
        draft = *inherited;
    else {
        draft.body = "none";
        draft.size = fitted;
    }
    applied = draft;
    if (draft.body == "none")
        show(Page::body);
}
void BodyEditor::fitShape() {
    draft.size = fitted;
    if (draft.shape == Shape::sphere)
        draft.size[0] = *std::max_element(fitted.begin(), fitted.end()) * .5f;
    if (draft.shape == Shape::cylinder || draft.shape == Shape::capsule) {
        draft.size[0] = std::max(fitted[0], fitted[2]) * .5f;
        if (draft.shape == Shape::capsule)
            draft.size[1] = std::max(.001f, fitted[1] - 2 * draft.size[0]);
    }
}
void BodyEditor::show(Page next) {
    page = next;
    cursor = 0;
    pad.reset();
    error.clear();
}
float BodyEditor::value(Field f) const {
    if (f <= Field::sizeZ)
        return draft.size[int(f)];
    if (f == Field::friction)
        return draft.effectiveFriction();
    if (f == Field::bounce)
        return draft.effectiveRestitution();
    if (f == Field::density)
        return draft.effectiveDensity();
    if (f >= Field::offsetX) return draft.extraBox->offset[int(f) - int(Field::offsetX)];
    if (f >= Field::boxX) return draft.extraBox->size[int(f) - int(Field::boxX)];
    if (f >= Field::spinX) return draft.angularVelocity.value_or(V{})[int(f) - int(Field::spinX)];
    if (f >= Field::velocityX) return draft.velocity.value_or(V{})[int(f) - int(Field::velocityX)];
    return draft.push.value_or(V{})[int(f) - int(Field::pushX)];
}
void BodyEditor::set(Field f, float v) {
    auto before = draft;
    if (f <= Field::sizeZ)
        draft.size[int(f)] = v;
    else if (f == Field::friction)
        draft.friction = v;
    else if (f == Field::bounce)
        draft.restitution = v;
    else if (f == Field::density)
        draft.density = v;
    else if (f >= Field::offsetX)
        draft.extraBox->offset[int(f) - int(Field::offsetX)] = v;
    else if (f >= Field::boxX)
        draft.extraBox->size[int(f) - int(Field::boxX)] = v;
    else if (f >= Field::velocityX) {
        const bool spin = f >= Field::spinX;
        auto& motion = spin ? draft.angularVelocity : draft.velocity;
        auto vector = motion.value_or(V{});
        vector[int(f) - int(spin ? Field::spinX : Field::velocityX)] = v;
        motion = vector; // An explicit zero overrides an inherited launch.
    } else {
        auto vec = draft.push.value_or(V{});
        vec[int(f) - int(Field::pushX)] = v;
        draft.push = vec == V{} ? std::optional<V>{} : std::optional<V>{vec};
    }
    try {
        draft.validate();
        error.clear();
    } catch (const std::exception &e) {
        draft = before;
        error = e.what();
    }
}
std::vector<BodyEditor::Row> BodyEditor::rows() const {
    std::vector<Row> r;
    auto row = [&](std::string s) { r.push_back({std::move(s), {}}); };
    auto field = [&](std::string s, Field f) {
        r.push_back({s + "   " + bitgui::formatHudNumber(value(f)), f});
    };
    switch (page) {
    case Page::main:
        row("Body   " + draft.body);
        if (draft.body != "none") {
            row(std::string("Shape   ") + shapes[int(draft.shape)]);
            if (draft.shape != Shape::plane)
                row("Dimensions");
            if (draft.shape != Shape::plane)
                row(draft.extraBox ? "Extra box" : "Add extra box");
            row("Properties");
            if (draft.body == "dynamic" || draft.body == "switchable") {
                const bool zero = draft.push.value_or(V{}) == V{};
                r.push_back({zero ? "Push   0" : "Push", {}, false, true});
            }
            if (draft.body == "dynamic") row("Starting motion");
            if (draft.supportsSensor()) r.push_back({draft.isSensor() ? "Sensor   On" : "Sensor   Off", {}, true});
            if (draft.body == "dynamic") row(supportsLocks ? "Axis locks" : "Axis locks (Bullet3)");
        }
        break;
    case Page::scaleFix:
        row(retryDetach ? "Detach + Apply Scale" : "Apply Scale + Retry");
        row("Back");
        break;
    case Page::detach:
        row(std::string("Clear parent + ") + bodies[pendingBody]);
        row("Back");
        break;
    case Page::body:
        for (auto b : bodies)
            row(b);
        row("Back");
        break;
    case Page::shape:
        for (auto s : shapes)
            row(s);
        row("Back");
        break;
    case Page::size:
        field(draft.shape == Shape::box ? "Width X" : "Radius", Field::sizeX);
        if (draft.shape != Shape::sphere)
            field(draft.shape == Shape::capsule ? "Cylinder height" : "Height Y", Field::sizeY);
        if (draft.shape == Shape::box)
            field("Depth Z", Field::sizeZ);
        row("Fit to mesh");
        row("Back");
        break;
    case Page::properties:
        field("Friction", Field::friction);
        field("Bounce", Field::bounce);
        field("Density", Field::density);
        row("Back");
        break;
    case Page::locks:
        for (bool rotate : {false, true}) {
            const auto factors = (rotate ? draft.angularFactor : draft.linearFactor).value_or(BodySettings::freeAxes);
            for (int axis = 0; axis < 3; ++axis) {
                const float v = factors[axis];
                const std::string state = v == 0 ? "Locked" : v == 1 ? "Free" : bitgui::formatHudNumber(v);
                row(std::string(rotate ? "Rotate " : "Move ") + "XYZ"[axis] + "   " + state);
            }
        }
        row("Back");
        break;
    case Page::extraSize:
    case Page::extraOffset:
        for (int i = 0; i < 3; ++i)
            field(std::string(page == Page::extraSize ? "Size " : "Offset ") + "XYZ"[i], handleField(i));
        row(page == Page::extraSize ? "Edit offset" : "Edit size");
        row("Remove extra box");
        row("Back");
        break;
    case Page::motion:
        field("Velocity X", Field::velocityX);
        field("Velocity Y", Field::velocityY);
        field("Velocity Z", Field::velocityZ);
        field("Spin X", Field::spinX);
        field("Spin Y", Field::spinY);
        field("Spin Z", Field::spinZ);
        row("Back");
        break;
    case Page::push:
        field("X", Field::pushX);
        field("Y", Field::pushY);
        field("Z", Field::pushZ);
        row(draft.localPush ? "Axes   local" : "Axes   world");
        row("Back");
        break;
    }
    return r;
}
BodyEditor::Action BodyEditor::activate() {
    auto r = rows().at(cursor);
    if (r.field) {
        pad.emplace(value(*r.field));
        error.clear();
    } else if (r.label == "Back")
        show(page == Page::detach || page == Page::scaleFix ? Page::body : Page::main);
    else if (page == Page::scaleFix) {
        draft = retryBody;
        show(Page::main);
        return Action::applyScale;
    } else if (page == Page::body || page == Page::detach) {
        const bool detach = page == Page::detach;
        const std::string type = bodies[detach ? pendingBody : cursor];
        if (parented && !detach && type != "static" && type != "none") {
            pendingBody = cursor;
            show(Page::detach);
            error = type + " needs a root object. Clear parent and keep the current world pose?";
            return Action::stay;
        }
        draft.body = type;
        if (draft.body == "none") draft.extraBox.reset();
        if (draft.isSensor() && !draft.supportsSensor()) draft.sensorOverride = false;
        if (draft.body != "dynamic") draft.clearDynamicMotion();
        if (draft.body == "static" || draft.body == "kinematic")
            draft.push.reset();
        show(Page::main);
        if (detach) return Action::clearParent;
    } else if (page == Page::shape) {
        auto s = Shape(cursor);
        if (s != draft.shape) {
            if (s == Shape::plane && draft.extraBox) {
                error = "Remove the extra box before choosing a plane";
                return Action::stay;
            }
            draft.shape = s;
            if (draft.isSensor() && !draft.supportsSensor()) draft.sensorOverride = false;
            fitShape();
        }
        show(Page::main);
    } else if (page == Page::main) {
        if (cursor == 0)
            show(Page::body);
        else if (cursor == 1)
            show(Page::shape);
        else if (r.label == "Dimensions")
            show(Page::size);
        else if (r.label == "Add extra box" || r.label == "Extra box") {
            if (!draft.extraBox) {
                draft.extraBox = BodySettings::Box{fitted, {0, -fitted[1], 0}};
                draft.removedExtraBox = false;
            }
            show(Page::extraOffset);
        } else if (r.label == "Properties")
            show(Page::properties);
        else if (r.sensorToggle)
            draft.sensorOverride = !draft.isSensor();
        else if (r.label == "Starting motion")
            show(Page::motion);
        else if (r.editPush)
            show(Page::push);
        else if (supportsLocks)
            show(Page::locks);
        else
            error = "Axis locks require Bullet3";
    } else if (page == Page::locks) {
        auto& factor = cursor < 3 ? draft.linearFactor : draft.angularFactor;
        if (!factor) factor = BodySettings::freeAxes;
        float& axis = (*factor)[cursor % 3];
        axis = axis == 0 ? 1 : 0;
    } else if (editingBox()) {
        if (r.label == "Remove extra box") {
            draft.extraBox.reset();
            draft.removedExtraBox = true;
            show(Page::main);
        } else show(page == Page::extraSize ? Page::extraOffset : Page::extraSize);
    } else if (page == Page::size)
        fitShape();
    else if (page == Page::push)
        draft.localPush = !draft.localPush;
    return Action::stay;
}
void BodyEditor::finishNumber(bitgui::NumberPad::Action a) {
    if (a == bitgui::NumberPad::Action::cancel) {
        pad.reset();
        error.clear();
    }
    if (a == bitgui::NumberPad::Action::accept) {
        if (auto n = pad->number()) {
            set(*rows()[cursor].field, *n);
            if (error.empty())
                pad.reset();
        } else
            error = "Enter a finite number";
    }
}
// A modal editor consumes input even outside its panel. Window and app events
// still go through the main dispatcher.
std::optional<BodyEditor::Action> BodyEditor::handleInput(const SDL_Event& e, const bitgui::DisplaySpace& space) {
    if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        finger.reset();
        cancelPointer();
        return {};
    }
    if (e.type < SDL_EVENT_KEY_DOWN || e.type >= SDL_EVENT_USER) return {};
    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) return key(e.key.key);
    if (e.type >= SDL_EVENT_FINGER_DOWN && e.type <= SDL_EVENT_FINGER_CANCELED) {
        const auto& f = e.tfinger;
        if (f.touchID == SDL_MOUSE_TOUCHID || f.touchID == SDL_PEN_TOUCHID) return Action::stay;
        const auto id = std::make_pair(f.touchID, f.fingerID);
        const bool down = e.type == SDL_EVENT_FINGER_DOWN, up = e.type == SDL_EVENT_FINGER_UP;
        if (down && !finger) finger = id;
        if (finger != id) return Action::stay;
        if (up || e.type == SDL_EVENT_FINGER_CANCELED) finger.reset();
        if (e.type == SDL_EVENT_FINGER_CANCELED) {
            cancelPointer();
            return Action::stay;
        }
        return pointer(int(f.x * space.width), space.height - 1 - int(f.y * space.height), down, up);
    }
    if (!finger && e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which != SDL_TOUCH_MOUSEID)
        return pointer(space.inputX(e.motion.x), space.inputY(e.motion.y), false, false);
    if (!finger && (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
        e.button.which != SDL_TOUCH_MOUSEID && e.button.button == SDL_BUTTON_LEFT)
        return pointer(space.inputX(e.button.x), space.inputY(e.button.y),
                       e.type == SDL_EVENT_MOUSE_BUTTON_DOWN, e.type == SDL_EVENT_MOUSE_BUTTON_UP);
    return Action::stay;
}

BodyEditor::Action BodyEditor::key(SDL_Keycode k) {
    if (k == SDLK_X) return Action::close;
    if (pad) {
        finishNumber(pad->key(k));
        return Action::stay;
    }
    if (k == SDLK_ESCAPE) {
        if (page == Page::main)
            return Action::close;
        show(page == Page::detach || page == Page::scaleFix ? Page::body : Page::main);
    }
    auto n = rows().size();
    if (k == SDLK_UP)
        cursor = (cursor + n - 1) % n;
    if (k == SDLK_DOWN)
        cursor = (cursor + 1) % n;
    if (k == SDLK_RETURN || k == SDLK_KP_ENTER)
        return activate();
    return Action::stay;
}
bitgui::CalloutRow BodyEditor::rowBox(int i) const {
    return {panel.x, panel.y - (i + 1) * rowHeight, panel.width, rowHeight};
}
bitgui::CalloutRow BodyEditor::closeBox() const {
    const int side = std::min(panel.width, panel.height);
    return {panel.x + panel.width - side, panel.y, side, panel.height};
}
void BodyEditor::layout(int w, int h, const Matrix &pose, const Camera &cam) {
    world = pose;
    worldClip = compose(cam.projection, cam.view);
    clip = compose(worldClip, world);
    Matrix axes = draft.localPush ? world : identityMatrix;
    for (int i = 0; i < 3; ++i)
        axes[12 + i] = world[12 + i];
    pushView = compose(cam.view, axes);
    projection = cam.projection;
    auto pushClip = compose(projection, pushView);
    auto push = draft.push.value_or(V{});
    pushTip = projectMeshPoint(push, pushClip, {0, 0, w, h});
    if (!dragPush)
        pushDepth = pushClip[15] + pushClip[3] * push[0] + pushClip[7] * push[1] + pushClip[11] * push[2];
    view = {0, 0, w, h};
    handles = {};
    if (pad || (page != Page::size && page != Page::push && !editingBox())) return;
    const int count = page != Page::size || draft.shape == Shape::box ? 3 : draft.shape == Shape::sphere ? 1 : 2;
    for (int i = 0; i < count; ++i) {
        V tip{};
        float factor = 1;
        if (page == Page::push) {
            tip = push;
            tip[i] += .3f;
        } else if (editingBox()) {
            tip = draft.extraBox->offset;
            tip[i] += draft.extraBox->size[i] * .5f;
            if (page == Page::extraSize) factor = .5f;
        } else {
            factor = draft.shape == Shape::box || i == 1 ? .5f : 1.f;
            tip[i] = draft.size[i] * factor;
        }
        const auto& matrix = page == Page::push ? pushClip : clip;
        handles[i] = projectMeshPoint(tip, matrix, view);
        // Project a small change at the actual handle, including the box's local offset.
        constexpr float step = .01f;
        tip[i] += step * factor;
        const auto next = projectMeshPoint(tip, matrix, view);
        if (!handles[i] || !next) {
            handles[i].reset();
            continue;
        }
        handleSlope[i] = {(next->x - handles[i]->x) / step, (next->y - handles[i]->y) / step};
    }
}
BodyEditor::Field BodyEditor::handleField(int axis) const {
    Field first = Field::sizeX;
    if (page == Page::push) first = Field::pushX;
    if (page == Page::extraSize) first = Field::boxX;
    if (page == Page::extraOffset) first = Field::offsetX;
    return Field(int(first) + axis);
}
void BodyEditor::offerScaleFix(bool detach) {
    retryBody = draft;
    retryDetach = detach;
    // Keep the unaccepted body out of live edits, including pointer motion.
    draft = applied;
    show(Page::scaleFix);
    error = std::string("Colliders need unit scale. ") + (detach ? "Clear parent, apply" : "Apply") +
            " scale to the mesh and fit the " + retryBody.body + " collider?";
}
void BodyEditor::revert() {
    draft = applied;
    show(Page::main);
}
bitgui::CalloutRow BodyEditor::layoutMenu(int bottom, bitgui::CalloutRow badge, int count) {
    // Size rows for the longest page (dynamic body plus title). Only the
    // visible rows affect placement so short pages stay near the toolbar.
    constexpr int margin = 6, maxRows = 10, preferredWidth = 184, touchHeight = 32, maxHeight = 36;
    const int floor = std::clamp(bottom + margin, margin, std::max(margin, view.height - margin - maxRows * touchHeight));
    const bitgui::CalloutRow area{margin, floor, std::max(0, view.width - 2 * margin), std::max(0, view.height - margin - floor)};
    auto source = menuSource.width > 0 ? menuSource : badge;
    if (source.width <= 0) source = {0, view.height - margin, 0, 0};
    const int available = std::clamp(area.height / maxRows, 1, maxHeight);
    rowHeight = std::min(available, std::max(touchHeight, (source.y + source.height - floor) / maxRows));
    constexpr int keypadRows = 4;
    const int content = pad ? 1 + keypadRows : count;
    const auto box = bitgui::placePopup(area, source, preferredWidth, (1 + content) * rowHeight);
    panel = {box.x, box.y + box.height - rowHeight, box.width, rowHeight};
    keypad = {panel.x, panel.y - (1 + keypadRows) * rowHeight, panel.width, keypadRows * rowHeight};
    return box;
}
void BodyEditor::draw(bitgui::Canvas &c, int bottom, bitgui::CalloutRow badge) {
    outline.clear();
    auto segment = [&](V a, V b, Page target = Page::size) {
        auto p = projectMeshPoint(a, clip, view), q = projectMeshPoint(b, clip, view);
        if (p && q) {
            c.line(p->x, p->y, q->x, q->y, 1.5f, target == Page::size ? cyan : orange);
            outline.push_back({*p, *q, target});
            if(!pad && page==Page::main && draft.shape!=Shape::plane)
                c.strokeTooltip(p->x,p->y,q->x,q->y,9,target == Page::size ? "Edit collider dimensions" : "Edit extra box offset");
        }
    };
    auto drawBox = [&](V size, V center, Page target) {
        for (int i = 0; i < 8; ++i) {
            V p = center;
            for (int axis = 0; axis < 3; ++axis)
                p[axis] += (i & (1 << axis) ? .5f : -.5f) * size[axis];
            for (int axis = 0; axis < 3; ++axis) {
                if (i & (1 << axis)) continue;
                auto q = p;
                q[axis] += size[axis];
                segment(p, q, target);
            }
        }
    };
    if (draft.body != "none") {
        const auto &s = draft.size;
        if (draft.shape == Shape::box || draft.shape == Shape::plane) {
            const V size = draft.shape == Shape::box ? s : V{fitted[0], 0, fitted[2]};
            drawBox(size, {}, Page::size);
        } else {
            auto circle = [&](int a, int b, float y, float begin, float end) {
                V prev{};
                for (int j = 0; j <= 32; ++j) {
                    float t = begin + (end - begin) * j / 32;
                    V p{0, y, 0};
                    p[a] += s[0] * std::cos(t);
                    p[b] += s[0] * std::sin(t);
                    if (j)
                        segment(prev, p);
                    prev = p;
                }
            };
            constexpr float pi = 3.14159265f;
            if (draft.shape == Shape::sphere) {
                circle(0, 1, 0, 0, 2 * pi);
                circle(0, 2, 0, 0, 2 * pi);
                circle(2, 1, 0, 0, 2 * pi);
            } else
                for (float sign : {-1.f, 1.f}) {
                    float y = sign * s[1] / 2;
                    circle(0, 2, y, 0, 2 * pi);
                    for (int a : {0, 2}) {
                        V p{0, y, 0};
                        p[a] = sign * s[0];
                        auto q = p;
                        q[1] = -y;
                        segment(p, q);
                        if (draft.shape == Shape::capsule)
                            circle(a, 1, y, 0, sign * pi);
                    }
                }
        }
        if (draft.extraBox) drawBox(draft.extraBox->size, draft.extraBox->offset, Page::extraOffset);
        if (draft.push || page == Page::push) {
            auto p = projectMeshPoint({}, clip, view), q = pushTip;
            if (p && q) {
                c.line(p->x, p->y, q->x, q->y, 2, orange);
                if(!pad && (page==Page::main || page==Page::push))
                    c.tooltip(int(q->x)-10,int(q->y)-10,21,21,"Drag to edit push velocity");
                if (page == Page::push)
                    c.rect(int(q->x) - 4, int(q->y) - 4, 9, 9, orange);
                float x = q->x - p->x, y = q->y - p->y, n = std::hypot(x, y);
                if (n > 1) {
                    x /= n;
                    y /= n;
                    for (float side : {-1.f, 1.f})
                        c.line(q->x, q->y, q->x - 8 * x + side * 4 * y, q->y - 8 * y - side * 4 * x, 2,
                               orange);
                }
            }
        }
    }
    for (int i = 0; i < 3; ++i)
        if (auto p = handles[i]) {
            if(!pad) c.tooltip(int(p->x)-14,int(p->y)-14,29,29,std::string("Drag ")+"XYZ"[i]+" handle");
            c.rect(int(p->x) - 5, int(p->y) - 5, 10, 10, orange);
            bitgui::drawBdfLine(c, std::string(1, "XYZ"[i]), int(p->x) + 7, view.width, int(p->y), orange);
        }
    const auto r = rows();
    const auto menu = layoutMenu(bottom, badge, int(r.size()));
    const auto close = closeBox();
    bitgui::HudControl({panel.x, panel.y, panel.width-close.width, panel.height}).button(c, "Physics | " + name);
    bitgui::HudControl(close).closeButton(c, "Close physics editor (X)");
    if (pad) {
        bitgui::HudControl(rowBox(0)).button(c, pad->value());
        pad->draw(c, keypad);
    } else
        for (size_t i = 0; i < r.size(); ++i) {
            const auto bounds = rowBox(int(i));
            bitgui::HudControl(bounds).choice(c, r[i].label, i == cursor, r[i].label == "Back");
            if (page == Page::scaleFix && i == 0)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,"Keep the mesh in place and reset scale to 1. Undo restores both edits.");
            if (r[i].label == "Add extra box" || r[i].label == "Extra box")
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,"One body with a second box in local space");
            if (editingBox() && r[i].field)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,
                          page == Page::extraSize ? "Full length along the local axis" : "Distance from the node origin along the local axis");
            if (page == Page::locks && i < 6)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,
                          i < 3 ? "Toggle movement along this world axis" : "Toggle rotation around this world axis");
            if (page == Page::main && r[i].label.find("Axis locks") == 0)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,
                          supportsLocks ? "Restrict movement and rotation in world space" : "Requires the Bullet3 physics engine");
            if (r[i].editPush)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,"Velocity added on tap. Set X, Y or Z to push the body.");
            if (page == Page::push && r[i].field)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,
                          draft.localPush ? "Tap velocity along the local axis (units/s)" : "Tap velocity along the world axis (units/s)");
            if (r[i].sensorToggle)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,"Detect overlaps and let bodies pass through");
            if (page == Page::motion && r[i].field)
                c.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,*r[i].field >= Field::spinX ?
                    "Initial rotation about a world axis (radians/s)" : "Initial world velocity (units/s)");
        }
    const int floor = std::min(bottom, menu.y);
    notice = bitgui::drawMenuNotice(c, {0, floor, view.width, view.height - floor}, menu, error);
}
BodyEditor::Action BodyEditor::pointer(int x, int y, bool down, bool up) {
    if (!dragging() && notice.contains(x, y)) {
        pressed = -1;
        return Action::stay;
    }
    bool overPanel = panel.contains(x, y) || (pad && keypad.contains(x, y));
    int hit = -1;
    auto count = rows().size();
    for (size_t i = 0; i < count; ++i)
        if (rowBox(int(i)).contains(x, y))
            hit = int(i);
    overPanel |= hit >= 0;
    if (dragPush) {
        try {
            auto delta = viewPlaneMove(pushView, projection, pushDepth, 2 * (x - startX) / view.width,
                                       2 * (y - startY) / view.height);
            auto vec = initialPush;
            for (int i = 0; i < 3; ++i)
                vec[i] = std::clamp(vec[i] + delta[i], -100.f, 100.f);
            draft.push = vec;
        } catch (const std::exception &e) {
            error = e.what();
        }
        if (up)
            dragPush = false;
        return Action::stay;
    }
    if (!overPanel && down && !pad && pushTip && (page == Page::push || (page == Page::main && draft.push)) &&
        std::hypot(pushTip->x - x, pushTip->y - y) < 10) {
        show(Page::push);
        startX = x;
        startY = y;
        initialPush = draft.push.value_or(V{});
        dragPush = true;
        return Action::stay;
    }
    if (!overPanel && down && !pad && page == Page::main && draft.shape != Shape::plane) {
        for (auto [a, b, target] : outline) {
            float vx = b.x - a.x, vy = b.y - a.y, len = vx * vx + vy * vy;
            float t = len ? std::clamp(((x - a.x) * vx + (y - a.y) * vy) / len, 0.f, 1.f) : 0.f;
            if (std::hypot(a.x + t * vx - x, a.y + t * vy - y) < 9) {
                show(target);
                return Action::stay;
            }
        }
    }
    if (dragAxis >= 0) {
        if (!down) {
            auto f = handleField(dragAxis);
            float n = dx * dx + dy * dy;
            if (n > 1.e-6f)
                set(f, startValue + ((x - startX) * dx + (y - startY) * dy) / n);
        }
        if (up)
            dragAxis = -1;
        return Action::stay;
    }
    if (!overPanel && down && !pad)
        for (int i = 0; i < 3; ++i)
            if (auto p = handles[i]; p && std::hypot(p->x - x, p->y - y) < 14) {
                dx = handleSlope[i][0];
                dy = handleSlope[i][1];
                dragAxis = i;
                startX = x;
                startY = y;
                startValue = value(handleField(i));
                return Action::stay;
            }
    constexpr int closeTarget = -2;
    if (down && closeBox().contains(x,y)) {
        pressed = closeTarget;
        return Action::stay;
    }
    if (pressed == closeTarget) {
        if (up) {
            pressed = -1;
            if (closeBox().contains(x,y)) return Action::close;
        }
        return Action::stay;
    }
    if (pad) {
        if (up)
            finishNumber(pad->press(x, y, keypad));
        return Action::stay;
    }
    if (down)
        pressed = hit;
    if (up && hit >= 0 && hit == pressed) {
        pressed = -1;
        cursor = size_t(hit);
        return activate();
    }
    return Action::stay;
}
