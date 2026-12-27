from bisect import bisect_left, bisect_right
from pathlib import Path
import argparse
import json
import os
import re

from tree_sitter import Parser

from laws import closing_parenthesis
from rpl_captures import capture_warnings


CATALOG = Path(os.environ.get("STYLECHECK_CATALOG",
    Path(__file__).with_name("laws") / "catalog.json"))
LAYOUT = json.loads(CATALOG.read_bytes())["layout"]
MAX_COLUMNS = LAYOUT["columns"]
TAB_WIDTH = LAYOUT["tab_width"]
CPP = closing_parenthesis.CPP
ARG_CHAIN_MESSAGE = "Align multiline QString .arg links, one per line."
CALL_MESSAGE = ("Put each argument of the multiline call on its own line"
    " after the opening parenthesis.")
PARAMETER_MESSAGE = "Put each parameter of a multiline function signature on its own line."
SHORT_RETURN_MESSAGE = "Use a leading return type when the opening fits in 77 columns."
RETURN_ARROW_MESSAGE = "Start the trailing return type on a new line with ->."
CLOSE_ARGUMENT_MESSAGE = "Keep the closing parenthesis with the final argument."
LAMBDA_PARAMETER_MESSAGE = "Keep the sole lambda parameter on the same line as the capture."
LAMBDA_BODY_MESSAGE = "Keep the short lambda body on one line."
PIPELINE_MESSAGE = "Wrap before the producer closing parenthesis and keep the short RPL stage together."
PIPELINE_BAR_MESSAGE = "Keep the RPL pipe with the closing parenthesis of the preceding stage."
MEMBER_CALL_MESSAGE = "Keep the method name with its receiver and wrap the arguments."
SUM_MESSAGE = "Start each continuation term on its own line with + or -."
LOGICAL_MESSAGE = "Start the continuation with {operator} and its right operand."
ASSIGNMENT_MESSAGE = "Start the continuation with = and its right operand."
EMPTY_MARKED_MESSAGE = "Use tr::marked() to create empty TextWithEntities."
QSTRING_LITERAL_MESSAGE = 'Use u"..."_q instead of QStringLiteral(...).'
PAINTER_QUALITY_MESSAGE = (
    'Replace the manual high-quality render hints with a named guard: include'
    ' "ui/painter.h" and declare auto hq = PainterHighQualityEnabler(p); using your'
    ' QPainter reference (dereference a pointer). Keep the guard alive for all'
    ' drawing that needs the hints. It enables Antialiasing, SmoothPixmapTransform'
    ' and TextAntialiasing and restores the previous hints when the scope ends.')
CONVERT_SCALE_MESSAGE = (
    "ConvertScale() with an integer literal hardcodes a UI dimension in C++."
    " Add a named pixel value to the .style file that owns the widget, for"
    " example sharePreviewInset: 8px;. Name it for its purpose, include the"
    " generated style header,"
    " and replace style::ConvertScale(8) with st::sharePreviewInset."
    " The style system scales pixel values automatically."
    " If the call supplies a separate scale, preserve that behavior explicitly."
    " For a negative offset, define the positive size and negate it in C++.")
INTEGER_LITERAL = re.compile(
    rb"[+-]?(?:0[xX][0-9a-fA-F](?:'?[0-9a-fA-F])*"
    rb"|0[bB][01](?:'?[01])*|[0-9](?:'?[0-9])*)"
    rb"(?:[uU](?:ll|LL|[lLzZ])?|(?:ll|LL|[lLzZ])[uU]?)?")
DROP_SHADOW_MESSAGE = (
    'QGraphicsDropShadowEffect is forbidden in Telegram Desktop application code.'
    ' Use Ui::BoxShadow for a cached rounded box shadow or Ui::Shadow::paint for'
    ' style-provided shadow assets (ui/widgets/shadow.h). For a custom silhouette,'
    ' blur its mask with Images::BlurLargeImage (ui/image/image_prepare.h) when'
    ' its geometry changes and reuse the result while painting.')
NATIVE_TOOLTIP_MESSAGE = (
    'Telegram Desktop forbids native Qt setToolTip() calls in application code.'
    ' Use the project tooltip class Ui::Tooltip from "ui/widgets/tooltip.h".'
    ' For a Ui::RpWidget, install Ui::InstallTooltip(widget, callback) once'
    ' during setup and return the current QString from the callback on hover.'
    ' See Telegram/lib_ui/ui/widgets/tooltip.cpp for the implementation.')
INCLUDE_ORDER_MESSAGE = "Sort the include block with the Python formatter."
INLINE_METHOD_MESSAGE = "Define the method outside the class body."
BRACED_ARGUMENT_MESSAGE = ("Indent the multiline braced argument one tab per level"
    " and align each closing brace with its opening line.")
SINGLE_INITIALIZER_MESSAGE = "Separate the braces from the multiline designated initializer entry."
INITIALIZER_ENTRY_MESSAGE = "Put each entry of the multiline initializer on its own line."
TERNARY_BRACE_MESSAGE = "Align the closing brace with the ternary branch marker."
NEW_EXPRESSION_MESSAGE = (
    'Raw new is forbidden. For a UI child, use '
    'Ui::CreateChild<Type>(parent, args...) from "ui/qt_object_factory.h".')
VOID_CAST_MESSAGE = (
    "Do not discard a result with a cast to void. Use the result or revise"
    " the API instead of silencing [[nodiscard]].")
SUM_OPERATORS = ("+", "-")
LOGICAL_OPERATORS = ("&&", "||")


def starts_of_lines(source):
    return [0] + [match.end() for match in re.finditer(b"\n", source)]


def line_width(line):
    return len(line.rstrip("\r\n").expandtabs(TAB_WIDTH))


def fits_width(line):
    return line_width(line.decode("utf-8", "surrogateescape")) <= MAX_COLUMNS


def changed_nodes(root, added_lines, line_at):
    pending = [root]
    while pending:
        node = pending.pop()
        index = bisect_left(added_lines, line_at(node.start_byte))
        last = line_at(max(node.start_byte, node.end_byte - 1))
        if index == len(added_lines) or added_lines[index] > last:
            continue
        yield node
        pending.extend(node.named_children)


def inline_lambda_branches(node, arguments, opening_line, line_at):
    function = node.child_by_field_name("function")
    field = function.child_by_field_name("field")
    if function.text == b"v::match":
        branches = arguments[1:]
    elif ((field is not None and field.text == b"match")
            or (function.text == b"enumerate" and len(arguments) == 2)):
        branches = arguments
    else:
        return False
    return (line_at(branches[0].start_byte) == opening_line
        and all(branch.type == "lambda_expression" for branch in branches)
        and all(line_at(first.start_byte) < line_at(second.start_byte)
            for first, second in zip(branches, branches[1:])))


def inline_rpl_handler(node, arguments, opening_line, line_at):
    if len(arguments) != 2:
        return False
    handler, lifetime = arguments
    return (node.child_by_field_name("function").text == b"rpl::on_next"
        and handler.type == "lambda_expression"
        and lifetime.type != "lambda_expression"
        and line_at(handler.start_byte) == opening_line
        and line_at(handler.end_byte - 1) > opening_line
        and line_at(lifetime.start_byte) == line_at(lifetime.end_byte - 1))


def inline_final_lambda(arguments, opening_line, source, line_starts, line_at):
    if len(arguments) != 2:
        return False
    value, callback = arguments
    if value.type == "lambda_expression" or callback.type != "lambda_expression":
        return False
    body = callback.child_by_field_name("body")
    return (body is not None
        and line_at(body.start_byte) == opening_line
        and fits_width(source[line_starts[opening_line - 1]:body.start_byte + 1]))


