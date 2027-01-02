#include "proxy_page.hpp"
#include "comparison.hpp"
#include "project_tabs.hpp"
#include "workspace.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <tuple>

namespace desktop {
namespace {
constexpr qsizetype maxLine = 4 * 1024 * 1024;
constexpr qsizetype maxBody = 1024 * 1024;

QLabel* plainLabel(const QString& text, const char* name) {
    auto* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setObjectName(name);
    label->setWordWrap(true);
    return label;
}

QLineEdit* input(const char* name, const QString& hint) {
    auto* field = new QLineEdit;
    field->setObjectName(name);
    field->setPlaceholderText(hint);
    field->setAccessibleName(hint);
    return field;
}

QPushButton* button(const char* name, const QString& title, QLayout* layout) {
    auto* result = new QPushButton(title);
    result->setObjectName(name);
    result->setFocusPolicy(Qt::StrongFocus);
    result->setAccessibleName(title);
    layout->addWidget(result);
    return result;
}

QTableWidget* table(const char* name, const QStringList& columns) {
    auto* view = new QTableWidget;
    view->setObjectName(name);
    view->setColumnCount(columns.size());
    view->setHorizontalHeaderLabels(columns);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->horizontalHeader()->setStretchLastSection(true);
    view->verticalHeader()->hide();
    view->setAlternatingRowColors(true);
    return view;
}

QString pathText(const std::filesystem::path& path) {
#ifdef _WIN32
    return QString::fromStdWString(path.wstring());
#else
    return QString::fromStdString(path.string());
#endif
}

bool positivePort(const QString& text) {
    bool valid = false;
    const auto value = text.toUShort(&valid);
    return valid && value != 0;
}

bool replayHeadersPreviewable(const QString& headers) {
    if (headers.isEmpty()) return true;
    const auto lines = headers.split('\n');
    if (lines.size() > 60) return false;
    for (const auto& line : lines) {
        const auto colon = line.indexOf(':');
        if (colon <= 0 || colon > 128 || line.size() - colon - 1 > 8192)
            return false;
        const auto name = line.left(colon).toLower();
        if (!std::all_of(name.begin(), name.end(), [](QChar c) {
                const auto u = c.unicode();
                return (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || u == '-';
            }) ||
            !std::all_of(line.begin() + colon + 1, line.end(), [](QChar c) {
                return c.unicode() >= 0x20 && c.unicode() <= 0x7e;
            })) return false;
        if (name == "host" || name == "content-length" ||
            name == "transfer-encoding" || name == "connection" ||
            name == "proxy-authorization" || name == "proxy-connection" ||
            name == "proxy-authenticate" || name == "keep-alive" ||
            name == "upgrade" || name == "expect" || name == "trailer" ||
            name == "te" || name == "forwarded" || name == "via" ||
            name == "x-real-ip" || name == "client-ip" ||
            name.startsWith("x-client-ip") || name.startsWith("x-forwarded-") ||
            name == "true-client-ip" || name == "cf-connecting-ip" ||
            name.startsWith("sec-websocket-")) return false;
    }
    return true;
}

QString printableBody(const QJsonObject& message) {
    const auto body = message.value("body").toObject();
    if (body.isEmpty())
        return "Body unavailable";
    return QString("Body: %1, observed %2 bytes, retained %3 bytes")
        .arg(body.value("availability").toString("unknown"))
        .arg(body.value("observed_bytes").toInteger())
        .arg(body.value("retained_bytes").toInteger());
}

QString durationText(const QJsonValue& value) {
    if (!value.isDouble())
        return "—";
    const auto milliseconds = value.toDouble();
    if (!std::isfinite(milliseconds) || milliseconds < 0)
        return "—";
    return QString::number(milliseconds, 'f', 2);
}

QStringList messageLines(const QJsonObject& message, bool response) {
    if (message.isEmpty())
        return {"No message recorded"};
    QStringList lines;
    if (response)
        lines << QString("HTTP response %1").arg(message.value("status").toInteger());
    else
        lines << message.value("method").toString() + " " + message.value("target").toString();
    for (const auto& field : message.value("headers").toArray()) {
        const auto item = field.toObject();
        lines << item.value("name").toString() + ": " + item.value("value").toString();
    }
    lines << printableBody(message);
    return lines;
}

QString encoded(const QByteArray& value) {
    return value.isEmpty() ? QString("~") : QString::fromLatin1(value.toBase64());
}

bool headerToken(const QString& value) {
    if (value.isEmpty() || value.size() > 128)
        return false;
    for (const auto character : value) {
        const auto code = character.unicode();
        if (code > 127)
            return false;
        if ((code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z') ||
            (code >= '0' && code <= '9'))
            continue;
        if (!QByteArray("!#$%&'*+-.^_`|~").contains(char(code)))
            return false;
    }
    return true;
}

std::optional<QByteArray> decoded(const QJsonValue& value) {
    if (!value.isString())
        return {};
    auto result = QByteArray::fromBase64Encoding(value.toString().toLatin1(),
                                                 QByteArray::AbortOnBase64DecodingErrors);
    if (!result || result.decoded.size() > maxBody)
        return {};
    return result.decoded;
}

QByteArray encodeRuleRows(const QJsonArray& rules) {
    if (rules.size() > 16) return {};
    QByteArray wire("MR1\n");
    const auto hex = [](QByteArray value) {
        return value.isEmpty() ? QByteArray("-") : value.toHex();
    };
    const auto optional = [&](const QJsonValue& value) {
        return value.isString() ? hex(value.toString().toUtf8()) : QByteArray(".");
    };
    const auto number = [](const QJsonValue& value) {
        return value.isDouble() ? QByteArray::number(value.toInteger()) : QByteArray(".");
    };
    for (const auto& entry : rules) {
        if (!entry.isObject()) return {};
        const auto item = entry.toObject();
        const auto found = decoded(item.value("find_base64"));
        const auto replacement = decoded(item.value("replace_base64"));
        if (!found || !replacement) return {};
        const QList<QByteArray> fields{
            hex(item.value("id").toString().toUtf8()),
            item.value("enabled").toBool() ? QByteArray("1") : QByteArray("0"),
            QByteArray::number(item.value("target").toInteger(-1)),
            hex(item.value("header").toString().toUtf8()),
            hex(*found), hex(*replacement), optional(item.value("host")),
            number(item.value("port")), optional(item.value("path")),
            optional(item.value("method")), number(item.value("status")),
            optional(item.value("media"))};
        wire += fields.join('\t') + '\n';
        if (wire.size() > 32768) return {};
    }
    return wire;
}
} // namespace

ProxyPage::ProxyPage(Workspace& owner) : QWidget(&owner), workspace(owner) {
    setObjectName("proxyWorkspace");
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 10, 16, 8);
    outer->setSpacing(10);
    auto* top = new QHBoxLayout;
    outer->addLayout(top);
    auto* heading = plainLabel("MAPP   /   Proxy", "proxyHeading");
    auto headingFont = heading->font();
    headingFont.setBold(true);
    headingFont.setPointSizeF(headingFont.pointSizeF() * 1.25);
    heading->setFont(headingFont);
    top->addWidget(heading, 1);
    state = plainLabel("Stopped", "proxyState");
    top->addWidget(state);
    queueCount = plainLabel("0 queued", "proxyQueueCount");
    top->addWidget(queueCount);
    startButton = button("proxyStart", "Start listener", top);
    stopButton = button("proxyStop", "Stop listener", top);
    stopButton->setEnabled(false);
    connect(startButton, &QPushButton::clicked, this, &ProxyPage::start);
    connect(stopButton, &QPushButton::clicked, this, &ProxyPage::stop);

    message = plainLabel("Open a project, then configure an owned loopback origin and a private client token file.",
                         "proxyMessage");
    outer->addWidget(message);
    interceptState = plainLabel("Interception off", "proxyInterceptState");
    outer->addWidget(interceptState);
    views = new QTabWidget;
    views->setObjectName("proxyViews");
    outer->addWidget(views, 1);

    auto* intercept = new QScrollArea;
    intercept->setWidgetResizable(true);
    intercept->setFrameShape(QFrame::NoFrame);
    auto* interceptContent = new QWidget;
    auto* interceptLayout = new QVBoxLayout(interceptContent);
    interceptLayout->setContentsMargins(0, 8, 0, 0);
    auto* interceptActions = new QHBoxLayout;
    interceptLayout->addLayout(interceptActions);
    auto* on = button("proxyInterceptOn", "Intercept on", interceptActions);
    auto* off = button("proxyInterceptOff", "Intercept off", interceptActions);
    auto* inspect = button("proxyInspect", "Inspect selected", interceptActions);
    auto* prepare = button("proxyPrepare", "Prepare body", interceptActions);
    interceptActions->addStretch();
    connect(on, &QPushButton::clicked, this, [this] { toggleInterception(true); });
    connect(off, &QPushButton::clicked, this, [this] { toggleInterception(false); });
    connect(inspect, &QPushButton::clicked, this, &ProxyPage::inspectSelected);
    connect(prepare, &QPushButton::clicked, this, &ProxyPage::prepareBody);
    queued = table("proxyQueued", {"ID", "Phase", "Method / status", "Target", "Destination"});
    queued->setMinimumHeight(120);
    interceptLayout->addWidget(queued);
    connect(queued, &QTableWidget::itemSelectionChanged, this, [this] {
        const auto row = queued->currentRow();
        clearRaw();
        selectedId = selectedRevision = selectedConnection = selectedExchange = 0;
        selectedTarget.clear();
        if (row < 0)
            return;
        selectedId = queued->item(row, 0)->data(Qt::UserRole).toLongLong();
        selectedRevision = queued->item(row, 0)->data(Qt::UserRole + 1).toLongLong();
        selectedConnection = queued->item(row, 0)->data(Qt::UserRole + 2).toLongLong();
        selectedExchange = queued->item(row, 0)->data(Qt::UserRole + 3).toLongLong();
        selectedTarget = queued->item(row, 3)->text();
        inspectSelected();
    });

    editState = plainLabel("Select a paused request or response. Source bytes stay transient.",
                           "proxyEditState");
    interceptLayout->addWidget(editState);
    sourceKind = plainLabel("Raw headers are parsed and normalized; original wire octets are unavailable.",
                            "proxySourceKind");
    interceptLayout->addWidget(sourceKind);
    auto* editors = new QHBoxLayout;
    interceptLayout->addLayout(editors);
    auto* sourceColumn = new QVBoxLayout;
    auto* stagedColumn = new QVBoxLayout;
    editors->addLayout(sourceColumn, 1);
    editors->addLayout(stagedColumn, 1);
    sourceColumn->addWidget(plainLabel("Source header", "proxySourceHeaderLabel"));
    stagedColumn->addWidget(plainLabel("Staged header (raw editor)", "proxyStagedHeaderLabel"));
    sourceHeader = new QPlainTextEdit;
    sourceHeader->setObjectName("proxySourceHeader");
    sourceHeader->setReadOnly(true);
    sourceHeader->setUndoRedoEnabled(false);
    stagedHeader = new QPlainTextEdit;
    stagedHeader->setObjectName("proxyStagedHeader");
    stagedHeader->setUndoRedoEnabled(false);
    sourceHeader->setMinimumHeight(100);
    stagedHeader->setMinimumHeight(100);
    sourceColumn->addWidget(sourceHeader);
    stagedColumn->addWidget(stagedHeader);
    sourceColumn->addWidget(plainLabel("Source body bytes (hex)", "proxySourceBodyLabel"));
    stagedColumn->addWidget(plainLabel("Staged body bytes (hex editor)", "proxyStagedBodyLabel"));
    sourceBody = new QPlainTextEdit;
    sourceBody->setObjectName("proxySourceBody");
    sourceBody->setReadOnly(true);
    sourceBody->setUndoRedoEnabled(false);
    stagedBody = new QPlainTextEdit;
    stagedBody->setObjectName("proxyStagedBody");
    stagedBody->setUndoRedoEnabled(false);
    stagedBody->setReadOnly(true);
    sourceBody->setMinimumHeight(70);
    stagedBody->setMinimumHeight(70);
    sourceColumn->addWidget(sourceBody);
    stagedColumn->addWidget(stagedBody);
    auto* fields = new QHBoxLayout;
    interceptLayout->addLayout(fields);
    fieldName = input("proxyFieldName", "Header name");
    fieldValue = input("proxyFieldValue", "Header value");
    responseStatus = input("proxyResponseStatus", "Response status (100–599)");
    fields->addWidget(fieldName);
    fields->addWidget(fieldValue);
    fields->addWidget(responseStatus);
    auto* editActions = new QHBoxLayout;
    interceptLayout->addLayout(editActions);
    auto* header = button("proxyApplyHeader", "Set header", editActions);
    auto* status = button("proxyApplyStatus", "Set status", editActions);
    auto* body = button("proxyApplyBody", "Replace body bytes", editActions);
    auto* raw = button("proxyApplyRaw", "Apply raw header", editActions);
    auto* revertButton = button("proxyRevert", "Revert", editActions);
    connect(header, &QPushButton::clicked, this, &ProxyPage::editHeader);
    connect(status, &QPushButton::clicked, this, &ProxyPage::editStatus);
    connect(body, &QPushButton::clicked, this, &ProxyPage::editBody);
    connect(raw, &QPushButton::clicked, this, &ProxyPage::editRaw);
    connect(revertButton, &QPushButton::clicked, this, &ProxyPage::revert);
    auto* queueActions = new QHBoxLayout;
    interceptLayout->addLayout(queueActions);
    auto* forward = button("proxyForward", "Forward selected", queueActions);
    auto* drop = button("proxyDrop", "Drop selected", queueActions);
    auto* jump = button("proxyJump", "Go to paired history", queueActions);
    queueActions->addStretch();
    connect(forward, &QPushButton::clicked, this, [this] { decide(true); });
    connect(drop, &QPushButton::clicked, this, [this] { decide(false); });
    connect(jump, &QPushButton::clicked, this, &ProxyPage::jumpToHistory);
    intercept->setWidget(interceptContent);
    views->addTab(intercept, "Intercept");

    auto* http = new QWidget;
    auto* httpLayout = new QVBoxLayout(http);
    auto* httpActions = new QHBoxLayout;
    httpLayout->addLayout(httpActions);
    auto* refreshHistory = button("proxyRefreshHistory", "Refresh paired history", httpActions);
    auto* openReplay = button("proxyOpenReplay", "Open selected in replay", httpActions);
    httpActions->addStretch();
    connect(refreshHistory, &QPushButton::clicked, this, [this] {
        send("HISTORY DESKTOP", "history", [this](const QJsonObject& value) { applyHistory(value); });
    });
    connect(openReplay, &QPushButton::clicked, this, &ProxyPage::openReplaySelected);
    historyLimit = plainLabel("Showing recent paired exchanges from this project.", "proxyHistoryLimit");
    httpLayout->addWidget(historyLimit);
    httpLayout->addWidget(plainLabel(
        "Original and transmitted messages remain separate. Capture policy redacts header values, so an edited value may appear the same on both sides; inspect the owned endpoint to verify delivered bytes.",
        "proxyHistoryPrivacy"));
    history = table("proxyHttpHistory", {"ID", "Method", "Destination", "Target", "Status",
                                         "Outcome", "Protocol", "Time (ms)"});
    httpLayout->addWidget(history, 1);
    historyDetails = plainLabel("Select an HTTP row to inspect its full bounded destination and target.",
                                "proxyHistoryDetails");
    historyDetails->setTextInteractionFlags(Qt::TextSelectableByKeyboard |
                                            Qt::TextSelectableByMouse);
    historyDetails->setFocusPolicy(Qt::StrongFocus);
    historyDetails->setAccessibleName("Selected HTTP destination, target and timing");
    httpLayout->addWidget(historyDetails);
    comparison = new Comparison;
    comparison->setObjectName("proxyComparison");
    httpLayout->addWidget(comparison, 2);
    connect(history, &QTableWidget::itemSelectionChanged, this,
            [this] { showHistoryComparison(history->currentRow()); });
    views->addTab(http, "HTTP history");

    auto* websocket = new QWidget;
    auto* wsLayout = new QVBoxLayout(websocket);
    auto* wsRefresh = button("proxyWsRefresh", "Refresh conversations", wsLayout);
    connect(wsRefresh, &QPushButton::clicked, this, [this] {
        send("WS HISTORY DESKTOP", "ws-history",
             [this](const QJsonObject& value) { applyWsHistory(value); });
    });
    wsHistoryLimit = plainLabel("Showing recent logical WebSocket messages from this project.",
                                "proxyWsHistoryLimit");
    wsLayout->addWidget(wsHistoryLimit);
    wsLayout->addWidget(plainLabel(
        "Ping, pong, close and wire fragments are normalized by the relay; this view shows completed text and binary messages. Payload retention requires explicit opt-in before start.",
        "proxyWsHistoryPrivacy"));
    wsHistory = table("proxyWsHistory", {"ID", "Connection", "Order", "Direction", "Kind",
                                          "Received bytes", "Sent bytes", "Outcome", "Time (ms)"});
    wsLayout->addWidget(wsHistory, 1);
    wsDetails = new QPlainTextEdit;
    wsDetails->setObjectName("proxyWsDetails");
    wsDetails->setReadOnly(true);
    wsDetails->setUndoRedoEnabled(false);
    wsDetails->setPlainText("Select a WebSocket message to compare original and transmitted content availability.");
    wsDetails->setAccessibleName("Selected WebSocket original and transmitted message details");
    wsLayout->addWidget(wsDetails, 1);
    connect(wsHistory, &QTableWidget::itemSelectionChanged, this,
            [this] { showWsMessage(wsHistory->currentRow()); });
    views->addTab(websocket, "WebSocket history");

    auto* settings = new QScrollArea;
    settings->setWidgetResizable(true);
    settings->setFrameShape(QFrame::NoFrame);
    auto* settingsContent = new QWidget;
    auto* settingsForm = new QFormLayout(settingsContent);
    settingsForm->addRow(plainLabel("Explicit local client configuration. No listener starts automatically; the test origin must be owned or authorized.",
                                     "proxyScopeNotice"));
    bearerFile = input("proxyBearerFile", "Private bearer token file");
    httpPort = input("proxyHttpOriginPort", "Owned HTTP origin port");
    scopeFile = input("proxyScopeFile", "Optional private project scope file");
    httpsPort = input("proxyHttpsOriginPort", "Optional owned HTTPS origin port");
    originCa = input("proxyOriginCa", "Optional trusted origin CA file");
    caStore = input("proxyCaStore", "Optional private inspection CA directory");
    publicCa = input("proxyPublicCa", "Optional public inspection CA export file");
    upstreamFile = input("proxyUpstreamFile", "Optional private upstream policy file");
    settingsForm->addRow("Client token file", bearerFile);
    settingsForm->addRow("HTTP origin port", httpPort);
    settingsForm->addRow("Scope rules", scopeFile);
    settingsForm->addRow("HTTPS origin port", httpsPort);
    settingsForm->addRow("Verified origin CA", originCa);
    settingsForm->addRow("Inspection CA store", caStore);
    settingsForm->addRow("Public CA export", publicCa);
    settingsForm->addRow("Upstream policy", upstreamFile);
    wsRetainPayload = new QCheckBox("Retain up to 64 KiB per original and sent WebSocket message in this private project");
    wsRetainPayload->setObjectName("proxyWsRetainPayload");
    wsRetainPayload->setChecked(false);
    settingsForm->addRow("WebSocket capture", wsRetainPayload);
    settingsForm->addRow(plainLabel("Connection settings are kept only in this window. The CLI checks private paths, explicit scope, destination pins and TLS trust before forwarding. Project rules have their own saved revision.",
                                     "proxySettingsLimit"));
    settings->setWidget(settingsContent);
    views->addTab(settings, "Settings");
    clients = new ProxyClients(this);
    views->addTab(clients, "Connect clients");
    auto* rulePage = new QScrollArea;
    rulePage->setWidgetResizable(true);
    rulePage->setFrameShape(QFrame::NoFrame);
    auto* ruleContent = new QWidget;
    auto* ruleLayout = new QVBoxLayout(ruleContent);
    ruleLayout->addWidget(plainLabel(
        "Rules are ordered, project-local literal replacements. Scope matches the original message. "
        "Route, credential, framing and provenance headers are locked. WebSocket Upgrade headers "
        "are excluded; preview uses only the supplied fixture. Text bodies need a complete "
        "bounded representation; SSE, encoded and binary content is left unchanged or denied before send.",
        "proxyRuleSafety"));
    ruleState = plainLabel("Start the proxy to load this project's saved rules.", "proxyRuleState");
    ruleLayout->addWidget(ruleState);
    rulesTable = table("proxyRules", {"Order", "Enabled", "ID", "Target", "Scope", "Find", "Replace"});
    ruleLayout->addWidget(rulesTable);
    auto* ruleActions = new QHBoxLayout;
    ruleLayout->addLayout(ruleActions);
    auto* applyRule = button("proxyRuleApply", "Apply rule", ruleActions);
    auto* removeRuleButton = button("proxyRuleRemove", "Remove", ruleActions);
    auto* toggleRuleButton = button("proxyRuleToggle", "Enable / disable", ruleActions);
    auto* moveUp = button("proxyRuleUp", "Move up", ruleActions);
    auto* moveDown = button("proxyRuleDown", "Move down", ruleActions);
    auto* undoRule = button("proxyRuleUndo", "Undo", ruleActions);
    auto* redoRule = button("proxyRuleRedo", "Redo", ruleActions);
    connect(applyRule, &QPushButton::clicked, this, &ProxyPage::editRule);
    connect(removeRuleButton, &QPushButton::clicked, this, &ProxyPage::removeRule);
    connect(toggleRuleButton, &QPushButton::clicked, this, &ProxyPage::toggleRule);
    connect(moveUp, &QPushButton::clicked, this, [this] { moveRule(-1); });
    connect(moveDown, &QPushButton::clicked, this, [this] { moveRule(1); });
    connect(undoRule, &QPushButton::clicked, this, [this] {
        if (ruleRevision > 0)
            send(QString("RULE UNDO %1").arg(ruleRevision), "rules",
                 [this](const QJsonObject& value) { applyRules(value); });
    });
    connect(redoRule, &QPushButton::clicked, this, [this] {
        if (ruleRevision > 0)
            send(QString("RULE REDO %1").arg(ruleRevision), "rules",
                 [this](const QJsonObject& value) { applyRules(value); });
    });
    auto* ruleForm = new QFormLayout;
    ruleLayout->addLayout(ruleForm);
    ruleTarget = new QComboBox;
    ruleTarget->setObjectName("proxyRuleTarget");
    ruleTarget->addItems({"Request header", "Request text body", "Response header",
                          "Response text body", "Client WebSocket text", "Origin WebSocket text"});
    ruleId = input("proxyRuleId", "Unique rule ID");
    ruleHeader = input("proxyRuleHeader", "Header name for header target");
    ruleFind = input("proxyRuleFind", "Literal text to find");
    ruleReplace = input("proxyRuleReplace", "Replacement text (may be empty)");
    ruleHost = input("proxyRuleHost", "Optional exact host");
    rulePort = input("proxyRulePort", "Optional exact port");
    rulePath = input("proxyRulePath", "Optional path prefix");
    ruleMethod = input("proxyRuleMethod", "Optional method");
    ruleStatus = input("proxyRuleStatus", "Optional response status");
    ruleMedia = input("proxyRuleMedia", "Optional media type");
    ruleEnabled = new QCheckBox("Enabled");
    ruleEnabled->setObjectName("proxyRuleEnabled");
    ruleEnabled->setChecked(true);
    ruleForm->addRow("Rule ID", ruleId);
    ruleForm->addRow("Target", ruleTarget);
    ruleForm->addRow("Header", ruleHeader);
    ruleForm->addRow("Find", ruleFind);
    ruleForm->addRow("Replace", ruleReplace);
    ruleForm->addRow("Host", ruleHost);
    ruleForm->addRow("Port", rulePort);
    ruleForm->addRow("Path prefix", rulePath);
    ruleForm->addRow("Method", ruleMethod);
    ruleForm->addRow("Status", ruleStatus);
    ruleForm->addRow("Media", ruleMedia);
    ruleForm->addRow("State", ruleEnabled);
    ruleLayout->addWidget(plainLabel(
        "Preview uses the scope fields above as an owned fixture context. It sends no traffic and "
        "shows the ordered matched rule IDs and final text for the current saved revision.",
        "proxyRulePreviewHelp"));
    rulePreviewInput = new QPlainTextEdit;
    rulePreviewInput->setObjectName("proxyRulePreviewInput");
    rulePreviewInput->setPlaceholderText("Fixture header value, body or WebSocket text");
    rulePreviewInput->setMaximumHeight(100);
    ruleLayout->addWidget(rulePreviewInput);
    auto* previewButton = button("proxyRulePreview", "Preview selected context", ruleLayout);
    connect(previewButton, &QPushButton::clicked, this, &ProxyPage::previewRule);
    rulePreviewOutput = new QPlainTextEdit;
    rulePreviewOutput->setObjectName("proxyRulePreviewOutput");
    rulePreviewOutput->setReadOnly(true);
    rulePreviewOutput->setMaximumHeight(130);
    ruleLayout->addWidget(rulePreviewOutput);
    connect(rulesTable, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = rulesTable->currentRow();
        if (row < 0 || row >= ruleRows.size()) return;
        const auto item = ruleRows.at(row).toObject();
        ruleId->setText(item.value("id").toString());
        ruleTarget->setCurrentIndex(int(item.value("target").toInteger()));
        ruleHeader->setText(item.value("header").toString());
        ruleFind->setText(QString::fromUtf8(decoded(item.value("find_base64")).value_or(QByteArray{})));
        ruleReplace->setText(QString::fromUtf8(decoded(item.value("replace_base64")).value_or(QByteArray{})));
        ruleHost->setText(item.value("host").toString());
        rulePort->setText(item.value("port").isDouble()
                              ? QString::number(item.value("port").toInteger()) : QString{});
        rulePath->setText(item.value("path").toString());
        ruleMethod->setText(item.value("method").toString());
        ruleStatus->setText(item.value("status").isDouble()
                                ? QString::number(item.value("status").toInteger()) : QString{});
        ruleMedia->setText(item.value("media").toString());
        ruleEnabled->setChecked(item.value("enabled").toBool());
    });
    rulePage->setWidget(ruleContent);
    views->addTab(rulePage, "Rules");
    auto* replayScroll = new QScrollArea;
    replayScroll->setWidgetResizable(true);
    replayScroll->setFrameShape(QFrame::NoFrame);
    replayPage = new QWidget;
    auto* replayLayout = new QVBoxLayout(replayPage);
    replayLayout->addWidget(plainLabel(
        "Select a captured HTTP request, then review the final destination and explicitly send once. "
        "History omits body bytes and redacts query, cookies and credentials; missing values are never "
        "reconstructed. Enter chosen values or leave their headers out. The original exchange is preserved.",
        "proxyReplayPrivacy"));
    replayState = plainLabel("Select a paired HTTP history row to open a manual draft.",
                             "proxyReplayState");
    replayDestination = plainLabel("No destination selected", "proxyReplayDestination");
    replayLayout->addWidget(replayState);
    replayLayout->addWidget(replayDestination);
    auto* replayForm = new QFormLayout;
    replayLayout->addLayout(replayForm);
    replayMethod = input("proxyReplayMethod", "HTTP method");
    replayTarget = input("proxyReplayTarget", "Complete target; replace any redacted query");
    replayProtocol = new QComboBox;
    replayProtocol->setObjectName("proxyReplayProtocol");
    replayProtocol->addItem("HTTP/1.1", "h1");
    replayProtocol->addItem("HTTP/2 over verified HTTPS", "h2");
    replayHeaders = new QPlainTextEdit;
    replayHeaders->setObjectName("proxyReplayHeaders");
    replayHeaders->setPlaceholderText("Selected application headers, one Name: value per line. Enter cookies explicitly.");
    replayHeaders->setMaximumHeight(115);
    replayBodyHex = new QPlainTextEdit;
    replayBodyHex->setObjectName("proxyReplayBodyHex");
    replayBodyHex->setPlaceholderText("Final request body as hex; empty is allowed only after confirmation.");
    replayBodyHex->setMaximumHeight(90);
    replayBodyConfirmed = new QCheckBox("I supplied the final body bytes, or intentionally chose an empty body");
    replayBodyConfirmed->setObjectName("proxyReplayBodyConfirmed");
    replayForm->addRow("Method", replayMethod);
    replayForm->addRow("Target", replayTarget);
    replayForm->addRow("Protocol", replayProtocol);
    replayForm->addRow("Selected headers", replayHeaders);
    replayForm->addRow("Body bytes (hex)", replayBodyHex);
    replayForm->addRow("Body decision", replayBodyConfirmed);
    replayPreview = new QPlainTextEdit;
    replayPreview->setObjectName("proxyReplayFinalPreview");
    replayPreview->setReadOnly(true);
    replayPreview->setUndoRedoEnabled(false);
    replayPreview->setMaximumHeight(150);
    replayLayout->addWidget(replayPreview);
    auto* replayActions = new QHBoxLayout;
    replayLayout->addLayout(replayActions);
    auto* previewReplayButton = button("proxyReplayPreview", "Preview final request", replayActions);
    auto* sendReplayButton = button("proxyReplaySend", "Confirm and send once", replayActions);
    auto* cancelReplayButton = button("proxyReplayCancel", "Cancel", replayActions);
    replayActions->addStretch();
    connect(previewReplayButton, &QPushButton::clicked, this, [this] { (void)previewReplay(); });
    connect(sendReplayButton, &QPushButton::clicked, this, &ProxyPage::sendReplay);
    connect(cancelReplayButton, &QPushButton::clicked, this, &ProxyPage::cancelReplay);
    replayComparison = new Comparison;
    replayComparison->setObjectName("proxyReplayComparison");
    // Keep the source history comparison's existing object names and focus
    // targets distinct from this second, linked-response comparison.
    for (auto* child : replayComparison->findChildren<QObject*>())
        if (!child->objectName().isEmpty())
            child->setObjectName("proxyReplay" + child->objectName());
    replayComparison->clear("Send an explicitly reviewed request to compare paired responses.");
    replayLayout->addWidget(replayComparison, 1);
    replayScroll->setWidget(replayPage);
    views->addTab(replayScroll, "Replay");
    connect(views, &QTabWidget::currentChanged, this, [this](int index) {
        if (index != 0)
            clearRaw();
    });

