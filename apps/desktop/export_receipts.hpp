#pragma once

#include <QJsonArray>
#include <optional>
#include <string>

namespace desktop {
class Preferences;

// Local write history. No destination names, external handles or undo entries.
class ExportReceipts {
  public:
    ExportReceipts(const Preferences& preferences, const std::string& project);
    static std::optional<QJsonArray> decode(const QByteArray& data, const QString& owner);
    bool available() const {
        return original.has_value();
    }
    bool hasRoom() const {
        return available() && rows.size() < capacity;
    }
    const QJsonArray& entries() const {
        return rows;
    }
    bool record(qint64 revision, bool summary, const QByteArray& output);
    bool remove(int index);

  private:
    static constexpr int capacity = 4096;
    QString path, owner;
    std::optional<QByteArray> original;
    QJsonArray rows;
    bool save(QJsonArray next);
};
} // namespace desktop