def call_layout_error(node, source, line_starts, line_at):
    call = node.child_by_field_name("arguments")
    if call is None or call.has_error:
        return None
    opening_line = line_at(call.start_byte)
    closing_line = line_at(call.end_byte - 1)
    if opening_line == closing_line:
        return None
    children = call.named_children
    arguments = [child for child in children if not child.is_extra]
    if len(arguments) <= 1:
        return None
    if (inline_lambda_branches(node, arguments, opening_line, line_at)
            or inline_rpl_handler(node, arguments, opening_line, line_at)
            or inline_final_lambda(
                arguments, opening_line, source, line_starts, line_at)):
        return None
    return packed_item_error(arguments, opening_line, line_at, CALL_MESSAGE)


def packed_item_error(items, opening_line, line_at, message):
    previous_line = opening_line
    for item in items:
        line = line_at(item.start_byte)
        if line <= previous_line:
            return line, message
        previous_line = line_at(item.end_byte - 1)
    return None


def binary_operator(node, types):
    if node is not None and node.type == "binary_expression":
        operator = node.child_by_field_name("operator")
        if operator is not None and operator.type in types:
            return operator
    return None


def term_lines(node, operator, line_at):
    left = node.child_by_field_name("left")
    right = node.child_by_field_name("right")
    return (line_at(left.end_byte - 1), line_at(operator.start_byte),
        line_at(right.start_byte))


def packed_terms(node, line_at):
    if node.has_error or line_at(node.start_byte) == line_at(node.end_byte - 1):
        return
    parent = node.parent
    if (binary_operator(parent, SUM_OPERATORS) is not None
            and parent.child_by_field_name("left") == node):
        return
    while (operator := binary_operator(node, SUM_OPERATORS)) is not None:
        left_line, operator_line, right_line = term_lines(node, operator, line_at)
        if operator_line == left_line or operator_line != right_line:
            yield operator_line
        node = node.child_by_field_name("left")


def packed_logical_term(node, source, added_lines, line_at):
    if node.has_error:
        return None
    operator = binary_operator(node, LOGICAL_OPERATORS)
    if operator is None:
        return None
    chain = node
    while binary_operator(chain.parent, LOGICAL_OPERATORS) is not None:
        chain = chain.parent
    if line_at(chain.start_byte) == line_at(chain.end_byte - 1):
        return None
    left_line, operator_line, right_line = term_lines(node, operator, line_at)
    if operator_line != left_line and operator_line == right_line:
        return None
    right = node.child_by_field_name("right")
    if operator_line != right_line and source[operator.end_byte:right.start_byte].strip():
        return None
    change = bisect_left(added_lines, left_line)
    if change < len(added_lines) and added_lines[change] <= right_line:
        return operator_line, LOGICAL_MESSAGE.format(operator=operator.type)
    return None


def assignment_layout_error(node, source, added_lines, line_at):
    if node.has_error:
        return None
    if node.type == "init_declarator":
        left = node.child_by_field_name("declarator")
        right = node.child_by_field_name("value")
    else:
        left = node.child_by_field_name("left")
        right = node.child_by_field_name("right")
    equal = next((child for child in node.children if child.type == "="), None)
    if left is None or right is None or equal is None:
        return None
    line = line_at(equal.start_byte)
    continuation = line_at(right.start_byte)
    if (line != line_at(left.end_byte - 1) or line >= continuation
            or source[equal.end_byte:right.start_byte].strip()):
        return None
    change = bisect_left(added_lines, line)
    if change < len(added_lines) and added_lines[change] <= continuation:
        return line, ASSIGNMENT_MESSAGE
    return None


def empty_marked_temporary(node):
    if node.has_error:
        return None
    if node.type == "call_expression":
        name = node.child_by_field_name("function")
        arguments = node.child_by_field_name("arguments")
    else:
        name = node.child_by_field_name("type")
        arguments = node.child_by_field_name("value")
    if (name is not None and name.text == b"TextWithEntities"
            and arguments is not None and not arguments.named_child_count):
        return name
    return None


def include_blocks(source, root, line_starts, line_at):
    pending = [root]
    while pending:
        block = []
        for node in pending.pop().named_children:
            path = node.child_by_field_name("path") if node.type == "preproc_include" else None
            if path is not None and (path.type == "string_literal"
                    or path.type == "system_lib_string"
                    and re.match(rb"<(?:Qt[A-Za-z0-9]+/|Q[A-Z]\w*>)", path.text)):
                start = line_starts[line_at(node.start_byte) - 1]
                end = node.end_byte
                line = source[start:end]
                if (line.endswith(b"\n") and b"\n" not in line[:-1]
                        and not source[start:node.start_byte].strip()
                        and (not block or not source[block[-1][1]:start].strip())):
                    block.append((start, end, path.text, line))
                    continue
            if block and node.type == "comment" and node.start_byte < block[-1][1]:
                continue
            if block:
                yield block
                block = []
            if node.type in ("preproc_if", "preproc_ifdef", "preproc_elif", "preproc_else"):
                pending.append(node)
        if block:
            yield block


def include_sort_key(name):
    first, *parts = name[1:-1].split(b"/")
    return first, tuple((index == len(parts) - 1, part) for index, part in enumerate(parts))


def include_edits(source, root, path, line_starts, line_at):
    own = os.fsencode(Path(path).with_suffix(".h").as_posix()) if path else None
    for block in include_blocks(source, root, line_starts, line_at):
        groups = [[], [], [], []]
        for _, _, name, line in block:
            header = name[1:-1]
            if name.startswith(b"<"):
                group = 3
            elif own is not None and (own == header or own.endswith(b"/" + header)):
                group = 0
            elif name.startswith(b'"styles/style_'):
                group = 2
            else:
                group = 1
            groups[group].append((name, line))
        newline = b"\r\n" if block[0][3].endswith(b"\r\n") else b"\n"
        formatted = newline.join(b"".join(line for _, line in sorted(
            group, key=lambda entry: include_sort_key(entry[0]))) for group in groups if group)
        first, last = block[0][0], block[-1][1]
        original = source[first:last]
        if formatted != original:
            yield first, last, formatted


def fix_includes(source, path):
    line_starts = starts_of_lines(source)

    def line_at(offset):
        return bisect_right(line_starts, offset)

    root = Parser(CPP).parse(source).root_node
    return apply_layout_edits(source, include_edits(source, root, path, line_starts, line_at))


def leading_return_fits(result, prefix, name, parameters):
    declarator = result.child_by_field_name("declarator")
    if declarator and declarator.type not in (
            "abstract_pointer_declarator", "abstract_reference_declarator"):
        return False
    words = set(re.findall(rb"\w+", result.text))
    if b"this" in words:
        return False
    for parameter in parameters.named_children:
        variable = parameter.child_by_field_name("declarator")
        if variable and words.intersection(re.findall(rb"\w+", variable.text)):
            return False
    spelling = re.sub(rb" ([*&]+)$", rb"\1", b" ".join(result.text.split()))
    opening = prefix + spelling + b" " + name.text + b"("
    return line_width(opening.decode("utf-8")) <= 77


