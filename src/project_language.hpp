#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

using AssetCopy = std::function<std::filesystem::path(const std::filesystem::path&)>;

enum class ProjectLanguage { legacy, yaml, scheme };
std::filesystem::path projectFile(std::filesystem::path scene, const std::string &kind,
                                  ProjectLanguage language);
void requireCompanion(const std::filesystem::path& scene, ProjectLanguage language,
                      const std::string& kind, const std::string& purpose);
std::string readTextFile(const std::filesystem::path &path);
std::string readProjectRecords(const std::filesystem::path &file, const char *header);
void writeProjectRecords(const std::filesystem::path &file, const std::string &records);
std::string readProjectAnimation(const std::filesystem::path &path);
std::string encodeProjectAnimation(const std::string &yaml);
using ScriptWords = std::vector<std::string>;
using ScriptForms = std::vector<ScriptWords>;
struct ScriptRule {
    ScriptWords event;
    ScriptForms actions;
};
struct YamlProgram {
    ScriptForms setup;
    std::vector<ScriptRule> rules;
};
YamlProgram readYamlProgram(const std::string &text);
ScriptWords readYamlAction(const std::string &text);
