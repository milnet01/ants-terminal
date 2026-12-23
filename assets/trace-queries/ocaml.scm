;; limits: operators, |> and @@ pipelines, functors, a function bound without fun or a parameter, and calls through a record field are not followed.
;; ANTS-5734 § 2.4 — trace queries for OCaml. Starts from upstream's tags.scm.

(module_binding (module_name) @name) @definition.module
(class_binding (class_name) @name) @definition.class
(method_definition (method_name) @name) @definition.method
(value_specification (value_name) @name) @declaration.function
(module_type_definition (module_type_name) @name) @definition.type
(type_binding name: (type_constructor) @name) @definition.type
(exception_definition (constructor_declaration (constructor_name) @name)) @definition.type
(variant_declaration (constructor_declaration (constructor_name) @name) @definition.constant)
(field_declaration (field_name) @name) @definition.field
(external (value_name) @name) @definition.function
(let_binding pattern: (value_name) @name (parameter)) @definition.function
(let_binding pattern: (value_name) @name
  body: [(fun_expression) (function_expression)]) @definition.function

(module_binding (module_name) @name body: (_)) @scope
(class_binding (class_name) @name) @scope

(application_expression function: (value_path (value_name) @name)) @reference.call
(method_invocation method: (method_name) @name) @reference.call

(open_module module: (module_path) @path) @reference.import
(include_module module: (module_path) @path) @reference.import
(include_module_type module_type: (module_type_path) @path) @reference.import
