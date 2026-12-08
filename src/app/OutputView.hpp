#pragma once

// A tool window's output, a line at a time as it comes: the Build window's, and the Run window's. Problems (compiler
// errors, or file:line in a program's output) are colored by severity, and clicking one that names a file opens it
// there. The oldest lines go past 20,000. The Run window adds a field under the output that sends what's typed to the
// program's input.

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class OutputView {
public:
    /** [input]: a field for the program's input under the output, saying [placeholder] when empty */
    explicit OutputView(Rml::Element* content, bool input = false, const std::string& placeholder = {});

    void clear();
    /**
     * Adds a line; [problem] is its index in the build's problems, -1 for plain output. [tone] is "error", "warning",
     * "note", "success", "echo" (typed input) or empty. [clickable] lines open their problem
     */
    void addLine(const std::string& text, int problem, const std::string& tone, bool clickable);
    std::size_t lineCount() const { return lines_; }
    /** Whether a line kept says exactly [text], for tests */
    bool hasLine(const std::string& text) const;
    /** Turns the input field on while a program runs */
    void setInputEnabled(bool enabled);
    void focus();
    void focusInput();

    std::function<void(int problem)> onOpen;
    /** A line typed in the input field (without its newline) */
    std::function<void(const std::string& line)> onInput;

private:
    Rml::Element* log_ = nullptr;
    Rml::Element* input_ = nullptr;
    std::size_t lines_ = 0;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