    child.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&child, &QProcess::readyReadStandardOutput, this, &ProxyPage::processOutput);
    connect(&child, &QProcess::readyReadStandardError, this, [this] {
        // Do not publish CLI stderr or client material in the desktop UI.
        (void)child.readAllStandardError();
    });
    connect(&child, &QProcess::finished, this, &ProxyPage::processExit);
    connect(&child, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && starting) {
            starting = false;
            clearLive("The packaged proxy executable could not start.");
            restoreWriter();
        }
    });
    poll = new QTimer(this);
    poll->setInterval(350);
    connect(poll, &QTimer::timeout, this, &ProxyPage::periodic);
    watchdog = new QTimer(this);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, this, [this] {
        if (!starting && !awaiting)
            return;
        setMessage("Proxy control timed out; the session is closing.");
        child.kill();
    });
    rawExpiry = new QTimer(this);
    rawExpiry->setSingleShot(true);
    connect(rawExpiry, &QTimer::timeout, this, &ProxyPage::clearRaw);
}

ProxyPage::~ProxyPage() {
    // Workspace members are destroyed before QMainWindow's child widgets.
    // Workspace explicitly releases the writer in its own destructor; this
    // fallback touches only our child process and never its destroyed owner.
    child.disconnect(this);
    if (child.state() != QProcess::NotRunning) {
        child.kill();
        (void)child.waitForFinished(2500);
    }
}

