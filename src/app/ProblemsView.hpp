#pragma once

// The Problems tool window: language servers' diagnostics, by file. Errors first, then warnings, then the rest, each
// file's in line order. Clicking a problem opens its file there.

#include "lsp/LspClient.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class ProblemsView {
public:
    explicit ProblemsView(Rml::Element* list);

    /** Shows [problems]; [relative] gives a file's folder as the project shows it */
    void show(const std::map<std::filesystem::path, std::vector<Diagnostic>>& problems,
              const std::function<std::string(const std::filesystem::path&)>& relative);
    int errors() const { return errors_; }
    int warnings() const { return warnings_; }
    std::size_t rowCount() const { return rows_.size(); }

    std::function<void(const std::filesystem::path& file, const Diagnostic& problem)> onOpen;

private:
    Rml::Element* list_;
    struct Row {
        std::filesystem::path file;
        Diagnostic problem;
    };
    std::vector<Row> rows_;
    int errors_ = 0, warnings_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
