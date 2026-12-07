#include "editor/EditModel.hpp"
#include "ext/Packs.hpp"
#include "syntax/Syntax.hpp"

#include <doctest/doctest.h>

#include <memory>
#include <string>

namespace {

/** An EditModel whose smart indentation comes from [language]'s indents query, parsed here and now */
struct Indenting {
    cm::EditModel model;
    std::unique_ptr<cm::Syntax> syntax;

    Indenting(const char* language, std::string text)
    {
        syntax = cm::Syntax::create(cm::packRegistry().language(language)->spec);
        REQUIRE(syntax);
        const std::size_t caret = text.find('|');
        if (caret != std::string::npos)
            text.erase(caret, 1);
        model.setText(text);
        model.setCaret(caret == std::string::npos ? 0 : caret);
        syntax->parse(model.buffer());
        model.smartIndent = [this](std::size_t boundary, std::size_t content, const cm::EditModel::IndentOf& indentOf) {
            return syntax->indentFor(model.buffer(), boundary, content, model.indentUnit(), indentOf);
        };
    }

    /** Presses Enter; the text, with "|" at the caret */
    std::string enter()
    {
        model.enter();
        std::string text = model.buffer().text();
        text.insert(model.primary().caret, "|");
        return text;
    }
};

std::string autoIndent(const char* language, const std::string& text)
{
    Indenting i(language, text);
    CHECK(i.model.autoIndentLines(true));
    return i.model.buffer().text();
}

} // namespace

TEST_CASE("Enter indents from the tree")
{
    // A block, opened and closed
    CHECK(Indenting("cpp", "void f() {|}").enter() == "void f() {\n    |\n}");
    // A statement ends: the next lines up with it
    CHECK(Indenting("cpp", "void f() {\n    int x = 1;|\n}").enter() == "void f() {\n    int x = 1;\n    |\n}");
    // A body without braces goes one in, and the line after it comes back
    CHECK(Indenting("cpp", "void f() {\n    if (x)|\n}").enter() == "void f() {\n    if (x)\n        |\n}");
    CHECK(Indenting("cpp", "void f() {\n    if (x)\n        foo();|\n}").enter() ==
          "void f() {\n    if (x)\n        foo();\n    |\n}");
    // A case goes on after its label
    CHECK(Indenting("cpp", "void f() {\n    switch (x) {\n    case 1:|\n    }\n}").enter() ==
          "void f() {\n    switch (x) {\n    case 1:\n        |\n    }\n}");
    // After an access specifier, members are one in from the class
    CHECK(Indenting("cpp", "class A {\npublic:|\n};").enter() == "class A {\npublic:\n    |\n};");
    // A namespace keeps the file's style: whatever its first member did
    CHECK(Indenting("cpp", "namespace n {\nint x;|\n}").enter() == "namespace n {\nint x;\n|\n}");
    CHECK(Indenting("cpp", "namespace n {\n    int x;|\n}").enter() == "namespace n {\n    int x;\n    |\n}");
    // A brace on its own line
    CHECK(Indenting("cpp", "void f()\n{|\n}").enter() == "void f()\n{\n    |\n}");
    // Text after the caret that closes the block goes back
    CHECK(Indenting("cpp", "void f() {\n    int x;|}").enter() == "void f() {\n    int x;\n|}");
}

TEST_CASE("where the tree can't say, Enter keeps the simple rule")
{
    // Inside a block comment the line keeps its indentation
    CHECK(Indenting("cpp", "  /* one|\n*/").enter() == "  /* one\n  |\n*/");
    // Broken code: the line's indentation, one more after an opening bracket
    CHECK(Indenting("cpp", "void f() {\n    foo(a,|").enter() == "void f() {\n    foo(a,\n    |");
}

TEST_CASE("auto-indent fixes every line")
{
    CHECK(autoIndent("cpp", "void f() {\nint x;\nif (y) {\nz();\n}\n}\n") ==
          "void f() {\n    int x;\n    if (y) {\n        z();\n    }\n}\n");
    CHECK(autoIndent("cpp", "void f() {\nif (x)\na();\nelse\nb();\n}\n") ==
          "void f() {\n    if (x)\n        a();\n    else\n        b();\n}\n");
    // A call continued on the next line
    CHECK(autoIndent("cpp", "int a = foo(1,\n2);\n") == "int a = foo(1,\n    2);\n");
    // Empty lines stay empty; a block comment's lines are left alone
    CHECK(autoIndent("cpp", "void f() {\n\n/*\n  x\n*/\n}\n") == "void f() {\n\n    /*\n  x\n*/\n}\n");
    CHECK(autoIndent("cmake", "if(A)\nx()\nelse()\ny()\nendif()\n") == "if(A)\n    x()\nelse()\n    y()\nendif()\n");
}

TEST_CASE("Java indents as C++ does")
{
    CHECK(Indenting("java", "class A {|}").enter() == "class A {\n    |\n}");
    CHECK(Indenting("java", "class A {\n    void f() {|}\n}").enter() == "class A {\n    void f() {\n        |\n    }\n}");
    CHECK(autoIndent("java", "class A {\nvoid f() {\nif (x) {\ny();\n} else {\nz();\n}\n}\n}\n") ==
          "class A {\n    void f() {\n        if (x) {\n            y();\n        } else {\n            z();\n        }\n    }\n}\n");
    CHECK(autoIndent("java", "class A {\nvoid f() {\nswitch (x) {\ncase 1:\na();\nbreak;\n}\n}\n}\n") ==
          "class A {\n    void f() {\n        switch (x) {\n            case 1:\n                a();\n                break;\n        }\n    }\n}\n");
}

TEST_CASE("Kotlin indents from its tree")
{
    CHECK(Indenting("kotlin", "class A {|}").enter() == "class A {\n    |\n}");
    CHECK(Indenting("kotlin", "fun f() {|}").enter() == "fun f() {\n    |\n}");
    CHECK(autoIndent("kotlin", "class A {\nfun f() {\nif (x) {\ny()\n}\n}\n}\n") ==
          "class A {\n    fun f() {\n        if (x) {\n            y()\n        }\n    }\n}\n");
}

TEST_CASE("the packs' indents queries compile")
{
    for (const char* id : {"cpp", "cmake", "java", "kotlin"}) {
        auto syntax = cm::Syntax::create(cm::packRegistry().language(id)->spec);
        REQUIRE(syntax);
        CHECK(syntax->hasIndents());
    }
}
