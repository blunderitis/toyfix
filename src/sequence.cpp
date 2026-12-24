#include "scene.hpp"
#include <istream>
#include <ostream>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <set>
#include <stdexcept>

namespace {
const RecordedClip& checkedTake(const Sequence& sequence, const std::string& name) {
    const auto& take = sequence.takes.at(name);
    if (!take || take->tracks.empty() || take->tracks.begin()->second.empty())
        throw std::runtime_error("Empty take: " + name);
    return *take;
}

const Matrix& takeSample(const std::vector<Matrix>& samples, int frame) {
    if (samples.empty() || frame < 0) throw std::runtime_error("Invalid take sample");
    return samples[std::min(size_t(frame), samples.size() - 1)];
}
}

AnimationKey samplePoseClip(const AnimationClip& clip,int frame,double fps) {
    if (clip.keys.empty()) throw std::runtime_error("Empty pose clip");
    double ms=frame*1000./fps;
    // Clip key times use whole milliseconds. Recover keys authored on this movie frame exactly.
    auto nearest=std::lround(ms);
    auto at=std::lower_bound(clip.keys.begin(),clip.keys.end(),nearest,[](const AnimationKey& k,long t){return k.frame<t;});
    if(at!=clip.keys.end() && at->frame==nearest) return *at;
    return sampleAnimation(clip.keys,ms,clip.smooth);
}

int Scene::clipDuration(const ClipPlacement &p) const {
    if (auto clip = sequence.materialClips.find(p.clip); clip != sequence.materialClips.end())
        return clip->second.duration();
    if (p.node.empty())
        return static_cast<int>(checkedTake(sequence, p.clip).tracks.begin()->second.size()) - 1;
    const auto &keys = clips.at(p.clip).keys;
    if (keys.empty()) throw std::runtime_error("Empty pose clip: " + p.clip);
    return static_cast<int>(std::ceil(std::max(0.0, keys.back().frame - .5) * fps / 1000.0));
}

decltype(Scene::clips) Scene::setFrameRate(double rate) {
    // Pose clips have millisecond precision. Above this rate adjacent movie
    // frames can no longer be represented by distinct clip keys.
    constexpr double msPerSecond = 1000;
    if (!std::isfinite(rate) || rate < 1 || rate > msPerSecond)
        throw std::runtime_error("Enter a frame rate from 1 to 1000 fps");
    auto adjusted = clips;
    std::set<std::string> placed;
    for (const auto& placement : sequence.placements) {
        if (placement.node.empty() || !placed.insert(placement.clip).second) continue;
        int previous = -1;
        for (auto& key : adjusted.at(placement.clip).keys) {
            // Recover editor-authored frame numbers before converting back to
            // milliseconds. Preserve subframe timing for imported keys.
            const double frame = key.frame * fps / msPerSecond;
            const double nearest = std::round(frame);
            const bool snapped = std::round(nearest * msPerSecond / fps) == key.frame;
            const double ms = std::round((snapped ? nearest : frame) * msPerSecond / rate);
            if (ms <= previous || ms > std::numeric_limits<int>::max())
                throw std::runtime_error("Cannot preserve key times in " + placement.clip + " at this frame rate");
            previous = key.frame = static_cast<int>(ms);
        }
    }
    clips.swap(adjusted);
    const double previousRate = fps;
    fps = rate;
    try {
        validateSequence();
    } catch (...) {
        clips.swap(adjusted);
        fps = previousRate;
        throw;
    }
    return adjusted;
}

