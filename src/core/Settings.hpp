#pragma once

// Settings in three layers, each a JSON object: CodeMan's defaults, then the user's settings.json, then the
// project's .codeman/settings.json. A lookup takes the topmost layer that has the key. Keys are dotted paths
// ("editor.tabSize"), looked up as nested objects, or as a flat key with dots in it if that's how the file says it.
//
// Files may have line and block comments. Writing goes to the user layer and saves its file through a temporary file,
// so a crash never leaves half a file.

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

class Settings {
public:
    using Json = nlohmann::json;

    enum class Layer { Defaults, User, Project };

    Settings();

    /** The user's settings file; read now, and written by set() */
    void loadUser(const std::filesystem::path& file);
    /** The project's settings file, or none (empty path) */
    void loadProject(const std::filesystem::path& file);
    /** Reads both files again, after they changed on disk */
    void reload();

    /** The value for [key] from the topmost layer that has it, or null */
    Json value(std::string_view key) const;

    template <typename T>
    T get(std::string_view key, T fallback) const
    {
        const Json found = value(key);
        if (found.is_null())
            return fallback;
        try {
            return found.get<T>();
        } catch (const Json::exception&) {
            return fallback;
        }
    }

    /**
     * [key] from the user's settings or the defaults, never the project's. For settings that say what to run (a
     * language server's program and arguments): a project's .codeman/settings.json comes with whatever was cloned,
     * and opening a project mustn't run something it names
     */
    Json userValue(std::string_view key) const;
    template <typename T>
    T getFromUser(std::string_view key, T fallback) const
    {
        const Json found = userValue(key);
        if (found.is_null())
            return fallback;
        try {
            return found.get<T>();
        } catch (const Json::exception&) {
            return fallback;
        }
    }

    /** Sets [key] in the user layer and saves the user file. False if it couldn't be written */
    bool set(std::string_view key, Json value);

    /** Runs after any change: set(), loads and reloads */
    void onChange(std::function<void()> handler) { handlers_.push_back(std::move(handler)); }

    const Json& layer(Layer layer) const { return layers_[int(layer)]; }
    const std::filesystem::path& userFile() const { return userFile_; }
    /** The last problem reading a file ("settings.json line 4: ..."), for a notice; empty if none */
    const std::string& error() const { return error_; }

    /** CodeMan's defaults, as a commented settings file the user can read */
    static const char* defaultsText();

private:
    void changed();
    Json read(const std::filesystem::path& file);

    Json layers_[3];
    std::filesystem::path userFile_;
    std::filesystem::path projectFile_;
    std::string error_;
    std::vector<std::function<void()>> handlers_;
};

/** Parses JSON that may have comments and trailing commas; null on error, with [error] saying where */
nlohmann::json parseJsonc(std::string_view text, std::string* error = nullptr);

/** Writes [text] to [file] through a temporary file in the same folder, so readers never see half of it */
bool writeFileAtomically(const std::filesystem::path& file, std::string_view text);

} // namespace cm
