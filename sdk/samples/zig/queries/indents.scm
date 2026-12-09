; Indentation (see extensions/cpp/queries/indents.scm for the captures). CodeMan's own.

[
  (block)
  (struct_declaration)
  (enum_declaration)
  (union_declaration)
  (opaque_declaration)
  (error_set_declaration)
  (switch_expression)
  (initializer_list)
  (parameters)
  (arguments)
  (call_expression)
] @indent

["}" ")" "]"] @outdent

[
  (comment)
  (multiline_string)
  (string)
] @indent.ignore
