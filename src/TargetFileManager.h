/*
 * Copyright (c) 2026 VG-Lab/URJC.
 *
 * Authors: Felix de las Pozas Alvarez <felix.delaspozas@urjc.es>
 *
 * This library is free software; you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3.0 as published
 * by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 *
 */

// C++
#include <cctype>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

class GenericTargetManager
{
  public:
    enum class Mode
    {
        Replace,
        Append
    };

    struct TargetInfo
    {
        std::string type; // Ej: "Cell", "Section", "Compartment"
        std::string name; // Target name
    };

    explicit GenericTargetManager(const fs::path& filepath) :
        filepath_(filepath)
    {
        loadAndParse();
    }

    /** \brief Returns the list of targets in appeareance order in the targets file. 
     */
    std::vector<TargetInfo> listTargets() const
    {
        std::vector<TargetInfo> result;
        for (const auto& node : nodes_) {
            if (node.kind == NodeKind::Target) {
                result.push_back({node.type, node.name});
            }
        }
        return result;
    }

    /** \brief Returns true if target exists in the file, false otherwise. 
     */
    bool exists(const std::string& targetName) const
    {
        return findTargetIndex(targetName).has_value();
    }

    /** \brief Returns the raw text of the given target.
    * \param[in] targetName target name.
    */
    std::string getRawBody(const std::string& targetName) const
    {
        auto idx = findTargetIndex(targetName);
        if (!idx) {
            throw std::out_of_range("Target not found: '" + targetName + "'");
        }
        return nodes_[*idx].body;
    }

    /** \brief Returns the list of ids of the given target.
     * \param[in] targetName target name
     */
    std::vector<uint64_t> getCellGids(const std::string& targetName) const
    {
        auto idx = findTargetIndex(targetName);
        if (!idx) {
            throw std::out_of_range("Target not found: '" + targetName + "'");
        }
        if (nodes_[*idx].type != "Cell") {
            throw std::runtime_error("Target '" + targetName + "' is from type '" + nodes_[*idx].type +
                                     "', not 'Cell'.");
        }
        std::set<uint64_t> gidSet;
        parseGidsIntoSet(nodes_[*idx].body, gidSet);
        return std::vector<uint64_t>(gidSet.begin(), gidSet.end());
    }

    /** \brief Modifies the given target using a raw text.
     * \param[in] targetName target name.
     * \param[in] rawBody raw contents of the target.
     * \param[in] mode Replace or Append.
     */
    void setRawTarget(const std::string& type, const std::string& targetName, const std::string& rawBody,
                      Mode mode = Mode::Replace)
    {
        validateIdentifier(type, "target type");
        validateIdentifier(targetName, "target name");

        std::string formattedBody = rawBody;
        if (!formattedBody.empty() && formattedBody.front() != '\n') {
            formattedBody.insert(formattedBody.begin(), '\n');
        }
        if (formattedBody.empty() || formattedBody.back() != '\n') {
            formattedBody.push_back('\n');
        }

        if (auto idx = findTargetIndex(targetName)) {
            if (nodes_[*idx].type != type) {
                throw std::runtime_error("Conflicting type for '" + targetName + "': is '" +
                                         nodes_[*idx].type + "', expects '" + type + "'.");
            }
            if (mode == Mode::Append) {
                nodes_[*idx].body += formattedBody;
            } else {
                nodes_[*idx].body = std::move(formattedBody);
            }
        } else {
            appendNewTargetNode(type, targetName, std::move(formattedBody));
        }
    }

    /** \brief Modifies the contents of a given target.
     * \param[in] targetName target name.
     * \param[in] gids List of neuron uint64_t ids. 
     * \param[in] mode Replace or Append.
     */
    void setCellTarget(const std::string& targetName, const std::vector<unsigned int>& gids, Mode mode = Mode::Replace)
    {
        validateIdentifier(targetName, "target name");

        std::set<uint64_t> finalGids(gids.begin(), gids.end());

        if (auto idx = findTargetIndex(targetName)) {
            if (nodes_[*idx].type != "Cell") {
                throw std::runtime_error("Conflicting type for '" + targetName + "': is '" +
                                         nodes_[*idx].type + "', not 'Cell'.");
            }
            if (mode == Mode::Append) {
                parseGidsIntoSet(nodes_[*idx].body, finalGids);
            }
            nodes_[*idx].body = formatGids(finalGids);
        } else {
            appendNewTargetNode("Cell", targetName, formatGids(finalGids));
        }
    }

    /** \brief Removes the given target from the file.
     * \param[in] targetName target name.
     */
    bool removeTarget(const std::string& targetName)
    {
        auto idx = findTargetIndex(targetName);
        if (!idx) {
            return false;
        }
        nodes_.erase(nodes_.begin() + static_cast<std::ptrdiff_t>(*idx));
        return true;
    }