def trailing_return_error(node, source, starts, line_at):
    owner = node.parent
    if owner.type not in ("declaration", "field_declaration", "function_definition"):
        return None
    trailing = next((child for child in node.named_children
        if child.type == "trailing_return_type"), None)
    if trailing is None or node.has_error:
        return None
    placeholder = owner.child_by_field_name("type")
    name = node.child_by_field_name("declarator")
    if (placeholder is None or placeholder.text != b"auto"
            or name.type == "parenthesized_declarator"):
        return None
    result = next((child for child in trailing.named_children
        if child.type == "type_descriptor"), None)
    arrow = line_at(trailing.start_byte)
    start = starts[line_at(placeholder.start_byte) - 1]
    parameters = node.child_by_field_name("parameters")
    prefix = source[start:placeholder.start_byte]
    if result and leading_return_fits(result, prefix, name, parameters):
        return arrow, SHORT_RETURN_MESSAGE
    if source[starts[arrow - 1]:trailing.start_byte].strip():
        return arrow, RETURN_ARROW_MESSAGE
    return None


def inline_method_error(node, added_lines, line_at):
    owner = node.parent
    if owner is None or owner.type != "field_declaration_list":
        return None
    owner = owner.parent
    if owner is None or owner.type != "class_specifier":
        return None
    while (owner := owner.parent) is not None:
        if owner.type in ("class_specifier", "struct_specifier", "function_definition",
                "lambda_expression", "template_declaration"):
            return None
    body = node.child_by_field_name("body")
    if body is None or body.type != "compound_statement":
        return None
    first = line_at(node.start_byte)
    body_line = line_at(body.start_byte)
    change = bisect_left(added_lines, first)
    if (body_line < line_at(body.end_byte - 1)
            and change < len(added_lines) and added_lines[change] <= body_line):
        return first, INLINE_METHOD_MESSAGE
    return None


def braced_argument_indent_edits(node, source, line_starts, line_at):
    def value_of(initializer):
        parent = initializer.parent
        return parent if parent and parent.type == "compound_literal_expression" else initializer

    argument = value_of(node)
    context = argument.parent
    if context is None or node.has_error:
        return []
    owner = context
    while owner is not None and owner.type == "initializer_pair":
        initializer = owner.parent
        if initializer is None or initializer.type != "initializer_list":
            return []
        owner = value_of(initializer).parent
    if owner is None or owner.type != "argument_list":
        return []

    first = line_at(argument.start_byte)
    opening = line_at(node.start_byte)
    last = line_at(node.end_byte - 1)
    if opening == last:
        return []

    context_line = line_at(context.start_byte)
    context_start = line_starts[context_line - 1]
    context_indent = re.compile(rb"[ \t]*").match(source, context_start).group()
    brace_indent = context_indent + (b"\t" if first != context_line else b"")
    edits = []

    def set_indent(offset, expected):
        start = line_starts[line_at(offset) - 1]
        actual = source[start:offset]
        if not actual.strip() and actual != expected:
            edits.append((start, offset, expected))
            return actual
        return None

    if first != context_line:
        if source[line_starts[first - 1]:argument.start_byte].strip():
            return []
        set_indent(argument.start_byte, brace_indent)
    entry_indent = brace_indent + b"\t"
    for child in node.named_children:
        if child.is_extra:
            continue
        line = line_at(child.start_byte)
        if line == opening:
            continue
        old_indent = set_indent(child.start_byte, entry_indent)
        if old_indent is None or re.search(
                rb'R"|/\*|\\\r?\n|(?m:^[ \t]*#)', child.text):
            continue
        for continuation in range(line + 1, line_at(child.end_byte - 1) + 1):
            start = line_starts[continuation - 1]
            end = source.find(b"\n", start)
            raw = source[start:end if end != -1 else len(source)]
            if not raw.strip() or not raw.startswith(old_indent):
                continue
            if fits_width(entry_indent + raw[len(old_indent):]):
                edits.append((start, start + len(old_indent), entry_indent))
    set_indent(node.end_byte - 1, brace_indent)
    return edits


def initializer_layout_errors(node, source, line_starts, added_lines, line_at):
    if node.has_error:
        return
    first, last = line_at(node.start_byte), line_at(node.end_byte - 1)
    if first == last:
        return
    for start, _, _ in braced_argument_indent_edits(node, source, line_starts, line_at):
        yield line_at(start), BRACED_ARGUMENT_MESSAGE
    entries = [child for child in node.named_children if not child.is_extra]
    if len(entries) == 1 and entries[0].type == "initializer_pair":
        entry = entries[0]
        if line_at(entry.start_byte) == first:
            yield first, SINGLE_INITIALIZER_MESSAGE
        if line_at(entry.end_byte - 1) == last:
            yield last, SINGLE_INITIALIZER_MESSAGE
    parent = node.parent
    is_argument = parent is not None and parent.type == "argument_list"
    is_range = parent is not None and parent.type == "for_range_loop"
    declarator = (parent.child_by_field_name("declarator")
        if parent is not None and parent.type == "init_declarator" else None)
    if (entries and all(entry.type == "initializer_pair" for entry in entries)
            or declarator is not None and declarator.type == "array_declarator"
            or is_argument or is_range):
        for previous, entry in zip(entries, entries[1:]):
            line = line_at(entry.start_byte)
            if line == line_at(previous.end_byte - 1) and line in added_lines:
                yield line, INITIALIZER_ENTRY_MESSAGE
    if parent is None or parent.type != "compound_literal_expression":
        return
    marker = parent.prev_sibling
    if marker is None or marker.type not in ("?", ":") or line_at(marker.start_byte) != first:
        return
    branch_indent = source[line_starts[first - 1]:marker.start_byte]
    closer_indent = source[line_starts[last - 1]:node.end_byte - 1]
    if (not branch_indent.strip() and not closer_indent.strip()
            and branch_indent != closer_indent and (first in added_lines or last in added_lines)):
        yield last, TERNARY_BRACE_MESSAGE


def lambda_parameter_join(node, source, line_starts, line_at):
    declarator = node.child_by_field_name("declarator")
    body = node.child_by_field_name("body")
    if node.has_error or declarator is None or body is None:
        return None
    parameters = declarator.child_by_field_name("parameters")
    if parameters is None or parameters.named_child_count != 1:
        return None
    parameter = parameters.named_children[0]
    if parameter.type not in ("parameter_declaration", "optional_parameter_declaration"):
        return None
    opening, closing = parameters.start_byte, parameters.end_byte - 1
    first, last = line_at(opening), line_at(body.start_byte)
    if (first == last or line_at(node.start_byte) != first
            or line_at(closing) != last
            or line_at(parameter.start_byte) != line_at(parameter.end_byte - 1)
            or source[opening + 1:parameter.start_byte].strip()
            or source[parameter.end_byte:closing].strip()):
        return None

    end = line_starts[last] if last < len(line_starts) else len(source)
    joined = (source[line_starts[first - 1]:opening + 1] + parameter.text
        + source[closing:end].rstrip(b"\r\n"))
    if fits_width(joined):
        return opening + 1, closing, parameter.text
    return None


def lambda_body_join(node, source, line_starts, line_at, parameter):
    body = node.child_by_field_name("body")
    if node.has_error or body is None or body.named_child_count != 1:
        return None
    statement = body.named_children[0]
    if statement.type not in ("expression_statement", "return_statement"):
        return None
    opening, closing = body.start_byte, body.end_byte - 1
    first, last = line_at(node.start_byte), line_at(closing)
    if (line_at(opening) == last
            or (line_at(opening) != first and parameter is None)
            or line_at(statement.start_byte) != line_at(statement.end_byte - 1)
            or source[opening + 1:statement.start_byte].strip()
            or source[statement.end_byte:closing].strip()):
        return None

    arguments = node.parent
    if arguments is not None and arguments.type == "argument_list":
        complete_call = (line_at(arguments.start_byte) == first
            and line_at(arguments.end_byte - 1) == last)
        others = [child for child in arguments.named_children
            if child != node and not child.is_extra]
        if others and not complete_call and (
                line_at(arguments.start_byte) == first
                or any(line_at(child.start_byte) == last for child in others)):
            return None

    start = opening + 1
    replacement = b" " + statement.text + b" "
    if parameter is not None:
        start, end, value = parameter
        replacement = value + source[end:opening + 1] + replacement
    eol = line_starts[last] if last < len(line_starts) else len(source)
    joined = (source[line_starts[first - 1]:start] + replacement
        + source[closing:eol].rstrip(b"\r\n"))
    if fits_width(joined):
        return start, closing, replacement
    return None


