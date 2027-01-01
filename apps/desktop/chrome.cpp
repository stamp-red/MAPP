#include "chrome.hpp"
#include <QAction>
#include <QEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QPainter>
#include <QToolButton>
#include <utility>

namespace desktop {
namespace {
// Draw at the device scale. The same outlines work with both palette polarities.
void draw(QPainter& painter, Glyph shape) {
    auto line = [&](int x, int y, int endX, int endY) {
        painter.drawLine(QPointF(x, y), QPointF(endX, endY));
    };
    switch (shape) {
    case Glyph::ring: {
        auto pen = painter.pen();
        pen.setWidthF(2.6);
        painter.setPen(pen);
        painter.drawEllipse(QRectF(2.5, 2.5, 19, 19));
        break;
    }
    case Glyph::history:
        painter.drawEllipse(QRectF(2, 2, 20, 20));
        line(12, 6, 12, 12);
        line(12, 12, 17, 15);
        break;
    case Glyph::compare:
        line(4, 3, 4, 21);
        line(9, 6, 9, 18);
        line(15, 3, 15, 21);
        line(20, 6, 20, 18);
        break;
    case Glyph::collection:
        for (int x : {3, 9})
            painter.drawRoundedRect(QRectF(x, 4, 4, 16), 1, 1);
        line(16, 5, 21, 20);
        break;
    case Glyph::book:
        painter.drawRoundedRect(QRectF(5, 2, 15, 20), 2, 2);
        for (int y : {7, 12, 17})
            line(3, y, 7, y);
        line(10, 7, 16, 7);
        line(10, 11, 14, 11);
        break;
    case Glyph::settings:
        painter.drawEllipse(QRectF(8.5, 8.5, 7, 7));
        painter.drawEllipse(QRectF(4, 4, 16, 16));
        painter.translate(12, 12);
        for (int i = 0; i < 8; ++i) {
            line(0, -8, 0, -10);
            painter.rotate(45);
        }
        break;
    case Glyph::upload:
        line(12, 3, 12, 15);
        line(7, 8, 12, 3);
        line(12, 3, 17, 8);
        painter.drawPolyline(QPolygonF{{3, 13}, {3, 21}, {21, 21}, {21, 13}});
        break;
    case Glyph::create:
        painter.drawPolygon(QPolygonF{{5, 2}, {13, 2}, {19, 8}, {19, 22}, {5, 22}});
        painter.drawPolyline(QPolygonF{{13, 2}, {13, 8}, {19, 8}});
        line(9, 14, 15, 14);
        line(12, 11, 12, 17);
        break;
    case Glyph::open:
        painter.drawPolyline(QPolygonF{{2, 19}, {2, 5}, {9, 5}, {11, 7}, {21, 7}, {21, 10}});
        painter.drawPolygon(QPolygonF{{2, 19}, {5, 10}, {22, 10}, {19, 19}});
        break;
    case Glyph::search:
        painter.drawEllipse(QRectF(3, 3, 14, 14));
        line(15, 15, 21, 21);
        break;
    case Glyph::command:
        painter.drawRect(QRectF(9, 9, 6, 6));
        painter.translate(12, 12);
        for (int i = 0; i < 4; ++i) {
            line(-3, -3, -3, -6);
            line(-3, -3, -6, -3);
            painter.drawArc(QRectF(-9, -9, 6, 6), 0, 270 * 16);
            painter.rotate(90);
        }
        break;
    }
}

class CommandButton final : public QToolButton {
    Glyph shape;
    QString caption;
    void updateIcon() {
        setIcon(glyph(shape, palette().buttonText().color()));
        setText(caption);
    }
    void changeEvent(QEvent* event) override {
        QToolButton::changeEvent(event);
        if (event->type() == QEvent::PaletteChange)
            updateIcon();
    }

  public:
    CommandButton(QAction* action, QString title, Glyph image)
        : shape(image), caption(std::move(title)) {
        setDefaultAction(action);
        setAccessibleName(caption.isEmpty() ? action->text() : caption);
        if (!caption.isEmpty())
            setAccessibleDescription(action->text());
        setFocusPolicy(Qt::StrongFocus);
        setIconSize(shape == Glyph::ring ? QSize(26, 26) : QSize(19, 19));
        setToolButtonStyle(caption.isEmpty() ? Qt::ToolButtonIconOnly
                                             : Qt::ToolButtonTextBesideIcon);
        auto refresh = [this, action] {
            auto tip = action->text();
            if (!action->shortcut().isEmpty())
                tip += "   " + action->shortcut().toString(QKeySequence::NativeText);
            setToolTip(tip);
            updateIcon();
        };
        connect(action, &QAction::changed, this, refresh);
        refresh();
    }
};
} // namespace

QIcon glyph(Glyph shape, QColor color) {
    QIcon result;
    for (int scale : {1, 2, 3}) {
        QPixmap pixmap(24 * scale, 24 * scale);
        pixmap.fill(Qt::transparent);
        pixmap.setDevicePixelRatio(scale);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(color, 1.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        draw(p, shape);
        p.end();
        result.addPixmap(pixmap);
    }
    return result;
}

QToolButton* commandButton(QAction* action, QString label, Glyph shape) {
    return new CommandButton(action, std::move(label), shape);
}

QFont sourceFont() {
    auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    font.setPointSizeF(QFontInfo(font).pointSizeF() + 1);
    return font;
}
} // namespace desktop
