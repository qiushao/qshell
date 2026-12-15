#include "CodeHighlighter.h"
#include <QFileInfo>
#include <QTextBlock>
#include <iterator>

EditorLanguage detectEditorLanguage(const QString &path, const QString &firstLine) {
    const QFileInfo file(path);
    const auto name = file.fileName().toLower();
    const auto extension = file.suffix();
    const auto suffix = extension.toLower();
    static const QRegularExpression shellName(R"(^(?:sh|bash|zsh|ksh|bashrc|zshrc|profile|bash_profile)$)");
    static const QRegularExpression shellHeader(R"(^#!.*\b(?:sh|bash|dash|ash|ksh|zsh)\b)");
    static const QRegularExpression cppSuffix(R"(^(?:h|cc|hh|cpp|hpp|cxx|hxx)$)");
    static const QRegularExpression xmlSuffix(R"(^(?:xml|xsd|xsl|xslt|svg|plist)$)");
    static const QRegularExpression xmlHeader(R"(^\s*<\?xml\b)");
    if (name == u"cmakelists.txt")
        return EditorLanguage::CMake;
    if (name == u"makefile" || name == u"android.mk")
        return EditorLanguage::Makefile;
    if (name == u"android.bp")
        return EditorLanguage::Blueprint;
    if (suffix == u"ini")
        return EditorLanguage::Ini;
    if (suffix == u"json")
        return EditorLanguage::Json;
    if (xmlSuffix.match(suffix).hasMatch() || xmlHeader.match(firstLine).hasMatch())
        return EditorLanguage::Xml;
    if (shellName.match(suffix).hasMatch() || shellHeader.match(firstLine).hasMatch())
        return EditorLanguage::Shell;
    if (extension == u"C" || cppSuffix.match(suffix).hasMatch())
        return EditorLanguage::Cpp;
    if (suffix == u"c")
        return EditorLanguage::C;
    if (suffix == u"java")
        return EditorLanguage::Java;
    if (suffix == u"js" || suffix == u"mjs" || suffix == u"cjs")
        return EditorLanguage::JavaScript;
    return EditorLanguage::PlainText;
}

CodeHighlighter::CodeHighlighter(QTextDocument *document, const QMap<int, EditorLanguage> &languages, bool dark)
    : QSyntaxHighlighter(document), languages_(languages), darkTheme_(dark) {}

void CodeHighlighter::setDarkTheme(bool dark) {
    if (darkTheme_ == dark) return;
    darkTheme_ = dark;
    rehighlight();
}

