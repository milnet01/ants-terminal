;; limits: calls through a variable, a callable string or a magic method, and include and require paths, are not followed.
;; ANTS-5734 § 2.4 — trace queries for PHP, HTML around it included. Starts from upstream's tags.scm.

(namespace_definition name: (namespace_name) @name) @definition.module
(class_declaration name: (name) @name) @definition.class
(interface_declaration name: (name) @name) @definition.type
(trait_declaration name: (name) @name) @definition.type
(enum_declaration name: (name) @name) @definition.type
(function_definition name: (name) @name) @definition.function
(method_declaration name: (name) @name body: (_)) @definition.method
(method_declaration name: (name) @name !body) @declaration.method
(const_declaration (const_element . (name) @name)) @definition.constant
(enum_case name: (name) @name) @definition.constant
(property_element name: (variable_name (name) @name)) @definition.field
(property_promotion_parameter name: (variable_name (name) @name)) @definition.field

(class_declaration name: (name) @name body: (_)) @scope
(interface_declaration name: (name) @name body: (_)) @scope
(trait_declaration name: (name) @name body: (_)) @scope
(enum_declaration name: (name) @name body: (_)) @scope

(function_call_expression function: (name) @name) @reference.call
(function_call_expression
  function: [(qualified_name (name) @name) (relative_name (name) @name)]) @reference.call
(member_call_expression name: (name) @name) @reference.call
(nullsafe_member_call_expression name: (name) @name) @reference.call
(scoped_call_expression name: (name) @name) @reference.call
(object_creation_expression (name) @name) @reference.call
(object_creation_expression
  [(qualified_name (name) @name) (relative_name (name) @name)]) @reference.call

(namespace_use_clause . [(name) (qualified_name)] @path) @reference.import
