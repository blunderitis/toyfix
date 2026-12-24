#include "project_input.hpp"
#include "project_language.hpp"
#include "../third_party/fkYAML/node.hpp"
#include "embed/eval.h"

#include <array>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <memory>
#include <stdexcept>

namespace fs = std::filesystem;
using Yaml = fkyaml::node;

fs::path projectFile(fs::path scene, const std::string &kind, ProjectLanguage lang) {
    scene += "." + kind;
    if (lang == ProjectLanguage::scheme)
        return scene += ".scm";
    if (lang == ProjectLanguage::yaml || kind == "animation")
        return scene += ".yaml";
    return scene;
}

void requireCompanion(const fs::path& scene, ProjectLanguage language,
                      const std::string& kind, const std::string& purpose) {
    const auto file = projectFile(scene, kind, language);
    if (!projectExists(file))
        throw std::runtime_error("Missing " + file.filename().u8string() + " for " + purpose +
            ".\nRestore it beside " + scene.filename().u8string() + " or open the complete project folder.");
}

std::string readTextFile(const fs::path &path) {
    ProjectInput in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot open " + path.u8string());
    constexpr size_t maxTextBytes = 64 * 1024 * 1024;
    std::array<char, 32768> chunk;
    std::string text;
    do {
        in.read(chunk.data(), chunk.size());
        const auto count = static_cast<size_t>(in.gcount());
        if (count > maxTextBytes - text.size())
            throw std::runtime_error("Project text exceeds 64 MiB: " + path.u8string());
        text.append(chunk.data(), count);
    } while (in);
    if (in.bad() || !in.eof()) throw std::runtime_error("Cannot read " + path.u8string());
    if (text.find('\0') != std::string::npos)
        throw std::runtime_error("NUL byte in " + path.u8string());
    return text;
}