void Scene::validateSequence(const fs::path& source) const {
    for (const auto& [name,clip] : sequence.materialClips) {
        if (clips.count(name) || sequence.takes.count(name) || !materials.count(clip.material))
            throw std::runtime_error("Invalid material clip: " + name);
    }
    std::map<std::string, std::vector<std::pair<RenderRange, unsigned>>> intervals;
    auto reserve = [&](const std::string &node, RenderRange range, unsigned channels) {
        if (std::none_of(objects.begin(), objects.end(),
                         [&](const Object &o) { return o.matchesSidecarName(node); }))
            throw std::runtime_error("Missing clip target: " + node);
        auto &spans = intervals[node];
        for (const auto &[span, mask] : spans)
            if ((channels & mask) && range.first <= span.last && span.first <= range.last)
                throw std::runtime_error("Overlapping transform clips on " + node);
        spans.emplace_back(range, channels);
    };
    for (const auto &o : objects)
        if (!o.animation.empty())
            reserve(o.bindingName(),
                    {o.animation.front().frame, o.animation.back().frame}, 7);
    std::map<std::pair<std::string,std::string>, std::vector<std::pair<RenderRange,std::string>>> materialSpans;
    auto reserveValues = [&](const std::string& material, const MaterialKeys& keys, RenderRange range, const std::string& clip) {
        std::set<std::string> properties;
        for (const auto& [at, values] : keys)
            for (const auto& entry : values) properties.insert(entry.first);
        for (const auto& property : properties) {
            auto& spans = materialSpans[{material,property}];
            for (const auto& [span,other] : spans)
                if (range.first <= span.last && span.first <= range.last)
                    throw std::runtime_error(clip+" overlaps "+other+" on "+material+" / "+property);
            spans.emplace_back(range,clip);
        }
    };
    for (const auto &p : sequence.placements) {
        if (p.node.empty() ? !sequence.takes.count(p.clip) && !sequence.materialClips.count(p.clip) : !clips.count(p.clip)) {
            if (!source.empty()) requireCompanion(source, language, "animation", "animation clip '" + p.clip + "'");
            throw std::runtime_error("Unknown sequence clip: " + p.clip);
        }
        if (!p.node.empty() && sequence.materialClips.count(p.clip))
            throw std::runtime_error("Material clips target their own material");
        const int duration = clipDuration(p);
        if (p.start < 0 || duration > end - start - p.start)
            throw std::runtime_error(sequence.takes.count(p.clip)
                ? "Take extends past the movie end. Place it earlier."
                : "Clip exceeds the scene timeline: " + p.clip);
        RenderRange range{p.start, p.start + duration};
        if (auto clip = sequence.materialClips.find(p.clip); clip != sequence.materialClips.end()) {
            reserveValues(clip->second.material, clip->second.keys, range, p.clip);
        } else if (p.node.empty()) {
            const auto &take = *sequence.takes.at(p.clip);
            for (const auto &track : take.tracks) {
                if (track.second.size() != size_t(duration) + 1)
                    throw std::runtime_error("Mismatched take track: " + track.first);
                reserve(track.first, range, 7);
            }
            for (const auto &[name, driver] : take.drivers) {
                if ((driver.values.empty() ? driver.blends.size() : driver.values.size()) != static_cast<size_t>(duration + 1))
                    throw std::runtime_error("Material sample count differs from take length");
                reserveValues(name, driver.values.empty() ? materials.at(name).keys : driver.values, range, p.clip);
            }
        } else
            reserve(p.node, range, clips.at(p.clip).channels);
    }
}

