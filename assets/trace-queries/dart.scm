;; limits: calls through a variable that holds a function, call(), operators, and functions a macro or build step writes are not followed.
;; ANTS-5734 § 2.4 — trace queries for Dart. A body is its signature's next sibling, so @body carries a definition to its end.

(class_definition name: (identifier) @name) @definition.class
(mixin_declaration (mixin) . (identifier) @name) @definition.class
(enum_declaration name: (identifier) @name) @definition.type
(extension_declaration name: (identifier) @name) @definition.type
(extension_type_declaration name: (identifier) @name) @definition.type
(type_alias . (type_identifier) @name) @definition.type
(enum_constant name: (identifier) @name) @definition.constant
(static_final_declaration . (identifier) @name) @definition.constant
(declaration
  (initialized_identifier_list (initialized_identifier . (identifier) @name))) @definition.field
(program (initialized_identifier_list (initialized_identifier . (identifier) @name)) @definition.variable)

([(function_signature name: (identifier) @name)
  (getter_signature name: (identifier) @name)
  (setter_signature name: (identifier) @name)] @definition.function
 . (function_body) @body)
((method_signature
  [(function_signature name: (identifier) @name)
   (getter_signature name: (identifier) @name)
   (setter_signature name: (identifier) @name)
   (constructor_signature name: (identifier) @name . parameters: (_))
   (factory_constructor_signature (identifier) @name . (formal_parameter_list))]) @definition.method
 . (function_body) @body)
(declaration (constructor_signature name: (identifier) @name . parameters: (_))) @definition.method
(declaration
  [(constant_constructor_signature name: (identifier) @name . (formal_parameter_list))
   (redirecting_factory_constructor_signature (identifier) @name . (formal_parameter_list))]) @definition.method
(declaration
  [(function_signature name: (identifier) @name)
   (getter_signature name: (identifier) @name)
   (setter_signature name: (identifier) @name)]) @declaration.method

(class_definition name: (identifier) @name body: (_)) @scope
(mixin_declaration (mixin) . (identifier) @name (class_body)) @scope
(enum_declaration name: (identifier) @name body: (_)) @scope
(extension_declaration name: (identifier) @name body: (_)) @scope
(extension_type_declaration name: (identifier) @name body: (_)) @scope

((identifier) @name @reference.call . (selector (argument_part)))
((selector [(unconditional_assignable_selector (identifier) @name)
            (conditional_assignable_selector (identifier) @name)]) @reference.call
 . (selector (argument_part)))
((unconditional_assignable_selector (identifier) @name) @reference.call . (selector (argument_part)))
(cascade_section (cascade_selector (identifier) @name) . (argument_part)) @reference.call
(new_expression (type_identifier) @name) @reference.call
(const_object_expression (type_identifier) @name) @reference.call
(new_expression (type_identifier) (identifier) @name) @reference.call
(const_object_expression (type_identifier) (identifier) @name) @reference.call

(import_or_export (_ (_ (configurable_uri (uri (string_literal) @path))))) @reference.import
(import_or_export (library_export (configurable_uri (uri (string_literal) @path)))) @reference.import
(part_directive (uri (string_literal) @path)) @reference.import
(part_of_directive (uri (string_literal) @path)) @reference.import
