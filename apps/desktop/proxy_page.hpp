#pragma once

#include "proxy_clients.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QProcess>
#include <QWidget>
#include <functional>
#include <optional>

class QLabel;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QTableWidget;
class QTabWidget;
class QTimer;
class QPushButton;

namespace desktop {
class Comparison;
class Workspace;
class DesktopProxyProductTest;

// A desktop controller for the already authorized, loopback-only CLI proxy.
// The CLI owns the sole project writer until it exits. Raw paused-message
// bytes remain in this page only for the CLI's bounded display lifetime.
class ProxyPage final : public QWidget {
    Q_OBJECT
    friend class DesktopProxyProductTest;
  public:
    explicit ProxyPage(Workspace& owner);
    ~ProxyPage() override;
    [[nodiscard]] bool shutdownForProjectChange(bool preserveHistory = false);
    [[nodiscard]] bool ownsProjectWriter() const;
    void showProxy();

  private:
    struct Pending {
        QString line;
        QString event;
        std::function<void(const QJsonObject&)> accept;
        quint64 epoch = 0;
    };
    Workspace& workspace;
    QProcess child;
    QTimer* poll = nullptr;
    QTimer* watchdog = nullptr;
    QTimer* rawExpiry = nullptr;
    QList<Pending> commands;
    std::optional<Pending> awaiting;
    QByteArray output;
    quint64 epoch = 0;
    QString heldProjectId;
    QString heldProjectPath;
    bool starting = false;
    bool intentionalExit = false;
    bool busyClosing = false;
    int pollPhase = 0;
    qint64 selectedId = 0;
    qint64 selectedRevision = 0;
    qint64 selectedConnection = 0;
    qint64 selectedExchange = 0;
    qint64 jumpExchange = 0;
    QString selectedTarget;

    QTabWidget* views = nullptr;
    ProxyClients* clients = nullptr;
    ProxyClients::Session clientSession;
    QLabel *state = nullptr, *queueCount = nullptr, *message = nullptr;
    QLabel *interceptState = nullptr;
    QLabel *editState = nullptr, *sourceKind = nullptr, *historyLimit = nullptr;
    QLabel *historyDetails = nullptr, *wsHistoryLimit = nullptr;
    QTableWidget *queued = nullptr, *history = nullptr, *wsHistory = nullptr;
    QPlainTextEdit* wsDetails = nullptr;
    QPlainTextEdit *sourceHeader = nullptr, *stagedHeader = nullptr;
    QPlainTextEdit *sourceBody = nullptr, *stagedBody = nullptr;
    QLineEdit *fieldName = nullptr, *fieldValue = nullptr, *responseStatus = nullptr;
    QLineEdit *bearerFile = nullptr, *httpPort = nullptr, *scopeFile = nullptr;
    QLineEdit *httpsPort = nullptr, *originCa = nullptr, *caStore = nullptr;
    QLineEdit *publicCa = nullptr, *upstreamFile = nullptr;
    QCheckBox* wsRetainPayload = nullptr;
    QTableWidget* rulesTable = nullptr;
    QComboBox* ruleTarget = nullptr;
    QCheckBox* ruleEnabled = nullptr;
    QLineEdit *ruleId = nullptr, *ruleHeader = nullptr, *ruleFind = nullptr;
    QLineEdit *ruleReplace = nullptr, *ruleHost = nullptr, *rulePort = nullptr;
    QLineEdit *rulePath = nullptr, *ruleMethod = nullptr, *ruleStatus = nullptr;
    QLineEdit* ruleMedia = nullptr;
    QPlainTextEdit *rulePreviewInput = nullptr, *rulePreviewOutput = nullptr;
    QLabel* ruleState = nullptr;
    QJsonArray ruleRows;
    qint64 ruleRevision = 0;
    Comparison* comparison = nullptr;
    Comparison* replayComparison = nullptr;
    QWidget* replayPage = nullptr;
    QLabel *replayState = nullptr, *replayDestination = nullptr;
    QLineEdit *replayMethod = nullptr, *replayTarget = nullptr;
    QPlainTextEdit *replayHeaders = nullptr, *replayBodyHex = nullptr;
    QPlainTextEdit* replayPreview = nullptr;
    QComboBox* replayProtocol = nullptr;
    QCheckBox* replayBodyConfirmed = nullptr;
    QJsonObject replaySource;
    QString replayCommandId;
    qint64 replayLinkedId = 0;
    bool replayPolling = false;
    bool replayTerminal = true;
    QPushButton *startButton = nullptr, *stopButton = nullptr;

    void start();
    void stop();
    void toggleInterception(bool enabled);
    void inspectSelected();
    void prepareBody();
    void editHeader();
    void editStatus();
    void editBody();
    void editRaw();
    void revert();
    void decide(bool forward);
    void jumpToHistory();
    void setMessage(QString text);
    void clearRaw();
    bool clearLive(QString reason = {}, bool preserveHistory = false);
    void restoreWriter();
    void processOutput();
    void processExit(int code, QProcess::ExitStatus status);
    void send(QString line, QString event,
              std::function<void(const QJsonObject&)> accept);
    void pump();
    void periodic();
    void applyStatus(const QJsonObject& value);
    void applyQueue(const QJsonObject& value);
    void applyHistory(const QJsonObject& value);
    void applyWsHistory(const QJsonObject& value);
    void showWsMessage(int row);
    void showHistoryComparison(int row);
    void openReplaySelected();
    bool previewReplay();
    void sendReplay();
    void cancelReplay();
    void applyReplay(const QJsonObject& value);
    void showReplayComparison(const QJsonArray& rows);
    void applyView(const QJsonObject& value);
    void applyEdit(const QJsonObject& value);
    void applyRules(const QJsonObject& value);
    void clearRuleForm();
    void saveRuleRows(QJsonArray next);
    void editRule();
    void removeRule();
    void moveRule(int delta);
    void toggleRule();
    void previewRule();
    [[nodiscard]] QStringList options() const;
    [[nodiscard]] QString siblingCli() const;
};
} // namespace desktop
