#pragma once

// What CodeMan knows of a Java project without running its build: whether it has a Gradle or Maven build, and where
// its source folders are, from the package each .java file declares.

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cm {

/** A Gradle or Maven build at [root] (pom.xml, build.gradle(.kts), settings.gradle(.kts)) */
bool isJavaBuildProject(const std::filesystem::path& root);

/** The package a Java file declares ("com.example.app"), from its text; empty for the default package */
std::string javaPackageOf(std::string_view text);

/**
 * The source folders of the .java files among [files] (relative to [root], with forward slashes): each file's
 * folder less its package's ("src/main/java" for src/main/java/com/x/A.java in package com.x), or its own folder
 * when the two don't agree. Relative, sorted, each once. Reads the start of at most [limit] files
 */
std::vector<std::string> javaSourceFolders(const std::filesystem::path& root, const std::vector<std::string>& files,
                                           std::size_t limit = 5000);

} // namespace cm
