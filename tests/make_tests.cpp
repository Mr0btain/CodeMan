#include "TempDir.hpp"
#include "project/Make.hpp"

#include <doctest/doctest.h>

namespace fs = std::filesystem;

namespace {

// GNU Make 4.4.1's `make -pRrq .DEFAULT`, cut down, for the Makefile below
const char* kDatabase = R"(# GNU Make 4.4.1
# Make data base, printed on Sun Dec  6 12:02:08 2026

# Variables

MAKEFILE_LIST := Makefile common.mk
.DEFAULT_GOAL := all

# Files

# Not a target:
Makefile:
#  Implicit rule search has been done.

# Not a target:
util.o:
#  Implicit rule search has not been done.

clean:
#  Phony target (prerequisite of .PHONY).
#  recipe to execute (from 'Makefile', line 21):
	rm -f *.o hello libutil.a

# Not a target:
.DEFAULT:
#  Command line target.

all: hello libutil.a sub
#  Phony target (prerequisite of .PHONY).

main.o: main.cpp
#  recipe to execute (from 'Makefile', line 12):
	$(CXX) -c $< -o $@

tool: tool.c
#  recipe to execute (from 'Makefile', line 15):
	cd sub && $(CC) -o ../tool ../tool.c

hello: main.o util.o
#  recipe to execute (from 'Makefile', line 6):
	$(CXX) $(CXXFLAGS) -o $@ $^

libutil.a: util.o
	ar rcs $@ $^

libgone.a:

sub:
#  Phony target (prerequisite of .PHONY).
	$(MAKE) -C sub

%.o: %.cpp

.PHONY: all clean sub

# files hash-table stats:
# Load=8/1024=1%
# Finished Make data base on Sun Dec  6 12:02:08 2026
)";

const char* kMakefile = R"(CXXFLAGS = -Wall
.PHONY: all clean sub
all: hello libutil.a sub

hello: main.o util.o
	$(CXX) $(CXXFLAGS) -o $@ $^

libutil.a: util.o
	ar rcs $@ $^

tool: tool.c
	cd sub && $(CC) -o ../tool ../tool.c

sub:
	$(MAKE) -C sub

clean:
	rm -f *.o hello libutil.a
)";

const char* kDryRun = R"(make: Entering directory '/p'
g++ -Wall -g -Iinclude -c main.cpp -o main.o
ccache g++ -Wall -g -Iinclude -c util.cpp -o util.o
g++ -Wall -g -Iinclude -o hello main.o util.o
ar rcs libutil.a util.o
make -C sub
make[1]: Entering directory '/p/sub'
cc -c x.c -o x.o && cc x.o -o x
gcc -MM x.c > x.d
make[1]: Leaving directory '/p/sub'
cd sub && cc -DX="a b" -o ../tool ../tool.c 2>&1
gcc -shared -fPIC \
  -o libplug.so plug.c
make: *** No rule to make target 'missing.c', needed by 'gone'.
make: Leaving directory '/p'
)";

} // namespace

TEST_CASE("splitting shell commands")
{
    using Commands = std::vector<std::vector<std::string>>;
    CHECK(cm::splitShellCommands("cc -c a.c -o a.o") == Commands{{"cc", "-c", "a.c", "-o", "a.o"}});
    CHECK(cm::splitShellCommands("cd sub && cc -DX=\"a b\" x.c; echo 'done ok' | tee log") ==
          Commands{{"cd", "sub"}, {"cc", "-DX=a b", "x.c"}, {"echo", "done ok"}, {"tee", "log"}});
    CHECK(cm::splitShellCommands("cc a.c 2>&1 >out.txt || true") == Commands{{"cc", "a.c"}, {"true"}});
    CHECK(cm::splitShellCommands("gcc -MM x.c > x.d") == Commands{{"gcc", "-MM", "x.c"}});
    CHECK(cm::splitShellCommands("cc a\\ b.c &") == Commands{{"cc", "a b.c"}});
    CHECK(cm::splitShellCommands("").empty());
}

TEST_CASE("make's database")
{
    const cm::MakeDatabase db = cm::parseMakeDatabase(kDatabase, "/p", kMakefile);
    REQUIRE(db.ok);
    CHECK(db.defaultGoal == "all");
    CHECK(db.makefiles == std::vector<fs::path>{"/p/Makefile", "/p/common.mk"});
    CHECK(db.phony == std::vector<std::string>{"all", "clean", "sub"});
    // The default goal first, then in the Makefile's order; not files, objects, patterns or special targets
    CHECK(db.targets == std::vector<std::string>{"all", "hello", "libutil.a", "tool", "sub", "clean", "libgone.a"});

    CHECK_FALSE(cm::parseMakeDatabase("Makefile:3: *** missing separator.  Stop.\n", "/p").ok);
}