def pipeline_stage_join(node, source, line_starts, line_at):
    operator = binary_operator(node, ("|",))
    if operator is None or node.has_error:
        return None
    left = node.child_by_field_name("left")
    right = node.child_by_field_name("right")
    if left.type != "call_expression" or right.type != "call_expression":
        return None
    function = right.child_by_field_name("function")
    if not function.text.startswith(b"rpl::"):
        return None
    producer = left.child_by_field_name("arguments")
    stage = right.child_by_field_name("arguments")
    if producer.named_child_count or stage.named_child_count != 1:
        return None
    argument = stage.named_children[0]
    if argument.is_extra:
        return None

    end_producer = producer.end_byte - 1
    start_stage = stage.start_byte + 1
    first, last = line_at(end_producer), line_at(argument.start_byte)
    gap = source[start_stage:argument.start_byte]
    if (last != first + 1 or line_at(left.start_byte) != first
            or line_at(start_stage - 1) != first
            or line_at(stage.end_byte - 1) != last
            or source[producer.start_byte + 1:end_producer].strip()
            or source[producer.end_byte:operator.start_byte].strip()
            or source[operator.end_byte:right.start_byte].strip()
            or source[function.end_byte:stage.start_byte].strip()
            or gap.strip()):
        return None

    prefix = source[line_starts[first - 1]:end_producer]
    indent = prefix[:len(prefix) - len(prefix.lstrip(b" \t"))]
    end = line_starts[last] if last < len(line_starts) else len(source)
    stage_prefix = indent + source[end_producer:start_stage]
    continuation = stage_prefix + source[argument.start_byte:end].rstrip(b"\r\n")
    if fits_width(prefix) and fits_width(continuation):
        newline = b"\r\n" if b"\r\n" in gap else b"\n"
        return end_producer, argument.start_byte, newline + stage_prefix
    return None


def rpl_arguments(node):
    if node.type != "call_expression":
        return None
    function = node.child_by_field_name("function")
    if function is None or not function.text.startswith(b"rpl::"):
        return None
    return node.child_by_field_name("arguments")


def pipeline_arguments_wrap(arguments, source, line_starts, line_at, indent, newline):
    opening, closing = arguments.start_byte, arguments.end_byte - 1
    first, last = line_at(opening), line_at(closing)
    if first != last:
        prefix = source[line_starts[last - 1]:closing]
        if not prefix.strip():
            return closing, b""
        if fits_width(prefix.rstrip(b" \t")):
            return len(source[:closing].rstrip(b" \t")), newline + indent
        return None

    header = source[line_starts[first - 1]:opening + 1]
    if not fits_width(header):
        return None
    values = []
    start = opening + 1
    for argument in arguments.named_children:
        gap = source[start:argument.start_byte].strip()
        if argument.is_extra or gap != (b"," if values else b""):
            return None
        value = indent + b"\t" + argument.text
        if not fits_width(value):
            return None
        values.append(value)
        start = argument.end_byte
    if source[start:closing].strip() or any(
            not fits_width(value + b",") for value in values[:-1]):
        return None
    return opening + 1, newline + (b"," + newline).join(values) + (
        newline + indent if values else indent)


def leading_pipeline_layout(node, source, line_starts, line_at):
    operator = binary_operator(node, ("|",))
    if operator is None or node.has_error:
        return None
    left = node.child_by_field_name("left")
    right = node.child_by_field_name("right")
    preceding = left.child_by_field_name("right") if binary_operator(left, ("|",)) else left
    arguments = rpl_arguments(preceding)
    if arguments is None or rpl_arguments(right) is None:
        return None

    chain = node
    while binary_operator(chain.parent, ("|",)) is not None:
        chain = chain.parent
    if chain.parent is not None and chain.parent.type == "argument_list":
        return None

    closing = arguments.end_byte - 1
    previous, bar = line_at(closing), line_at(operator.start_byte)
    gap = source[closing + 1:operator.start_byte]
    if (previous >= bar or source[line_starts[bar - 1]:operator.start_byte].strip()
            or gap.strip()):
        return None

    first = line_at(chain.start_byte)
    prefix = source[line_starts[first - 1]:chain.start_byte]
    indent = prefix[:len(prefix) - len(prefix.lstrip(b" \t"))]
    newline = b"\r\n" if b"\r\n" in gap else b"\n"
    plan = pipeline_arguments_wrap(
        arguments, source, line_starts, line_at, indent, newline)
    edit = None
    end = line_starts[bar] if bar < len(line_starts) else len(source)
    suffix = source[operator.start_byte:end].rstrip(b"\r\n")
    if plan is not None:
        start, prefix = plan
        if start == closing:
            indent = source[line_starts[previous - 1]:closing]
        if fits_width(indent + b") " + suffix):
            edit = start, operator.start_byte, prefix + b") "
    return previous, bar, edit


def compact_argument(argument, source, line_at):
    if line_at(argument.start_byte) == line_at(argument.end_byte - 1):
        return argument.text
    if argument.type == "conditional_expression":
        parts = [argument.child_by_field_name(name)
            for name in ("condition", "consequence", "alternative")]
        if any(part is None or line_at(part.start_byte) != line_at(part.end_byte - 1)
                for part in parts):
            return None
        condition, yes, no = parts
        if (source[condition.end_byte:yes.start_byte].strip() != b"?"
                or source[yes.end_byte:no.start_byte].strip() != b":"):
            return None
        return condition.text + b" ? " + yes.text + b" : " + no.text
    if argument.type != "call_expression":
        return None
    arguments = argument.child_by_field_name("arguments")
    if (arguments.named_child_count != 1
            or line_at(arguments.start_byte) != line_at(argument.start_byte)):
        return None
    value = arguments.named_children[0]
    start, end = arguments.start_byte + 1, arguments.end_byte - 1
    if (value.is_extra
            or line_at(value.start_byte) != line_at(value.end_byte - 1)
            or source[start:value.start_byte].strip()
            or source[value.end_byte:end].strip()):
        return None
    return source[argument.start_byte:start] + value.text + b")"


def member_argument_wrap(arguments, source, line_starts, line_at, header, indent, newline):
    if arguments.named_child_count != 1:
        return None
    argument = arguments.named_children[0]
    opening, closing = arguments.start_byte, arguments.end_byte - 1
    if (argument.is_extra
            or source[opening + 1:argument.start_byte].strip()
            or source[argument.end_byte:closing].strip()):
        return None
    value = compact_argument(argument, source, line_at)
    if value is None:
        return None
    last = line_at(closing)
    end = line_starts[last] if last < len(line_starts) else len(source)
    suffix = source[closing:end].rstrip(b"\r\n")
    if fits_width(header + value + suffix):
        return value
    continuation = indent + b"\t" + value
    if fits_width(continuation + suffix):
        return newline + continuation
    return None