void ProxyPage::applyRules(const QJsonObject& value) {
    if (value.value("revision").toInteger() < 1 ||
        !value.value("rules").isArray() || value.value("rules").toArray().size() > 16 ||
        !value.value("active").isBool()) {
        setMessage("Proxy returned invalid project rules; closing the session.");
        child.kill();
        return;
    }
    ruleRevision = value.value("revision").toInteger();
    ruleRows = value.value("rules").toArray();
    const QSignalBlocker blocked(rulesTable);
    rulesTable->setRowCount(ruleRows.size());
    static const QStringList targets{"Request header", "Request body", "Response header",
                                     "Response body", "Client WS text", "Origin WS text"};
    for (int row = 0; row < ruleRows.size(); ++row) {
        const auto item = ruleRows.at(row).toObject();
        const auto target = int(item.value("target").toInteger(-1));
        if (target < 0 || target >= targets.size() || !item.value("id").isString()) {
            setMessage("Proxy returned invalid project rules; closing the session.");
            child.kill();
            return;
        }
        const auto scope = QString("%1:%2%3 %4")
            .arg(item.value("host").toString("*"),
                 item.value("port").isDouble()
                     ? QString::number(item.value("port").toInteger()) : QString("*"),
                 item.value("path").toString("/*"),
                 item.value("method").toString("*"));
        const QStringList columns{
            QString::number(row + 1), item.value("enabled").toBool() ? "On" : "Off",
            item.value("id").toString(), targets.at(target), scope,
            QString::fromUtf8(decoded(item.value("find_base64")).value_or(QByteArray{})),
            QString::fromUtf8(decoded(item.value("replace_base64")).value_or(QByteArray{}))};
        for (int column = 0; column < columns.size(); ++column) {
            auto* cell = new QTableWidgetItem(columns.at(column));
            cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
            rulesTable->setItem(row, column, cell);
        }
    }
    // A save may toggle or reorder the selected row. Never leave an editor
    // bound to its old row index or stale enabled state after publication.
    rulesTable->clearSelection();
    rulesTable->setCurrentCell(-1, -1);
    clearRuleForm();
    ruleState->setText(QString("Project rule revision %1 · %2 · %3 rule(s) · Undo %4 · Redo %5")
        .arg(ruleRevision)
        .arg(value.value("active").toBool() ? "active" : "saved, listener stopped")
        .arg(ruleRows.size())
        .arg(value.value("can_undo").toBool() ? "available" : "unavailable")
        .arg(value.value("can_redo").toBool() ? "available" : "unavailable"));
    rulePreviewOutput->clear();
}

