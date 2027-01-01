#pragma once

#include <QByteArray>
#include <QString>

namespace desktop {
// QTextDocument normalizes line endings and some Unicode characters. Make
// every byte independently inspectable, including a literal backslash.
inline QString escapedBundleBytes(const QByteArray& data) {
    QString text;
    for (unsigned char c : data) {
        switch (c) {
        case '\\':
            text += "\\\\";
            break;
        case '\n':
            text += "\\n\n";
            break;
        case '\r':
            text += "\\r";
            break;
        case '\t':
            text += "\\t";
            break;
        default:
            if (c > 32 && c <= 126)
                text += QChar(c);
            else
                text += QString("\\x%1").arg(c, 2, 16, QChar('0'));
        }
    }
    return text;
}
} // namespace desktop
