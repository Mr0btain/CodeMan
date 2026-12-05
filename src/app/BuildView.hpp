#pragma once

// The Build tool window: the last build's output as it comes. Compiler and linker messages are colored by severity,
// and clicking one that names a file opens it there. The oldest lines go past 20,000.

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class BuildView {
public:
    explicit BuildView(Rml::Element* content);

    void clear();
    /**
     * Adds a line; [problem] is its index in the build's problems, -1 for plain output. [tone] is "error", "warning",
     * "note", "success" or empty. [clickable] lines open their problem
     */
    void addLine(const std::string& text, int problem, const std::string& tone, bool clickable);
    std::size_t lineCount() const { return lines_; }
    void focus();

    std::function<void(int problem)> onOpen;

private:
    Rml::Element* log_ = nullptr;
    std::size_t lines_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