def member_call_layout(node, source, line_starts, line_at):
    function = node.child_by_field_name("function")
    if node.has_error or function is None or function.type != "field_expression":
        return None
    receiver = function.child_by_field_name("argument")
    operator = function.child_by_field_name("operator")
    arguments = node.child_by_field_name("arguments")
    if receiver is None or receiver.type not in ("identifier", "this"):
        return None
    if operator is None or arguments is None:
        return None
    first, arrow = line_at(receiver.start_byte), line_at(operator.start_byte)
    gap = source[receiver.end_byte:operator.start_byte]
    prefix = source[line_starts[first - 1]:receiver.start_byte]
    marker = prefix.lstrip(b" \t")
    indent = prefix[:len(prefix) - len(marker)]
    branch = (marker.rstrip(b" \t") in (b"?", b":")
        and node.parent is not None and node.parent.type == "conditional_expression")
    if (operator.type != "->" or marker) and not (operator.type == "." and branch):
        return None
    if (arrow != first + 1 or line_at(arguments.start_byte) != arrow
            or gap.strip()
            or any(child.is_extra for child in function.named_children)):
        return None
    head = source[operator.start_byte:arguments.start_byte + 1]
    header = prefix + receiver.text + head
    if not fits_width(header):
        return None
    newline = b"\r\n" if b"\r\n" in gap else b"\n"
    wrap = member_argument_wrap(
        arguments, source, line_starts, line_at, header, indent, newline)
    edit = ((receiver.end_byte, arguments.end_byte - 1, head + wrap)
        if wrap is not None else None)
    return first, arrow, edit


def single_line_call_edit(node, source, line_starts, line_at):
    parent = node.parent
    if (binary_operator(parent, ("|",)) is not None
            or parent is not None and parent.type == "field_expression"):
        return None
    arguments = node.child_by_field_name("arguments")
    if arguments is None or arguments.has_error:
        return None
    opening, closing = arguments.start_byte, arguments.end_byte - 1
    first, last = line_at(opening), line_at(closing)
    if first == last or line_at(node.start_byte) != first:
        return None
    values = arguments.named_children
    if not values:
        return None
    previous = opening + 1
    for index, value in enumerate(values):
        gap = source[previous:value.start_byte].strip()
        if (gap != (b"," if index else b"") or value.is_extra
                or line_at(value.start_byte) != line_at(value.end_byte - 1)):
            return None
        previous = value.end_byte
    if source[previous:closing].strip():
        return None
    end = line_starts[last] if last < len(line_starts) else len(source)
    joined = b", ".join(value.text for value in values)
    if fits_width(source[line_starts[first - 1]:opening + 1] + joined + source[closing:end]):
        return opening + 1, closing, joined
    return None


def join_short_argument_lists(source):
    parser = Parser(CPP)
    while True:
        starts = starts_of_lines(source)
        line_at = lambda offset: bisect_right(starts, offset)
        edits = []
        for node in changed_nodes(parser.parse(source).root_node, range(1, len(starts) + 1), line_at):
            if node.type != "call_expression":
                continue
            args = node.child_by_field_name("arguments")
            if args is not None and args.named_child_count > 1:
                edit = single_line_call_edit(node, source, starts, line_at)
                if edit is not None:
                    edits.append(edit)
        if not edits:
            return source
        # Calls that share a physical line must be remeasured after a join.
        separate = []
        last = 0
        for edit in sorted(edits):
            first = line_at(edit[0])
            if first > last:
                separate.append(edit)
                last = line_at(edit[1])
        source = apply_layout_edits(source, separate)


def layout_join(node, source, line_starts, line_at):
    if node.type == "lambda_expression":
        parameter = lambda_parameter_join(node, source, line_starts, line_at)
        body = lambda_body_join(node, source, line_starts, line_at, parameter)
        if body is not None:
            return body, LAMBDA_BODY_MESSAGE
        if parameter is not None:
            return parameter, LAMBDA_PARAMETER_MESSAGE
    elif node.type == "binary_expression":
        edit = pipeline_stage_join(node, source, line_starts, line_at)
        if edit is not None:
            return edit, PIPELINE_MESSAGE
    return None


def manual_painter_quality(node):
    function = node.child_by_field_name("function")
    field = function.child_by_field_name("field") if function else None
    if field is None or field.text != b"setRenderHints" or node.has_error:
        return False
    args = [arg for arg in node.child_by_field_name("arguments").named_children
        if not arg.is_extra]
    if len(args) != 1 and not (len(args) == 2 and args[1].type == "true"):
        return False
    pending = [args[0]]
    hints = set()
    while pending:
        term = pending.pop()
        if term.type == "parenthesized_expression":
            pending.extend(child for child in term.named_children if not child.is_extra)
        elif term.type == "binary_expression" and term.child_by_field_name("operator").type == "|":
            pending.extend((term.child_by_field_name("left"), term.child_by_field_name("right")))
        elif term.type == "qualified_identifier":
            scope = term.child_by_field_name("scope")
            if scope is None or scope.text != b"QPainter":
                return False
            hints.add(term.child_by_field_name("name").text)
        else:
            return False
    required = {b"Antialiasing", b"SmoothPixmapTransform"}
    return required <= hints <= required | {b"TextAntialiasing"}


QT_STYLE_ALIASES = {
    b"CursorShape": "cursor", b"Alignment": "align",
    b"ArrowCursor": "cur_default", b"PointingHandCursor": "cur_pointer",
    b"IBeamCursor": "cur_text", b"CrossCursor": "cur_cross",
    b"SizeVerCursor": "cur_sizever", b"SizeHorCursor": "cur_sizehor",
    b"SizeBDiagCursor": "cur_sizebdiag", b"SizeFDiagCursor": "cur_sizefdiag",
    b"SizeAllCursor": "cur_sizeall", b"AlignCenter": "al_center",
    b"AlignJustify": "al_justify",
}
ALIGN_HORIZONTAL = {
    b"AlignLeft": "left", b"AlignLeading": "left", b"AlignHCenter": "",
    b"AlignRight": "right", b"AlignTrailing": "right",
}
ALIGN_VERTICAL = {b"AlignTop": "top", b"AlignVCenter": "", b"AlignBottom": "bottom"}


def qt_style_name(node):
    if node.type != "qualified_identifier":
        return None
    scope = node.child_by_field_name("scope")
    name = node.child_by_field_name("name")
    if scope is None:
        return qt_style_name(name) if name else None
    if scope.text != b"Qt" or name is None:
        return None
    if name.type == "qualified_identifier":
        enum = name.child_by_field_name("scope")
        if enum is None or enum.text not in (b"AlignmentFlag", b"CursorShape"):
            return None
        name = name.child_by_field_name("name")
    return name.text if name else None


def widget_method_receiver(call, name):
    if call.type != "call_expression":
        return None
    function = call.child_by_field_name("function")
    args = call.child_by_field_name("arguments")
    if args is None or any(not child.is_extra for child in args.named_children):
        return None
    if function.type == "identifier" and function.text == name:
        return b"this"
    if function.type != "field_expression":
        return None
    if function.child_by_field_name("field").text == name:
        return function.child_by_field_name("argument").text
    return None


def simple_widget_paint(node):
    receiver = widget_method_receiver(node.child_by_field_name("left"), b"paintRequest")
    stage = node.child_by_field_name("right")
    if receiver is None or stage.type != "call_expression":
        return None
    if stage.child_by_field_name("function").text != b"rpl::on_next":
        return None
    args = [child for child in stage.child_by_field_name("arguments").named_children
        if not child.is_extra]
    if len(args) != 2 or args[0].type != "lambda_expression":
        return None
    if widget_method_receiver(args[1], b"lifetime") != receiver:
        return None
    declarator = args[0].child_by_field_name("declarator")
    parameters = declarator.child_by_field_name("parameters") if declarator else None
    if parameters and any(not child.is_extra for child in parameters.named_children):
        return None
    return args[0].child_by_field_name("body")


