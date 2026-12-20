(comment) @comment

["if" "elif" "else" "while" "for" "in" "return" "break" "continue" "TC"] @keyword.control
["fn" "struct" "complexity"] @keyword
"O" @function.builtin
((memo_modifier) @keyword.modifier
 (#eq? @keyword.modifier "dp"))
["read" "print" "println"] @function.builtin

[(primitive_type) "vec" "map" "pq"] @type.builtin
(range_type "int" @type.builtin)
(named_type (identifier) @type)
((named_type (identifier) @type.builtin)
 (#match? @type.builtin "^[iu]([1-9][0-9]?|1[0-9][0-9]|2[0-4][0-9]|25[0-6])$"))
(struct_definition name: (identifier) @type.definition)
(struct_field name: (identifier) @property)

(function_definition name: (identifier) @function)
(parameter name: (identifier) @variable.parameter)
(declarator name: (identifier) @variable)
(for_in_statement name: (identifier) @variable)
(call function: (identifier) @function.call)
((call function: (identifier) @type.builtin)
 (#match? @type.builtin "^[iu]([1-9][0-9]?|1[0-9][0-9]|2[0-4][0-9]|25[0-6])$"))
((call function: (identifier) @function.builtin)
 (#any-of? @function.builtin "min" "max" "abs" "exit" "gcd" "lcm" "isqrt" "modpow"))
(method_call method: (identifier) @function.method.call)
(field_expression field: (identifier) @property)

(integer) @number
(float) @number.float
(boolean) @boolean
(string) @string
(character) @character
(escape_sequence) @string.escape

[(binary_expression operator: _ @operator)
 (assignment operator: _ @operator)
 (unary_expression operator: _ @operator)
 (update_expression operator: _ @operator)]
["(" ")" "[" "]" "{" "}"] @punctuation.bracket
["," ";" "." ":" ".."] @punctuation.delimiter