Matrix Scene::sequencePose(const Object &node, int frame, PoseSources* sources) const {
    Matrix result = node.localPose(frame);
    if (sources) sources->fill(nullptr);
    if (previewBaseNode >= 0 && &node == &objects.at(previewBaseNode)) return result;
    if (previewClip) {
        const auto& clip = *previewClip;
        if (sequence.materialClips.count(clip.clip)) return result;
        if (clip.node.empty()) {
            const auto& tracks = checkedTake(sequence, clip.clip).tracks;
            auto it = tracks.find(node.bindingName());
            if (it != tracks.end()) {
                if (sources) sources->fill(&clip);
                return takeSample(it->second, frame);
            }
        } else if (node.matchesSidecarName(clip.node)) {
            if (sources) sources->fill(&clip);
            const auto& source = clips.at(clip.clip);
            const auto& base = node.basePose(frame);
            return compose(base, animationMatrix(samplePoseClip(source,frame,fps)));
        }
        return result;
    }
    if (sequence.placements.empty())
        return result;
    const int prior =
        !node.animation.empty() && frame >= node.animation.front().frame ? node.animation.front().frame : -1;
    std::array<int, 3> latest{prior, prior, prior};
    const auto base = node.basePose(frame);
    for (const auto &p : sequence.placements) {
        if (p.start > frame || sequence.materialClips.count(p.clip))
            continue;
        Matrix pose;
        unsigned channels = 7;
        if (p.node.empty()) {
            const auto &tracks = checkedTake(sequence, p.clip).tracks;
            auto track = tracks.find(node.bindingName());
            if (track == tracks.end())
                continue;
            pose = takeSample(track->second, frame - p.start);
        } else {
            if (!node.matchesSidecarName(p.node))
                continue;
            const auto &clip = clips.at(p.clip);
            channels = clip.channels;
            pose = compose(base, animationMatrix(samplePoseClip(clip,frame-p.start,fps)));
        }
        if ((channels & 1) && p.start >= latest[0]) {
            std::copy_n(pose.begin() + 12, 3, result.begin() + 12);
            latest[0] = p.start;
            if (sources) (*sources)[0] = &p;
        }
        const bool rotate = (channels & 2) && p.start >= latest[1];
        const bool scale = (channels & 4) && p.start >= latest[2];
        if (rotate && scale)
            std::copy_n(pose.begin(), 12, result.begin());
        else if (rotate || scale) {
            for (int col = 0; col < 3; ++col) {
                auto *dst = result.data() + 4 * col;
                const auto *src = pose.data() + 4 * col;
                const auto *basis = rotate ? src : dst;
                const auto *length = scale ? src : dst;
                const float a = std::hypot(basis[0], basis[1], basis[2]);
                const float b = std::hypot(length[0], length[1], length[2]);
                if (a > 0)
                    for (int j = 0; j < 3; ++j)
                        dst[j] = basis[j] * (b / a);
            }
        }
        if (rotate) {
            latest[1] = p.start;
            if (sources) (*sources)[1] = &p;
        }
        if (scale) {
            latest[2] = p.start;
            if (sources) (*sources)[2] = &p;
        }
    }
    return result;
}

const ClipPlacement* Scene::controllingTake(const Object& node, int frame, char mode) const {
    if (sequence.takes.empty()) return nullptr;
    PoseSources sources;
    sequencePose(node,frame,&sources);
    const auto* source = sources[mode == 'm' ? 0 : mode == 'r' ? 1 : 2];
    return source && sequence.takes.count(source->clip) ? source : nullptr;
}

void Scene::writeSequence(std::ostream &out) const {
    if (sequence.placements.empty() && sequence.takes.empty())
        return;
    out << "SEQUENCE " << sequence.takes.size() << ' ' << sequence.placements.size() << '\n';
    for (const auto &[name, take] : sequence.takes) {
        out << std::quoted(name) << ' ' << take->tracks.size() << ' ' << take->drivers.size() << '\n';
        for (const auto &[material, driver] : take->drivers) {
            if (!driver.values.empty()) {
                const auto& schema = driver.values.begin()->second;
                out << std::quoted(material) << " VALUES " << schema.size() << ' ' << driver.values.size() << '\n';
                for (const auto& [property,value] : schema)
                    out << std::quoted(property) << ' ' << value.components << '\n';
                for (const auto& [at,values] : driver.values) {
                    for (const auto& [property,value] : values)
                        for (int i=0;i<value.components;++i) out << value.values[i] << ' ';
                    out << '\n';
                }
                continue;
            }
            out << std::quoted(material) << ' ' << driver.endpoints[0] << ' ' << driver.endpoints[1] << ' '
                << driver.blends.size() << '\n';
            for (float blend : driver.blends)
                out << blend << '\n';
        }
        for (const auto &[node, samples] : take->tracks) {
            out << std::quoted(node) << ' ' << samples.size() << '\n';
            for (const auto &m : samples) {
                for (float v : m)
                    out << v << ' ';
                out << '\n';
            }
        }
    }
    for (const auto &p : sequence.placements)
        out << std::quoted(p.clip) << ' ' << std::quoted(p.node) << ' ' << p.start << '\n';
}