void ProxyPage::clearRuleForm() {
    for (auto* field : {ruleId, ruleHeader, ruleFind, ruleReplace, ruleHost,
                        rulePort, rulePath, ruleMethod, ruleStatus, ruleMedia})
        field->setText({}); // setText also discards Qt's undo history.
    ruleTarget->setCurrentIndex(0);
    ruleEnabled->setChecked(true);
}

void ProxyPage::saveRuleRows(QJsonArray next) {
    if (ruleRevision < 1) {
        setMessage("Start the project proxy and load its rules before editing.");
        return;
    }
    const auto wire = encodeRuleRows(next);
    if (wire.isEmpty()) {
        setMessage("Rule configuration exceeded the bounded project format.");
        return;
    }
    send(QString("RULE SAVE %1 %2").arg(ruleRevision).arg(encoded(wire)), "rules",
         [this](const QJsonObject& value) { applyRules(value); });
}

void ProxyPage::editRule() {
    if (ruleId->text().isEmpty() || ruleFind->text().isEmpty() ||
        ruleFind->text().toUtf8().size() > 256 ||
        ruleReplace->text().toUtf8().size() > 256) {
        setMessage("Set a rule ID and a nonempty literal of at most 256 bytes.");
        return;
    }
    const auto optional = [](const QString& text) -> QJsonValue {
        return text.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text);
    };
    auto number = [this](const QLineEdit* field, int low, int high) -> QJsonValue {
        if (field->text().isEmpty()) return QJsonValue(QJsonValue::Null);
        bool okay = false;
        const auto value = field->text().toInt(&okay);
        if (!okay || value < low || value > high) {
            setMessage("Rule scope has an invalid port or response status.");
            return QJsonValue(QJsonValue::Undefined);
        }
        return QJsonValue(value);
    };
    const auto port = number(rulePort, 1, 65535);
    const auto status = number(ruleStatus, 100, 599);
    if (port.isUndefined() || status.isUndefined()) return;
    const auto target = ruleTarget->currentIndex();
    QJsonObject item{
        {"id", ruleId->text()}, {"enabled", ruleEnabled->isChecked()},
        {"target", target},
        {"header", (target == 0 || target == 2) ? ruleHeader->text() : QString{}},
        {"find_base64", encoded(ruleFind->text().toUtf8())},
        {"replace_base64", encoded(ruleReplace->text().toUtf8())},
        {"host", optional(ruleHost->text())}, {"port", port},
        {"path", optional(rulePath->text())},
        {"method", optional(ruleMethod->text())}, {"status", status},
        {"media", optional(ruleMedia->text())}};
    auto next = ruleRows;
    const auto row = rulesTable->currentRow();
    if (row >= 0 && row < next.size()) next.replace(row, item);
    else next.append(item);
    saveRuleRows(std::move(next));
}

void ProxyPage::removeRule() {
    const auto row = rulesTable->currentRow();
    if (row < 0 || row >= ruleRows.size()) return;
    auto next = ruleRows;
    next.removeAt(row);
    saveRuleRows(std::move(next));
}

void ProxyPage::moveRule(int delta) {
    const auto row = rulesTable->currentRow();
    if (row < 0 || row >= ruleRows.size() || row + delta < 0 ||
        row + delta >= ruleRows.size()) return;
    auto next = ruleRows;
    const auto item = next.takeAt(row);
    next.insert(row + delta, item);
    saveRuleRows(std::move(next));
}

void ProxyPage::toggleRule() {
    const auto row = rulesTable->currentRow();
    if (row < 0 || row >= ruleRows.size()) return;
    auto next = ruleRows;
    auto item = next.at(row).toObject();
    item["enabled"] = !item.value("enabled").toBool();
    next.replace(row, item);
    saveRuleRows(std::move(next));
}

void ProxyPage::previewRule() {
    if (ruleRevision < 1) return;
    const auto value = rulePreviewInput->toPlainText().toUtf8();
    if (value.size() > 65536) {
        setMessage("Rule preview is limited to 64 KiB of owned fixture text.");
        return;
    }
    const auto target = ruleTarget->currentIndex();
    const auto host = ruleHost->text().isEmpty() ? QString("127.0.0.1") : ruleHost->text();
    const auto port = rulePort->text().isEmpty() ? httpPort->text() : rulePort->text();
    const auto path = rulePath->text().isEmpty() ? QString("/owned") : rulePath->text();
    const auto method = ruleMethod->text().isEmpty() ? QString("GET") : ruleMethod->text();
    const auto status = ruleStatus->text().isEmpty() && (target == 2 || target == 3)
        ? QString("200") : ruleStatus->text().isEmpty() ? QString("~") : ruleStatus->text();
    const auto media = ruleMedia->text().isEmpty() && (target == 1 || target == 3)
        ? QString("text/plain") : ruleMedia->text();
    if (!positivePort(port)) {
        setMessage("Set an owned fixture port for rule preview.");
        return;
    }
    const auto line = QString("RULE PREVIEW %1 %2 %3 %4 %5 %6 %7 %8 %9")
        .arg(target).arg(encoded(host.toUtf8())).arg(port).arg(encoded(path.toUtf8()))
        .arg(encoded(method.toUtf8())).arg(status).arg(encoded(media.toUtf8()))
        .arg(encoded(ruleHeader->text().toUtf8())).arg(encoded(value));
    send(line, "rule-preview", [this, value](const QJsonObject& answer) {
        const auto after = decoded(answer.value("result_base64"));
        if (!after || !answer.value("changed_rules").isArray()) {
            setMessage("Proxy returned invalid rule preview; closing the session.");
            child.kill();
            return;
        }
        QStringList ids;
        for (const auto& item : answer.value("changed_rules").toArray())
            ids.append(item.toString());
        rulePreviewOutput->setPlainText(
            QString("Revision %1 · ordered matches: %2 · replacements: %3\nBefore: %4\nAfter: %5")
                .arg(answer.value("revision").toInteger())
                .arg(ids.isEmpty() ? "none" : ids.join(", "))
                .arg(answer.value("replacements").toInteger())
                .arg(QString::fromUtf8(value)).arg(QString::fromUtf8(*after)));
    });
}

bool ProxyPage::ownsProjectWriter() const {
    return !heldProjectId.isEmpty();
}

void ProxyPage::showProxy() {
    workspace.mainTabs->setCurrentWidget(this);
    views->setCurrentIndex(0);
    startButton->setFocus();
}

QString ProxyPage::siblingCli() const {
#ifdef _WIN32
    return QCoreApplication::applicationDirPath() + "/mapp.exe";
#else
    return QCoreApplication::applicationDirPath() + "/mapp";
#endif
}

QStringList ProxyPage::options() const {
    if (!positivePort(httpPort->text()) || bearerFile->text().isEmpty() ||
        !QFileInfo(bearerFile->text()).isAbsolute())
        return {};
    QStringList args{"--bearer-file", bearerFile->text(), "--http-origin", httpPort->text()};
    auto optionalFile = [&](const QString& flag, const QLineEdit* field) -> bool {
        if (field->text().isEmpty())
            return true;
        if (!QFileInfo(field->text()).isAbsolute())
            return false;
        args << flag << field->text();
        return true;
    };
    if (!optionalFile("--scope-file", scopeFile) ||
        !optionalFile("--upstream-file", upstreamFile))
        return {};
    const bool anyTls = !httpsPort->text().isEmpty() || !originCa->text().isEmpty() ||
                        !caStore->text().isEmpty() || !publicCa->text().isEmpty();
    if (anyTls) {
        if (!positivePort(httpsPort->text()) || originCa->text().isEmpty() ||
            caStore->text().isEmpty() || publicCa->text().isEmpty() ||
            !QFileInfo(originCa->text()).isAbsolute() ||
            !QFileInfo(caStore->text()).isAbsolute() ||
            !QFileInfo(publicCa->text()).isAbsolute())
            return {};
        args << "--https-origin" << httpsPort->text() << "--origin-ca" << originCa->text()
             << "--ca-store" << caStore->text() << "--public-ca" << publicCa->text();
    }
    if (wsRetainPayload->isChecked())
        args << "--ws-retain-payload" << "yes";
    return args;
}

void ProxyPage::start() {
    if (starting || child.state() != QProcess::NotRunning || ownsProjectWriter()) {
        setMessage("Stop the current proxy session before starting another.");
        return;
    }
    if (!workspace.project || workspace.project->read_only()) {
        setMessage("Open a writable project before starting the proxy.");
        return;
    }
    const auto args = options();
    if (args.isEmpty()) {
        setMessage("Set an owned HTTP origin port, an absolute private token file, and complete optional TLS paths.");
        views->setCurrentIndex(3);
        return;
    }
    const auto executable = siblingCli();
    const QFileInfo file(executable);
    if (!file.isFile() || !file.isExecutable()) {
        setMessage("The packaged sibling mapp proxy executable is unavailable.");
        return;
    }
    if (!workspace.projectTabs->save()) {
        setMessage("Save the current project workspace before handing off its writer.");
        return;
    }
    workspace.cancelLarge();
    heldProjectId = QString::fromStdString(workspace.project->id());
    heldProjectPath = pathText(workspace.projectPath);
    workspace.project.reset();
    workspace.commands.setProjectState(false, false);
    workspace.edits.setOwner({});
    ++epoch;
    commands.clear();
    awaiting.reset();
    output.clear();
    clientSession = {0, httpPort->text().toUShort(), httpsPort->text().toUShort(),
                     bearerFile->text(), publicCa->text(), {}};
    starting = true;
    intentionalExit = false;
    state->setText("Starting");
    queueCount->setText("0 queued");
    startButton->setEnabled(false);
    stopButton->setEnabled(true);
    clearRaw();
    setMessage("Starting the explicitly configured local proxy.");
    QStringList command{"proxy", "serve", "--project", heldProjectPath,
                        "--expected-project-id", heldProjectId};
    command << args;
    child.setProgram(executable);
    child.setArguments(command);
    child.start();
    watchdog->start(15000);
}

