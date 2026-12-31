#pragma once
#include <QPainter>
#include <QStyledItemDelegate>

namespace desktop {
// Both tables keep their selection. Only the cell receiving keyboard input
// gets this outline, using the foreground for its current background.
class FocusDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        if (!(option.state & QStyle::State_HasFocus))
            return;
        const auto role =
            option.state & QStyle::State_Selected ? QPalette::HighlightedText : QPalette::Text;
        painter->save();
        painter->setPen(QPen(option.palette.color(role), 2));
        painter->drawRect(option.rect.adjusted(2, 2, -2, -2));
        painter->restore();
    }
};
} // namespace desktop
