; The Structure window's items (see the cpp pack's outline.scm for the captures)
(function_def (function_command (function) @context (argument_list . (argument) @name))) @item.function
(macro_def (macro_command (macro) @context (argument_list . (argument) @name))) @item.function

(normal_command
  (identifier) @context
  (argument_list . (argument) @name)
  (#match? @context "^[pP][rR][oO][jJ][eE][cC][tT]$")) @item.namespace

(normal_command
  (identifier) @context
  (argument_list . (argument) @name)
  (#match? @context "^([aA][dD][dD]_[eE][xX][eE][cC][uU][tT][aA][bB][lL][eE]|[aA][dD][dD]_[lL][iI][bB][rR][aA][rR][yY]|[aA][dD][dD]_[cC][uU][sS][tT][oO][mM]_[tT][aA][rR][gG][eE][tT])$")) @item.target

(normal_command
  (identifier) @context
  (argument_list . (argument) @name)
  (#match? @context "^[oO][pP][tT][iI][oO][nN]$")) @item.field