def bitwise_or(node):
    return (node.type == "binary_expression"
        and node.child_by_field_name("operator").type == "|")


RPL_CALLBACK_COUNTS = {
    b"start": 0,
    b"on_next": 1,
    b"on_error": 1,
    b"on_done": 1,
    b"on_next_error": 2,
    b"on_next_done": 2,
    b"on_error_done": 2,
    b"on_next_error_done": 3,
}


def discarded_subscription_warning(node, added, line_at):
    stage = node.child_by_field_name("right")
    while stage.type == "parenthesized_expression":
        stage = next((child for child in stage.named_children if not child.is_extra), None)
        if stage is None:
            return None
    if stage.type != "call_expression":
        return None
    function = stage.child_by_field_name("function")
    handler = re.fullmatch(rb"(?:::\s*)?rpl\s*::\s*(\w+)", function.text)
    if not handler or handler[1] not in RPL_CALLBACK_COUNTS:
        return None
    callbacks = RPL_CALLBACK_COUNTS[handler[1]]
    arguments = stage.child_by_field_name("arguments")
    if sum(not child.is_extra for child in arguments.named_children) != callbacks:
        return None
    for offset in (function.start_byte, arguments.end_byte - 1, node.start_byte):
        number = line_at(offset)
        if number in added:
            return (number, f"Pass a lifetime to rpl::{handler[1].decode()} or store"
                " the lifetime returned by the pipeline.")
    return None


def alignment_pair(node, added_lines, line_at):
    pending = [node]
    horizontal, vertical, changed = [], [], []
    while pending:
        term = pending.pop()
        if bitwise_or(term):
            operator = term.child_by_field_name("operator")
            if line_at(operator.start_byte) in added_lines:
                changed.append(line_at(operator.start_byte))
            pending.extend((term.child_by_field_name("left"), term.child_by_field_name("right")))
        elif term.type == "parenthesized_expression":
            pending.extend(child for child in term.named_children if not child.is_extra)
        else:
            name = qt_style_name(term)
            if name in ALIGN_HORIZONTAL:
                horizontal.append(ALIGN_HORIZONTAL[name])
            elif name in ALIGN_VERTICAL:
                vertical.append(ALIGN_VERTICAL[name])
            else:
                continue
            changed.extend(line for line in range(line_at(term.start_byte),
                line_at(term.end_byte - 1) + 1) if line in added_lines)
    if changed and len(horizontal) == len(vertical) == 1:
        return min(changed), "al_" + ((vertical[0] + horizontal[0]) or "center")
    return None


def is_void_cast(node):
    if node.text != b"void":
        return False
    parent = node.parent
    if parent.type == "cast_expression":
        return True
    if parent.type != "template_argument_list":
        return False
    function = parent.parent
    return (function.type == "template_function"
        and function.child_by_field_name("name").text == b"static_cast"
        and function.parent.type == "call_expression")


TEXT_PROJECTIONS = {
    b"Ui::Text::Bold": "tr::bold",
    b"Ui::Text::Italic": "tr::italic",
    b"Ui::Text::RichLangValue": "tr::rich",
    b"Ui::Text::WithEntities": "tr::marked",
}
TRANSLATION_CALL = re.compile(rb"(?:::\s*)?tr\s*::\s*lng_\w+")


def in_translation_arguments(node):
    parent = node.parent
    while parent is not None and parent.type != "lambda_expression":
        if parent.type == "argument_list" and parent.parent.type == "call_expression":
            function = parent.parent.child_by_field_name("function")
            if (function.type == "qualified_identifier"
                    and TRANSLATION_CALL.fullmatch(function.text)):
                return True
        parent = parent.parent
    return False


def call_name(node):
    name = node.child_by_field_name("function")
    if name is not None and name.type == "field_expression":
        name = name.child_by_field_name("field")
    while name is not None and name.type == "qualified_identifier":
        name = name.child_by_field_name("name")
    return name


SIZE_SETTER = re.compile(rb"set(?:Fixed|Minimum|Maximum)(?:Width|Height|Size)")
ZERO_DIMENSION = re.compile(
    rb"[+-]?(?:(?:0[xX]0+|0[bB]0+|0+)[uUlLzZ]*"
    rb"|(?:0[xX][0.]+[pP][+-]?\d+|[0.]+(?:[eE][+-]?\d+)?)[fFlL]?)")


def size_literals(node):
    if node.type == "number_literal":
        if not ZERO_DIMENSION.fullmatch(node.text.replace(b"'", b"")):
            yield node
        return
    if node.type == "call_expression":
        if node.child_by_field_name("function").text != b"QSize":
            return
        node = node.child_by_field_name("arguments")
    elif node.type == "compound_literal_expression":
        if node.child_by_field_name("type").text != b"QSize":
            return
        node = node.child_by_field_name("value")
    elif node.type == "unary_expression":
        if node.child_by_field_name("operator").type not in ("+", "-"):
            return
    elif node.type not in ("argument_list", "initializer_list", "parenthesized_expression"):
        return
    for child in node.named_children:
        yield from size_literals(child)


def convert_scale_integer(node):
    function = node.child_by_field_name("function")
    if function is not None and function.type == "qualified_identifier":
        scope = function.child_by_field_name("scope")
        if scope is None:
            function = function.child_by_field_name("name")
            scope = function.child_by_field_name("scope") if function else None
        if scope is None or scope.text != b"style":
            return False
        function = function.child_by_field_name("name")
    if function is None or function.type != "identifier" or function.text != b"ConvertScale":
        return False
    arguments = node.child_by_field_name("arguments")
    if arguments is None:
        return False
    argument = next((child for child in arguments.named_children if not child.is_extra), None)
    while argument is not None and argument.type in ("parenthesized_expression", "unary_expression"):
        if argument.type == "unary_expression":
            operator = argument.child_by_field_name("operator")
            if operator is None or operator.type not in ("+", "-"):
                return False
        argument = next((child for child in argument.named_children if not child.is_extra), None)
    return (argument is not None and argument.type == "number_literal"
        and INTEGER_LITERAL.fullmatch(argument.text) is not None)


def qstring_arg(node):
    if node is None or node.type != "call_expression" or node.has_error:
        return None
    function = node.child_by_field_name("function")
    if function is None or function.type != "field_expression":
        return None
    field = function.child_by_field_name("field")
    operator = function.child_by_field_name("operator")
    if field is None or field.text != b"arg" or operator is None or operator.type != ".":
        return None
    return function.child_by_field_name("argument"), operator

def fits_single_line_arg(args, source):
    if args is None or args.named_child_count != 1 or b"\n" not in args.text:
        return False
    argument = args.named_children[0]
    return (not argument.is_extra and b"\n" not in argument.text
        and not source[args.start_byte + 1:argument.start_byte].strip()
        and not source[argument.end_byte:args.end_byte - 1].strip())

