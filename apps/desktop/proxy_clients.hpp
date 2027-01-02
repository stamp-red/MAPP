#pragma once

#include <QProcess>
#include <QTemporaryDir>
#include <QWidget>
#include <memory>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTimer;

namespace desktop {
// External clients use the existing proxy listener. This widget owns only the
// dedicated browser process/profile and a bounded curl connectivity check.
class ProxyClients final : public QWidget {
    Q_OBJECT
  public:
    struct Session {
        quint16 port = 0;
        quint16 httpOrigin = 0;
        quint16 httpsOrigin = 0;
        QString tokenFile;
        QString publicCa;
        QString caFingerprint;
    };
    explicit ProxyClients(QWidget* parent = nullptr);
    ~ProxyClients() override;
    void setSession(Session value);
    [[nodiscard]] bool clearSession();
    [[nodiscard]] bool removeProfile();
    [[nodiscard]] QString profilePath() const;
    // Shared by the real-browser acceptance harness; contains no credentials.
    [[nodiscard]] static QByteArray firefoxPreferences(quint16 port);

  private:
    Session session;
    QProcess browser, probe;
    std::unique_ptr<QTemporaryDir> profile;
    QString ownedProfilePath;
    QLineEdit* executable = nullptr;
    QLabel *configuration = nullptr, *result = nullptr, *profileState = nullptr;
    QPlainTextEdit* commands = nullptr;
    QPushButton *open = nullptr, *remove = nullptr, *testHttp = nullptr, *testHttps = nullptr;
    QTimer* timeout = nullptr;
    QByteArray probeOutput;
    bool checkingHttps = false;
    void openBrowser();
    void testConnection(bool https);
    void updateControls();
    [[nodiscard]] QString target(bool https) const;
};
} // namespace desktop
