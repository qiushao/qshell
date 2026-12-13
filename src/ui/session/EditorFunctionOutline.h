#ifndef QSHELL_EDITOR_FUNCTION_OUTLINE_H
#define QSHELL_EDITOR_FUNCTION_OUTLINE_H

#include <QList>
#include <QString>

enum class EditorLanguage { PlainText, Shell, C, Cpp, Java, JavaScript, Ini, Json, Xml, CMake, Makefile, Blueprint };

struct EditorFunction {
    QString name;
    int position;
};

QList<EditorFunction> editorFunctionOutline(EditorLanguage language, const QString &source);

#endif
