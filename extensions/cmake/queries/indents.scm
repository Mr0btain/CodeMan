; Indentation; see the cpp pack's indents.scm for what the captures mean

[
  (if_condition)
  (foreach_loop)
  (while_loop)
  (function_def)
  (macro_def)
  (block_def)
  (normal_command)
  ; A body can start on the line before its first command, right after "else()"
  (body)
] @indent

[
  (elseif_command)
  (else_command)
  (endif_command)
  (endforeach_command)
  (endwhile_command)
  (endfunction_command)
  (endmacro_command)
  (endblock_command)
  ")"
] @outdent

[
  (bracket_argument)
  (bracket_comment)
  (line_comment)
  (quoted_argument)
] @indent.ignore