void CodeHighlighter::setLanguage(EditorLanguage language) {
    language_ = language;
    if (language == EditorLanguage::Xml) return;
    if (language == EditorLanguage::Ini) {
        // Comments, section headers, assignment keys and values.
        tokens_.setPattern(QStringLiteral(
            R"re(((?:^\h*|(?<=\h))[;#].*)|(^\h*\[[^\]]+\])|^\h*([^;#:=\s][^:=]*)[:=]|)re"
            R"re(("(?:\\.|[^"\\]++)*"?|'(?:\\.|[^'\\]++)*'?|[^\s"']+))re"));
        return;
    }
    if (language == EditorLanguage::Json) {
        const auto stringBody = QStringLiteral(R"re("(?:\\.|[^"\\]++)*)re");
        // Property names, string values, literals and numbers.
        tokens_.setPattern(QStringLiteral(
            R"re((%1")(?=\s*:)|(%1"?)|(\b(?:true|false|null)\b)|(-?\b(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?\b))re")
                               .arg(stringBody));
        return;
    }
    if (language == EditorLanguage::CMake) {
        // Comments, strings, commands and keywords, variable references and numbers.
        tokens_.setPattern(QStringLiteral(
            R"re(((?<!\\)#.*)|("(?:\\.|[^"\\]++)*"?)|)re"
            R"re((\b[a-zA-Z_]\w*(?=\h*\()|\b(?:PUBLIC|PRIVATE|INTERFACE|REQUIRED|OPTIONAL|ON|OFF|TRUE|FALSE|NOT|AND|OR|DEFINED)\b)|)re"
            R"re((\$(?:ENV|CACHE)?\{[^}]*\}|\b\d+(?:\.\d+)*\b))re"));
        return;
    }
    if (language == EditorLanguage::Makefile) {
        // Makefile and Android.mk share directives, targets, assignments and variable expansions.
        tokens_.setPattern(QStringLiteral(
            R"re(((?<!\\)#.*)|("(?:\\.|[^"\\]++)*"?|'(?:\\.|[^'\\]++)*'?)|)re"
            R"re((^\h*(?:-?include|sinclude|ifeq|ifneq|ifdef|ifndef|else|endif|define|endef|export|unexport|override|undefine)\b|)re"
            R"re((?<!\S)[\w./%+-]+(?=\h*(?::|[+?!]?=)))|)re"
            R"re((\$(?:\((?:[^()]++|\([^()]*\))*\)|\{[^}]*\}|[@%<?^+*|$]|\w)))re"));
        return;
    }
    if (language == EditorLanguage::Blueprint) {
        // Android.bp module types, properties and variable assignments precede {, :, = or +=.
        tokens_.setPattern(QStringLiteral(
            R"re((//.*|/\*.*?(?:\*/|$))|("(?:\\.|[^"\\]++)*"?)|)re"
            R"re((\b[a-zA-Z_]\w*(?=\h*(?:[{:]|\+?=)))|(\b(?:true|false|\d+)\b))re"));
        return;
    }
    const bool shell = language == EditorLanguage::Shell;
    const QString words = shell
                                  ? QStringLiteral("if|then|else|elif|fi|for|while|until|do|done|case|in|esac|function|return|"
                                                   "break|continue|export|local|readonly|source|echo|printf|set|unset|exit")
                                  : QStringLiteral("if|else|for|while|do|switch|case|default|break|continue|return|class|struct|enum|"
                                                   "union|public|protected|private|static|final|const|constexpr|volatile|void|bool|"
                                                   "boolean|byte|int|long|short|unsigned|signed|double|float|char|auto|new|delete|"
                                                   "try|catch|finally|throw|throws|interface|extends|implements|import|package|"
                                                   "namespace|using|template|typename|typedef|virtual|override|null|nullptr|true|false|"
                                                   "function|var|let|export|async|await|yield|typeof|instanceof");
    const QString comment = shell ? QStringLiteral(R"((?:^|(?<=[\s;&|()]))\#.*)")
                                  : QStringLiteral(R"(//.*|/\*.*?(?:\*/|$))");
    const QString special = shell ? QStringLiteral(R"(\$(?:\w+|\{[^}]*\}|[?#@$*!-]))")
                                  : QStringLiteral(R"(#\s*[a-zA-Z_]+)");
    tokens_.setPattern(QStringLiteral(R"re((%1)|("(?:\\.|[^"\\])*"?|'(?:\\.|[^'\\])*'?)|(\b(?:%2)\b|%3)|(\b\d+(?:\.\d+)?\b))re")
                               .arg(comment, words, special));
}

void CodeHighlighter::highlightBlock(const QString &text) {
    auto section = languages_.upperBound(currentBlock().blockNumber());
    const auto language = section == languages_.cbegin() ? EditorLanguage::PlainText : std::prev(section).value();
    if (language == EditorLanguage::PlainText) {
        setCurrentBlockState(0);
        return;
    }

    if (language != language_) setLanguage(language);
    static const QColor darkColors[] = {QColor(148, 203, 145), QColor(255, 192, 149),
                                        QColor(188, 193, 255), QColor(119, 222, 232)};
    static const QColor lightColors[] = {QColor(94, 143, 100), QColor(181, 107, 50),
                                         QColor(108, 113, 196), QColor(38, 139, 155)};
    const auto &colors = darkTheme_ ? darkColors : lightColors;
    if (language_ == EditorLanguage::Xml) {
        highlightXmlBlock(text, colors);
        return;
    }
    qsizetype pos = 0;
    setCurrentBlockState(0);
    if (previousBlockState() == 1) {
        const auto end = text.indexOf(QStringLiteral("*/"));
        pos = end < 0 ? text.size() : end + 2;
        setFormat(0, static_cast<int>(pos), colors[0]);
        if (end < 0) {
            setCurrentBlockState(1);
            return;
        }
    }
    auto matches = tokens_.globalMatch(text, pos);
    while (matches.hasNext()) {
        const auto match = matches.next();
        const auto comment = match.capturedView(1);
        if (comment.startsWith(u"/*") && !comment.sliced(2).endsWith(u"*/")) setCurrentBlockState(1);
        const int group = match.lastCapturedIndex();
        setFormat(static_cast<int>(match.capturedStart(group)), static_cast<int>(match.capturedLength(group)),
                  colors[group - 1]);
    }
}

static bool isXmlNameStart(QChar ch) {
    return ch.isLetter() || ch == u'_' || ch == u':';
}

static bool isXmlNameChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == u'_' || ch == u'-' || ch == u'.' || ch == u':';
}

void CodeHighlighter::highlightXmlBlock(const QString &text, const QColor (&colors)[4]) {
    static const QRegularExpression entityRegex(QStringLiteral(R"(&(?:[A-Za-z_][\w.-]*|#[0-9]+|#x[0-9A-Fa-f]+);)"));
    int state = previousBlockState() > 0 ? previousBlockState() : 0;
    qsizetype pos = 0;
    const qsizetype len = text.size();

    while (pos < len) {
        if (state == 1) {
            const auto end = text.indexOf(QStringLiteral("-->"), pos);
            const qsizetype next = end < 0 ? len : end + 3;
            setFormat(static_cast<int>(pos), static_cast<int>(next - pos), colors[0]);
            pos = next;
            if (end >= 0) {
                state = 0;
            }
        } else if (state == 2) {
            const auto end = text.indexOf(QStringLiteral("]]>"), pos);
            if (end < 0) {
                pos = len;
            } else {
                setFormat(static_cast<int>(end), 3, colors[2]);
                pos = end + 3;
                state = 0;
            }
        } else if (state == 3) {
            while (pos < len && text[pos].isSpace()) {
                ++pos;
            }
            if (pos >= len) {
                break;
            }
            const auto rest = QStringView(text).sliced(pos);
            if (rest.startsWith(u"/>") || rest.startsWith(u"?>")) {
                setFormat(static_cast<int>(pos), 2, colors[2]);
                pos += 2;
                state = 0;
            } else if (text[pos] == u'>') {
                setFormat(static_cast<int>(pos), 1, colors[2]);
                ++pos;
                state = 0;
            } else if (text[pos] == u'"' || text[pos] == u'\'') {
                const auto end = text.indexOf(text[pos], pos + 1);
                const qsizetype next = end < 0 ? len : end + 1;
                setFormat(static_cast<int>(pos), static_cast<int>(next - pos), colors[1]);
                pos = next;
            } else if (text[pos] == u'<') {
                state = 0;
            } else if (isXmlNameChar(text[pos])) {
                qsizetype end = pos + 1;
                while (end < len && isXmlNameChar(text[end])) {
                    ++end;
                }
                setFormat(static_cast<int>(pos), static_cast<int>(end - pos), colors[3]);
                pos = end;
            } else {
                ++pos;
            }
        } else if (text[pos] == u'<') {
            const auto rest = QStringView(text).sliced(pos);
            if (rest.startsWith(u"<!--")) {
                const auto end = text.indexOf(QStringLiteral("-->"), pos + 4);
                const qsizetype next = end < 0 ? len : end + 3;
                setFormat(static_cast<int>(pos), static_cast<int>(next - pos), colors[0]);
                pos = next;
                state = end < 0 ? 1 : 0;
            } else if (rest.startsWith(u"<![CDATA[")) {
                setFormat(static_cast<int>(pos), 9, colors[2]);
                pos += 9;
                state = 2;
            } else if (pos + 1 < len && (text[pos + 1] == u'/' || text[pos + 1] == u'?' || text[pos + 1] == u'!')) {
                qsizetype end = pos + 2;
                while (end < len && isXmlNameChar(text[end])) {
                    ++end;
                }
                if (end > pos + 2) {
                    setFormat(static_cast<int>(pos), static_cast<int>(end - pos), colors[2]);
                    pos = end;
                    state = 3;
                } else {
                    ++pos;
                }
            } else if (pos + 1 < len && isXmlNameStart(text[pos + 1])) {
                qsizetype end = pos + 2;
                while (end < len && isXmlNameChar(text[end])) {
                    ++end;
                }
                setFormat(static_cast<int>(pos), static_cast<int>(end - pos), colors[2]);
                pos = end;
                state = 3;
            } else {
                ++pos;
            }
        } else if (text[pos] == u'&') {
            const auto match = entityRegex.match(text, pos, QRegularExpression::NormalMatch,
                                                 QRegularExpression::AnchorAtOffsetMatchOption);
            if (match.hasMatch()) {
                setFormat(static_cast<int>(pos), static_cast<int>(match.capturedLength()), colors[3]);
                pos += match.capturedLength();
            } else {
                ++pos;
            }
        } else {
            ++pos;
        }
    }
    setCurrentBlockState(state);
}
