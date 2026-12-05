; Indentation. A new line, or a line being re-indented, is placed relative to the innermost node that holds it and
; starts on an earlier line:
;
; @indent         Lines inside the node go one level in from the line it starts on. Several on one line count once,
;                 so "if (x) {" is one level, and so is "foo([] {".
; @outdent        A line that starts with this goes back to the level of the line the holding node starts on: a
;                 closing bracket, "else", an access specifier.
; @indent.open    The node goes on after its last line: a line right after "case 1:" or its last statement is still
;                 in the case.
; @indent.ignore  Lines inside it are left alone: comments and strings.
;
; A line with a sibling before it (a statement, a field, an argument on its own line) lines up with that sibling, so
; whatever style the file already has (indented namespaces, say) carries on.

[
  (compound_statement)
  (field_declaration_list)
  (enumerator_list)
  (initializer_list)
  (argument_list)
  (parameter_list)
  (template_parameter_list)
  (template_argument_list)
  (condition_clause)
  (parenthesized_expression)
  (case_statement)
  (if_statement)
  (else_clause)
  (for_statement)
  (for_range_loop)
  (while_statement)
  (do_statement)
  (expression_statement)
  (declaration)
  (field_declaration)
  (return_statement)
] @indent

[
  "}"
  ")"
  "]"
  "{"
  "else"
  (access_specifier)
] @outdent

(case_statement) @indent.open

[
  (comment)
  (string_literal)
  (raw_string_literal)
  (char_literal)
] @indent.ignore
