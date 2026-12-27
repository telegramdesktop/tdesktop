import re


def takes_one(source):
    while source.type in ("parenthesized_expression", "binary_expression"):
        if source.type == "parenthesized_expression":
            source = next((c for c in source.named_children if not c.is_extra), None)
            if source is None:
                return False
            continue
        if source.child_by_field_name("operator").type != "|":
            break
        stage = source.child_by_field_name("right")
        if (stage.type == "call_expression"
                and re.fullmatch(rb"(?:::\s*)?rpl\s*::\s*take",
                    stage.child_by_field_name("function").text)):
            args = stage.child_by_field_name("arguments")
            if [c.text for c in args.named_children if not c.is_extra] == [b"1"]:
                return True
        source = source.child_by_field_name("left")
    return False


def declares(node, name):
    if any(c.type == "storage_class_specifier" for c in node.named_children):
        return False
    for item in node.children_by_field_name("declarator"):
        while item is not None and item.type != "identifier":
            item = item.child_by_field_name("declarator")
        if item is not None and item.text == name:
            return True
    return False


def capture_mode(handler, name):
    mode = None
    for capture in handler.child_by_field_name("captures").named_children:
        if capture.type == "lambda_default_capture":
            mode = capture.text
        elif capture.type == "identifier" and capture.text == name:
            previous = capture.prev_sibling
            while previous.is_extra:
                previous = previous.prev_sibling
            return b"&" if previous.type == "&" else b"value"
        elif capture.type == "lambda_capture_initializer":
            left = capture.child_by_field_name("left")
            if left is not None and left.text == name:
                return b"&" if capture.text.startswith(b"&") else b"value"
    return mode


def copied_capture(target, handler):
    name = target.text
    outside = False
    node = target
    while node.parent is not None:
        scope = node.parent
        if scope.type == "compound_statement":
            sibling = node.prev_named_sibling
            while sibling is not None:
                if sibling.type == "declaration" and declares(sibling, name):
                    return outside
                sibling = sibling.prev_named_sibling
        elif scope.type in ("lambda_expression", "function_definition"):
            declarator = scope.child_by_field_name("declarator")
            params = declarator.child_by_field_name("parameters") if declarator else None
            if params and any(declares(param, name) for param in params.named_children):
                return outside
            if scope.type == "function_definition":
                return False
            mode = capture_mode(scope, name)
            if scope != handler:
                return mode == b"value"
            if mode != b"=":
                return mode == b"value"
            outside = True
        node = scope
    return False


def capture_warnings(pipeline, added, line_at):
    stage = pipeline.child_by_field_name("right")
    if (stage.type != "call_expression"
            or not re.fullmatch(rb"(?:::\s*)?rpl\s*::\s*on_next",
                stage.child_by_field_name("function").text)):
        return
    args = stage.child_by_field_name("arguments")
    handler = next((c for c in args.named_children if not c.is_extra), None)
    if handler is None or handler.type != "lambda_expression" or handler.has_error:
        return
    decl = handler.child_by_field_name("declarator")
    if (decl is None or not any(c.type == "type_qualifier" and c.text == b"mutable"
            for c in decl.named_children) or takes_one(pipeline.child_by_field_name("left"))):
        return
    body = handler.child_by_field_name("body")
    header = next((n for n in range(line_at(handler.start_byte),
        line_at(body.start_byte) + 1) if n in added), None)
    pending = [body]
    while pending:
        node = pending.pop()
        if node.type == "lambda_expression":
            continue
        pending.extend(node.named_children)
        if node.type == "assignment_expression":
            target = node.child_by_field_name("left")
        elif node.type == "update_expression":
            target = node.child_by_field_name("argument")
        else:
            continue
        if target is None or target.type != "identifier":
            continue
        number = line_at(target.start_byte)
        if (number in added or header) and copied_capture(target, handler):
            yield (number if number in added else header,
                "rpl::on_next copies the handler on each emission."
                f" Changes to captured {target.text.decode()} are lost."
                " Use lifetime.make_state<T>() for persistent state.")