void Scene::readSequence(std::istream &in) {
    auto fail = [] { throw std::runtime_error("Malformed clip sequence"); };
    size_t takeCount, placementCount;
    if (!(in >> takeCount >> placementCount) || takeCount > 100000 || placementCount > 100000)
        fail();
    for (size_t i = 0; i < takeCount; ++i) {
        auto take = std::make_shared<RecordedClip>();
        std::string name;
        size_t count, materialsCount;
        if (!(in >> std::quoted(name) >> count >> materialsCount) || !count || count > 0xffffff ||
            materialsCount > materials.size() || !sequence.takes.emplace(name, take).second)
            fail();
        for (size_t j = 0; j < materialsCount; ++j) {
            std::string material;
            if (!(in >> std::quoted(material)) || !materials.count(material))
                fail();
            RecordedMaterialDriver driver{};
            size_t samples;
            if ((in >> std::ws).peek() == 'V') {
                std::string tag;
                size_t properties;
                if (!(in >> tag >> properties >> samples) || tag != "VALUES" || !samples ||
                    samples > static_cast<size_t>(end-start+1) || !properties ||
                    properties > materials.at(material).properties.size()) fail();
                MaterialProperties schema;
                for (size_t n=0;n<properties;++n) {
                    std::string property;
                    MaterialValue value;
                    if (!(in >> std::quoted(property) >> value.components) || !materials.at(material).properties.count(property)
                        || value.components != materials.at(material).properties.at(property).components
                        || !schema.emplace(property,value).second) fail();
                }
                for (size_t at=0;at<samples;++at) {
                    for (auto& [property,value] : schema)
                        for (int c=0;c<value.components;++c)
                            if (!(in >> value.values[c]) || !std::isfinite(value.values[c])) fail();
                    driver.values.emplace(static_cast<int>(at),schema);
                }
                if (!take->drivers.emplace(material,std::move(driver)).second) fail();
                continue;
            }
            if (!(in >> driver.endpoints[0] >> driver.endpoints[1] >> samples) || driver.endpoints[0] < 0 ||
                driver.endpoints[1] <= driver.endpoints[0] || driver.endpoints[1] > end - start || !samples ||
                samples > static_cast<size_t>(end - start + 1))
                fail();
            for (size_t k = 0; k < samples; ++k) {
                float blend;
                if (!(in >> blend) || !std::isfinite(blend) || blend < 0 || blend > 1)
                    fail();
                driver.blends.push_back(blend);
            }
            if (!take->drivers.emplace(material, std::move(driver)).second)
                fail();
        }
        size_t length = 0;
        for (size_t j = 0; j < count; ++j) {
            std::string node;
            size_t n;
            if (!(in >> std::quoted(node) >> n) || !n || n > static_cast<size_t>(end - start + 1) ||
                (length && n != length) || take->tracks.count(node))
                fail();
            length = n;
            auto &samples = take->tracks[node];
            for (size_t k = 0; k < n; ++k) {
                Matrix m;
                for (float &v : m)
                    if (!(in >> v) || !std::isfinite(v))
                        fail();
                samples.push_back(m);
            }
        }
        for (const auto& [material,driver] : take->drivers)
            if ((driver.values.empty() ? driver.blends.size() : driver.values.size()) != length) fail();
    }
    for (size_t i = 0; i < placementCount; ++i) {
        ClipPlacement p;
        if (!(in >> std::quoted(p.clip) >> std::quoted(p.node) >> p.start))
            fail();
        sequence.placements.push_back(std::move(p));
    }
}

void Scene::syncSequenceMaterials() {
    for (auto &[name, material] : materials) {
        material.placedDrivers.clear();
        material.placedValues.clear();
    }
    auto install = [&](const ClipPlacement& p) {
        if (auto clip = sequence.materialClips.find(p.clip); clip != sequence.materialClips.end()) {
            materials.at(clip->second.material).placedValues.emplace(p.start,
                std::make_shared<const MaterialKeys>(clip->second.keys));
        } else if (p.node.empty()) {
            const auto& take = sequence.takes.at(p.clip);
            for (const auto& [name,driver] : take->drivers) {
                materials.at(name).placedDrivers.emplace(p.start,
                    std::shared_ptr<const RecordedMaterialDriver>(take,&driver));
            }
        }
    };
    if (previewClip) install(*previewClip);
    else for (const auto& p : sequence.placements) install(p);
}
