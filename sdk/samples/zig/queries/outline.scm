; The Structure window's items (see extensions/cpp/queries/outline.scm for the captures). CodeMan's own.
(variable_declaration (identifier) @name (struct_declaration)) @item.struct
(variable_declaration (identifier) @name (enum_declaration)) @item.enum
(variable_declaration (identifier) @name (union_declaration)) @item.union
(variable_declaration (identifier) @name (opaque_declaration)) @item.type
(variable_declaration (identifier) @name (error_set_declaration)) @item.enum
(function_declaration "fn" @context name: (identifier) @name) @item.function
(test_declaration "test" @context [(string) (identifier)] @name) @item.function
(container_field name: (_) @name) @item.field