    /** \brief Saves the targets to the file. Warning, overwrites!
     */
    void save() const
    {
        if (filepath_.has_parent_path() && !filepath_.parent_path().empty()) {
            fs::create_directories(filepath_.parent_path());
        }
        std::ofstream out(filepath_, std::ios::binary);
        if (!out) {
            throw std::runtime_error("Unable to open for write: " + filepath_.string());
        }

        for (const auto& node : nodes_) {
            if (node.kind == NodeKind::RawText) {
                out.write(node.rawText.data(), static_cast<std::streamsize>(node.rawText.size()));
            } else {
                out << "Target " << node.type << " " << node.name << "\n{" << node.body << "}";
            }
        }
    }

  private:
    enum class NodeKind
    {
        RawText,
        Target
    };

    struct Node
    {
        NodeKind kind;
        std::string rawText; // Used if kind == RawText (coments, spaces)
        std::string type;    // Used if kind == Target
        std::string name;    // Used if kind == Target
        std::string body;    // Contents between '{' y '}'
    };

    fs::path filepath_;
    std::vector<Node> nodes_;

    /** \brief Returns the index of the given target or invalid if not exists in the file.
     * \param[in] targetName target name. 
     */
    std::optional<size_t> findTargetIndex(const std::string& targetName) const
    {
        for (size_t i = 0; i < nodes_.size(); ++i) {
            if (nodes_[i].kind == NodeKind::Target && nodes_[i].name == targetName) {
                return i;
            }
        }
        return std::nullopt;
    }

    /** \brief Appends a new target to the file using raw text.
     * \param[in] type Type of target: Cell, Compartment, etc..
     * \param[in] name Name of the target.
     * \param[in] body Raw text of the target.
     */
    void appendNewTargetNode(std::string type, std::string name, std::string body)
    {
        // Make the append safe ensuring the other targets are kept in the file.
        if (!nodes_.empty()) {
            if (nodes_.back().kind == NodeKind::Target) {
                nodes_.push_back({NodeKind::RawText, "\n\n", "", "", ""});
            } else {
                std::string& tail = nodes_.back().rawText;
                while (!tail.empty() && (tail.back() == ' ' || tail.back() == '\t')) {
                    tail.pop_back();
                }
                if (tail.empty()) {
                    tail = "\n\n";
                } else if (tail.back() != '\n') {
                    tail += "\n\n";
                } else if (tail.size() < 2 || tail[tail.size() - 2] != '\n') {
                    tail += "\n";
                }
            }
        }

        nodes_.push_back({NodeKind::Target, "", std::move(type), std::move(name), std::move(body)});
        nodes_.push_back({NodeKind::RawText, "\n", "", "", ""});
    }

    /** \brief Helper method to load and parse the targets file.
     */
    void loadAndParse()
    {
        nodes_.clear();
        if (!fs::exists(filepath_)) {
            return;
        }

        std::ifstream in(filepath_, std::ios::binary | std::ios::ate);
        if (!in) {
            throw std::runtime_error("Can't read targets file: " + filepath_.string());
        }

        std::string content;
        auto size = in.tellg();
        if (size > 0) {
            content.resize(static_cast<size_t>(size));
            in.seekg(0, std::ios::beg);
            in.read(content.data(), size);
        }

        size_t pos = 0;
        size_t rawStart = 0;

        while (pos < content.size()) {
            if (content[pos] == '#') {
                size_t eol = content.find('\n', pos);
                pos = (eol == std::string::npos) ? content.size() : eol + 1;
                continue;
            }

            if (isWordAt(content, pos, "Target")) {
                size_t cursor = pos + 6;
                skipWhitespace(content, cursor);
                std::string_view type = readToken(content, cursor);
                skipWhitespace(content, cursor);
                std::string_view name = readToken(content, cursor);
                skipWhitespace(content, cursor);

                if (!type.empty() && !name.empty() && cursor < content.size() && content[cursor] == '{') {
                    size_t openBrace = cursor;
                    size_t closeBrace = content.find('}', openBrace + 1);
                    if (closeBrace == std::string::npos) {
                        throw std::runtime_error("Syntax error: no closing brace '}'.");
                    }

                    // Guardar el texto crudo anterior al bloque Target
                    if (pos > rawStart) {
                        nodes_.push_back({NodeKind::RawText, content.substr(rawStart, pos - rawStart), "", "", ""});
                    }

                    // Guardar el bloque Target
                    nodes_.push_back({NodeKind::Target, "", std::string(type), std::string(name),
                                      content.substr(openBrace + 1, closeBrace - (openBrace + 1))});

                    pos = closeBrace + 1;
                    rawStart = pos;
                    continue;
                }
            }
            ++pos;
        }

        if (rawStart < content.size()) {
            nodes_.push_back({NodeKind::RawText, content.substr(rawStart), "", "", ""});
        }
    }

