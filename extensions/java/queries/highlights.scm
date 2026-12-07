; Java highlighting, from tree-sitter-java's own (MIT), with parameters, fields and punctuation. Later patterns win
; over earlier ones for the same node, so the general ones come first.

(identifier) @variable

; Parameters and fields

(formal_parameter name: (identifier) @variable.parameter)
(spread_parameter (variable_declarator name: (identifier) @variable.parameter))
(lambda_expression parameters: (identifier) @variable.parameter)
(inferred_parameters (identifier) @variable.parameter)
(catch_formal_parameter name: (identifier) @variable.parameter)

(field_declaration declarator: (variable_declarator name: (identifier) @property))
(field_access field: (identifier) @property)
(enum_constant name: (identifier) @constant)

; ALL_CAPS names are constants, fields or not
((identifier) @constant
 (#match? @constant "^_*[A-Z][A-Z\\d_]+$"))

; Methods

(method_declaration name: (identifier) @function.method)
(method_invocation name: (identifier) @function.method)
(method_reference (identifier) @function.method .)
(super) @function.builtin

; Annotations

(annotation name: (identifier) @attribute)
(marker_annotation name: (identifier) @attribute)
(annotation name: (scoped_identifier) @attribute)
(marker_annotation name: (scoped_identifier) @attribute)
"@" @attribute

; Types

(type_identifier) @type

(interface_declaration name: (identifier) @type)
(class_declaration name: (identifier) @type)
(enum_declaration name: (identifier) @type)
(record_declaration name: (identifier) @type)
(annotation_type_declaration name: (identifier) @type)
(constructor_declaration name: (identifier) @type)
(compact_constructor_declaration name: (identifier) @type)

((field_access object: (identifier) @type)
 (#match? @type "^[A-Z][a-z]"))
((scoped_identifier scope: (identifier) @type)
 (#match? @type "^[A-Z][a-z]"))
((method_invocation object: (identifier) @type)
 (#match? @type "^[A-Z][a-z]"))
((method_reference . (identifier) @type)
 (#match? @type "^[A-Z][a-z]"))

[
  (boolean_type)
  (integral_type)
  (floating_point_type)
  (void_type)
] @type.builtin

; Packages and imports

(package_declaration (scoped_identifier) @namespace)
(package_declaration (identifier) @namespace)
(import_declaration (scoped_identifier) @namespace)
(import_declaration (identifier) @namespace)

; Builtins and literals

(this) @variable.builtin

[
  (hex_integer_literal)
  (decimal_integer_literal)
  (octal_integer_literal)
  (binary_integer_literal)
  (decimal_floating_point_literal)
  (hex_floating_point_literal)
] @number

[
  (character_literal)
  (string_literal)
] @string
(escape_sequence) @string.escape

[
  (true)
  (false)
  (null_literal)
] @constant.builtin

[
  (line_comment)
  (block_comment)
] @comment

; Keywords

[
  "abstract"
  "assert"
  "break"
  "case"
  "catch"
  "class"
  "continue"
  "default"
  "do"
  "else"
  "enum"
  "exports"
  "extends"
  "final"
  "finally"
  "for"
  "if"
  "implements"
  "import"
  "instanceof"
  "interface"
  "module"
  "native"
  "new"
  "non-sealed"
  "open"
  "opens"
  "package"
  "permits"
  "private"
  "protected"
  "provides"
  "public"
  "requires"
  "record"
  "return"
  "sealed"
  "static"
  "strictfp"
  "switch"
  "synchronized"
  "throw"
  "throws"
  "to"
  "transient"
  "transitive"
  "try"
  "uses"
  "volatile"
  "when"
  "while"
  "with"
  "yield"
] @keyword

; Operators and punctuation

[
  "=" "+=" "-=" "*=" "/=" "%=" "&=" "|=" "^=" "<<=" ">>=" ">>>="
  "==" "!=" "<" ">" "<=" ">="
  "+" "-" "*" "/" "%" "++" "--"
  "&&" "||" "!" "&" "|" "^" "~" "<<" ">>" ">>>"
  "?" ":" "->" "::"
] @operator

[";" "." ","] @delimiter