namespace {
std::string quote(const std::string &text) {
    if (text.find_first_of("\r\n\t") != std::string::npos)
        throw std::runtime_error("Unexpected control character in declaration");
    std::ostringstream out;
    out << std::quoted(text);
    return out.str();
}
std::string number(double n) {
    if (!std::isfinite(n))
        throw std::runtime_error("Expected a finite number");
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << n;
    return out.str();
}
std::string scalar(const Yaml &n) {
    if (n.is_string())
        return n.get_value<std::string>();
    if (n.is_integer())
        return std::to_string(n.get_value<int64_t>());
    if (n.is_float_number())
        return number(n.get_value<double>());
    if (n.is_boolean())
        return n.get_value<bool>() ? "true" : "false";
    throw std::runtime_error("Expected a scalar");
}
ScriptWords action(const Yaml &n) {
    if (!n.is_mapping() || n.size() != 1)
        throw std::runtime_error("Expected one action mapping");
    auto it = n.begin();
    ScriptWords words{scalar(it.key())};
    if (it->is_sequence())
        for (const auto &arg : *it)
            words.push_back(scalar(arg));
    else
        words.push_back(scalar(*it));
    return words;
}
struct Datum {
    std::string text;
    bool list = false, quoted = false;
    std::vector<Datum> items;
};
// Shared Scheme sublists can expand many times when converted to a tree.
struct DeclarationBudget {
    size_t nodes = 1000000;
    size_t textBytes = 16 * 1024 * 1024;
};
Datum datum(scm_val v, int depth, DeclarationBudget& budget) {
    if (!budget.nodes) throw std::runtime_error("Too many declaration values");
    --budget.nodes;
    Datum d;
    if (depth > 32)
        throw std::runtime_error("Declaration nesting too deep");
    if (scm_is_nil(v) || scm_is_pair(v)) {
        d.list = true;
        while (scm_is_pair(v)) {
            d.items.push_back(datum(scm_car(v), depth + 1, budget));
            v = scm_cdr(v);
        }
        if (!scm_is_nil(v))
            throw std::runtime_error("Expected a proper list");
    } else if (scm_is_symbol(v))
        d.text = static_cast<scm_symbol_t *>(scm_to_ptr(v))->name;
    else if (scm_is_string(v)) {
        auto s = static_cast<scm_string_t *>(scm_to_ptr(v));
        d.text.assign(s->data, s->length);
        d.quoted = true;
    } else if (scm_is_fixnum(v))
        d.text = std::to_string(scm_to_fixnum(v));
    else if (scm_is_flonum(v))
        d.text = number(static_cast<scm_flonum_t *>(scm_to_ptr(v))->value);
    else if (scm_is_boolean(v))
        d.text = v == SCM_TRUE ? "true" : "false";
    else
        throw std::runtime_error("Unsupported declaration value");
    if (d.text.size() > budget.textBytes || d.text.find('\0') != std::string::npos)
        throw std::runtime_error("Invalid or oversized declaration text");
    budget.textBytes -= d.text.size();
    return d;
}
Datum readData(const fs::path &file) {
    auto text = readTextFile(file);
    pscm_error error{};
    std::unique_ptr<pscm_vm, decltype(&pscm_vm_destroy)> vm(pscm_vm_create(nullptr, &error), pscm_vm_destroy);
    if (vm)
        pscm_vm_set_budget(vm.get(), 1000000);
    scm_val value = SCM_VOID;
    if (!vm || pscm_eval(vm.get(), file.u8string().c_str(), text.c_str(), &value, &error) != PSCM_OK)
        throw std::runtime_error(file.u8string() + ": " + error.message);
    DeclarationBudget budget;
    auto data = datum(value, 0, budget);
    if (!data.list)
        throw std::runtime_error("Expected a list in " + file.u8string());
    return data;
}
void animationRows(const Datum &rows, int indent, std::ostringstream &out) {
    for (const auto &row : rows.items) {
        if (!row.list || row.items.empty() || row.items.front().list)
            throw std::runtime_error("Invalid animation declaration");
        const auto &key = row.items.front();
        out << std::string(indent, ' ') << (key.quoted ? quote(key.text) : key.text) << ':';
        if (row.items.size() == 2 && !row.items[1].list) {
            const auto &v = row.items[1];
            out << ' ' << (v.quoted ? quote(v.text) : v.text);
        } else if (indent == 6 && row.items.size() == 2 && row.items[1].list && !row.items[1].items.empty() &&
                   !row.items[1].items.front().list && row.items[1].items.front().text == "values") {
            out << " [";
            for (size_t i = 1; i < row.items[1].items.size(); ++i)
                out << (i > 1 ? ", " : "") << row.items[1].items[i].text;
            out << ']';
        } else {
            out << '\n';
            Datum children;
            children.items.assign(row.items.begin() + 1, row.items.end());
            animationRows(children, indent + 2, out);
            continue;
        }
        out << '\n';
    }
}
} // namespace
ScriptWords readYamlAction(const std::string &text) { return action(Yaml::deserialize(text)); }
YamlProgram readYamlProgram(const std::string &text) {
    YamlProgram program;
    auto root = Yaml::deserialize(text);
    if (!root.is_mapping())
        throw std::runtime_error("Expected a YAML program mapping");
    for (auto it = root.begin(); it != root.end(); ++it) {
        auto name = scalar(it.key());
        if (!it->is_sequence())
            throw std::runtime_error("Expected a sequence in " + name);
        if (name == "setup")
            for (const auto &item : *it)
                program.setup.push_back(action(item));
        else if (name == "rules")
            for (const auto &item : *it) {
                if (!item.is_mapping() || item.size() != 2 || !item.contains("when") ||
                    !item.contains("do") || !item["when"].is_sequence() || !item["do"].is_sequence())
                    throw std::runtime_error("Expected when and do sequences");
                ScriptRule rule;
                for (const auto &arg : item["when"])
                    rule.event.push_back(scalar(arg));
                for (const auto &op : item["do"])
                    rule.actions.push_back(action(op));
                program.rules.push_back(std::move(rule));
            }
        else
            throw std::runtime_error("Unknown YAML program section: " + name);
    }
    return program;
}