void ProxyPage::stop() {
    clearRaw();
    // Stop must not wait behind a bounded but still nonempty edit/forward UI
    // queue. Cancel queued actions and close the CLI's listener and writer now.
    if (shutdownForProjectChange(true) && state->text() == "Stopped" &&
        workspace.project && !workspace.project->read_only())
        setMessage("Listener stopped; the project writer has returned.");
}

bool ProxyPage::shutdownForProjectChange(bool preserveHistory) {
    if (busyClosing)
        return child.state() == QProcess::NotRunning;
    // Stop the listener before attempting browser cleanup. A retained profile
    // still blocks a project switch, but cannot keep authorized traffic live.
    busyClosing = true;
    ++epoch;
    poll->stop();
    watchdog->stop();
    clearRaw();
    commands.clear();
    awaiting.reset();
    intentionalExit = true;
    bool forced = false;
    if (child.state() != QProcess::NotRunning) {
        if (child.state() == QProcess::Running) {
            child.write("QUIT\n");
            (void)child.waitForBytesWritten(250);
        }
        if (!child.waitForFinished(2500)) {
            forced = true;
            child.kill();
            (void)child.waitForFinished(2500);
        }
    }
    const bool stopped = child.state() == QProcess::NotRunning;
    busyClosing = false;
    if (!stopped) {
        setMessage("Proxy process has not exited; project switch is blocked.");
        return false;
    }
    starting = false;
    const bool abnormal = child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0;
    const bool profileCleared = clearLive(forced || abnormal
                  ? QString("Proxy required a forced or abnormal stop; queued traffic was cancelled.")
                  : QString{}, preserveHistory);
    restoreWriter();
    if (!profileCleared) {
        setMessage("Listener stopped; dedicated browser profile retained. Remove only that profile before changing project.");
        return false;
    }
    return true;
}

void ProxyPage::restoreWriter() {
    if (heldProjectId.isEmpty())
        return;
    const auto id = heldProjectId;
    const auto path = heldProjectPath;
    heldProjectId.clear();
    heldProjectPath.clear();
    if (pathText(workspace.projectPath) != path)
        return;
    try {
        if (QString::fromStdString(mapp::Project::read_existing_id(workspace.projectPath)) != id)
            throw mapp::ProjectInUse{};
        auto previous = std::move(workspace.project);
        try {
            auto writer = std::make_unique<mapp::Project>(workspace.projectPath,
                                                           mapp::Project::Open::existing);
            if (QString::fromStdString(writer->id()) != id)
                throw mapp::ProjectInUse{};
            workspace.project = std::move(writer);
        } catch (...) {
            workspace.project = std::move(previous);
            throw;
        }
        workspace.commands.setProjectState(true, true);
        workspace.edits.setOwner(id);
        workspace.setWindowTitle("MAPP   /   " + id);
    } catch (const mapp::ProjectError&) {
        setMessage("Proxy exited, but the original project writer could not be restored. Reopen the project explicitly.");
        workspace.commands.setProjectState(bool(workspace.project), false);
        workspace.edits.setOwner({});
    }
}

void ProxyPage::setMessage(QString text) {
    message->setText(text);
    workspace.statusBar()->showMessage(text);
}

void ProxyPage::clearRaw() {
    rawExpiry->stop();
    sourceHeader->clear();
    stagedHeader->clear();
    sourceBody->clear();
    stagedBody->clear();
    stagedBody->setReadOnly(true);
    fieldName->setText({});
    fieldValue->setText({});
    responseStatus->setText({});
    editState->setText("Select a paused request or response. Source bytes stay transient.");
    sourceKind->setText("Select a paused message to inspect its normalized source.");
    for (const auto* name : {"proxyApplyHeader", "proxyApplyStatus", "proxyApplyRaw", "proxyPrepare"})
        if (auto* action = findChild<QPushButton*>(name))
            action->setEnabled(true);
}

bool ProxyPage::clearLive(QString reason, bool preserveHistory) {
    const bool profileCleared = clients->clearSession();
    clientSession = {};
    poll->stop();
    watchdog->stop();
    commands.clear();
    awaiting.reset();
    output.clear();
    clearRaw();
    ruleRows = {};
    ruleRevision = 0;
    rulesTable->setRowCount(0);
    clearRuleForm();
    rulePreviewInput->setPlainText({});
    rulePreviewOutput->setPlainText({});
    ruleState->setText("Start the proxy to load this project's saved rules.");
    replaySource = {};
    replayCommandId.clear();
    replayLinkedId = 0;
    replayPolling = false;
    replayTerminal = true;
    replayMethod->setText({});
    replayTarget->setText({});
    replayHeaders->setPlainText({});
    replayBodyHex->setPlainText({});
    replayPreview->setPlainText({});
    replayBodyConfirmed->setChecked(false);
    replayDestination->setText("No destination selected");
    replayState->setText("Select a paired HTTP history row to open a manual draft.");
    replayComparison->clear("Send an explicitly reviewed request to compare paired responses.");
    selectedId = selectedRevision = selectedConnection = selectedExchange = jumpExchange = 0;
    selectedTarget.clear();
    queued->setRowCount(0);
    if (!preserveHistory) {
        history->setRowCount(0);
        wsHistory->setRowCount(0);
        wsHistoryLimit->setText("Showing recent logical WebSocket messages from this project.");
        wsDetails->setPlainText("Select a WebSocket message to compare original and transmitted content availability.");
        historyLimit->setText("Showing recent paired exchanges from this project.");
        historyDetails->setText("Select an HTTP row to inspect its full bounded destination and target.");
        comparison->clear("Select a paired HTTP exchange to compare redacted message fields.");
    }
    queueCount->setText("0 queued");
    state->setText(reason.isEmpty() ? "Stopped" : "Failed");
    interceptState->setText(reason.isEmpty() ? "Interception off"
                                            : "Interception unavailable · listener failed");
    startButton->setEnabled(true);
    stopButton->setEnabled(false);
    if (!reason.isEmpty())
        setMessage(reason);
    return profileCleared;
}

void ProxyPage::processExit(int code, QProcess::ExitStatus status) {
    if (busyClosing)
        return;
    const bool normal = intentionalExit && status == QProcess::NormalExit && code == 0;
    starting = false;
    clearLive(normal ? QString{} : QString("Proxy process exited; listener and queue are no longer active."),
              normal);
    restoreWriter();
    intentionalExit = false;
}

void ProxyPage::processOutput() {
    if (busyClosing) {
        (void)child.readAllStandardOutput();
        return;
    }
    output += child.readAllStandardOutput();
    if (output.size() > maxLine + 1) {
        setMessage("Proxy control output exceeded the desktop limit; closing the session.");
        child.kill();
        return;
    }
    qsizetype newline = 0;
    while ((newline = output.indexOf('\n')) >= 0) {
        auto line = output.left(newline);
        output.remove(0, newline + 1);
        if (line.endsWith('\r'))
            line.chop(1);
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(line, &parse);
        if (parse.error != QJsonParseError::NoError || !document.isObject()) {
            setMessage("Proxy control returned an invalid message; closing the session.");
            child.kill();
            return;
        }
        const auto value = document.object();
        const auto event = value.value("event").toString();
        if (starting) {
            if (event != "ready" || value.value("state").toString() != "running" ||
                value.value("project_id").toString() != heldProjectId ||
                value.value("bind").toString() != "127.0.0.1" ||
                value.value("port").toInteger() <= 0 ||
                value.value("port").toInteger() > 65535 ||
                value.value("capture_enabled") != true) {
                setMessage("Proxy startup did not confirm the expected project and loopback listener.");
                child.kill();
                return;
            }
            try {
                auto reader = std::make_unique<mapp::Project>(workspace.projectPath,
                                                               mapp::Project::Open::read_only);
                if (QString::fromStdString(reader->id()) != heldProjectId)
                    throw mapp::ProjectInUse{};
                workspace.project = std::move(reader);
                workspace.commands.setProjectState(true, false);
                workspace.edits.setOwner({});
                workspace.setWindowTitle("MAPP   /   " + heldProjectId + "   /   Proxy reader");
            } catch (const mapp::ProjectError&) {
                setMessage("The proxy writer started, but its matching read-only project could not open.");
                child.kill();
                return;
            }
            starting = false;
            watchdog->stop();
            clientSession.port = quint16(value.value("port").toInteger());
            clientSession.caFingerprint = value.value("inspection_ca_sha256").toString();
            clients->setSession(clientSession);
            applyStatus(value);
            send("RULE LIST", "rules", [this](const QJsonObject& rules) { applyRules(rules); });
            poll->start();
            setMessage("Authorized local proxy running. Configure the client for the displayed loopback port.");
            continue;
        }
        if (!awaiting || awaiting->epoch != epoch) {
            setMessage("Unexpected proxy control response; closing the session.");
            child.kill();
            return;
        }
        auto completed = std::move(*awaiting);
        awaiting.reset();
        watchdog->stop();
        if (event == "error") {
            const auto reason = value.value("reason").toString("unknown");
            setMessage("Proxy rejected the action: " + reason + ".");
            if (completed.event == "intercept-view")
                clearRaw();
            if (completed.event == "replay") {
                replayPolling = false;
                replayTerminal = true;
                replayMethod->setText({});
                replayTarget->setText({});
                replayHeaders->setPlainText({});
                replayBodyHex->setPlainText({});
                replayPreview->setPlainText({});
                replayBodyConfirmed->setChecked(false);
                replayState->setText("Replay control was rejected. Verify history before another deliberate send.");
            }
        } else if (event != completed.event) {
            setMessage("Unexpected proxy control response; closing the session.");
            child.kill();
            return;
        } else {
            completed.accept(value);
        }
        pump();
    }
}

void ProxyPage::send(QString line, QString event,
                     std::function<void(const QJsonObject&)> accept) {
    if (starting || child.state() != QProcess::Running || heldProjectId.isEmpty())
        return;
    if (line.isEmpty() || line.size() > 1398300 || line.contains('\n') || line.contains('\r')) {
        setMessage("Invalid desktop proxy command was refused.");
        return;
    }
    if (commands.size() >= 4) {
        setMessage("Proxy control is busy; retry after the current actions finish.");
        return;
    }
    commands.append({std::move(line), std::move(event), std::move(accept), epoch});
    pump();
}

void ProxyPage::pump() {
    if (awaiting || starting || child.state() != QProcess::Running)
        return;
    while (!commands.isEmpty() && commands.front().epoch != epoch)
        commands.removeFirst();
    if (commands.isEmpty())
        return;
    awaiting = std::move(commands.front());
    commands.removeFirst();
    const auto bytes = awaiting->line.toUtf8() + '\n';
    if (child.write(bytes) != bytes.size()) {
        setMessage("Proxy control write failed; closing the session.");
        child.kill();
        return;
    }
    watchdog->start(10000);
}

