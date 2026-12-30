;; limits: calls through a closure variable, operators, key paths, property wrappers and macros are not followed.
;; ANTS-5734 § 2.4 — trace queries for Swift. Starts from upstream's tags.scm. A struct, an enum, an actor and an extension are class_declaration nodes too.

(class_declaration name: (type_identifier) @name) @definition.class
(protocol_declaration name: (type_identifier) @name) @definition.type
(typealias_declaration name: (type_identifier) @name) @definition.type
(macro_declaration (simple_identifier) @name) @definition.macro
;; First, so that it wins over the next pattern: an extension is no class of its own.
(class_body (function_declaration name: (simple_identifier) @name) @definition.method)
(function_declaration name: (simple_identifier) @name) @definition.function
(init_declaration "init" @name) @definition.method
(protocol_function_declaration name: (simple_identifier) @name) @declaration.method
(protocol_property_declaration name: (pattern bound_identifier: (simple_identifier) @name)) @declaration.field
(associatedtype_declaration name: (type_identifier) @name) @declaration.type
(enum_entry name: (simple_identifier) @name) @definition.constant
(class_body (property_declaration name: (pattern bound_identifier: (simple_identifier) @name)) @definition.field)
(enum_class_body (property_declaration name: (pattern bound_identifier: (simple_identifier) @name)) @definition.field)
(source_file (property_declaration name: (pattern bound_identifier: (simple_identifier) @name)) @definition.variable)

(class_declaration name: (type_identifier) @name body: (_)) @scope
(class_declaration name: (user_type (type_identifier) @name .) body: (_)) @scope
(protocol_declaration name: (type_identifier) @name body: (_)) @scope

(call_expression . (simple_identifier) @name) @reference.call
(call_expression
  . (navigation_expression suffix: (navigation_suffix suffix: (simple_identifier) @name))) @reference.call
(call_expression . (prefix_expression target: (simple_identifier) @name)) @reference.call
(constructor_expression constructed_type: (user_type (type_identifier) @name)) @reference.call

(import_declaration (identifier) @path) @reference.import
