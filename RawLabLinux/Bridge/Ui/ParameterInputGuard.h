#pragma once

#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtQml/qqmlregistration.h>

#include <vector>

class QJSEngine;
class QQmlEngine;

namespace rawlab {

// 统一管理所有参数数字输入框的焦点、点别处提交、Tab/Shift+Tab 跳转与跨状态提交/放弃。
class ParameterInputGuard : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    static ParameterInputGuard* instance();
    static ParameterInputGuard* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    // 供 C++ 控制器在换照片、导出、撤销、重置、助手接管前统一收尾。
    static void commitPendingInputs();
    static void cancelPendingInputs();
    static bool hasActiveOrDirtyInputs();

    Q_INVOKABLE void registerField(QQuickItem* rowItem, QQuickItem* inputItem, QQuickItem* boxItem);
    Q_INVOKABLE void unregisterField(QQuickItem* rowItem);
    Q_INVOKABLE void notifyFieldFocused(QQuickItem* rowItem, bool focused);
    Q_INVOKABLE bool focusAdjacent(QQuickItem* currentRow, int delta);
    Q_INVOKABLE void commitAll();
    Q_INVOKABLE void cancelAll();
    Q_INVOKABLE bool hasPendingInputs() const;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit ParameterInputGuard(QObject* parent = nullptr);

    struct FieldEntry {
        QPointer<QQuickItem> row;
        QPointer<QQuickItem> input;
        QPointer<QQuickItem> box;
    };

    void pruneDeadEntries();
    void ensureWindowFilter(QQuickWindow* window);
    void pruneWindowFilters();
    static bool isFieldNavigable(const FieldEntry& entry);
    static void scrollItemIntoViewIfNeeded(QQuickItem* item);

    std::vector<FieldEntry> fields_;
    std::vector<QPointer<QQuickWindow>> filteredWindows_;
    QPointer<QQuickItem> activeRow_;
    bool committingOrCancelling_ = false;
};

}  // namespace rawlab