std::string readProjectRecords(const fs::path &file, const char *header) {
    std::ostringstream out;
    out << header << '\n';
    if (file.extension() == ".scm") {
        for (const auto &row : readData(file).items) {
            if (!row.list || row.items.empty())
                throw std::runtime_error("Empty project declaration");
            for (const auto &v : row.items) {
                if (v.list)
                    throw std::runtime_error("Expected a scalar in project declaration");
                out << (v.quoted ? quote(v.text) : v.text) << ' ';
            }
            out << '\n';
        }
    } else if (file.extension() == ".yaml") {
        auto rows = Yaml::deserialize(readTextFile(file));
        if (!rows.is_sequence())
            throw std::runtime_error("Expected a sequence in " + file.u8string());
        for (const auto &row : rows) {
            if (!row.is_sequence() || !row.size())
                throw std::runtime_error("Expected a nonempty record");
            for (size_t i = 0; i < row.size(); ++i) {
                const auto &v = row[i];
                auto text = scalar(v);
                out << (i && v.is_string() ? quote(text) : text) << ' ';
            }
            out << '\n';
        }
    } else
        return readTextFile(file);
    return out.str();
}

void writeProjectRecords(const fs::path &file, const std::string &records) {
    std::ofstream out(file);
    bool scheme = file.extension() == ".scm";
    if (!scheme && file.extension() != ".yaml")
        out << records;
    else {
        std::istringstream input(records);
        std::string line;
        std::getline(input, line);
        if (scheme)
            out << "'(\n";
        else if (input.peek() == EOF)
            out << "[]\n";
        while (std::getline(input, line)) {
            std::istringstream row(line);
            std::string word;
            out << (scheme ? "  (" : "- [");
            bool first = true;
            while ((row >> std::ws).peek() != EOF) {
                bool quoted = row.peek() == '"';
                if (!(row >> std::quoted(word)))
                    throw std::runtime_error("Invalid project record");
                if (!first)
                    out << (scheme ? " " : ", ");
                out << (quoted ? quote(word) : word);
                first = false;
            }
            out << (scheme ? ")\n" : "]\n");
        }
        if (scheme)
            out << ")\n";
    }
    out.close();
    if (!out)
        throw std::runtime_error("Cannot write " + file.u8string());
}

std::string readProjectAnimation(const fs::path &file) {
    if (file.extension() != ".scm")
        return readTextFile(file);
    std::ostringstream out;
    animationRows(readData(file), 0, out);
    return out.str();
}
std::string encodeProjectAnimation(const std::string &yaml) {
    std::istringstream input(yaml);
    std::ostringstream out;
    out << "'(\n";
    std::string line;
    int open = 0;
    while (std::getline(input, line)) {
        auto begin = line.find_first_not_of(' ');
        if (begin == line.npos)
            continue;
        int depth = int(begin / 2);
        while (open > depth) {
            out << std::string(2 * open, ' ') << ")\n";
            --open;
        }
        std::istringstream row(line.substr(begin));
        std::string key;
        if (row.peek() == '"') {
            row >> std::quoted(key);
            key = quote(key);
            row.get();
        } else {
            std::getline(row, key, ':');
            if (depth == 1)
                key = quote(key);
        }
        std::string value;
        std::getline(row >> std::ws, value);
        out << std::string(begin + 2, ' ') << '(' << key;
        if (value.empty()) {
            ++open;
            out << '\n';
            continue;
        }
        if (value.front() == '[') {
            if (value.size() < 2 || value.back() != ']')
                throw std::runtime_error("Incomplete animation value list");
            value = value.substr(1, value.size() - 2);
            std::replace(value.begin(), value.end(), ',', ' ');
            out << " (values " << value << ')';
        } else
            out << ' ' << value;
        out << ")\n";
    }
    while (open--)
        out << ")\n";
    out << ")\n";
    return out.str();
}
