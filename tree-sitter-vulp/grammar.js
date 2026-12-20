const PREC = {
  assignment: 1,
  logicalOr: 2,
  logicalAnd: 3,
  comparison: 4,
  bitOr: 5,
  bitXor: 6,
  bitAnd: 7,
  shift: 8,
  sum: 9,
  product: 10,
  unary: 11,
  postfix: 12,
};

const OPS = [
  [PREC.logicalOr, '||'],
  [PREC.logicalAnd, '&&'],
  [PREC.comparison, '==', '!=', '<', '<=', '>', '>='],
  [PREC.bitOr, '|'],
  [PREC.bitXor, '^'],
  [PREC.bitAnd, '&'],
  [PREC.shift, '<<', '>>'],
  [PREC.sum, '+', '-'],
  [PREC.product, '*', '/', '%'],
];

function commaSeparated(rule) {
  return seq(rule, repeat(seq(',', rule)));
}

module.exports = grammar({
  name: 'vulp',
  word: $ => $.identifier,
  extras: $ => [/\s/, $.comment],

  // A bare name followed by '[' can begin either a named array type or an index.
  conflicts: $ => [[$.named_type, $._expression]],

  rules: {
    source_file: $ => repeat(choice($.function_definition, $.struct_definition, $._statement)),

    comment: _ => token(seq('#', /[^\r\n]*/)),
    identifier: _ => /[A-Za-z_][A-Za-z_0-9]*/,
    integer: _ => token(choice(/[0-9][0-9_]*/, /0[xX]_*[0-9a-fA-F][0-9a-fA-F_]*/)),
    float: _ => token(choice(
      /[0-9][0-9_]*\.[0-9][0-9_]*([eE][+-]?[0-9]+)?/,
      /[0-9][0-9_]*[eE][+-]?[0-9]+/,
    )),
    boolean: _ => choice('true', 'false'),
    escape_sequence: _ => token.immediate(/\\[^\n\r]/),
    string: $ => seq('"', repeat(choice(token.immediate(/[^"\\\r\n]+/), $.escape_sequence)), token.immediate('"')),
    character: $ => seq("'", choice(token.immediate(/[^'\\\r\n]/), $.escape_sequence), token.immediate("'")),

    function_definition: $ => seq(
      // The compiler validates the modifier spelling. Parsing it as a name
      // keeps ordinary uses of `dp` available wherever an identifier is valid.
      optional(field('modifier', alias($.identifier, $.memo_modifier))), 'fn', field('name', $.identifier),
      field('parameters', $.parameters),
      optional(seq('->', field('return_type', $._unsized_type))),
      optional(seq('complexity', field('complexity', $.complexity_contract))),
      field('body', $.block),
    ),
    complexity_contract: $ => seq('O', '(', choice('1', seq('n', optional(seq('^', $.integer)))), ')'),
    parameters: $ => seq('(', optional(commaSeparated($.parameter)), ')'),
    parameter: $ => seq(
      field('type', $._unsized_type), optional('&'), field('name', $.identifier),
    ),
    struct_definition: $ => seq('struct', field('name', $.identifier), '{', repeat($.struct_field), '}'),
    struct_field: $ => seq(field('type', $._unsized_type), commaSeparated(field('name', $.identifier)), ';'),

    primitive_type: _ => choice('int', 'char', 'bool', 'float', 'string'),
    named_type: $ => $.identifier,
    _base_type: $ => choice($.primitive_type, $.named_type, $.range_type, $.vec_type, $.map_type, $.pq_type),
    _unsized_type: $ => choice($._base_type, alias($._unsized_array_type, $.array_type)),
    _declaration_type: $ => choice($._base_type, $.array_type),
    _unsized_array_type: $ => seq(field('element', $._base_type), repeat1($.unsized_dimension)),
    array_type: $ => seq(field('element', $._base_type), repeat1(choice($.unsized_dimension, $.sized_dimension))),
    unsized_dimension: _ => seq('[', ']'),
    sized_dimension: $ => seq('[', field('size', $._expression), ']'),
    range_type: $ => seq('int', '<', optional('-'), $.integer, '..', optional('-'), $.integer, '>'),
    vec_type: $ => seq('vec', '<', field('element', $._unsized_type), '>'),
    pq_type: $ => seq('pq', '<', field('priority', $._unsized_type), optional(seq(',', field('value', $._unsized_type))), '>'),
    map_type: $ => seq('map', '<', field('key', $._unsized_type), ',', field('value', $._unsized_type), '>'),

    _statement: $ => choice(
      $.block, $.declaration, $.read_declaration, $.read_statement, $.print_statement,
      $.if_statement, $.while_statement, $.for_statement, $.for_in_statement, $.testcase_statement,
      $.return_statement, $.break_statement, $.continue_statement, $.expression_statement, $.empty_statement,
    ),
    block: $ => seq('{', repeat($._statement), '}'),
    _declaration: $ => seq(field('type', $._declaration_type), commaSeparated($.declarator)),
    declaration: $ => seq($._declaration, ';'),
    declarator: $ => seq(field('name', $.identifier), optional(seq('=', field('value', $._expression)))),
    read_declaration: $ => seq('read', $._declaration, ';'),
    read_statement: $ => seq('read', $.arguments, ';'),
    print_statement: $ => seq(choice('print', 'println'), $.arguments, ';'),
    if_statement: $ => prec.right(seq(
      'if', field('condition', $._expression), ':', field('body', $._statement),
      repeat($.elif_clause), optional($.else_clause),
    )),
    elif_clause: $ => seq('elif', field('condition', $._expression), ':', field('body', $._statement)),
    else_clause: $ => seq('else', ':', field('body', $._statement)),
    while_statement: $ => seq('while', field('condition', $._expression), ':', field('body', $._statement)),
    for_statement: $ => seq(
      'for', '(', optional(field('initializer', choice($._declaration, $._expression))), ';',
      optional(field('condition', $._expression)), ';', optional(field('update', $._expression)), ')',
      ':', field('body', $._statement),
    ),
    for_in_statement: $ => seq(
      'for', field('name', $.identifier), 'in', field('iterable', $._expression), ':', field('body', $._statement),
    ),
    testcase_statement: $ => seq('TC', ':', field('body', $._statement)),
    return_statement: $ => seq('return', optional($._expression), ';'),
    break_statement: _ => seq('break', ';'),
    continue_statement: _ => seq('continue', ';'),
    expression_statement: $ => seq($._expression, ';'),
    empty_statement: _ => ';',

    _expression: $ => choice(
      $.identifier, $.integer, $.float, $.boolean, $.string, $.character, $.parenthesized_expression,
      $.array, $.range, $.assignment, $.binary_expression, $.unary_expression, $.update_expression,
      $.call, $.cast, $.index, $.field_expression, $.method_call,
    ),
    parenthesized_expression: $ => seq('(', $._expression, ')'),
    array: $ => seq('[', optional(seq(commaSeparated($._expression), optional(','))), ']'),
    range: $ => seq('[', field('start', $._expression), '..', field('end', $._expression), ']'),
    arguments: $ => seq('(', optional(commaSeparated($._expression)), ')'),
    call: $ => prec(PREC.postfix, seq(field('function', $.identifier), $.arguments)),
    cast: $ => prec(PREC.postfix, seq(
      field('type', choice($.primitive_type, $.range_type, $.vec_type, $.map_type, $.pq_type)),
      '(', field('value', $._expression), ')',
    )),
    index: $ => prec.left(PREC.postfix, seq(field('object', $._expression), '[', field('index', $._expression), ']')),
    field_expression: $ => prec.left(PREC.postfix, seq(field('object', $._expression), '.', field('field', $.identifier))),
    method_call: $ => prec(PREC.postfix, seq(
      field('object', $._expression), '.', field('method', $.identifier), $.arguments,
    )),
    update_expression: $ => prec.left(PREC.postfix, seq(field('operand', $._expression), field('operator', choice('++', '--')))),
    unary_expression: $ => prec.right(PREC.unary, seq(field('operator', choice('-', '!', '~')), field('operand', $._expression))),
    binary_expression: $ => choice(...OPS.map(([precedence, ...operators]) => prec.left(precedence, seq(
      field('left', $._expression), field('operator', choice(...operators)), field('right', $._expression),
    )))),
    assignment: $ => prec.right(PREC.assignment, seq(
      field('left', $._expression),
      field('operator', choice('=', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '<<=', '>>=')),
      field('right', $._expression),
    )),
  },
});
