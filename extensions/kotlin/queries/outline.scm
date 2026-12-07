; The Structure window's items. @item.<kind> is the whole declaration, @name what the list shows, and @context the
; words shown before it, muted. Kinds: class, interface, enum, type, function, field
(class_declaration "class" @context (type_identifier) @name) @item.class
(class_declaration "interface" @context (type_identifier) @name) @item.interface
(object_declaration "object" @context (type_identifier) @name) @item.class
(companion_object "companion" @name) @item.class
(type_alias "typealias" @context (type_identifier) @name) @item.type

; A function's name is its only identifier of its own: a receiver is a type, parameters are in their list
(function_declaration (simple_identifier) @name) @item.function
(secondary_constructor "constructor" @name) @item.function

; Properties of a class or the file, not a function's local variables
(class_body (property_declaration (variable_declaration (simple_identifier) @name)) @item.field)
(source_file (property_declaration (variable_declaration (simple_identifier) @name)) @item.field)
(class_parameter (binding_pattern_kind) (simple_identifier) @name) @item.field
(enum_entry (simple_identifier) @name) @item.field
