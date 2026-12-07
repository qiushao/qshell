#ifndef CONFIGMANAGER_H
#define CONFIGMANAGER_H

#include "datatype.h"
#include <QMap>
#include <QObject>

class ConfigManager : public QObject {
    Q_OBJECT
    
public:
    static ConfigManager* instance();
    static QString generateMcpBearerToken();
    
    // 加载/保存配置
    bool load();
    bool save();
    bool importConfig(const QString& filePath, QString* errorMessage = nullptr);
    bool exportConfig(const QString& filePath, QString* errorMessage = nullptr);

    static QString configFilePath();
    
    // 会话管理
    QList<SessionData> sessions() const;
    SessionData sessionById(const QString& id) const;
    SessionData sessionByName(const QString& name) const;
    void addSession(const SessionData& session);
    void updateSession(const SessionData& session);
    void removeSession(const QString& id);
    QList<SessionData> sessionsByGroup(const QString& groupId) const;
    
    // 会话排序
    void moveSessionUp(const QString& id);
    void moveSessionDown(const QString& id);
    void moveSessionToIndex(const QString& id, int newIndex);
    void reorderSessions(const QStringList& sessionIds);  // 按给定ID顺序重新排序

    // 分组管理
    QList<GroupData> groups() const;
    GroupData group(const QString& id) const;
    void addGroup(const GroupData& group);
    void updateGroup(const GroupData& group);
    void removeGroup(const QString& id);
    bool isGroupEmpty(const QString& groupId) const;

    // 分组排序
    void moveGroupUp(const QString& id);
    void moveGroupDown(const QString& id);
    void moveGroupToIndex(const QString& id, int newIndex);
    void reorderGroups(const QStringList& groupIds);  // 按给定ID顺序重新排序

    // 按钮分组管理
    QList<ButtonGroup> buttonGroups() const;
    ButtonGroup buttonGroup(const QString& id) const;
    void addButtonGroup(const ButtonGroup& group);
    void updateButtonGroup(const ButtonGroup& group);
    void removeButtonGroup(const QString& id);

    // 按钮分组排序
    void moveButtonGroupUp(const QString& id);
    void moveButtonGroupDown(const QString& id);
    void moveButtonGroupToIndex(const QString& id, int newIndex);
    void reorderButtonGroups(const QStringList& groupIds);

    // 快捷按钮管理
    QList<QuickButton> quickButtons() const;
    QList<QuickButton> quickButtonsByGroup(const QString& groupId) const;
    QuickButton quickButton(const QString& id) const;
    void addQuickButton(const QuickButton& button);
    void updateQuickButton(const QuickButton& button);
    void removeQuickButton(const QString& id);

    // 快捷按钮排序
    void moveQuickButtonUp(const QString& id);
    void moveQuickButtonDown(const QString& id);
    void moveQuickButtonToIndex(const QString& id, int newIndex);
    void reorderQuickButtons(const QStringList& buttonIds);

    // 全局设置
    GlobalSettings globalSettings() const;
    void setGlobalSettings(const GlobalSettings& settings);

    //ui 布局
    void showToolBar(bool show);
    void showSessions(bool show);
    void showCommandWindow(bool show);
    void showCommandButton(bool show);
    void expendSessionDock(bool expend);
    void setSessionDockWidth(int width);
    void setCommandWindowHeight(int height);
    WindowLayout getWindowLayout() const;

signals:
    void sessionTreeUpdated();
    void buttonGroupsChanged();
    void quickButtonsChanged();
    void globalSettingsChanged();
    void interfaceThemeChanged(const QString& theme);

private:
    explicit ConfigManager(QObject* parent = nullptr);
    static ConfigManager* instance_;

    // 辅助函数：获取下一个可用的排序号
    int nextSessionSortOrder(const QString& groupId) const;
    int nextGroupSortOrder() const;
    int nextButtonGroupSortOrder() const;
    int nextQuickButtonSortOrder(const QString& groupId) const;

    // 辅助函数：规范化排序号（消除间隙）
    void normalizeSessionSortOrders(const QString& groupId);
    void normalizeGroupSortOrders();
    void normalizeButtonGroupSortOrders();
    void normalizeQuickButtonSortOrders(const QString& groupId);
    
    QMap<QString, SessionData> sessions_;
    QMap<QString, GroupData> groups_;
    QMap<QString, ButtonGroup> buttonGroups_;
    QMap<QString, QuickButton> quickButtons_;
    GlobalSettings globalSettings_;
    WindowLayout windowLayout_{};
};

#endif // CONFIGMANAGER_H
