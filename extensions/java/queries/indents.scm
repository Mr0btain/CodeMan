; Indentation, as for C++ (see the cpp pack's indents.scm for what each capture means)

[
  (class_body)
  (interface_body)
  (enum_body)
  (annotation_type_body)
  (constructor_body)
  (block)
  (switch_block)
  (array_initializer)
  (argument_list)
  (formal_parameters)
  (parenthesized_expression)
  (switch_block_statement_group)
  (switch_rule)
  (if_statement)
  (for_statement)
  (enhanced_for_statement)
  (while_statement)
  (do_statement)
  (expression_statement)
  (local_variable_declaration)
  (field_declaration)
  (return_statement)
  (module_body)
] @indent

[
  "}"
  ")"
  "]"
  "{"
  "else"
] @outdent

(switch_block_statement_group) @indent.open

[
  (line_comment)
  (block_comment)
  (string_literal)
] @indent.ignore
