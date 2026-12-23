;; limits: an interface file has no calls, and operators are not followed.
;; ANTS-5734 § 2.4 — trace queries for OCaml interface files (.mli). Starts from upstream's tags.scm.

(module_binding (module_name) @name) @definition.module
(class_binding (class_name) @name) @definition.class
(method_specification (method_name) @name) @declaration.method
(value_specification (value_name) @name) @declaration.function
(module_type_definition (module_type_name) @name) @definition.type
(type_binding name: (type_constructor) @name) @definition.type
(exception_definition (constructor_declaration (constructor_name) @name)) @definition.type
(variant_declaration (constructor_declaration (constructor_name) @name) @definition.constant)
(field_declaration (field_name) @name) @definition.field
(external (value_name) @name) @definition.function

(module_binding (module_name) @name) @scope

(open_module module: (module_path) @path) @reference.import
(include_module_type module_type: (module_type_path) @path) @reference.import
