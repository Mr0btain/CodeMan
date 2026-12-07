; Indentation, as for C++ (see the cpp pack's indents.scm for what each capture means)

[
  (class_body)
  (enum_class_body)
  (function_body)
  (lambda_literal)
  (when_expression)
  (control_structure_body)
  (value_arguments)
  (function_value_parameters)
  (parenthesized_expression)
  (collection_literal)
] @indent

[
  "}"
  ")"
  "]"
  "{"
  "else"
] @outdent

[
  (multiline_comment)
  (string_literal)
] @indent.ignore
