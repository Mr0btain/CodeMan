; The Structure window's items. @item.<kind> is the whole declaration, @name what the list shows, and @context the
; words shown before it, muted. Kinds: class, interface, enum, function, field
(class_declaration "class" @context name: (_) @name) @item.class
(record_declaration "record" @context name: (_) @name) @item.class
(interface_declaration "interface" @context name: (_) @name) @item.interface
(annotation_type_declaration "@interface" @context name: (_) @name) @item.interface
(enum_declaration "enum" @context name: (_) @name) @item.enum

(method_declaration name: (_) @name) @item.function
(constructor_declaration name: (_) @name) @item.function
(compact_constructor_declaration name: (_) @name) @item.function
(annotation_type_element_declaration name: (_) @name) @item.function

(field_declaration declarator: (variable_declarator name: (_) @name)) @item.field
(constant_declaration declarator: (variable_declarator name: (_) @name)) @item.field
(enum_constant name: (_) @name) @item.field