void ProxyPage::periodic() {
    if (starting || child.state() != QProcess::Running || awaiting || !commands.isEmpty())
        return;
    switch (pollPhase++ % 5) {
    case 0:
        send("STATUS", "status", [this](const QJsonObject& value) { applyStatus(value); });
        break;
    case 1:
        send("INTERCEPT LIST", "intercept",
             [this](const QJsonObject& value) { applyQueue(value); });
        break;
    case 2:
        send("HISTORY DESKTOP", "history", [this](const QJsonObject& value) { applyHistory(value); });
        break;
    case 3:
        send("WS HISTORY DESKTOP", "ws-history",
             [this](const QJsonObject& value) { applyWsHistory(value); });
        break;
    default:
        if (replayPolling && !replayCommandId.isEmpty())
            send("REPLAY STATUS " + replayCommandId, "replay",
                 [this](const QJsonObject& value) { applyReplay(value); });
        else send("STATUS", "status", [this](const QJsonObject& value) { applyStatus(value); });
        break;
    }
}

void ProxyPage::applyStatus(const QJsonObject& value) {
    if (value.value("project_id").toString() != heldProjectId) {
        setMessage("Proxy reported a different project; closing the session.");
        child.kill();
        return;
    }
    const auto current = value.value("state").toString();
    if (current != "running" && current != "stopped" && current != "stopping") {
        setMessage("Proxy returned an invalid listener state; closing the session.");
        child.kill();
        return;
    }
    if (!value.value("interception_enabled").isBool()) {
        setMessage("Proxy returned an invalid interception state; closing the session.");
        child.kill();
        return;
    }
    state->setText(QString("%1  ·  127.0.0.1:%2  ·  %3 active")
                       .arg(current, QString::number(value.value("port").toInteger()),
                            QString::number(value.value("active").toInteger())));
    queueCount->setText(QString("%1 queued").arg(value.value("pending_intercepts").toInteger()));
    interceptState->setText(current == "running" && value.value("interception_enabled").toBool()
                                ? "Interception armed for scoped traffic"
                                : "Interception off");
    startButton->setEnabled(false);
    stopButton->setEnabled(true);
}

void ProxyPage::applyQueue(const QJsonObject& value) {
    const auto rows = value.value("queued").toArray();
    const auto selected = selectedId;
    qint64 selectedRow = -1;
    {
        QSignalBlocker blocker(queued);
        queued->setRowCount(rows.size());
        for (qsizetype row = 0; row < rows.size(); ++row) {
            const auto item = rows.at(row).toObject();
            const auto id = item.value("id").toInteger();
            const auto revision = item.value("revision").toInteger();
            const auto connection = item.value("connection_id").toInteger();
            const auto exchange = item.value("exchange_id").toInteger();
            if (id == selected)
                selectedRow = row;
            const auto method = item.value("websocket").toBool()
                ? QString("WS %1 #%2").arg(item.value("ws_kind").toString())
                      .arg(item.value("ws_ordinal").toInteger())
                : item.value("method").toString();
            const QStringList columns{QString::number(id), item.value("phase").toString(),
                                      method +
                                          (item.value("status").isNull() ? QString{} :
                                           " / " + QString::number(item.value("status").toInteger())),
                                      item.value("target").toString(),
                                      item.value("destination").toString()};
            for (int column = 0; column < columns.size(); ++column)
                queued->setItem(row, column, new QTableWidgetItem(columns.at(column)));
            queued->item(row, 0)->setData(Qt::UserRole, id);
            queued->item(row, 0)->setData(Qt::UserRole + 1, revision);
            queued->item(row, 0)->setData(Qt::UserRole + 2, connection);
            queued->item(row, 0)->setData(Qt::UserRole + 3, exchange);
        }
        if (selectedRow < 0 && !rows.isEmpty())
            selectedRow = 0;
        if (selectedRow >= 0)
            queued->setCurrentCell(selectedRow, 0);
    }
    queueCount->setText(QString("%1 queued").arg(rows.size()));
    if (selectedRow >= 0) {
        auto* item = queued->item(selectedRow, 0);
        const auto id = item->data(Qt::UserRole).toLongLong();
        const auto revision = item->data(Qt::UserRole + 1).toLongLong();
        if (selectedId != id || selectedRevision != revision) {
            clearRaw();
            selectedId = id;
            selectedRevision = revision;
            selectedConnection = item->data(Qt::UserRole + 2).toLongLong();
            selectedExchange = item->data(Qt::UserRole + 3).toLongLong();
            selectedTarget = queued->item(selectedRow, 3)->text();
            inspectSelected();
        }
    } else if (selected) {
        selectedId = selectedRevision = selectedConnection = selectedExchange = 0;
        selectedTarget.clear();
        clearRaw();
    }
}

void ProxyPage::applyHistory(const QJsonObject& value) {
    const auto rows = value.value("rows").toArray();
    historyLimit->setText(value.value("display_limited").toBool()
                              ? QString("Showing %1 recent of %2 retained exchanges; earlier rows or fields are limited in this view. Full project history is unchanged.")
                                    .arg(value.value("visible").toInteger())
                                    .arg(value.value("retained").toInteger())
                              : QString("Showing %1 paired exchanges from the live project.")
                                    .arg(value.value("visible").toInteger()));
    const auto selected = history->currentRow() >= 0
                              ? history->item(history->currentRow(), 0)->data(Qt::UserRole)
                                    .toJsonObject().value("id").toInteger()
                              : 0;
    qint64 focus = -1;
    {
        QSignalBlocker blocker(history);
        history->setRowCount(rows.size());
        for (qsizetype row = 0; row < rows.size(); ++row) {
            const auto exchange = rows.at(row).toObject();
            const auto id = exchange.value("id").toInteger();
            const auto original = exchange.value("original_request").toObject();
            const auto response = exchange.value("delivered_response").toObject();
            const auto target = original.value("target").toString();
            if (jumpExchange && id == jumpExchange)
                focus = row;
            else if (!jumpExchange && selected == id)
                focus = row;
            const auto clientProtocol = exchange.value("protocol").toString();
            const auto originProtocol = exchange.value("origin_protocol").toString("HTTP/1.1");
            const auto protocolPair = clientProtocol == originProtocol
                                          ? clientProtocol
                                          : clientProtocol + " → " + originProtocol;
            const QStringList columns{QString::number(id), original.value("method").toString(),
                                      exchange.value("destination").toString(), target,
                                      response.isEmpty() ? QString("—")
                                                                : QString::number(response.value("status").toInteger()),
                                      exchange.value("outcome").toString(),
                                      protocolPair,
                                      durationText(exchange.value("duration_ms"))};
            for (int column = 0; column < columns.size(); ++column) {
                auto* cell = new QTableWidgetItem(columns.at(column));
                cell->setToolTip(columns.at(column));
                history->setItem(row, column, cell);
            }
            history->item(row, 0)->setData(Qt::UserRole, exchange);
        }
    }
    if (focus >= 0) {
        history->setCurrentCell(focus, 0);
        showHistoryComparison(focus);
        if (jumpExchange) {
            views->setCurrentIndex(1);
            history->setFocus();
            jumpExchange = 0;
        }
    } else {
        // The bounded live projection can evict the selected exchange while
        // retaining the same row count. Clear its current index as well as the
        // visible comparison, so the next refresh cannot select a new row by
        // reusing the evicted row's index.
        if (jumpExchange) {
            jumpExchange = 0;
            setMessage("The requested exchange is not available in the recent desktop history view.");
        }
        const QSignalBlocker blocker(history);
        history->clearSelection();
        history->setCurrentCell(-1, -1);
        showHistoryComparison(-1);
    }
}

void ProxyPage::applyWsHistory(const QJsonObject& value) {
    const auto rows = value.value("rows").toArray();
    if (rows.size() > 16) {
        setMessage("WebSocket history exceeded the bounded desktop view; closing the session.");
        child.kill();
        return;
    }
    wsHistoryLimit->setText(value.value("retained").toInteger() > rows.size()
        ? QString("Showing %1 recent of %2 retained logical messages. Earlier messages remain in project history.")
              .arg(rows.size()).arg(value.value("retained").toInteger())
        : QString("Showing %1 logical messages from this live project.").arg(rows.size()));
    const auto current = wsHistory->currentRow();
    const auto selected = current >= 0 && wsHistory->item(current, 0)
        ? wsHistory->item(current, 0)->data(Qt::UserRole).toJsonObject().value("id").toInteger()
        : 0;
    qint64 focus = -1;
    {
        QSignalBlocker blocker(wsHistory);
        wsHistory->setRowCount(rows.size());
        for (qsizetype row = 0; row < rows.size(); ++row) {
            const auto message = rows.at(row).toObject();
            const auto id = message.value("id").toInteger();
            if (id == selected)
                focus = row;
            const QStringList columns{
                QString::number(id),
                QString::number(message.value("connection_id").toInteger()),
                QString::number(message.value("ordinal").toInteger()),
                message.value("direction").toString(), message.value("kind").toString(),
                QString::number(message.value("original_size").toInteger()),
                QString::number(message.value("transmitted_size").toInteger()),
                message.value("outcome").toString(),
                durationText(message.value("duration_ms"))};
            for (int column = 0; column < columns.size(); ++column)
                wsHistory->setItem(row, column, new QTableWidgetItem(columns.at(column)));
            wsHistory->item(row, 0)->setData(Qt::UserRole, message);
        }
    }
    if (focus >= 0) {
        wsHistory->setCurrentCell(focus, 0);
        showWsMessage(focus);
    } else {
        const QSignalBlocker blocker(wsHistory);
        wsHistory->clearSelection();
        wsHistory->setCurrentCell(-1, -1);
        showWsMessage(-1);
    }
}

void ProxyPage::showWsMessage(int row) {
    if (row < 0 || row >= wsHistory->rowCount() || !wsHistory->item(row, 0)) {
        wsDetails->setPlainText("Select a WebSocket message to compare original and transmitted content availability.");
        return;
    }
    const auto message = wsHistory->item(row, 0)->data(Qt::UserRole).toJsonObject();
    QStringList lines{
        QString("Message %1, connection %2, order %3, %4 %5")
            .arg(message.value("id").toInteger())
            .arg(message.value("connection_id").toInteger())
            .arg(message.value("ordinal").toInteger())
            .arg(message.value("direction").toString(), message.value("kind").toString()),
        QString("Outcome %1, duration %2 ms")
            .arg(message.value("outcome").toString(), durationText(message.value("duration_ms")))};
    for (const auto& [title, availability, bytes, payload] : {
             std::tuple{"Original", "original_availability", "original_size", "original_base64"},
             std::tuple{"Transmitted", "transmitted_availability", "transmitted_size", "transmitted_base64"}}) {
        const auto state = message.value(availability).toString("none");
        lines << QString("%1: %2; %3 logical bytes")
                     .arg(title, state).arg(message.value(bytes).toInteger());
        if (const auto encodedPayload = message.value(payload); encodedPayload.isString()) {
            const auto content = decoded(encodedPayload);
            if (!content || content->size() > 65536) {
                wsDetails->clear();
                setMessage("WebSocket payload exceeded the desktop retention bound or was invalid.");
                return;
            }
            if (message.value("kind").toString() == "text")
                lines << "UTF-8 text: " + QString::fromUtf8(*content);
            lines << "Hex bytes: " + QString::fromLatin1(content->toHex(' '));
        }
    }
    wsDetails->setPlainText(lines.join('\n'));
}

