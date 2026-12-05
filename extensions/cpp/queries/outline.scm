; The Structure window's items. @item.<kind> is the whole declaration, @name what the list shows, and @context the
; words shown before it, muted. Kinds: namespace, class, struct, union, enum, concept, type, macro, function, field
(namespace_definition "namespace" @context name: (_) @name) @item.namespace
(class_specifier "class" @context name: (_) @name body: (_)) @item.class
(struct_specifier "struct" @context name: (_) @name body: (_)) @item.struct
(union_specifier "union" @context name: (_) @name body: (_)) @item.union
(enum_specifier "enum" @context name: (_) @name body: (_)) @item.enum
(concept_definition "concept" @context name: (_) @name) @item.concept
(alias_declaration "using" @context name: (_) @name) @item.type
(type_definition "typedef" @context declarator: (_) @name) @item.type
(preproc_def "#define" @context name: (_) @name) @item.macro
(preproc_function_def "#define" @context name: (_) @name) @item.macro

(function_definition declarator: (function_declarator declarator: (_) @name)) @item.function
(function_definition declarator: (pointer_declarator declarator: (function_declarator declarator: (_) @name))) @item.function
(function_definition declarator: (reference_declarator (function_declarator declarator: (_) @name))) @item.function
(declaration declarator: (function_declarator declarator: (_) @name)) @item.function
(field_declaration declarator: (function_declarator declarator: (_) @name)) @item.function
(template_declaration (declaration declarator: (function_declarator declarator: (_) @name))) @item.function

(field_declaration declarator: (field_identifier) @name) @item.field
