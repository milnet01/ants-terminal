;; limits: calls through a code reference, a method name held in a variable, AUTOLOAD and names built at run time are not followed.
;; ANTS-5734 § 2.4 — trace queries for Perl. Upstream ships no tags.scm; written against tree-sitter-perl 2.1.4's node types.

(package_statement name: (package) @name) @definition.module
(class_statement name: (package) @name) @definition.class
(subroutine_declaration_statement name: (bareword) @name) @definition.function
(method_declaration_statement name: (bareword) @name) @definition.method
(use_statement
  module: (package) @_pragma
  (list_expression . (autoquoted_bareword) @name)
  (#eq? @_pragma "constant")) @definition.constant
(use_statement
  module: (package) @_pragma
  (anonymous_hash_expression (list_expression (autoquoted_bareword) @name))
  (#eq? @_pragma "constant")) @definition.constant

(package_statement name: (package) @name (block)) @scope
(class_statement name: (package) @name (block)) @scope
;; `package Foo;` holds until the next one, or the end of what it is in.
(package_statement name: (package) @name .) @scope.rest
(package_statement name: (package) @name . version: (_) .) @scope.rest
(class_statement name: (package) @name .) @scope.rest
(class_statement name: (package) @name . version: (_) .) @scope.rest

(function_call_expression function: (function) @name) @reference.call
(ambiguous_function_call_expression function: (function) @name) @reference.call
(method_call_expression method: (method) @name) @reference.call
(method_call_expression invocant: (bareword) @qualifier method: (method) @name) @reference.call

(use_statement module: (package) @path) @reference.import
(require_expression (bareword) @path) @reference.import