void ProxyPage::showHistoryComparison(int row) {
    if (row < 0 || row >= history->rowCount() || !history->item(row, 0)) {
        historyDetails->setText("Select an HTTP row to inspect its full bounded destination and target.");
        comparison->clear("Select a paired HTTP exchange to compare redacted message fields.");
        return;
    }
    const auto value = history->item(row, 0)->data(Qt::UserRole).toJsonObject();
    const auto original = value.value("original_request").toObject();
    const auto deliveredResponse = value.value("delivered_response").toObject();
    historyDetails->setText(QString("%1 %2  ·  %3  ·  %4\n"
                                    "Status %5  ·  %6  ·  started %7  ·  duration %8 ms")
                                .arg(original.value("method").toString(),
                                     original.value("target").toString(),
                                     value.value("scheme").toString(),
                                     value.value("destination").toString(),
                                     deliveredResponse.isEmpty()
                                         ? QString("—")
                                         : QString::number(deliveredResponse.value("status").toInteger()),
                                     value.value("outcome").toString(),
                                     QString::number(value.value("started_ms").toInteger()),
                                     durationText(value.value("duration_ms"))));
    QString metadata = QString("%1  %2 → %3  ·  %4  ·  connection %5")
                                 .arg(value.value("scheme").toString(),
                                      value.value("protocol").toString(),
                                      value.value("origin_protocol").toString("HTTP/1.1"),
                                      value.value("destination").toString())
                                 .arg(value.value("connection_id").toInteger());
    if (const auto stream = value.value("client_stream_id").toInteger(); stream > 0)
        metadata += QString("  ·  client stream %1").arg(stream);
    if (const auto stream = value.value("origin_stream_id").toInteger(); stream > 0)
        metadata += QString("  ·  origin stream %1").arg(stream);
    if (const auto normalization = value.value("normalization").toString();
        !normalization.isEmpty() && normalization != "none")
        metadata += "  ·  " + normalization;
    if (value.value("protocol").toString() == "HTTP/2")
        metadata += "  ·  :authority value not retained";
    const auto source = QStringList{metadata} +
                        messageLines(value.value("original_request").toObject(), false) +
                        QStringList{""} +
                        messageLines(value.value("received_response").toObject(), true);
    const auto delivered = QStringList{metadata} +
                           messageLines(value.value("transmitted_request").toObject(), false) +
                           QStringList{""} +
                           messageLines(value.value("delivered_response").toObject(), true);
    comparison->showBundleLines(source.join('\n').toUtf8().toStdString(),
                                delivered.join('\n').toUtf8().toStdString());
}

void ProxyPage::openReplaySelected() {
    if (!replayTerminal) {
        setMessage("Finish or cancel the pending replay before opening another request.");
        return;
    }
    const auto row = history->currentRow();
    if (row < 0 || !history->item(row, 0) || child.state() != QProcess::Running) {
        setMessage("Select a captured HTTP exchange while its project listener is running.");
        return;
    }
    const auto source = history->item(row, 0)->data(Qt::UserRole).toJsonObject();
    const auto request = source.value("original_request").toObject();
    if (source.value("id").toInteger() <= 0 || request.isEmpty() ||
        source.value("outcome").toString() == "in-flight") {
        setMessage("Only a terminal captured request can seed a manual replay draft.");
        return;
    }
    replaySource = source;
    replayCommandId.clear();
    replayLinkedId = 0;
    replayPolling = false;
    replayTerminal = true;
    replayMethod->setText(request.value("method").toString());
    replayTarget->setText(request.value("target").toString());
    replayProtocol->setCurrentIndex(0);
    QStringList selectedHeaders;
    QStringList missingHeaders;
    for (const auto& entry : request.value("headers").toArray()) {
        const auto field = entry.toObject();
        const auto name = field.value("name").toString();
        const auto value = field.value("value").toString();
        const auto lower = name.toLower();
        if (lower == "host" || lower == "content-length" ||
            lower == "proxy-authorization" || lower == "connection") continue;
        if (value == "[redacted]") missingHeaders << name;
        else selectedHeaders << name + ": " + value;
    }
    replayHeaders->setPlainText(selectedHeaders.join('\n'));
    replayBodyHex->setPlainText({});
    replayBodyConfirmed->setChecked(false);
    replayPreview->setPlainText({});
    const auto body = request.value("body").toObject();
    replayDestination->setText(QString("Source #%1  ·  %2  ·  %3  ·  body %4 (%5 observed bytes)")
        .arg(source.value("id").toInteger())
        .arg(source.value("scheme").toString(), source.value("destination").toString(),
             body.value("availability").toString("unavailable"))
        .arg(body.value("observed_bytes").toInteger()));
    replayState->setText(missingHeaders.isEmpty()
        ? "Draft opened. Review the target and explicitly decide the final body bytes."
        : "Draft opened. Values unavailable from history: " + missingHeaders.join(", ") +
          ". Enter only the headers you choose to send; missing values are not copied.");
    replayComparison->clear("Send an explicitly reviewed request to compare paired responses.");
    views->setCurrentIndex(views->count() - 1);
}

bool ProxyPage::previewReplay() {
    if (replaySource.value("id").toInteger() <= 0 || !replayBodyConfirmed->isChecked()) {
        replayState->setText("Select a captured request and explicitly decide the final body bytes.");
        return false;
    }
    const auto method = replayMethod->text().trimmed();
    const auto target = replayTarget->text().trimmed();
    const auto headers = replayHeaders->toPlainText();
    auto hex = replayBodyHex->toPlainText();
    hex.remove(' '); hex.remove('\n'); hex.remove('\t');
    if (method.isEmpty() || method.size() > 32 || target.isEmpty() || target.size() > 8192 ||
        target.contains("[redacted]") || target.contains('\r') || target.contains('\n') ||
        headers.contains("[redacted]") || headers.contains('\r') ||
        headers.toUtf8().size() > 16 * 1024 || !replayHeadersPreviewable(headers) ||
        hex.size() % 2 || hex.size() > 128 * 1024 ||
        !std::all_of(hex.begin(), hex.end(), [](QChar c) {
            const auto u = c.unicode();
            return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') ||
                   (u >= 'A' && u <= 'F');
        }) ||
        (replayProtocol->currentData().toString() == "h2" &&
         (replaySource.value("scheme").toString() != "https" || !hex.isEmpty()))) {
        replayState->setText("Complete the redacted target and use bounded valid headers/body bytes before sending.");
        replayPreview->setPlainText({});
        return false;
    }
    const auto bodyBytes = QByteArray::fromHex(hex.toLatin1());
    replayPreview->setPlainText(QString("Confirm one request to %1 %2\n%3 %4 %5\n"
                                        "Selected application headers:\n%6\nFinal body: %7 bytes (hex below)\n%8")
        .arg(replaySource.value("scheme").toString(), replaySource.value("destination").toString(),
             method, target, replayProtocol->currentText(),
             headers.isEmpty() ? QString("(none)") : headers)
        .arg(bodyBytes.size())
        .arg(hex.isEmpty() ? QString("(intentionally empty)") : hex));
    replayState->setText("Final request preview ready. Confirm and send once to the displayed destination.");
    return true;
}

void ProxyPage::sendReplay() {
    if (!replayCommandId.isEmpty()) {
        replayState->setText("This draft already has a send command. Open a new draft for another intentional submission.");
        return;
    }
    if (starting || child.state() != QProcess::Running || commands.size() >= 4 ||
        !previewReplay()) {
        setMessage("Replay control is unavailable or busy; retry before confirming a new draft.");
        return;
    }
    replayCommandId = QUuid::createUuid().toString(QUuid::Id128).toLower();
    replayTerminal = false;
    auto hex = replayBodyHex->toPlainText();
    hex.remove(' '); hex.remove('\n'); hex.remove('\t');
    const auto body = QByteArray::fromHex(hex.toLatin1());
    const QStringList fields{
        "REPLAY", "SEND", QString::number(replaySource.value("id").toInteger()),
        replayCommandId, replayProtocol->currentData().toString(),
        encoded(replayMethod->text().trimmed().toUtf8()),
        encoded(replayTarget->text().trimmed().toUtf8()),
        encoded(replayHeaders->toPlainText().toUtf8()), encoded(body)};
    if (fields.join(' ').size() > 1398300) {
        replayCommandId.clear();
        replayTerminal = true;
        setMessage("The replay draft exceeds the control limit.");
        return;
    }
    send(fields.join(' '), "replay", [this](const QJsonObject& value) { applyReplay(value); });
}

void ProxyPage::cancelReplay() {
    if (replayCommandId.isEmpty()) {
        replaySource = {};
        replayMethod->setText({});
        replayTarget->setText({});
        replayHeaders->setPlainText({});
        replayBodyHex->setPlainText({});
        replayBodyConfirmed->setChecked(false);
        replayPreview->setPlainText({});
        replayComparison->clear("Draft cancelled before any submission.");
        replayState->setText("Draft cancelled before any submission.");
        return;
    }
    send("REPLAY CANCEL " + replayCommandId, "replay",
         [this](const QJsonObject& value) { applyReplay(value); });
}

void ProxyPage::applyReplay(const QJsonObject& value) {
    if (value.value("command_id").toString() != replayCommandId ||
        value.value("source_id").toInteger() != replaySource.value("id").toInteger()) {
        setMessage("Replay receipt did not match the selected project draft; closing the session.");
        child.kill();
        return;
    }
    const auto current = value.value("state").toString();
    replayLinkedId = value.value("exchange_id").toInteger();
    replayPolling = current == "sending";
    replayTerminal = current == "complete" || current == "incomplete" ||
                     current == "known" || current == "cancelled" ||
                     current == "outcome_unknown";
    // The command has its own durable receipt. Clear entered application
    // secrets and each editor's undo history after the first send response.
    replayMethod->setText({});
    replayTarget->setText({});
    replayHeaders->setPlainText({});
    replayBodyHex->setPlainText({});
    replayPreview->setPlainText({});
    replayBodyConfirmed->setChecked(false);
    if (current == "complete" || current == "incomplete" || current == "known") {
        setMessage(current == "complete"
            ? "Replay completed. The original and linked exchanges remain separate."
            : current == "incomplete"
                ? "Replay ended incomplete. Review the linked exchange before another send."
                : "Showing a prior command receipt; no request was sent again.");
        replayState->setText(QString("%1. Original #%2 remains separate; linked exchange #%3. "
                                     "Original response %4, replay response %5.")
            .arg(current == "known" ? QString("Prior command receipt; this draft was not sent again")
                                    : QString("Replay %1").arg(current))
            .arg(replaySource.value("id").toInteger()).arg(replayLinkedId)
            .arg(value.value("original_status").isDouble()
                     ? QString::number(value.value("original_status").toInteger())
                     : QString("unavailable"))
            .arg(value.value("replay_status").isDouble()
                     ? QString::number(value.value("replay_status").toInteger())
                     : QString("unavailable")));
        send("HISTORY DESKTOP", "history", [this](const QJsonObject& rows) {
            applyHistory(rows);
            showReplayComparison(rows.value("rows").toArray());
        });
    } else if (current == "outcome_unknown") {
        replayState->setText("Replay outcome is uncertain. This command will not resend; review history before a new confirmation.");
    } else if (current == "cancelled") {
        replayState->setText("Replay cancelled. Any already sent bytes remain recorded as incomplete.");
    } else if (current == "sending") {
        replayState->setText("Replay sending once; the origin response and linked pair are pending.");
    } else {
        setMessage("Proxy returned an invalid replay receipt; closing the session.");
        child.kill();
    }
}

