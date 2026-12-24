#include "project_archive.hpp"
#include "project_input.hpp"
#include "skin.hpp"
#include "record_set.hpp"
#include "interactive_scene.hpp"
#include <algorithm>
#include <fstream>
#include <iomanip>

std::set<std::string> RecordCandidates::resolve(const RecordSet& choice) const {
    if (choice) return *choice;
    std::set<std::string> result;
    for (const auto& entry : reasons) result.insert(entry.first);
    return result;
}

RecordCandidates recordCandidates(const Scene& scene, const fs::path& path, const InteractiveSpec& spec,
                                  std::optional<PhysicsEngine> engine) {
    RecordCandidates result;
    auto generated=std::find_if(scene.objects.begin(),scene.objects.end(),[](const auto& o){return o.skin && o.skin->autoRagdoll;});
    if (spec.effectiveEngine(engine, generated != scene.objects.end())!=PhysicsEngine::bullet3) {
        result.hint="Take recording requires Bullet3";
        return result;
    }
    if(generated!=scene.objects.end()){
        result.ragdoll=generated->bindingName();result.reasons.emplace(result.ragdoll,"skeletal fall");return result;
    }
    auto ragdollPath=path;
    ProjectInput rig(ragdollPath += ".ragdoll");
    if (scene.language==ProjectLanguage::legacy && rig) {
        std::string magic; int version;
        if (!(rig >> magic >> version >> std::quoted(result.ragdoll)) || magic!="RAGDOLL" || version!=1)
            throw std::runtime_error("Invalid ragdoll header");
        result.reasons.emplace(result.ragdoll,"skeletal fall");
        return result;
    }
    auto add=[&](const std::string& name,const std::string& reason) {
        auto node=std::find_if(scene.objects.begin(),scene.objects.end(),[&](const Object& o){return o.matchesSidecarName(name);});
        if (node!=scene.objects.end() && !node->skin && node->animation.empty() && node->poses.size()<=1)
            result.reasons.emplace(node->bindingName(),reason);
    };
    for (const auto& [node,body]:spec.physics)
        if (body.body!="static") add(node,body.body+" body");
    if (!spec.physics.empty()) {
        for (const auto& binding : spec.lookAt) add(binding.first, "tracks a target");
        for (const auto& [clip,targets]:spec.playTargets())
            for (const auto& node:targets) add(node,"plays "+clip);
        if (scene.language != ProjectLanguage::legacy) {
            for (const auto& [name, clip] : scene.clips)
                if (!clip.owner.empty()) add(clip.owner, "owns " + name);
        }
    }
    if (result.reasons.empty()) result.hint="No recordable rigid actors";
    return result;
}

void writeInteractiveSidecar(const fs::path& original, const fs::path& staged, const RecordSet* changedSet,
                             const AssetCopy& copyShader) {
    std::map<size_t, fs::path> looks;
    if (original.parent_path() != staged.parent_path()) InteractiveSpec::load(original, &looks);
    size_t lineNumber = 0;
    ProjectInput in(original,std::ios::binary);
    if (!in && projectExists(original)) throw std::runtime_error("Cannot read Interactive YAML");
    std::ofstream out(staged,std::ios::binary);
    bool skipping=false;
    std::string text, line;
    while (std::getline(in,line)) {
        const auto look = looks.find(++lineNumber);
        if (look != looks.end()) {
            auto shader = projectAsset(original.parent_path(), look->second);
            if (copyShader) shader = copyShader(shader);
            const auto relative = shader.lexically_relative(staged.parent_path());
            if (relative.empty()) throw std::runtime_error("Cannot make Interactive shader path relative");
            const bool cr = !line.empty() && line.back() == '\r';
            line.resize(line.find(':') + 1);
            line += " " + relative.generic_u8string();
            if (cr) line += '\r';
        }
        const auto first=line.find_first_not_of(" \t\r");
        if (changedSet && first!=std::string::npos && line[first]!='#') {
            if (first==0) {
                skipping=line.substr(0,line.find_last_not_of(" \r")+1)=="record_nodes:";
                if (skipping) continue;
            } else if (skipping) continue;
        }
        text+=line;
        if (!in.eof()) text+='\n';
    }
    if (in.bad()) throw std::runtime_error("Cannot read Interactive YAML");
    const std::string newline=text.find("\r\n")==std::string::npos ? "\n" : "\r\n";
    if (text.empty()) text="version: 1"+newline;
    out<<text;
    if (changedSet && *changedSet) {
        if (text.back()!='\n') out<<newline;
        out<<"record_nodes:"<<newline;
        for (const auto& node:**changedSet) out<<"  "<<node<<": true"<<newline;
    }
    out.close();
    if (!out) throw std::runtime_error("Cannot write Interactive YAML");
}
