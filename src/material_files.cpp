#include "project_archive.hpp"
#include "project_input.hpp"
#include "material_files.hpp"
#include "project_language.hpp"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {
fs::path resolve(const fs::path& file, const std::string& reference) {
    return projectAsset(fs::absolute(file).parent_path(), fs::u8path(reference));
}

std::string reference(const fs::path& file, const fs::path& asset, bool keepAbsolute) {
    if (asset.empty()) return {};
    if (keepAbsolute) return asset.generic_u8string();
    const auto relative = asset.lexically_relative(fs::absolute(file).parent_path());
    return (relative.empty() ? asset : relative).generic_u8string();
}

std::istringstream openRecords(const fs::path& file, const char* header) {
    std::istringstream input(readProjectRecords(file, header));
    std::string line;
    std::getline(input, line);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!input || line != header)
        throw std::runtime_error(std::string("Expected ") + header + " in " + file.u8string());
    return input;
}

// A preset contains the same shader and property lines as a project entry.
void readFile(const fs::path& file, Materials* project, Material* current) {
    auto input = openRecords(file, project ? "TOYFIX_MATERIALS 1" : "TOYFIX_MATERIAL 1");
    std::string line;
    size_t number = 1;
    while (std::getline(input, line)) {
        ++number;
        std::istringstream row(line);
        row.imbue(std::locale::classic());
        std::string key, name, path;
        if (!(row >> key) || key.front() == '#') continue;
        auto invalid = [&] {
            throw std::runtime_error(file.u8string() + ":" + std::to_string(number) + ": invalid material entry");
        };
        if (project && key == "material") {
            if (!(row >> std::quoted(name) >> std::quoted(path)) || name.empty()) invalid();
            auto entry = project->emplace(name, Material::phong());
            if (!entry.second) invalid();
            current = &entry.first->second;
            if (!path.empty()) {
                current->absolutePresetPath = fs::u8path(path).is_absolute();
                current->presetPath = resolve(file, path);
                readFile(current->presetPath, nullptr, current);
                current->presetShader = current->shaderPath;
                current->presetProperties = current->properties;
            }
        } else if (current && key == "shader") {
            if (!(row >> std::quoted(path))) invalid();
            current->absoluteShaderPath = fs::u8path(path).is_absolute();
            const auto shader = path.empty() ? fs::path{} : resolve(file, path);
            if (current->shaderPath != shader) {
                current->shaderPath = shader;
                current->properties = shader.empty() ? Material::phong().properties : MaterialProperties{};
            }
        } else if (current && key == "property") {
            MaterialValue value;
            if (!(row >> std::quoted(name) >> value.components) || name.empty() ||
                value.components < 1 || value.components > 4) invalid();
            for (int i = 0; i < value.components; ++i)
                if (!(row >> value.values[i]) || !std::isfinite(value.values[i])) invalid();
            current->properties[name] = value;
        } else invalid();
        if (!(row >> std::ws).eof()) invalid();
    }
    if (input.bad()) throw std::runtime_error("Cannot read " + file.u8string());
}
}

ImageCatalog loadProjectImages(const fs::path& file) {
    ImageCatalog images;
    if (!projectExists(file)) return images;
    auto in = openRecords(file, "TOYFIX_IMAGES 1");
    std::string line;
    while (std::getline(in,line)) {
        std::istringstream row(line);
        int id;
        std::string key, path;
        if (!(row >> key) || key.front() == '#') continue;
        if (key != "image" || !(row >> id >> std::quoted(path)) || !(row >> std::ws).eof() ||
            id < 1 || id > 16777215 || path.empty() || fs::u8path(path).has_root_path() ||
            !images.emplace(id,resolve(file,path)).second)
            throw std::runtime_error("Invalid image catalog entry: " + line);
    }
    if (in.bad()) throw std::runtime_error("Cannot read " + file.u8string());
    return images;
}

void writeProjectImages(const ImageCatalog& images, const fs::path& file) {
    std::ostringstream out;
    out << "TOYFIX_IMAGES 1\n";
    for (const auto& [id,path] : images) {
        auto relative = path.lexically_relative(fs::absolute(file).parent_path());
        if (relative.empty()) throw std::runtime_error("Image needs to be on the project volume: " + path.u8string());
        out << "image " << id << ' ' << std::quoted(relative.generic_u8string()) << '\n';
    }
    writeProjectRecords(file,out.str());
}

void loadProjectMaterials(Materials& materials, const fs::path& file) {
    if (!projectExists(file)) return;
    Materials entries;
    readFile(file, &entries, nullptr);
    for (auto& [name, entry] : entries) materials.insert_or_assign(name, std::move(entry));
}

void writeProjectMaterials(const Materials& materials, const fs::path& file) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "TOYFIX_MATERIALS 1\n" << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (const auto& [name, material] : materials) {
        out << "material " << std::quoted(name) << ' ' << std::quoted(reference(file, material.presetPath, material.absolutePresetPath)) << '\n';
        const bool inherit = !material.presetPath.empty() && material.shaderPath == material.presetShader;
        if (!inherit && (!material.shaderPath.empty() || !material.presetPath.empty()))
            out << "shader " << std::quoted(reference(file, material.shaderPath, material.absoluteShaderPath)) << '\n';
        for (const auto& [uniform, value] : material.properties) {
            const auto inherited = material.presetProperties.find(uniform);
            if (inherit && inherited != material.presetProperties.end() && inherited->second == value) continue;
            out << "property " << std::quoted(uniform) << ' ' << value.components;
            for (int c = 0; c < value.components; ++c) out << ' ' << value.values[c];
            out << '\n';
        }
    }
    writeProjectRecords(file,out.str());
}