void ProxyPage::showReplayComparison(const QJsonArray& rows) {
    QJsonObject replay;
    for (const auto& entry : rows)
        if (entry.toObject().value("id").toInteger() == replayLinkedId)
            replay = entry.toObject();
    if (replay.isEmpty()) {
        replayComparison->clear("The linked exchange is outside the bounded desktop history view.");
        return;
    }
    const auto originalLines = QStringList{QString("Original #%1")
        .arg(replaySource.value("id").toInteger())} +
        messageLines(replaySource.value("delivered_response").toObject(), true);
    const auto replayLines = QStringList{QString("Replay #%1")
        .arg(replayLinkedId)} +
        messageLines(replay.value("delivered_response").toObject(), true);
    replayComparison->showBundleLines(originalLines.join('\n').toUtf8().toStdString(),
                                      replayLines.join('\n').toUtf8().toStdString());
}

void ProxyPage::toggleInterception(bool enabled) {
    send(enabled ? "INTERCEPT ON" : "INTERCEPT OFF", "intercept-action",
         [this, enabled](const QJsonObject&) {
             setMessage(enabled ? "Interception enabled for this authorized project."
                                : "Interception disabled; queued actions follow the proxy policy.");
             send("STATUS", "status", [this](const QJsonObject& value) { applyStatus(value); });
             send("INTERCEPT LIST", "intercept",
                  [this](const QJsonObject& value) { applyQueue(value); });
         });
}

void ProxyPage::inspectSelected() {
    if (selectedId <= 0 || selectedRevision <= 0) {
        setMessage("Select a currently paused message first.");
        return;
    }
    const auto id = selectedId, revision = selectedRevision;
    send(QString("INTERCEPT VIEW %1 %2").arg(id).arg(revision), "intercept-view",
         [this, id](const QJsonObject& value) {
             if (selectedId == id)
                 applyView(value);
         });
}

void ProxyPage::prepareBody() {
    if (selectedId <= 0 || selectedRevision <= 0) {
        setMessage("Select a currently paused message first.");
        return;
    }
    const auto id = selectedId, revision = selectedRevision;
    send(QString("INTERCEPT PREPARE %1 %2").arg(id).arg(revision), "intercept-edit",
         [this, id](const QJsonObject& value) {
             if (selectedId != id)
                 return;
             applyEdit(value);
             if (!value.value("body_ready").toBool())
                 setMessage("Body preparation is in progress or unavailable; the unchanged stream remains bounded.");
         });
}

void ProxyPage::applyView(const QJsonObject& value) {
    const auto source = decoded(value.value("source_header_b64"));
    const auto staged = decoded(value.value("staged_header_b64"));
    if (!source || !staged) {
        clearRaw();
        setMessage("Paused header view exceeded the desktop limit or was invalid.");
        return;
    }
    const auto revision = value.value("revision").toInteger();
    if (revision <= 0) {
        clearRaw();
        return;
    }
    selectedRevision = revision;
    sourceHeader->setPlainText(QString::fromLatin1(*source));
    stagedHeader->setPlainText(QString::fromLatin1(*staged));
    const bool websocket = value.value("source_kind").toString() == "websocket-logical-message";
    sourceKind->setText(websocket
        ? "Source is a reassembled, decompressed WebSocket logical message. Wire fragments and compressed octets are unavailable. Only its body can be edited."
        : "Source is parsed and normalized; original wire header octets are unavailable.");
    for (const auto* name : {"proxyApplyHeader", "proxyApplyStatus", "proxyApplyRaw", "proxyPrepare"})
        if (auto* action = findChild<QPushButton*>(name))
            action->setEnabled(!websocket);
    editState->setText(QString("Revision %1  ·  Header %2 at byte %3  ·  Body %4")
                           .arg(revision)
                           .arg(value.value("header_changed").toBool() ? "changed" : "unchanged")
                           .arg(value.value("first_header_difference").toInteger())
                           .arg(value.value("body_ready").toBool()
                                    ? (value.value("body_changed").toBool() ? "changed" : "unchanged")
                                    : (value.value("body_preparing").toBool() ? "preparing" : "unavailable")));
    if (value.value("body_ready").toBool()) {
        const auto before = decoded(value.value("source_body_b64"));
        const auto after = decoded(value.value("staged_body_b64"));
        if (!before || !after) {
            clearRaw();
            setMessage("Paused body view exceeded the desktop limit or was invalid.");
            return;
        }
        sourceBody->setPlainText(QString::fromLatin1(before->toHex(' ')));
        stagedBody->setPlainText(QString::fromLatin1(after->toHex(' ')));
        stagedBody->setReadOnly(false);
    } else {
        sourceBody->setPlainText("Body bytes are unavailable until explicit bounded preparation succeeds.");
        stagedBody->clear();
        stagedBody->setReadOnly(true);
    }
    const auto ttl = value.value("ttl_ms").toInteger(0);
    if (ttl <= 0) {
        clearRaw();
        return;
    }
    rawExpiry->start(int(std::min<qint64>(ttl, 30000)));
}

void ProxyPage::applyEdit(const QJsonObject& value) {
    const auto revision = value.value("revision").toInteger();
    if (revision <= 0) {
        setMessage("Proxy did not return a valid edit revision.");
        child.kill();
        return;
    }
    selectedRevision = revision;
    const auto row = queued->currentRow();
    if (row >= 0 && queued->item(row, 0) &&
        queued->item(row, 0)->data(Qt::UserRole).toLongLong() == selectedId)
        queued->item(row, 0)->setData(Qt::UserRole + 1, revision);
    setMessage("Paused message revision updated. Review the staged view before forwarding.");
    inspectSelected();
}

void ProxyPage::editHeader() {
    if (selectedId <= 0 || selectedRevision <= 0 || !headerToken(fieldName->text())) {
        setMessage("Select a paused message and enter one valid header name.");
        return;
    }
    const auto id = selectedId, revision = selectedRevision;
    const auto line = QString("INTERCEPT EDIT %1 %2 HEADER %3 %4")
                          .arg(id).arg(revision).arg(fieldName->text(), encoded(fieldValue->text().toUtf8()));
    send(line, "intercept-edit", [this, id](const QJsonObject& value) {
        if (selectedId == id)
            applyEdit(value);
    });
}

void ProxyPage::editStatus() {
    bool valid = false;
    const auto code = responseStatus->text().toUShort(&valid);
    if (selectedId <= 0 || selectedRevision <= 0 || !valid || code < 100 || code > 599) {
        setMessage("Select a paused response and enter a status from 100 to 599.");
        return;
    }
    const auto id = selectedId, revision = selectedRevision;
    send(QString("INTERCEPT EDIT %1 %2 STATUS %3").arg(id).arg(revision).arg(code),
         "intercept-edit", [this, id](const QJsonObject& value) {
             if (selectedId == id)
                 applyEdit(value);
         });
}

void ProxyPage::editBody() {
    if (selectedId <= 0 || selectedRevision <= 0 || stagedBody->isReadOnly() ||
        !rawExpiry->isActive()) {
        setMessage("Prepare a bounded body for the selected paused message first.");
        return;
    }
    const auto text = stagedBody->toPlainText().toLatin1();
    QByteArray compact;
    compact.reserve(text.size());
    for (const char character : text) {
        if (character == ' ' || character == '\t' || character == '\n' || character == '\r')
            continue;
        if (!((character >= '0' && character <= '9') ||
              (character >= 'a' && character <= 'f') ||
              (character >= 'A' && character <= 'F'))) {
            setMessage("Body editor accepts only hexadecimal byte pairs and spaces.");
            return;
        }
        compact.append(character);
    }
    if (compact.size() % 2 || compact.size() / 2 > maxBody) {
        setMessage("Body editor requires complete byte pairs up to 1 MiB.");
        return;
    }
    const auto id = selectedId, revision = selectedRevision;
    send(QString("INTERCEPT EDIT %1 %2 BODY %3").arg(id).arg(revision).arg(encoded(QByteArray::fromHex(compact))),
         "intercept-edit", [this, id](const QJsonObject& value) {
             if (selectedId == id)
                 applyEdit(value);
         });
}

void ProxyPage::editRaw() {
    if (selectedId <= 0 || selectedRevision <= 0) {
        setMessage("Select a paused message first.");
        return;
    }
    const auto text = stagedHeader->toPlainText();
    auto bytes = text.toLatin1();
    if (QString::fromLatin1(bytes) != text || bytes.size() > 64 * 1024) {
        setMessage("Raw header editor accepts Latin-1 bytes up to 64 KiB.");
        return;
    }
    bytes.replace("\n", "\r\n");
    const auto id = selectedId, revision = selectedRevision;
    send(QString("INTERCEPT EDIT %1 %2 RAW %3").arg(id).arg(revision).arg(encoded(bytes)),
         "intercept-edit", [this, id](const QJsonObject& value) {
             if (selectedId == id)
                 applyEdit(value);
         });
}

void ProxyPage::revert() {
    if (selectedId <= 0 || selectedRevision <= 0) {
        setMessage("Select a paused message first.");
        return;
    }
    const auto id = selectedId, revision = selectedRevision;
    send(QString("INTERCEPT EDIT %1 %2 REVERT").arg(id).arg(revision),
         "intercept-edit", [this, id](const QJsonObject& value) {
             if (selectedId == id)
                 applyEdit(value);
         });
}

void ProxyPage::decide(bool forward) {
    if (selectedId <= 0) {
        setMessage("Select a currently paused message first.");
        return;
    }
    const auto id = selectedId;
    jumpExchange = selectedExchange;
    send(QString("INTERCEPT %1 %2").arg(forward ? "FORWARD" : "DROP").arg(id),
         "intercept-action", [this, id, forward](const QJsonObject& value) {
             if (value.value("affected").toInteger() != 1) {
                 setMessage("The selected message was no longer queued.");
                 return;
             }
             if (selectedId == id) {
                 selectedId = selectedRevision = selectedConnection = selectedExchange = 0;
                 clearRaw();
             }
             setMessage(forward ? "Selected message forwarded." : "Selected message dropped.");
             send("INTERCEPT LIST", "intercept",
                  [this](const QJsonObject& row) { applyQueue(row); });
             send("HISTORY DESKTOP", "history", [this](const QJsonObject& row) { applyHistory(row); });
            send("WS HISTORY DESKTOP", "ws-history", [this](const QJsonObject& row) { applyWsHistory(row); });
         });
}

void ProxyPage::jumpToHistory() {
    if (selectedExchange > 0)
        jumpExchange = selectedExchange;
    if (jumpExchange <= 0) {
        setMessage("This paused message has no captured pair to open in history.");
        return;
    }
    send("HISTORY DESKTOP", "history", [this](const QJsonObject& value) { applyHistory(value); });
}

} // namespace desktop