def qstring_chain_edit(node, source, starts, line_at):
    if node.type != "call_expression" or qstring_arg(node) is None:
        return None
    if node.parent is not None and node.parent.type == "field_expression":
        return None
    links = []
    receiver = node
    while link := qstring_arg(receiver):
        base, dot = link
        links.append((base.end_byte, dot.start_byte, receiver))
        receiver = base
    value = receiver
    if value.type == "parenthesized_expression" or (
            value.type == "call_expression"
            and value.child_by_field_name("function").text in (
                b"QString", b"QStringLiteral", b"qsl")):
        if value.type == "call_expression":
            value = value.child_by_field_name("arguments")
        children = [child for child in value.named_children if not child.is_extra]
        if len(children) != 1:
            return None
        value = children[0]
    if value.type not in ("concatenated_string", "string_literal",
                          "raw_string_literal", "user_defined_literal"):
        return None
    start, stop = receiver.end_byte, node.end_byte
    if line_at(receiver.start_byte) == line_at(stop - 1):
        return None
    head_line = starts[line_at(receiver.start_byte) - 1]
    indent = re.match(rb"[ \t]*", source[head_line:receiver.start_byte])[0] + b"\t"
    newline = b"\r\n" if b"\r\n" in node.text else b"\n"
    last_receiver_line = source[starts[line_at(start - 1) - 1]:start]
    result = []
    for index, (left, dot, call) in enumerate(reversed(links)):
        gap = source[left:dot]
        if gap.strip() or gap.count(b"\n") > 1:
            return None
        preserve_inline = index == 0 and b"\n" not in gap and (
            last_receiver_line.strip() == b")"
            or (len(links) == 1 and line_at(receiver.start_byte) == line_at(start - 1)))
        prefix = gap if preserve_inline else newline + indent
        spelling = source[dot:call.end_byte]
        args = call.child_by_field_name("arguments")
        if not preserve_inline and fits_single_line_arg(args, source):
            argument = args.named_children[0]
            spelling = source[dot:args.start_byte + 1] + argument.text + b")"
            last = index == len(links) - 1
            tail_end = (starts + [len(source)])[line_at(call.end_byte - 1)]
            tail = source[call.end_byte:tail_end] if last else b""
            if not fits_width(indent + spelling + tail):
                spelling = source[dot:call.end_byte]
        result.append(prefix + spelling)
    replacement = b"".join(result)
    return (start, stop, replacement) if replacement != source[start:stop] else None


def new_class_qobject(node, added, line_at):
    if node.type not in ("identifier", "type_identifier", "field_identifier"):
        return False
    if node.text != b"Q_OBJECT":
        return False
    while node.parent:
        parent = node.parent
        if parent.type == "field_declaration_list":
            return (parent.parent.type in ("class_specifier", "struct_specifier")
                and line_at(parent.start_byte) in added)
        if parent.type == "compound_statement":
            return False
        if parent.type.startswith("preproc_") and node in (
                parent.child_by_field_name("name"), parent.child_by_field_name("condition")):
            return False
        node = parent
    return False


def layout_errors(source, added_lines, path="", deletion_lines=(), *, warnings=None):
    file = Path(path)
    application = file.parts[:2] == ("Telegram", "SourceFiles")
    check_tooltips = (application
        and "linux" not in file.parts[2:-1]
        and "linux" not in file.stem.split("_"))
    line_starts = starts_of_lines(source)

    def line_at(offset):
        return bisect_right(line_starts, offset)

    tree = Parser(CPP).parse(source)
    touched = sorted(set(added_lines).union(deletion_lines))
    boundary_lines = set(touched)
    candidates = sorted(boundary_lines.union(line + 1 for line in touched))
    for node in changed_nodes(tree.root_node, candidates, line_at):
        if node.type != "function_definition":
            continue
        while node.parent.type == "template_declaration":
            node = node.parent
        previous = node.prev_named_sibling
        if previous is not None and previous.type == "comment":
            comment_line = line_at(previous.start_byte)
            if comment_line == line_at(previous.end_byte):
                before = previous.prev_named_sibling
                if before and line_at(before.end_byte) == comment_line:
                    previous = before
        if previous is None or previous.type not in (
                "declaration", "alias_declaration", "type_definition",
                "using_declaration", "static_assert_declaration"):
            continue
        first = line_at(node.start_byte)
        last = line_at(previous.end_byte - 1)
        if first <= last + 1 and (first in boundary_lines or last in boundary_lines):
            yield first, "Add an empty line between the declaration and the function definition."
    for node in changed_nodes(tree.root_node, touched, line_at):
        if node.type != "class_specifier":
            continue
        body = node.child_by_field_name("body")
        if body is None or not any(child.type == "access_specifier"
                for child in body.named_children):
            continue
        closer = body.children[-1]
        if closer.type != "}" or closer.is_missing:
            continue
        line = line_at(closer.start_byte)
        if (line <= 1 or source[line_starts[line - 2]:line_starts[line - 1]].strip()
                or source[line_starts[line - 1]:closer.start_byte].strip()):
            yield line, "Add an empty line before the closing brace of the class."
    for first, last, formatted in include_edits(
            source, tree.root_node, path, line_starts, line_at):
        change = bisect_left(added_lines, line_at(first))
        if change < len(added_lines) and added_lines[change] <= line_at(last - 1):
            difference = next((offset for offset, (left, right)
                in enumerate(zip(source[first:last], formatted)) if left != right),
                min(last - first, len(formatted)))
            yield line_at(first + difference), INCLUDE_ORDER_MESSAGE
    findings = closing_parenthesis.inspect(source, LAYOUT, tree.root_node)
    for finding in closing_parenthesis.select(findings, ((line, line) for line in added_lines)):
        yield finding.last_line, CLOSE_ARGUMENT_MESSAGE
    added_set = set(added_lines)
    check_qobject = b"Q_OBJECT" in source
    for node in changed_nodes(tree.root_node, added_lines, line_at):
        if check_qobject and new_class_qobject(node, added_set, line_at):
            yield line_at(node.start_byte), "Do not use Q_OBJECT in new classes or structs."
        if application and node.type == "qualified_identifier" and node.parent.type != "qualified_identifier":
            alias = QT_STYLE_ALIASES.get(qt_style_name(node))
            if alias:
                yield line_at(node.start_byte), f"Use style::{alias} instead of the Qt spelling."
            if warnings is not None:
                helper = b"".join(node.text.split()).removeprefix(b"::")
                projection = TEXT_PROJECTIONS.get(helper)
                if projection and in_translation_arguments(node):
                    number = added_lines[bisect_left(added_lines, line_at(node.start_byte))]
                    warnings.add((number,
                        f"Use {projection} instead of {helper.decode()} in tr::lng_* calls."))
        if application and bitwise_or(node):
            if warnings is not None:
                warnings.update(capture_warnings(node, added_set, line_at))
            body = simple_widget_paint(node)
            if body is not None:
                first, last = line_at(node.start_byte), line_at(body.start_byte)
                if any(line in added_set for line in range(first, last + 1)):
                    yield first, "Use paintOn with QPainter & for a widget-owned paint handler without event arguments."
            parent = node.parent
            while parent.type == "parenthesized_expression":
                parent = parent.parent
            if warnings is not None and parent.type == "expression_statement":
                warning = discarded_subscription_warning(node, added_set, line_at)
                if warning:
                    warnings.add(warning)
            if not bitwise_or(parent):
                pair = alignment_pair(node, added_set, line_at)
                if pair:
                    line, alias = pair
                    yield line, f"Use style::{alias} for this pair of Qt alignment flags."
        if application and (node.type in ("type_identifier", "identifier")
                and node.text == b"QGraphicsDropShadowEffect"
                or node.type == "preproc_include" and re.fullmatch(
                    rb'[<"](?:QtWidgets/)?QGraphicsDropShadowEffect[>"]',
                    node.child_by_field_name("path").text)):
            yield line_at(node.start_byte), DROP_SHADOW_MESSAGE
        if node.type in ("call_expression", "compound_literal_expression"):
            name = empty_marked_temporary(node)
            if name is not None:
                yield line_at(name.start_byte), EMPTY_MARKED_MESSAGE
        joined = layout_join(node, source, line_starts, line_at)
        if joined is not None:
            edit, message = joined
            first, last = line_at(edit[0]), line_at(edit[1])
            change = bisect_left(added_lines, first)
            if change < len(added_lines) and added_lines[change] <= last:
                yield first, message
        if node.type == "call_expression":
            function = node.child_by_field_name("function")
            if (function.type == "identifier" and function.text == b"QStringLiteral"
                    and line_at(function.start_byte) in added_set):
                yield line_at(function.start_byte), QSTRING_LITERAL_MESSAGE
            if qstring_chain_edit(node, source, line_starts, line_at) is not None:
                yield line_at(node.start_byte), ARG_CHAIN_MESSAGE
            compact = single_line_call_edit(node, source, line_starts, line_at)
            if compact is not None:
                yield line_at(node.start_byte), "Keep the call on one line when it fits."
            if application and convert_scale_integer(node):
                yield line_at(node.start_byte), CONVERT_SCALE_MESSAGE
            name = call_name(node) if application else None
            if check_tooltips and name is not None and name.text == b"setToolTip":
                yield line_at(node.start_byte), NATIVE_TOOLTIP_MESSAGE
            if (warnings is not None and name is not None
                    and name.type in ("identifier", "field_identifier")
                    and SIZE_SETTER.fullmatch(name.text)):
                setter_line = line_at(name.start_byte)
                for literal in size_literals(node.child_by_field_name("arguments")):
                    number = line_at(literal.start_byte)
                    if number in added_set or setter_line in added_set:
                        warnings.add((number if number in added_set else setter_line,
                            f"{name.text.decode()}() uses a hardcoded dimension."
                            " Define it in a .style file and use st:: for runtime scaling."))
                        break
            if manual_painter_quality(node):
                yield line_at(node.start_byte), PAINTER_QUALITY_MESSAGE
            split = member_call_layout(node, source, line_starts, line_at)
            if split is not None:
                first, arrow, _ = split
                change = bisect_left(added_lines, first)
                if change < len(added_lines) and added_lines[change] <= arrow:
                    yield first, MEMBER_CALL_MESSAGE
            error = None if compact else call_layout_error(node, source, line_starts, line_at)
            if error is not None:
                yield error
        elif node.type == "function_declarator":
            error = trailing_return_error(node, source, line_starts, line_at)
            if error is not None:
                yield error
        elif (node.type == "parameter_list"
                and node.parent.type == "function_declarator"
                and not node.has_error
                and line_at(node.start_byte) != line_at(node.end_byte - 1)):
            parameters = [child for child in node.named_children if not child.is_extra]
            if len(parameters) > 1:
                error = packed_item_error(
                    parameters, line_at(node.start_byte), line_at, PARAMETER_MESSAGE)
                if error is not None:
                    yield error
        elif node.type in ("init_declarator", "assignment_expression"):
            error = assignment_layout_error(node, source, added_lines, line_at)
            if error is not None:
                yield error
        elif node.type == "function_definition" and path.endswith((".cpp", ".cxx", ".mm")):
            error = inline_method_error(node, added_lines, line_at)
            if error is not None:
                yield error
        elif node.type == "initializer_list":
            yield from initializer_layout_errors(node, source, line_starts, added_lines, line_at)
        elif node.type == "binary_expression":
            split = leading_pipeline_layout(node, source, line_starts, line_at)
            if split is not None:
                previous, bar, _ = split
                change = bisect_left(added_lines, previous)
                if change < len(added_lines) and added_lines[change] <= bar:
                    yield bar, PIPELINE_BAR_MESSAGE
            if binary_operator(node, SUM_OPERATORS) is not None:
                for line in packed_terms(node, line_at):
                    yield line, SUM_MESSAGE
            else:
                error = packed_logical_term(node, source, added_lines, line_at)
                if error is not None:
                    yield error
        elif node.type == "new_expression":
            yield line_at(node.start_byte), NEW_EXPRESSION_MESSAGE
        elif node.type == "type_descriptor" and is_void_cast(node):
            yield line_at(node.start_byte), VOID_CAST_MESSAGE


