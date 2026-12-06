#pragma once

// The CMake tool window: the last configure's output, a line at a time as it comes, with CMake's errors and warnings
// colored; and, for a project that isn't trusted yet, a banner asking before anything runs.

#include <functional>
#include <memory>
#include <string>

namespace Rml {
class Element;
} // namespace Rml

namespace cm {

class CMakeView {
public:
    explicit CMakeView(Rml::Element* content);

    /** Starts over ([start]) or adds [text] */
    void output(const std::string& text, bool start);
    /** Shows or hides the banner asking to trust the project; [makefile]: it asks about make, not CMake */
    void showTrust(bool show, bool makefile = false);
    std::size_t lineCount() const { return lines_; }
    void focus();

    std::function<void()> onTrust;

private:
    void addLine(const std::string& line);

    Rml::Element* banner_ = nullptr;
    Rml::Element* bannerText_ = nullptr;
    Rml::Element* trustButton_ = nullptr;
    Rml::Element* log_ = nullptr;
    std::string partial_;
    std::size_t lines_ = 0;
    // The warning or error a line belongs to: CMake indents what follows the first line
    std::string tone_;
    std::shared_ptr<char> alive_ = std::make_shared<char>(0);
};

} // namespace cm
