;; limits: calls through function pointers, virtual dispatch and Qt signal and slot connections are not followed.
;; ANTS-5734 § 2.4 — trace queries for C++. Not upstream's tags.scm as
;; shipped: that has no call pattern, and its function_declarator pattern
;; also matches prototypes. @qualifier carries an out-of-line definition's
;; class or namespace (`void Foo::bar() {}`), added to its scope.

; Definitions with a body. The declarator may sit under a pointer or
; reference declarator (a function returning T* or T&).
(function_definition
  declarator: (function_declarator
    declarator: [(identifier) (operator_name)] @name)) @definition.function
(function_definition
  declarator: (function_declarator
    declarator: [(field_identifier) (destructor_name)] @name)) @definition.method
(function_definition
  declarator: (function_declarator
    declarator: (qualified_identifier
      scope: (_) @qualifier
      name: [(identifier) (destructor_name) (operator_name)] @name))) @definition.method
(function_definition
  declarator: (_
    (function_declarator
      declarator: [(identifier) (operator_name)] @name))) @definition.function
(function_definition
  declarator: (_
    (function_declarator
      declarator: (field_identifier) @name))) @definition.method
(function_definition
  declarator: (_
    (function_declarator
      declarator: (qualified_identifier
        scope: (_) @qualifier
        name: [(identifier) (operator_name)] @name)))) @definition.method

; Prototypes: a declaration, or a member declaration in a class body.
(declaration
  declarator: (function_declarator
    declarator: [(identifier) (operator_name)] @name)) @declaration.function
(declaration
  declarator: (function_declarator
    declarator: (qualified_identifier
      scope: (_) @qualifier
      name: (identifier) @name))) @declaration.function
(declaration
  declarator: (_
    (function_declarator declarator: (identifier) @name))) @declaration.function
(field_declaration
  declarator: (function_declarator
    declarator: [(field_identifier) (operator_name)] @name)) @declaration.method
(field_declaration
  declarator: (_
    (function_declarator declarator: (field_identifier) @name))) @declaration.method

; ANTS-6208: a variable at file or namespace scope, and a class member with an
; initialiser. A local variable is not a definition worth tracing, unless it is
; a named lambda (ANTS-5798): then it is a function, matched last below.
(translation_unit (declaration declarator: (identifier) @name) @definition.variable)
(translation_unit (declaration
  declarator: (init_declarator declarator: (identifier) @name)) @definition.variable)
(translation_unit (declaration
  declarator: (init_declarator declarator: (array_declarator declarator: (identifier) @name))) @definition.variable)
(translation_unit (declaration declarator: (array_declarator declarator: (identifier) @name)) @definition.variable)
(namespace_definition body: (declaration_list
  (declaration declarator: (identifier) @name) @definition.variable))
(namespace_definition body: (declaration_list
  (declaration declarator: (init_declarator declarator: (identifier) @name)) @definition.variable))
(namespace_definition body: (declaration_list
  (declaration declarator: (init_declarator declarator: (array_declarator declarator: (identifier) @name))) @definition.variable))
(namespace_definition body: (declaration_list
  (declaration declarator: (array_declarator declarator: (identifier) @name)) @definition.variable))
(compound_statement (declaration
  declarator: (init_declarator
    declarator: (identifier) @name
    value: (lambda_expression))) @definition.function)
(field_declaration declarator: (field_identifier) @name default_value: (_)) @definition.variable

(class_specifier name: (type_identifier) @name body: (_)) @definition.class
(struct_specifier name: (type_identifier) @name body: (_)) @definition.class
(union_specifier name: (type_identifier) @name body: (_)) @definition.class
(enum_specifier name: (type_identifier) @name body: (_)) @definition.type
(type_definition declarator: (type_identifier) @name) @definition.type
(alias_declaration name: (type_identifier) @name) @definition.type
(namespace_definition name: (namespace_identifier) @name) @definition.module
(preproc_def name: (identifier) @name) @definition.macro
(preproc_function_def name: (identifier) @name) @definition.macro
(enumerator name: (identifier) @name) @definition.constant

(class_specifier name: (type_identifier) @name body: (_)) @scope
(struct_specifier name: (type_identifier) @name body: (_)) @scope
(namespace_definition name: (namespace_identifier) @name body: (_)) @scope

(call_expression function: (identifier) @name) @reference.call
(call_expression
  function: (qualified_identifier scope: (_) @qualifier name: (identifier) @name)) @reference.call
(call_expression
  function: (field_expression field: (field_identifier) @name)) @reference.call
(call_expression
  function: (template_function name: (identifier) @name)) @reference.call
(call_expression
  function: (qualified_identifier
    scope: (_) @qualifier
    name: (template_function name: (identifier) @name))) @reference.call

(preproc_include path: (_) @path) @reference.import
