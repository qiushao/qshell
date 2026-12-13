#ifndef QSHELL_PLAINTEXTEDITOR_H
#define QSHELL_PLAINTEXTEDITOR_H

#include "EditorFunctionOutline.h"
#include <QList>
#include <QPlainTextEdit>
#include <functional>
#include <utility>

class QMenu;

class PlainTextEditor : public QPlainTextEdit {
    Q_OBJECT
public:
    struct BlameAnnotation {
        QString hash;
        QString shortHash;
        QString author;
        QString date;
        QString dateTime;
        QString summary;
        bool uncommitted = false;
    };

    explicit PlainTextEditor(QWidget *parent);
    EditorLanguage detectLanguage(const QString &path);
    void setContextMenuExtender(std::function<void(QMenu *)> extender);
    void setBlameAnnotations(const QList<BlameAnnotation> &annotations);
    void clearBlameAnnotations();
    [[nodiscard]] bool isBlameActive() const { return blameVisible_; }
    [[nodiscard]] std::pair<int, int> selectedLineRange() const;

signals:
    void blameCommitActivated(const QString &commitHash);
    void closeBlameRequested();

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void moveLines(bool up);
    void deleteLines();
    void toggleLineComment();
    void highlightCurrentLine();
    void updateFontMetrics();
    void updateLineNumberArea();
    void paintLineNumberArea();
    void paintBlameArea();
    [[nodiscard]] int blameLineAtY(int y) const;
    [[nodiscard]] int blameAreaWidth() const;

    EditorLanguage language_ = EditorLanguage::PlainText;
    QWidget *lineNumberArea_;
    QWidget *blameArea_;
    bool lineNumbersVisible_ = true;
    bool blameVisible_ = false;
    QList<BlameAnnotation> blameAnnotations_;
    QString hoveredBlameHash_;
    std::function<void(QMenu *)> contextMenuExtender_;
};

#endif