    /** \brief Helper method to validate the given identifier.
     * \param[inout] id 
     * \param[inout] label Target label
     */
    static void validateIdentifier(const std::string& id, const std::string& label)
    {
        if (id.empty()) {
            throw std::invalid_argument("Identifier " + label + " cannot be empty.");
        }
        for (unsigned char c : id) {
            if (std::isspace(c) || c == '{' || c == '}' || c == '#') {
                throw std::invalid_argument("Invalid char in " + label + ": '" + id + "'");
            }
        }
    }

    /** \brief Returns true if the given character is a space.
     * \param[in] c Character to check.
     */
    static bool isSpace(char c)
    {
        return std::isspace(static_cast<int>(c)) != 0;
    }

    /** \brief Helper method to skip whitespaces
     * \param[in] sv String view to check.
     * \param[inout] pos Start position of the check. Returns next position after skipping the whitespace.
     */
    static void skipWhitespace(std::string_view sv, size_t& pos)
    {
        while (pos < sv.size() && isSpace(sv[pos])) {
            ++pos;
        }
    }

    /** \brief Returns true if the position at the given string is the given word.
     * \param[in] sv String to check
     * \param[in] pos Position in the string.
     * \param[in] word Word to check.
     */
    static bool isWordAt(std::string_view sv, size_t pos, std::string_view word)
    {
        if (pos + word.size() > sv.size()) {
            return false;
        }
        if (pos > 0 && !isSpace(sv[pos - 1]) && sv[pos - 1] != '}') {
            return false;
        }
        if (sv.substr(pos, word.size()) != word) {
            return false;
        }
        if (pos + word.size() < sv.size() && !isSpace(sv[pos + word.size()])) {
            return false;
        }
        return true;
    }

    /** \brief Returns the next token in the string.
     * \param[in] sv String to search.
     * \param[inout] pos Starting position. Returns next position after parse. 
     */
    static std::string_view readToken(std::string_view sv, size_t& pos)
    {
        size_t start = pos;
        while (pos < sv.size() && !isSpace(sv[pos]) && sv[pos] != '{' && sv[pos] != '}') {
            ++pos;
        }
        return sv.substr(start, pos - start);
    }

    /** \brief Parses and returns the ids in a target. */
    static void parseGidsIntoSet(std::string_view body, std::set<uint64_t>& outSet)
    {
        size_t i = 0;
        while (i < body.size()) {
            if (body[i] == '#') {
                size_t eol = body.find('\n', i);
                i = (eol == std::string_view::npos) ? body.size() : eol + 1;
                continue;
            }

            if (isSpace(body[i])) {
                ++i;
                continue;
            }

            size_t start = i;
            while (i < body.size() && !isSpace(body[i]) && body[i] != '#') {
                ++i;
            }

            std::string_view token = body.substr(start, i - start);
            if (token.size() > 1 && token[0] == 'a') {
                uint64_t val = 0;
                const char* begin = token.data() + 1;
                const char* end = token.data() + token.size();
                auto [ptr, ec] = std::from_chars(begin, end, val);
                if (ec == std::errc() && ptr == end) {
                    outSet.insert(val);
                }
            }
        }
    }

    /** \brief Returns the list of gids as a string. */
    static std::string formatGids(const std::set<uint64_t>& gids, size_t perLine = 10)
    {
        if (gids.empty()) {
            return "\n";
        }
        std::string out = "\n";
        size_t count = 0;
        char numBuf[32];
        for (uint64_t gid : gids) {
            out.append((count % perLine == 0) ? "    " : " ");
            out.push_back('a');
            auto [ptr, ec] = std::to_chars(numBuf, numBuf + sizeof(numBuf), gid);
            out.append(numBuf, static_cast<size_t>(ptr - numBuf));
            if (++count % perLine == 0) {
                out.push_back('\n');
            }
        }
        if (count % perLine != 0) {
            out.push_back('\n');
        }
        return out;
    }
};

/** \brief Usage example of the GenericTargetManager.
 */
// int main()
// {
//     try {
//         GenericTargetManager manager("user.target");
//         // 1. List all targets in the file
//         std::cout << "--- Targets ---\n";
//         for (const auto& t : manager.listTargets()) {
//             std::cout << "Type: " << t.type << " | Name: " << t.name << "\n";
//         }
//         // 2. Create or edit a Target Cell with neuron IDs
//         manager.setCellTarget("MyNeurons", {1, 5, 12, 42});
//         // 3. Create or edit a generic Target (ej. Section or Compartment)
//         manager.setRawTarget("Section", "Somas", "    a1 soma\n    a5 soma");
//         // 4. Create a compound Target Cell (one that references other targets by name)
//         manager.setRawTarget("Cell", "SuperGrupo", "    MisNeuronas L5_TTPC1");
//         // 5. Read target contents
//         if (manager.exists("Somas")) {
//             std::cout << "\n Content of Somas:" << manager.getRawBody("Somas");
//         }
//         // 6. Save changes
//         manager.save();
//     } catch (const std::exception& ex) {
//         std::cerr << "Error: " << ex.what() << "\n";
//         return 1;
//     }
//     return 0;
// }