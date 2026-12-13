#include "EditorFunctionOutline.h"
#include <QByteArrayView>
#include <memory>
#include <tree_sitter/api.h>

extern "C" {
// NOLINTBEGIN(readability-identifier-naming): These are the upstream grammar entry points.
const TSLanguage *tree_sitter_bash();
const TSLanguage *tree_sitter_c();
const TSLanguage *tree_sitter_cpp();
const TSLanguage *tree_sitter_java();
const TSLanguage *tree_sitter_javascript();
// NOLINTEND(readability-identifier-naming)
}

namespace {
struct FunctionQuery {
    const TSLanguage *grammar = nullptr;
    QByteArrayView pattern;
};

FunctionQuery functionQuery(EditorLanguage language) {
    constexpr auto declarators = R"(
        (function_definition declarator: (_) @declarator)
        (declaration declarator: (_) @declarator)
        (field_declaration declarator: (_) @declarator)
    )";
    switch (language) {
        case EditorLanguage::C: return {tree_sitter_c(), declarators};
        case EditorLanguage::Cpp: return {tree_sitter_cpp(), declarators};
        case EditorLanguage::Shell: return {tree_sitter_bash(), "(function_definition name: (_) @name)"};
        case EditorLanguage::Java: return {tree_sitter_java(), R"(
            (method_declaration name: (_) @name)
            (constructor_declaration name: (_) @name)
            (compact_constructor_declaration name: (_) @name)
            (annotation_type_element_declaration name: (_) @name)
        )"};
        case EditorLanguage::JavaScript: return {tree_sitter_javascript(), R"(
            (function_declaration name: (_) @name)
            (generator_function_declaration name: (_) @name)
            (method_definition name: (_) @name)
            (variable_declarator name: (identifier) @name value: [(arrow_function) (function_expression) (generator_function)])
            (field_definition property: (_) @name value: [(arrow_function) (function_expression) (generator_function)])
            (pair key: (_) @name value: [(arrow_function) (function_expression) (generator_function)])
            (assignment_expression left: (_) @name right: [(arrow_function) (function_expression) (generator_function)])
        )"};
        case EditorLanguage::Ini:
        case EditorLanguage::Json:
        case EditorLanguage::Xml:
        case EditorLanguage::CMake:
        case EditorLanguage::Makefile:
        case EditorLanguage::Blueprint:
        case EditorLanguage::PlainText: return {};
    }
    return {};
}

// In C and C++, the innermost declarator distinguishes a function returning a pointer
// from a pointer variable whose pointed-to type happens to be a function.
TSNode functionName(TSNode node) {
    bool function = QByteArrayView(ts_node_type(ts_node_parent(node))) == "function_definition";
    while (!ts_node_is_null(node)) {
        const QByteArrayView type(ts_node_type(node));
        if (type == "operator_cast") return node;
        if (type == "identifier" || type == "field_identifier" || type == "qualified_identifier" ||
            type == "destructor_name" || type == "operator_name" || type == "template_function")
            return function ? node : TSNode{};
        if (type == "parenthesized_declarator" || type == "attributed_declarator") {
            node = ts_node_named_child(node, 0);
        } else {
            function = type == "function_declarator";
            node = type == "reference_declarator" ? ts_node_named_child(node, 0)
                                                  : ts_node_child_by_field_name(node, "declarator", 10);
        }
    }
    return {};
}
}

QList<EditorFunction> editorFunctionOutline(EditorLanguage language, const QString &source) {
    const auto spec = functionQuery(language);
    if (!spec.grammar || source.isEmpty()) return {};

    const std::unique_ptr<TSParser, decltype(&ts_parser_delete)> parser(ts_parser_new(), ts_parser_delete);
    if (!ts_parser_set_language(parser.get(), spec.grammar)) return {};
    // Native UTF-16 makes every node byte offset directly convertible to a QTextCursor position.
    constexpr auto encoding = Q_BYTE_ORDER == Q_LITTLE_ENDIAN ? TSInputEncodingUTF16LE : TSInputEncodingUTF16BE;
    const std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(ts_parser_parse_string_encoding(
        parser.get(), nullptr, reinterpret_cast<const char *>(source.utf16()), static_cast<uint32_t>(source.size() * 2), encoding), ts_tree_delete);
    if (!tree) return {};

    uint32_t errorOffset;
    TSQueryError error;
    const std::unique_ptr<TSQuery, decltype(&ts_query_delete)> query(ts_query_new(
        spec.grammar, spec.pattern.data(), static_cast<uint32_t>(spec.pattern.size()), &errorOffset, &error), ts_query_delete);
    if (!query) {
        qWarning("Invalid editor function query at byte %u (error %d)", errorOffset, error);
        return {};
    }
    const std::unique_ptr<TSQueryCursor, decltype(&ts_query_cursor_delete)> cursor(ts_query_cursor_new(), ts_query_cursor_delete);
    ts_query_cursor_exec(cursor.get(), query.get(), ts_tree_root_node(tree.get()));
    QList<EditorFunction> functions;
    TSQueryMatch match;
    uint32_t index;
    while (ts_query_cursor_next_capture(cursor.get(), &match, &index)) {
        auto name = match.captures[index].node;
        if (language == EditorLanguage::C || language == EditorLanguage::Cpp) name = functionName(name);
        if (ts_node_is_null(name) || ts_node_is_missing(name)) continue;
        const int start = static_cast<int>(ts_node_start_byte(name) / 2);
        const int end = static_cast<int>(ts_node_end_byte(name) / 2);
        functions.append({source.mid(start, end - start), start});
    }
    return functions;
}
