;; limits: names are matched with their case and quotes as written; the body of a PL/pgSQL or other procedural function is not parsed, so its calls are missed and its file may report parse_error.
;; ANTS-5734 § 2.4 — trace queries for SQL. Upstream ships no tags.scm; written against tree-sitter-sql 0.3.13's node types. A table or view counts as a type, a column as its field.

(create_function [(keyword_function) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.function
(create_procedure [(keyword_procedure) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.function
(create_trigger [(keyword_trigger) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.function
(create_table [(keyword_table) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.type
(create_view [(keyword_view) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.type
(create_materialized_view [(keyword_view) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.type
(create_type [(keyword_type) (keyword_exists)] . (object_reference name: (identifier) @name)) @definition.type
(column_definition name: (identifier) @name) @definition.field

(create_table [(keyword_table) (keyword_exists)] . (object_reference name: (identifier) @name)) @scope

(invocation (object_reference name: (identifier) @name)) @reference.call
(create_trigger [(keyword_function) (keyword_procedure)] . (object_reference name: (identifier) @name)) @reference.call