TEST_CASE("make's dry run")
{
    const cm::MakeDryRun run = cm::parseMakeDryRun(kDryRun, "/p");
    REQUIRE(run.commands.size() == 5);
    CHECK(run.commands[0]["directory"] == "/p");
    CHECK(run.commands[0]["file"] == "/p/main.cpp");
    CHECK(run.commands[0]["arguments"] == nlohmann::json{"g++", "-Wall", "-g", "-Iinclude", "-c", "main.cpp", "-o", "main.o"});
    // ccache is left out
    CHECK(run.commands[1]["arguments"][0] == "g++");
    CHECK(run.commands[2]["directory"] == "/p/sub");
    CHECK(run.commands[2]["file"] == "/p/sub/x.c");
    // cd changes the folder for what follows on the line
    CHECK(run.commands[3]["directory"] == "/p/sub");
    CHECK(run.commands[3]["file"] == "/p/tool.c");
    CHECK(run.commands[3]["arguments"][1] == "-DX=a b");
    // A line continued with a backslash
    CHECK(run.commands[4]["file"] == "/p/plug.c");

    REQUIRE(run.outputs.size() == 5);
    using Kind = cm::MakeOutput::Kind;
    CHECK((run.outputs[0].path == "/p/hello" && run.outputs[0].kind == Kind::Executable));
    CHECK((run.outputs[1].path == "/p/libutil.a" && run.outputs[1].kind == Kind::StaticLibrary));
    CHECK((run.outputs[2].path == "/p/sub/x" && run.outputs[2].kind == Kind::Executable));
    CHECK((run.outputs[3].path == "/p/tool" && run.outputs[3].kind == Kind::Executable));
    CHECK((run.outputs[4].path == "/p/libplug.so" && run.outputs[4].kind == Kind::SharedLibrary));

    REQUIRE(run.errors.size() == 1);
    CHECK(run.errors[0].find("No rule to make target") != std::string::npos);
}

TEST_CASE("a Makefile project's model")
{
    const cm::MakeDatabase db = cm::parseMakeDatabase(kDatabase, "/p", kMakefile);
    const cm::MakeDryRun run = cm::parseMakeDryRun(kDryRun, "/p");
    const cm::CMakeModel model = cm::makeModel(db, run, "/p");
    CHECK(model.ok);
    std::vector<std::string> names;
    for (const cm::CMakeTarget& t : model.targets)
        names.push_back(t.name);
    // libgone.a: nothing writes it
    CHECK(names == std::vector<std::string>{"all", "hello", "libutil.a", "tool", "sub", "clean"});
    REQUIRE(model.target("hello"));
    CHECK(model.target("hello")->type == "EXECUTABLE");
    CHECK(model.target("hello")->artifacts == std::vector<fs::path>{"/p/hello"});
    CHECK(model.target("tool")->type == "EXECUTABLE");
    CHECK(model.target("libutil.a")->type == "STATIC_LIBRARY");
    CHECK(model.target("all")->type == "UTILITY");
    CHECK(model.cmakeFiles.size() == 2);
}

TEST_CASE("make commands")
{
    using cm::BuildAction;
    CHECK(cm::makeBuildCommand("make", "", BuildAction::Build, 8) == std::vector<std::string>{"make", "-j8", "-w"});
    CHECK(cm::makeBuildCommand("make", "hello", BuildAction::Rebuild, 2) ==
          std::vector<std::string>{"make", "-j2", "-w", "-B", "hello"});
    CHECK(cm::makeBuildCommand("make", "hello", BuildAction::Clean, 0) ==
          std::vector<std::string>{"make", "-j1", "-w", "clean"});
    CHECK(cm::makeDryRunCommand("make") == std::vector<std::string>{"make", "-n", "-B", "-k", "-w"});
}

TEST_CASE("finding a project's Makefile and compile_commands.json")
{
    TempDir dir;
    CHECK(cm::findMakefile(dir.path).empty());
    CHECK(cm::findCompileCommands(dir.path).empty());
    dir.write("Makefile", "all:\n");
    CHECK(cm::findMakefile(dir.path) == dir.path / "Makefile");
    CHECK(cm::isMakefileProject(dir.path));
    dir.write("GNUmakefile", "all:\n");
    CHECK(cm::findMakefile(dir.path) == dir.path / "GNUmakefile");
    dir.write("CMakeLists.txt", "project(x)\n");
    CHECK_FALSE(cm::isMakefileProject(dir.path));

    dir.write("zeta/compile_commands.json", "[]");
    dir.write(".hidden/compile_commands.json", "[]");
    CHECK(cm::findCompileCommands(dir.path) == dir.path / "zeta/compile_commands.json");
    dir.write("build/compile_commands.json", "[]");
    CHECK(cm::findCompileCommands(dir.path) == dir.path / "build/compile_commands.json");
    dir.write("compile_commands.json", "[]");
    CHECK(cm::findCompileCommands(dir.path) == dir.path / "compile_commands.json");
}