def format_braced_argument_indentation(source, added_lines, *, keep_width=False):
    added_lines = sorted(set(added_lines))
    parser = Parser(CPP)
    while True:
        starts = starts_of_lines(source)
        ends = starts[1:] + [len(source)]

        def line_at(offset):
            return bisect_right(starts, offset)

        edits = []
        covered_until = -1
        for node in changed_nodes(parser.parse(source).root_node, added_lines, line_at):
            if node.type != "initializer_list" or node.start_byte < covered_until:
                continue
            fixes = braced_argument_indent_edits(node, source, starts, line_at)
            if keep_width and any(not fits_width(indent + source[stop:ends[line_at(stop) - 1]])
                                  for _, stop, indent in fixes):
                continue
            if fixes:
                edits.extend(fixes)
                covered_until = node.end_byte
        if not edits:
            return source
        source = apply_layout_edits(source, edits)


def apply_layout_edits(source, edits):
    chunks, start = [], 0
    for first, last, replacement in sorted(edits):
        chunks.extend((source[start:first], replacement))
        start = last
    chunks.append(source[start:])
    return b"".join(chunks)


def join_short_layouts(source):
    line_starts = starts_of_lines(source)

    def line_at(offset):
        return bisect_right(line_starts, offset)

    tree = Parser(CPP).parse(source)
    edits = []
    for node in changed_nodes(tree.root_node, range(1, len(line_starts) + 1), line_at):
        joined = layout_join(node, source, line_starts, line_at)
        if joined is not None:
            edits.append(joined[0])
        elif node.type == "call_expression":
            split = member_call_layout(node, source, line_starts, line_at)
            if split is not None and split[2] is not None:
                edits.append(split[2])
        elif node.type == "binary_expression":
            split = leading_pipeline_layout(node, source, line_starts, line_at)
            if split is not None and split[2] is not None:
                edits.append(split[2])
    return apply_layout_edits(source, edits)


def format_qstring_arg_chains(source):
    starts = starts_of_lines(source)

    def line_at(offset):
        return bisect_right(starts, offset)

    root = Parser(CPP).parse(source).root_node
    edits = []
    for node in changed_nodes(root, range(1, len(starts) + 1), line_at):
        edit = qstring_chain_edit(node, source, starts, line_at)
        if edit is not None:
            edits.append(edit)
    distinct = []
    for edit in sorted(edits, key=lambda edit: (edit[0], -edit[1])):
        if not distinct or edit[0] >= distinct[-1][1]:
            distinct.append(edit)
    return apply_layout_edits(source, distinct)


def main():
    parser = argparse.ArgumentParser(description="Fix supported C++ line layouts.")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--fix", nargs="+", type=Path, metavar="FILE")
    mode.add_argument("--fix-includes", nargs="+", type=Path, metavar="FILE")
    args = parser.parse_args()
    for path in args.fix or args.fix_includes:
        source = path.read_bytes()
        formatted = fix_includes(source, path)
        if args.fix:
            joined = join_short_layouts(formatted)
            formatted = closing_parenthesis.apply(joined,
                closing_parenthesis.inspect(joined, LAYOUT))
            formatted = format_braced_argument_indentation(
                formatted, range(1, len(starts_of_lines(formatted)) + 1),
                keep_width=True)
            formatted = join_short_argument_lists(format_qstring_arg_chains(formatted))
        if formatted != source:
            path.write_bytes(formatted)


if __name__ == "__main__":
    main()
