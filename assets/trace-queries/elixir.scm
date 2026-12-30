;; limits: calls without parentheses or arguments, apply, captures (&name/1), functions a macro writes, and a module renamed by alias as: are not followed; a name ending in ? or ! cannot be asked for.
;; ANTS-5734 § 2.4 — trace queries for Elixir. Starts from upstream's tags.scm. `def` and an ordinary call are the same node, so the predicates tell them apart.

(call
  target: (identifier) @_kind
  (arguments . (alias) @name)
  (#any-of? @_kind "defmodule" "defprotocol")) @definition.module
;; With no body it is a function head or a protocol's function. A definition
;; and a declaration of one node count as the definition.
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")])
  (do_block)
  (#any-of? @_kind "def" "defp" "defn" "defnp")) @definition.function
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")] . (keywords))
  (#any-of? @_kind "def" "defp" "defn" "defnp")) @definition.function
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")] .)
  (#any-of? @_kind "def" "defp" "defn" "defnp")) @declaration.function
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")])
  (do_block)
  (#any-of? @_kind "defmacro" "defmacrop")) @definition.macro
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")] . (keywords))
  (#any-of? @_kind "defmacro" "defmacrop")) @definition.macro
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")] .)
  (#any-of? @_kind "defmacro" "defmacrop")) @declaration.macro
(call
  target: (identifier) @_kind
  (arguments .
    [(identifier) @name
     (call target: (identifier) @name)
     (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "when")])
  (#any-of? @_kind "defdelegate" "defguard" "defguardp")) @definition.function

(unary_operator
  operator: "@"
  operand: (call
    target: (identifier) @_kind
    (arguments . (binary_operator left: [(identifier) @name (call target: (identifier) @name)] operator: "::")))
  (#any-of? @_kind "type" "typep" "opaque")) @definition.type
(unary_operator
  operator: "@"
  operand: (call
    target: (identifier) @_kind
    (arguments . (binary_operator left: (call target: (identifier) @name) operator: "::")))
  (#any-of? @_kind "callback" "macrocallback")) @declaration.function
(unary_operator
  operator: "@"
  operand: (call target: (identifier) @name)
  (#not-any-of? @name
    "after_compile" "before_compile" "behaviour" "callback" "compile" "deprecated" "derive" "dialyzer" "doc"
    "enforce_keys" "external_resource" "impl" "macrocallback" "moduledoc" "on_load" "opaque" "optional_callbacks"
    "spec" "type" "typedoc" "typep")) @definition.constant

;; An attribute's name looks like a call, and so do the names in a type.
(unary_operator operator: "@" operand: (call target: (identifier) @ignore))
(unary_operator
  operator: "@"
  operand: (call
    target: (identifier) @_kind
    (#any-of? @_kind "callback" "macrocallback" "opaque" "optional_callbacks" "spec" "type" "typep"))) @ignore

(call
  target: (identifier) @_kind
  (arguments . (alias) @name)
  (do_block)
  (#any-of? @_kind "defmodule" "defprotocol" "defimpl")) @scope

(call
  target: (identifier) @name
  (#not-any-of? @name
    "alias" "case" "cond" "def" "defdelegate" "defexception" "defguard" "defguardp" "defimpl" "defmacro" "defmacrop"
    "defmodule" "defn" "defnp" "defoverridable" "defp" "defprotocol" "defstruct" "for" "if" "import"
    "quote" "raise" "receive" "require" "reraise" "super" "throw" "try" "unless" "unquote"
    "unquote_splicing" "use" "with")) @reference.call
;; `user.name` with no arguments is mostly a map's field; `Module.name` is a call.
(call target: (dot right: (identifier) @name) (arguments)) @reference.call
(call target: (dot left: (alias) @qualifier right: (identifier) @name)) @reference.call
(binary_operator operator: "|>" right: (identifier) @name) @reference.call

(call
  target: (identifier) @_kind
  (arguments . (_) @path)
  (#any-of? @_kind "alias" "import" "require" "use")) @reference.import
