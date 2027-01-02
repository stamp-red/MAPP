#include "preferences.hpp"
#include "proxy_page.hpp"
#include "workspace.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QDir>
#include <iostream>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTimer>
#include <QtTest>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {
constexpr auto token = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

bool privatePath(const QString& path, bool directory) {
#ifdef _WIN32
    // Match the product CLI's single-user ACL contract on hosted Windows.
    static const QString script = QString::fromLatin1(R"ps(
$ErrorActionPreference = 'Stop'
$user = [System.Security.Principal.WindowsIdentity]::GetCurrent().User
if ($env:MAPP_TEST_PRIVATE_DIRECTORY -eq '1') {
    $acl = [System.Security.AccessControl.DirectorySecurity]::new()
    $inheritance = [System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit
} else {
    $acl = [System.Security.AccessControl.FileSecurity]::new()
    $inheritance = [System.Security.AccessControl.InheritanceFlags]::None
}
$acl.SetOwner($user)
$acl.SetAccessRuleProtection($true, $false)
$rule = [System.Security.AccessControl.FileSystemAccessRule]::new(
    $user, [System.Security.AccessControl.FileSystemRights]::FullControl,
    $inheritance, [System.Security.AccessControl.PropagationFlags]::None,
    [System.Security.AccessControl.AccessControlType]::Allow)
$acl.AddAccessRule($rule)
Set-Acl -LiteralPath $env:MAPP_TEST_PRIVATE_PATH -AclObject $acl
)ps");
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("MAPP_TEST_PRIVATE_PATH", path);
    environment.insert("MAPP_TEST_PRIVATE_DIRECTORY", directory ? "1" : "0");
    process.setProcessEnvironment(environment);
    process.start("pwsh", {"-NoProfile", "-NonInteractive", "-Command", script});
    return process.waitForStarted(5000) && process.waitForFinished(10000) &&
           process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
#else
    const auto permissions = directory
                                 ? QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                       QFileDevice::ExeOwner
                                 : QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    return QFile::setPermissions(path, permissions);
#endif
}

QByteArray request(quint16 originPort, QString path, QByteArray extra = {},
                   bool keepAlive = false) {
    const auto authority = QByteArray("127.0.0.1:") + QByteArray::number(originPort);
    return "GET http://" + authority + path.toUtf8() + " HTTP/1.1\r\nHost: " + authority +
           "\r\nProxy-Authorization: Bearer " + QByteArray(token) + "\r\n" + extra +
           "Connection: " + QByteArray(keepAlive ? "keep-alive" : "close") + "\r\n\r\n";
}

void press(QPushButton* button) {
    button->setFocus();
    QTest::keyClick(button, Qt::Key_Space);
}

class OwnedOrigin final : public QObject {
  public:
    explicit OwnedOrigin(QObject* parent = nullptr) : QObject(parent) {
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (auto* client = server.nextPendingConnection()) {
                ++connections;
                connect(client, &QTcpSocket::readyRead, this, [this, client] {
                    auto& bytes = incoming[client];
                    bytes += client->readAll();
                    if (!bytes.contains("\r\n\r\n"))
                        return;
                    received.push_back(bytes);
                    incoming.remove(client);
                    client->write("HTTP/1.1 200 OK\r\nContent-Length: 8\r\n"
                                  "Connection: close\r\n\r\nOWNED-OK");
                    client->disconnectFromHost();
                });
                connect(client, &QTcpSocket::disconnected, client, &QTcpSocket::deleteLater);
            }
        });
    }
    bool listen() { return server.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return server.serverPort(); }
    int connections = 0;
    QList<QByteArray> received;

  private:
    QTcpServer server;
    QHash<QTcpSocket*, QByteArray> incoming;
};
} // namespace

namespace desktop {
class DesktopProxyProductTest final : public QObject {
    Q_OBJECT
  private slots:
    void welcomeProxyNavigation();
    void connectClientsAndProfileCleanup();
    void ownedClientKeyboardHistoryAndLifecycle();
    void shortPausedViewLifetime();
    void historyProjectionRolloverClearsEvictedSelection();
    void ownedWebSocketHistoryAndPrivacy();
    void ownedRulesUiAndWire();
    void ownedReplayUiAndWire();
};

void DesktopProxyProductTest::connectClientsAndProfileCleanup() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(privatePath(root.path(), true));
    QFile secret(root.filePath("token"));
    QVERIFY(secret.open(QIODevice::WriteOnly));
    QCOMPARE(secret.write(token), qint64(64));
    secret.close();
    QVERIFY(privatePath(secret.fileName(), false));
    OwnedOrigin origin;
    QVERIFY(origin.listen());
    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    QVERIFY(workspace.createProject(root.filePath("one.db")));
    workspace.findChild<QTabWidget*>("mainWorkspaceTabs")->setCurrentIndex(1);
    auto* page = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(page);
    page->views->setCurrentIndex(4);
    workspace.resize(1280, 900);
    workspace.show();
    auto* clients = page->findChild<ProxyClients*>("proxyClients");
    QVERIFY(clients);
    auto* launch = clients->findChild<QPushButton*>("proxyOpenBrowser");
    auto* test = clients->findChild<QPushButton*>("proxyTestHttp");
    QVERIFY(!launch->isEnabled() && !test->isEnabled());
    page->bearerFile->setText(secret.fileName());
    page->httpPort->setText(QString::number(origin.port()));
    page->start();
    QTRY_VERIFY_WITH_TIMEOUT(page->state->text().startsWith("running"), 15000);
    QVERIFY(launch->isEnabled());
    QVERIFY(!clients->findChild<QPushButton*>("proxyTestHttps")->isEnabled());
    auto* configuration = clients->findChild<QLabel*>("proxyClientConfiguration");
    QVERIFY(configuration->text().contains(secret.fileName()));
    QVERIFY(!configuration->text().contains(token));
    // Running clients retain the accepted session, not subsequently edited fields.
    page->bearerFile->setText(root.filePath("nonexistent"));
    page->httpPort->setText("1");
    test->click();
    auto* result = clients->findChild<QLabel*>("proxyClientResult");
    QTRY_VERIFY_WITH_TIMEOUT(result->text().contains("HTTP connected through MAPP"), 15000);
    if (const auto screenshot = qEnvironmentVariable("MAPP_TEST_CLIENT_SCREENSHOT"); !screenshot.isEmpty())
        QVERIFY(workspace.grab().save(screenshot));
    QCOMPARE(origin.received.size(), 1);
    QVERIFY(!origin.received.front().toLower().contains("proxy-authorization"));
    QVERIFY(!origin.received.front().contains(token));
    QTRY_VERIFY_WITH_TIMEOUT(page->history->rowCount() >= 1, 5000);

    auto* executable = clients->findChild<QLineEdit*>("proxyFirefoxExecutable");
    executable->setText("relative-firefox");
    launch->click();
    QVERIFY(result->text().contains("absolute path"));
    QVERIFY(clients->profilePath().isEmpty());
    // The test executable's stub mode verifies actual process argument handling
    // and leaves normal-profile data beside the owned profile as a deletion guard.
    QFile normal(root.filePath("normal-browser-prefs"));
    QVERIFY(normal.open(QIODevice::WriteOnly));
    normal.write("normal proxy and trust settings");
    normal.close();
    executable->setText(QCoreApplication::applicationFilePath());
    launch->click();
    const auto first = clients->profilePath();
    QVERIFY(!first.isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(first + "/launched.json"), 5000);
    QFile arguments(first + "/launched.json");
    QVERIFY(arguments.open(QIODevice::ReadOnly));
    const auto args = QJsonDocument::fromJson(arguments.readAll()).array();
    QCOMPARE(args[1].toString(), "--new-instance");
    QCOMPARE(args[2].toString(), "--profile");
    QCOMPARE(args[3].toString(), first);
    QCOMPARE(args[4].toString(), QString("http://127.0.0.1:%1/").arg(origin.port()));
    QFile user(first + "/user.js");
    QVERIFY(user.open(QIODevice::ReadOnly));
    const auto settings = user.readAll();
    QVERIFY(settings.contains("network.proxy.allow_hijacking_localhost\", true"));
    QVERIFY(settings.contains("network.proxy.failover_direct\", false"));
    QVERIFY(settings.contains("security.enterprise_roots.enabled\", false"));
    QVERIFY(!settings.contains(token));
    user.close();
    arguments.close();
    clients->findChild<QPushButton*>("proxyRemoveBrowser")->click();
    QVERIFY(!QFileInfo::exists(first));
    QVERIFY(normal.open(QIODevice::ReadOnly));
    QCOMPARE(normal.readAll(), QByteArray("normal proxy and trust settings"));
    normal.close();
    launch->click();
    const auto second = clients->profilePath();
    QVERIFY(second != first);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(second + "/launched.json"), 5000);
    const auto port = page->clientSession.port;
#ifdef _WIN32
    // A Windows file handle without FILE_SHARE_DELETE makes profile cleanup
    // fail while keeping this owned profile intact for explicit retry.
    struct HoldProfileFile {
        HANDLE file = INVALID_HANDLE_VALUE;
        ~HoldProfileFile() { close(); }
        void close() {
            if (file != INVALID_HANDLE_VALUE) {
                CloseHandle(file);
                file = INVALID_HANDLE_VALUE;
            }
        }
    } hold;
    const auto userPath = second + "/user.js";
    hold.file = CreateFileW(reinterpret_cast<LPCWSTR>(userPath.utf16()), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    QVERIFY(hold.file != INVALID_HANDLE_VALUE);
#else
    // A replaced profile root must be retained rather than followed or
    // deleted. The original owned directory remains private for retry.
    const auto moved = root.filePath("moved-owned-browser-profile");
    QVERIFY(QDir().rename(second, moved));
    QVERIFY(QFile::link(moved, second));
    struct RestoreProfile {
        QString path;
        QString moved;
        ~RestoreProfile() {
            if (QFileInfo(path).isSymLink())
                QFile::remove(path);
            if (QFileInfo(moved).isDir())
                QDir().rename(moved, path);
        }
    } restore{second, moved};
    QVERIFY(QFileInfo(second).isSymLink());
#endif
    press(page->findChild<QPushButton*>("proxyStop"));
    QTRY_COMPARE_WITH_TIMEOUT(page->state->text(), QString("Stopped"), 10000);
    QCOMPARE(page->child.state(), QProcess::NotRunning);
    QVERIFY(page->message->text().contains("profile retained"));
    QTcpSocket closed;
    closed.connectToHost(QHostAddress::LocalHost, port);
    QTRY_COMPARE_WITH_TIMEOUT(closed.state(), QAbstractSocket::UnconnectedState, 5000);
    QCOMPARE(closed.error(), QAbstractSocket::ConnectionRefusedError);
    QCOMPARE(origin.received.size(), 1);
    QVERIFY(!workspace.createProject(root.filePath("blocked.db")));
    QVERIFY(!QFileInfo::exists(root.filePath("blocked.db")));
    QCOMPARE(clients->profilePath(), second);
#ifdef _WIN32
    QVERIFY(QFileInfo(second).isDir());
    hold.close();
#else
    QVERIFY(QFileInfo(second).isSymLink());
    QVERIFY(QFileInfo(moved).isDir());
    QVERIFY(QFile::remove(second));
    QVERIFY(QDir().rename(moved, second));
#endif
    QVERIFY(clients->removeProfile());
    QVERIFY(workspace.createProject(root.filePath("two.db")));
    QVERIFY(!QFileInfo::exists(second));
    QVERIFY(!launch->isEnabled() && !test->isEnabled());
    QVERIFY(configuration->text().contains("Start a listener"));
    QVERIFY(!configuration->text().contains(secret.fileName()));
}

void DesktopProxyProductTest::welcomeProxyNavigation() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    workspace.showWelcome();
    workspace.show();
    workspace.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&workspace));
    auto* tabs = workspace.findChild<QTabWidget*>("mainWorkspaceTabs");
    auto* history = workspace.findChild<QTableView*>("history");
    QVERIFY(tabs && history);
    QVERIFY(!tabs->isVisible());
    auto* focused = QApplication::focusWidget();
    QVERIFY(focused);
    QTest::keyClick(focused, Qt::Key_P, Qt::ControlModifier | Qt::AltModifier);
    QTRY_COMPARE(tabs->currentIndex(), 1);
    auto* proxy = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(proxy && proxy->isVisible());
    QVERIFY(workspace.createProject(root.filePath("project.db")));
    QCOMPARE(tabs->currentIndex(), 1);
    QVERIFY(proxy->isVisible());
    tabs->setFocus();
    QTest::keyClick(tabs, Qt::Key_D, Qt::ControlModifier);
    QTRY_COMPARE(tabs->currentIndex(), 0);
    QTRY_COMPARE(history->model()->rowCount(), 2);
    history->setFocus();
    QTest::keyClick(history, Qt::Key_P, Qt::ControlModifier | Qt::AltModifier);
    QTRY_COMPARE(tabs->currentIndex(), 1);
    tabs->setFocus();
    QTest::keyClick(tabs, Qt::Key_H, Qt::ControlModifier);
    QTRY_COMPARE(tabs->currentIndex(), 0);
    QTRY_VERIFY(history->hasFocus());
}

void DesktopProxyProductTest::shortPausedViewLifetime() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    workspace.findChild<QTabWidget*>("mainWorkspaceTabs")->setCurrentIndex(1);
    auto* controller = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(controller);
    const auto header = QString::fromLatin1(QByteArray("fictional-header\r\n").toBase64());
    QJsonObject view{{"source_header_b64", header}, {"staged_header_b64", header},
                     {"revision", 1}, {"body_ready", false}, {"ttl_ms", 5}};
    auto* raw = controller->findChild<QPlainTextEdit*>("proxySourceHeader");
    controller->applyView(view);
    QVERIFY(!raw->toPlainText().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(raw->toPlainText().isEmpty(), 600);
    QVERIFY(controller->findChild<QPlainTextEdit*>("proxyStagedBody")->isReadOnly());
    view["ttl_ms"] = 0;
    controller->applyView(view);
    QVERIFY(raw->toPlainText().isEmpty());

    QJsonObject exchange{{"id", 1}, {"connection_id", 7}, {"scheme", "http"},
                         {"protocol", "HTTP/1.1"}, {"destination", "127.0.0.1:1234"},
                         {"started_ms", 123456}, {"duration_ms", 12.75},
                         {"original_request", QJsonObject{{"method", "GET"},
                                                          {"target", "/fractional"}}},
                         {"outcome", "complete"}};
    controller->applyHistory(QJsonObject{{"rows", QJsonArray{exchange}}, {"visible", 1}});
    auto* history = controller->findChild<QTableWidget*>("proxyHttpHistory");
    QCOMPARE(history->item(0, 7)->text(), "12.75");
    history->setCurrentCell(0, 0);
    QVERIFY(controller->findChild<QLabel*>("proxyHistoryDetails")->text().contains(
        "duration 12.75 ms"));
}

void DesktopProxyProductTest::historyProjectionRolloverClearsEvictedSelection() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    workspace.findChild<QTabWidget*>("mainWorkspaceTabs")->setCurrentIndex(1);
    auto* controller = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(controller);
    auto* history = controller->findChild<QTableWidget*>("proxyHttpHistory");
    auto* details = controller->findChild<QLabel*>("proxyHistoryDetails");
    auto* comparison = controller->findChild<QTableView*>("comparison");
    QVERIFY(history && details && comparison);

    const auto projection = [](int first) {
        QJsonArray rows;
        for (int id = first; id < first + 16; ++id) {
            rows.append(QJsonObject{{"id", id}, {"connection_id", id},
                                    {"scheme", "http"}, {"protocol", "HTTP/1.1"},
                                    {"destination", "127.0.0.1:1234"},
                                    {"started_ms", id}, {"duration_ms", 1.25},
                                    {"original_request", QJsonObject{{"method", "GET"},
                                                                     {"target", QString("/rollover-%1").arg(id)}}},
                                    {"outcome", "complete"}});
        }
        return QJsonObject{{"rows", rows}, {"visible", 16}, {"retained", first + 15},
                           {"display_limited", first > 1}};
    };
    controller->applyHistory(projection(1));
    QCOMPARE(history->rowCount(), 16);
    history->setCurrentCell(0, 0);
    QVERIFY(details->text().contains("/rollover-1"));
    QVERIFY(comparison->model()->rowCount() > 0);

    controller->applyHistory(projection(2));
    QCOMPARE(history->rowCount(), 16);
    QCOMPARE(history->currentRow(), -1);
    QVERIFY(history->selectedItems().isEmpty());
    QVERIFY(details->text().startsWith("Select an HTTP row"));
    QCOMPARE(comparison->model()->rowCount(), 0);
    QCOMPARE(controller->findChild<QPlainTextEdit*>("profileA")->toPlainText(), "");
    QCOMPARE(controller->findChild<QPlainTextEdit*>("profileB")->toPlainText(), "");

    // A repeated refresh must not rebind the old row index to a new exchange.
    controller->applyHistory(projection(2));
    QCOMPARE(history->currentRow(), -1);
    QCOMPARE(comparison->model()->rowCount(), 0);
    controller->jumpExchange = 1;
    controller->applyHistory(projection(2));
    QCOMPARE(controller->jumpExchange, qint64(0));
    QCOMPARE(history->currentRow(), -1);
    QVERIFY(controller->findChild<QLabel*>("proxyMessage")->text().contains(
        "not available in the recent desktop history view"));
    history->setCurrentCell(8, 0); // Exchange 10 remains visible on the next rollover.
    QVERIFY(details->text().contains("/rollover-10"));
    controller->applyHistory(projection(3));
    QCOMPARE(history->item(history->currentRow(), 0)->data(Qt::UserRole)
                 .toJsonObject().value("id").toInteger(), qint64(10));
    QVERIFY(details->text().contains("/rollover-10"));
}

void DesktopProxyProductTest::ownedWebSocketHistoryAndPrivacy() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(privatePath(root.path(), true));
    const auto tokenPath = root.filePath("owned-ws-token.txt");
    QFile tokenFile(tokenPath);
    QVERIFY(tokenFile.open(QIODevice::WriteOnly));
    QCOMPARE(tokenFile.write(token), qint64(64));
    tokenFile.close();
    QVERIFY(privatePath(tokenPath, false));

    QTcpServer origin;
    QVERIFY(origin.listen(QHostAddress::LocalHost, 0));
    const auto scopePath = root.filePath("owned-ws-scope.txt");
    QFile scopeFile(scopePath);
    QVERIFY(scopeFile.open(QIODevice::WriteOnly));
    const auto rule = QByteArray("owned-ws-edit intercept request include 127.0.0.1 ") +
        QByteArray::number(origin.serverPort()) + " /echo GET * *\n";
    QCOMPARE(scopeFile.write(rule), qint64(rule.size()));
    scopeFile.close();
    QVERIFY(privatePath(scopePath, false));
    QHash<QTcpSocket*, QByteArray> incoming;
    QSet<QTcpSocket*> upgraded;
    QList<QByteArray> received;
    QList<QByteArray> requests;
    bool badFrame = false;
    connect(&origin, &QTcpServer::newConnection, &origin, [&] {
        while (auto* peer = origin.nextPendingConnection()) {
            connect(peer, &QTcpSocket::readyRead, &origin, [&, peer] {
                auto& wire = incoming[peer];
                wire += peer->readAll();
                if (!upgraded.contains(peer)) {
                    const auto end = wire.indexOf("\r\n\r\n");
                    if (end < 0) return;
                    const auto header = wire.left(end + 4);
                    requests << header;
                    QByteArray key;
                    for (const auto& line : header.split('\n')) {
                        if (line.toLower().startsWith("sec-websocket-key:"))
                            key = line.mid(line.indexOf(':') + 1).trimmed();
                    }
                    if (key.isEmpty() || header.contains("Proxy-Authorization")) {
                        badFrame = true;
                        peer->disconnectFromHost();
                        return;
                    }
                    const auto accept = QCryptographicHash::hash(
                        key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
                        QCryptographicHash::Sha1).toBase64();
                    peer->write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                                "Connection: Upgrade\r\nSec-WebSocket-Accept: " +
                                accept + "\r\n\r\n");
                    wire.remove(0, end + 4);
                    upgraded.insert(peer);
                }
                while (wire.size() >= 6) {
                    const auto first = static_cast<unsigned char>(wire[0]);
                    const auto second = static_cast<unsigned char>(wire[1]);
                    const auto count = second & 127;
                    if (first != 0x81 || !(second & 0x80) || count > 125) {
                        badFrame = true;
                        peer->disconnectFromHost();
                        return;
                    }
                    if (wire.size() < 6 + count) return;
                    QByteArray payload;
                    for (int index = 0; index < count; ++index)
                        payload.append(char(wire[6 + index] ^ wire[2 + index % 4]));
                    wire.remove(0, 6 + count);
                    received << payload;
                    QByteArray answer;
                    answer.append(char(0x81));
                    answer.append(char(count));
                    answer += payload;
                    peer->write(answer);
                }
            });
            connect(peer, &QTcpSocket::disconnected, &origin, [&, peer] {
                incoming.remove(peer);
                upgraded.remove(peer);
                peer->deleteLater();
            });
        }
    });

    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    QVERIFY(workspace.createProject(root.filePath("owned-ws-project.db")));
    workspace.show();
    workspace.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&workspace));
    workspace.findChild<QTabWidget*>("mainWorkspaceTabs")->setCurrentIndex(1);
    auto* page = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(page);
    page->findChild<QLineEdit*>("proxyBearerFile")->setText(tokenPath);
    page->findChild<QLineEdit*>("proxyHttpOriginPort")->setText(QString::number(origin.serverPort()));
    page->findChild<QLineEdit*>("proxyScopeFile")->setText(scopePath);
    auto* state = page->findChild<QLabel*>("proxyState");
    auto* retain = page->findChild<QCheckBox*>("proxyWsRetainPayload");
    auto* history = page->findChild<QTableWidget*>("proxyWsHistory");
    auto* details = page->findChild<QPlainTextEdit*>("proxyWsDetails");
    auto* queued = page->findChild<QTableWidget*>("proxyQueued");
    auto* sourceKind = page->findChild<QLabel*>("proxySourceKind");
    auto* sourceBody = page->findChild<QPlainTextEdit*>("proxySourceBody");
    auto* stagedBody = page->findChild<QPlainTextEdit*>("proxyStagedBody");
    QVERIFY(state && retain && history && details && queued && sourceKind &&
            sourceBody && stagedBody);
    const QByteArray payload("owned-ws");
    for (int pass = 0; pass < 2; ++pass) {
        retain->setChecked(pass == 1);
        press(page->findChild<QPushButton*>("proxyStart"));
        QTRY_VERIFY_WITH_TIMEOUT(state->text().startsWith("running"), 15000);
        const QRegularExpression address(R"(127\.0\.0\.1:(\d+))");
        const auto port = address.match(state->text()).captured(1).toUShort();
        QVERIFY(port > 0);
        if (pass == 1) {
            press(page->findChild<QPushButton*>("proxyInterceptOn"));
            QTRY_VERIFY_WITH_TIMEOUT(page->findChild<QLabel*>("proxyInterceptState")
                                         ->text().contains("armed"), 5000);
        }
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, port);
        QTRY_COMPARE(client.state(), QAbstractSocket::ConnectedState);
        const auto authority = QByteArray("127.0.0.1:") + QByteArray::number(origin.serverPort());
        const auto header = "GET ws://" + authority + "/echo HTTP/1.1\r\nHost: " + authority +
            "\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
            "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
            "Sec-WebSocket-Version: 13\r\nProxy-Authorization: Bearer " +
            QByteArray(token) + "\r\n\r\n";
        QCOMPARE(client.write(header), qint64(header.size()));
        QByteArray reply;
        QTRY_VERIFY_WITH_TIMEOUT((reply += client.readAll()).contains("\r\n\r\n"), 10000);
        QVERIFY(reply.startsWith("HTTP/1.1 101"));
        QByteArray outbound;
        outbound.append(char(0x81));
        outbound.append(char(0x80 | payload.size()));
        const QByteArray mask = QByteArray::fromHex("12345678");
        outbound += mask;
        for (int index = 0; index < payload.size(); ++index)
            outbound.append(char(payload[index] ^ mask[index % 4]));
        QCOMPARE(client.write(outbound), qint64(outbound.size()));
        const QByteArray delivered = pass == 1 ? QByteArray("edited-ws") : payload;
        if (pass == 1) {
            QTRY_COMPARE_WITH_TIMEOUT(queued->rowCount(), 1, 10000);
            QVERIFY(queued->item(0, 2)->text().contains("WS text #1"));
            QTRY_VERIFY_WITH_TIMEOUT(sourceKind->text().contains("WebSocket logical message"),
                                     5000);
            QVERIFY(!page->findChild<QPushButton*>("proxyApplyHeader")->isEnabled());
            QVERIFY(!page->findChild<QPushButton*>("proxyApplyRaw")->isEnabled());
            QVERIFY(sourceBody->toPlainText().contains("6f 77 6e 65 64 2d 77 73"));
            stagedBody->setPlainText(QString::fromLatin1(delivered.toHex(' ')));
            press(page->findChild<QPushButton*>("proxyApplyBody"));
            QTRY_VERIFY_WITH_TIMEOUT(page->findChild<QLabel*>("proxyEditState")
                                         ->text().contains("Revision 2"), 5000);
            press(page->findChild<QPushButton*>("proxyForward"));
            QTRY_COMPARE_WITH_TIMEOUT(queued->rowCount(), 0, 5000);
        }
        QTRY_COMPARE_WITH_TIMEOUT(received.size(), pass + 1, 10000);
        QCOMPARE(received.last(), delivered);
        QByteArray echoed;
        QTRY_VERIFY_WITH_TIMEOUT((echoed += client.readAll()).contains(delivered), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(history->rowCount() >= (pass + 1) * 2, 10000);
        QCOMPARE(history->item(history->rowCount() - 2, 3)->text(), "client-to-origin");
        QCOMPARE(history->item(history->rowCount() - 1, 3)->text(), "origin-to-client");
        history->setCurrentCell(history->rowCount() - 1, 0);
        if (pass == 0) {
            QVERIFY(details->toPlainText().contains("omitted-by-policy"));
            QVERIFY(!details->toPlainText().contains("owned-ws"));
        } else {
            QVERIFY(details->toPlainText().contains("retained"));
            QVERIFY(details->toPlainText().contains("UTF-8 text: edited-ws"));
            QVERIFY(details->toPlainText().contains("Hex bytes: 65 64 69 74 65 64 2d 77 73"));
            history->setCurrentCell(history->rowCount() - 2, 0);
            QVERIFY(details->toPlainText().contains("UTF-8 text: owned-ws"));
            QVERIFY(details->toPlainText().contains("UTF-8 text: edited-ws"));

            // The same native controls can drop the next selected message
            // without sending a speculative frame to the owned origin.
            const QByteArray dropped("drop-me");
            QByteArray dropFrame;
            dropFrame.append(char(0x81));
            dropFrame.append(char(0x80 | dropped.size()));
            dropFrame += mask;
            for (int index = 0; index < dropped.size(); ++index)
                dropFrame.append(char(dropped[index] ^ mask[index % 4]));
            QCOMPARE(client.write(dropFrame), qint64(dropFrame.size()));
            QTRY_COMPARE_WITH_TIMEOUT(queued->rowCount(), 1, 10000);
            QVERIFY(queued->item(0, 2)->text().contains("WS text #3"));
            press(page->findChild<QPushButton*>("proxyDrop"));
            QTRY_COMPARE_WITH_TIMEOUT(queued->rowCount(), 0, 5000);
            QTRY_VERIFY_WITH_TIMEOUT(history->rowCount() >= 5, 10000);
            const auto droppedId = history->item(history->rowCount() - 1, 0)->text();
            QVERIFY(!droppedId.isEmpty());
            const auto droppedRow = [history, droppedId] {
                for (int row = 0; row < history->rowCount(); ++row) {
                    if (history->item(row, 0) && history->item(row, 0)->text() == droppedId)
                        return row;
                }
                return -1;
            };
            const auto droppedOutcome = [history, droppedRow] {
                const int row = droppedRow();
                return row >= 0 ? history->item(row, 7)->text() : QString("missing-row");
            };
            // Queue removal and the journal's terminal update arrive in separate polls.
            QTRY_COMPARE_WITH_TIMEOUT(droppedOutcome(), QString("dropped"), 5000);
            QCOMPARE(history->item(droppedRow(), 3)->text(), QString("client-to-origin"));
            QCOMPARE(received.size(), 2);
        }
        client.disconnectFromHost();
        press(page->findChild<QPushButton*>("proxyStop"));
        QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("Stopped"), 10000);
    }
    QCOMPARE(requests.size(), 2);
    QVERIFY(!badFrame);
}

void DesktopProxyProductTest::ownedRulesUiAndWire() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(privatePath(root.path(), true));
    QFile secret(root.filePath("token"));
    QVERIFY(secret.open(QIODevice::WriteOnly));
    QCOMPARE(secret.write(token), qint64(64));
    secret.close();
    QVERIFY(privatePath(secret.fileName(), false));
    OwnedOrigin origin;
    QVERIFY(origin.listen());
    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    QVERIFY(workspace.createProject(root.filePath("rules-a.db")));
    workspace.findChild<QTabWidget*>("mainWorkspaceTabs")->setCurrentIndex(1);
    auto* page = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(page);
    page->bearerFile->setText(secret.fileName());
    page->httpPort->setText(QString::number(origin.port()));
    workspace.resize(1280, 900);
    workspace.show();
    page->start();
    QTRY_VERIFY_WITH_TIMEOUT(page->state->text().startsWith("running"), 15000);
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(1), 5000);
    page->views->setCurrentIndex(5);
    page->ruleId->setText("owned-ui");
    page->ruleTarget->setCurrentIndex(0);
    page->ruleHeader->setText("X-Owned");
    page->ruleFind->setText("A");
    page->ruleReplace->setText("B");
    page->ruleHost->setText("127.0.0.1");
    page->rulePort->setText(QString::number(origin.port()));
    page->rulePath->setText("/owned-rule");
    page->ruleMethod->setText("GET");
    press(page->findChild<QPushButton*>("proxyRuleApply"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(2), 5000);
    QCOMPARE(page->rulesTable->rowCount(), 1);
    page->rulesTable->setCurrentCell(0, 0);
    QCOMPARE(page->ruleId->text(), QString("owned-ui"));
    QCOMPARE(page->ruleFind->text(), QString("A"));
    page->rulePreviewInput->setPlainText("A");
    press(page->findChild<QPushButton*>("proxyRulePreview"));
    QTRY_VERIFY_WITH_TIMEOUT(page->rulePreviewOutput->toPlainText().contains("After: B") &&
                                 page->rulePreviewOutput->toPlainText().contains("owned-ui"), 5000);
    const auto sendOwned = [&](QByteArray value, int expectedCount) {
        QTcpSocket client;
        client.connectToHost(QHostAddress::LocalHost, page->clientSession.port);
        QTRY_COMPARE_WITH_TIMEOUT(client.state(), QAbstractSocket::ConnectedState, 5000);
        const auto wire = request(origin.port(), "/owned-rule", "X-Owned: " + value + "\r\n");
        QCOMPARE(client.write(wire), qint64(wire.size()));
        client.flush();
        QByteArray answer;
        QTRY_VERIFY_WITH_TIMEOUT((answer += client.readAll()).contains("OWNED-OK"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(origin.received.size(), expectedCount, 5000);
        QVERIFY(!origin.received.back().toLower().contains("proxy-authorization"));
        QVERIFY(!origin.received.back().contains(token));
    };
    sendOwned("A", 1);
    QVERIFY(origin.received.back().contains("X-Owned: B\r\n"));
    page->rulesTable->setCurrentCell(-1, -1);
    page->ruleId->setText("owned-ui-second");
    page->ruleFind->setText("B");
    page->ruleReplace->setText("C");
    press(page->findChild<QPushButton*>("proxyRuleApply"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(3), 5000);
    QCOMPARE(page->rulesTable->rowCount(), 2);
    sendOwned("A", 2);
    QVERIFY(origin.received.back().contains("X-Owned: C\r\n"));
    page->rulesTable->setCurrentCell(1, 0);
    press(page->findChild<QPushButton*>("proxyRuleUp"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(4), 5000);
    QCOMPARE(page->rulesTable->item(0, 2)->text(), QString("owned-ui-second"));
    QCOMPARE(page->rulesTable->currentRow(), -1);
    QVERIFY(page->ruleId->text().isEmpty());
    page->rulesTable->setCurrentCell(1, 0);
    QCOMPARE(page->ruleId->text(), QString("owned-ui"));
    page->rulePreviewInput->setPlainText("A");
    press(page->findChild<QPushButton*>("proxyRulePreview"));
    QTRY_VERIFY_WITH_TIMEOUT(page->rulePreviewOutput->toPlainText().contains("After: B"), 5000);
    if (const auto screenshot = qEnvironmentVariable("MAPP_TEST_RULE_SCREENSHOT");
        !screenshot.isEmpty())
        QVERIFY(workspace.grab().save(screenshot));
    sendOwned("A", 3);
    QVERIFY(origin.received.back().contains("X-Owned: B\r\n"));
    page->rulesTable->setCurrentCell(1, 0);
    press(page->findChild<QPushButton*>("proxyRuleToggle"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(5), 5000);
    sendOwned("A", 4);
    QVERIFY(origin.received.back().contains("X-Owned: A\r\n"));
    press(page->findChild<QPushButton*>("proxyRuleUndo"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(6), 5000);
    sendOwned("A", 5);
    QVERIFY(origin.received.back().contains("X-Owned: B\r\n"));
    press(page->findChild<QPushButton*>("proxyRuleRedo"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(7), 5000);
    sendOwned("A", 6);
    QVERIFY(origin.received.back().contains("X-Owned: A\r\n"));
    page->rulesTable->setCurrentCell(1, 0);
    QVERIFY(!page->ruleEnabled->isChecked());
    page->ruleReplace->setText("D");
    press(page->findChild<QPushButton*>("proxyRuleApply"));
    QTRY_COMPARE_WITH_TIMEOUT(page->ruleRevision, qint64(8), 5000);
    QCOMPARE(page->rulesTable->item(1, 1)->text(), QString("Off"));
    sendOwned("A", 7);
    QVERIFY(origin.received.back().contains("X-Owned: A\r\n"));
    page->stop();
    QTRY_COMPARE_WITH_TIMEOUT(page->child.state(), QProcess::NotRunning, 10000);
    QCOMPARE(page->ruleRevision, qint64(0));
    QVERIFY(page->rulePreviewOutput->toPlainText().isEmpty());
    for (auto* field : {page->ruleId, page->ruleHeader, page->ruleFind,
                        page->ruleReplace, page->ruleHost, page->rulePort,
                        page->rulePath, page->ruleMethod, page->ruleStatus,
                        page->ruleMedia})
        QVERIFY(field->text().isEmpty());
    QCOMPARE(page->ruleTarget->currentIndex(), 0);
    page->ruleFind->undo();
    page->ruleReplace->undo();
    page->rulePreviewInput->undo();
    QVERIFY(page->ruleFind->text().isEmpty());
    QVERIFY(page->ruleReplace->text().isEmpty());
    QVERIFY(page->rulePreviewInput->toPlainText().isEmpty());
    QCOMPARE(mapp::Project(root.filePath("rules-a.db").toStdString(),
                           mapp::Project::Open::read_only).proxy_rules().revision, std::uint64_t(8));
    QVERIFY(workspace.createProject(root.filePath("rules-b.db")));
    const auto other = mapp::Project(root.filePath("rules-b.db").toStdString(),
                                     mapp::Project::Open::read_only).proxy_rules();
    QCOMPARE(other.revision, std::uint64_t(1));
    QVERIFY(other.encoded.empty());
    QVERIFY(page->ruleFind->text().isEmpty());
    QVERIFY(page->ruleReplace->text().isEmpty());
    QVERIFY(page->rulePreviewInput->toPlainText().isEmpty());
}

void DesktopProxyProductTest::ownedReplayUiAndWire() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(privatePath(root.path(), true));
    QFile secret(root.filePath("token"));
    QVERIFY(secret.open(QIODevice::WriteOnly));
    QCOMPARE(secret.write(token), qint64(64));
    secret.close();
    QVERIFY(privatePath(secret.fileName(), false));
    OwnedOrigin origin;
    QVERIFY(origin.listen());
    Preferences prefs(root.filePath("settings.json"));
    Workspace workspace(prefs);
    QVERIFY(workspace.createProject(root.filePath("replay-a.db")));
    workspace.findChild<QTabWidget*>("mainWorkspaceTabs")->setCurrentIndex(1);
    auto* page = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(page);
    page->bearerFile->setText(secret.fileName());
    page->httpPort->setText(QString::number(origin.port()));
    workspace.resize(1280, 900);
    workspace.show();
    page->start();
    QTRY_VERIFY_WITH_TIMEOUT(page->state->text().startsWith("running"), 15000);
    QCOMPARE(page->views->tabText(6), QString("Replay"));
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, page->clientSession.port);
    QTRY_COMPARE_WITH_TIMEOUT(client.state(), QAbstractSocket::ConnectedState, 5000);
    const auto initial = request(origin.port(), "/owned-source?private=fictional",
                                 "Cookie: original=fictional\r\nX-Repeat: selected\r\n");
    QCOMPARE(client.write(initial), qint64(initial.size()));
    client.flush();
    QByteArray answer;
    QTRY_VERIFY_WITH_TIMEOUT((answer += client.readAll()).contains("OWNED-OK"), 10000);
    QTRY_COMPARE_WITH_TIMEOUT(origin.received.size(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(page->history->rowCount() == 1 &&
        page->history->item(0, 5)->text() == "complete", 10000);
    page->history->setCurrentCell(0, 0);
    page->openReplaySelected();
    QCOMPARE(page->views->currentIndex(), 6);
    QVERIFY(page->replayTarget->text().contains("?[redacted]"));
    QVERIFY(page->replayState->text().contains("Cookie"));
    QVERIFY(page->replayHeaders->toPlainText().contains("X-Repeat: selected"));
    QVERIFY(!page->replayHeaders->toPlainText().contains("original=fictional"));
    QVERIFY(!page->previewReplay());
    QCOMPARE(origin.received.size(), 1);
    page->cancelReplay();
    QCOMPARE(origin.received.size(), 1);
    QVERIFY(page->replaySource.isEmpty());
    page->openReplaySelected();
    const auto selected = QString("http://127.0.0.1:%1/owned-replayed?selected=fictional")
                              .arg(origin.port());
    page->replayTarget->setText(selected);
    page->replayBodyConfirmed->setChecked(true);
    for (const auto& header : {"Client-IP: 203.0.113.7",
                               "x-client-ip: 203.0.113.7",
                               "X-Client-IP-Original: 203.0.113.7",
                               "Proxy-Authenticate: Basic fictional",
                               "Keep-Alive: timeout=5"}) {
        page->replayHeaders->setPlainText(header);
        QVERIFY(!page->previewReplay());
        QVERIFY(page->replayPreview->toPlainText().isEmpty());
        QCOMPARE(origin.received.size(), 1);
    }
    page->replayHeaders->setPlainText("Cookie: chosen=fictional\nX-Repeat: selected");
    QVERIFY(page->previewReplay());
    QVERIFY(page->replayPreview->toPlainText().contains("chosen=fictional"));
    auto* sendButton = page->findChild<QPushButton*>("proxyReplaySend");
    QVERIFY(sendButton);
    sendButton->click();
    const auto firstCommand = page->replayCommandId;
    QVERIFY(!firstCommand.isEmpty());
    QVERIFY(!page->replayTerminal);
    sendButton->click(); // Rapid second click must not issue a second command.
    QCOMPARE(page->replayCommandId, firstCommand);
    page->openReplaySelected(); // Selection during a pending send must retain its source.
    QCOMPARE(page->replayCommandId, firstCommand);
    QCOMPARE(page->replaySource.value("id").toInteger(), qint64(1));
    QTRY_VERIFY_WITH_TIMEOUT(page->replayTerminal && page->replayLinkedId > 1, 15000);
    QTRY_COMPARE_WITH_TIMEOUT(origin.received.size(), 2, 10000);
    QCOMPARE(page->history->rowCount(), 2);
    QVERIFY(origin.received.back().contains("GET /owned-replayed?selected=fictional HTTP/1.1"));
    QVERIFY(origin.received.back().contains("Cookie: chosen=fictional\r\n"));
    QVERIFY(origin.received.back().contains("X-Repeat: selected\r\n"));
    QVERIFY(!origin.received.back().contains(token));
    QVERIFY(!origin.received.back().toLower().contains("proxy-authorization"));
    QVERIFY(page->replayState->text().contains("Original #1") &&
            page->replayState->text().contains("linked exchange #2") &&
            page->replayState->text().contains("replay response 200"));
    QCOMPARE(page->history->item(1, 0)->data(Qt::UserRole).toJsonObject()
                 .value("replay_of").toInteger(), qint64(1));
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    page->replayHeaders->undo();
    page->replayTarget->undo();
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    QVERIFY(page->replayTarget->text().isEmpty());
    if (const auto screenshot = qEnvironmentVariable("MAPP_TEST_REPLAY_SCREENSHOT");
        !screenshot.isEmpty())
        QVERIFY(workspace.grab().save(screenshot));
    page->history->setCurrentCell(0, 0);
    page->openReplaySelected();
    page->replayTarget->setText(selected);
    page->replayHeaders->setPlainText("Forwarded: for=198.51.100.1");
    page->replayBodyConfirmed->setChecked(true);
    QVERIFY(!page->previewReplay());
    QVERIFY(page->replayPreview->toPlainText().isEmpty());
    sendButton->click();
    QVERIFY(page->replayCommandId.isEmpty());
    QCOMPARE(origin.received.size(), 2);
    page->cancelReplay();
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    page->replayHeaders->undo();
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    page->openReplaySelected();
    page->replayHeaders->setPlainText("Cookie: another=fictional");
    page->child.kill(); // Abnormal process exit must discard the private draft.
    QTRY_COMPARE_WITH_TIMEOUT(page->child.state(), QProcess::NotRunning, 10000);
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    page->replayHeaders->undo();
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    QVERIFY(workspace.createProject(root.filePath("replay-b.db")));
    QVERIFY(page->replaySource.isEmpty());
    QVERIFY(page->replayHeaders->toPlainText().isEmpty());
    QCOMPARE(origin.received.size(), 2);
}

void DesktopProxyProductTest::ownedClientKeyboardHistoryAndLifecycle() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    QVERIFY(privatePath(root.path(), true));
    const auto project = root.filePath("owned-project.db");
    const auto secret = root.filePath("client-token.txt");
    const auto scope = root.filePath("owned-scope.txt");
    QFile tokenFile(secret);
    QVERIFY(tokenFile.open(QIODevice::WriteOnly));
    QCOMPARE(tokenFile.write(token), qint64(64));
    tokenFile.close();
    QVERIFY(privatePath(secret, false));

    OwnedOrigin origin;
    QVERIFY(origin.listen());
    QFile scopeFile(scope);
    QVERIFY(scopeFile.open(QIODevice::WriteOnly));
    const auto rule = QByteArray("owned-intercept intercept request include 127.0.0.1 ") +
                      QByteArray::number(origin.port()) + " * GET * *\n";
    QCOMPARE(scopeFile.write(rule), qint64(rule.size()));
    scopeFile.close();
    QVERIFY(privatePath(scope, false));
    desktop::Preferences prefs(root.filePath("settings.json"));
    desktop::Workspace workspace(prefs);
    QVERIFY(workspace.createProject(project));
    workspace.show();
    workspace.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&workspace));

    auto* tabs = workspace.findChild<QTabWidget*>("mainWorkspaceTabs");
    QVERIFY(tabs);
    workspace.findChild<QTableView*>("history")->setFocus();
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_P,
                    Qt::ControlModifier | Qt::AltModifier);
    QTRY_COMPARE(tabs->currentIndex(), 1);
    auto* page = workspace.findChild<QWidget*>("proxyWorkspace");
    QVERIFY(page && page->isVisible());
    auto* views = page->findChild<QTabWidget*>("proxyViews");
    QVERIFY(views);
    QCOMPARE(views->count(), 7);
    QCOMPARE(views->tabText(4), "Connect clients");
    QCOMPARE(views->tabText(0), "Intercept");
    QCOMPARE(views->tabText(1), "HTTP history");
    QCOMPARE(views->tabText(2), "WebSocket history");
    QCOMPARE(views->tabText(3), "Settings");
    QCOMPARE(views->tabText(5), "Rules");
    QCOMPARE(views->tabText(6), "Replay");
    QVERIFY(page->findChild<QTableWidget*>("proxyWsHistory"));
    QVERIFY(!page->findChild<QCheckBox*>("proxyWsRetainPayload")->isChecked());
    page->findChild<QLineEdit*>("proxyBearerFile")->setText(secret);
    page->findChild<QLineEdit*>("proxyHttpOriginPort")->setText(QString::number(origin.port()));
    page->findChild<QLineEdit*>("proxyScopeFile")->setText(scope);
    auto* state = page->findChild<QLabel*>("proxyState");
    auto* count = page->findChild<QLabel*>("proxyQueueCount");
    auto* armed = page->findChild<QLabel*>("proxyInterceptState");
    auto* queue = page->findChild<QTableWidget*>("proxyQueued");
    auto* history = page->findChild<QTableWidget*>("proxyHttpHistory");
    QVERIFY(state && count && armed && queue && history);
    auto* start = page->findChild<QPushButton*>("proxyStart");
    auto* stop = page->findChild<QPushButton*>("proxyStop");
    QVERIFY(start && stop);
    press(start); // Native keyboard starts the packaged sibling CLI listener.
    QTRY_VERIFY_WITH_TIMEOUT(state->text().startsWith("running"), 15000);
    const QRegularExpression address(R"(127\.0\.0\.1:(\d+))");
    const auto match = address.match(state->text());
    QVERIFY(match.hasMatch());
    const auto port = match.captured(1).toUShort();
    QVERIFY(port > 0);
    QCOMPARE(tabs->currentIndex(), 1);
    QCOMPARE(count->text(), "0 queued");
    QCOMPARE(armed->text(), "Interception off");

    press(page->findChild<QPushButton*>("proxyInterceptOn"));
    QTRY_VERIFY_WITH_TIMEOUT(armed->text().contains("armed"), 5000);
    QTest::qWait(1100); // STATUS refresh must preserve the persistent indication.
    QVERIFY(armed->text().contains("armed"));
    press(page->findChild<QPushButton*>("proxyInterceptOff"));
    QTRY_COMPARE_WITH_TIMEOUT(armed->text(), QString("Interception off"), 5000);
    press(page->findChild<QPushButton*>("proxyInterceptOn"));
    QTRY_VERIFY_WITH_TIMEOUT(armed->text().contains("armed"), 5000);
    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, port);
    QTRY_COMPARE(client.state(), QAbstractSocket::ConnectedState);
    const auto first = request(origin.port(), "/owned-first",
                               "X-Public-Note: source\r\n");
    QCOMPARE(client.write(first), qint64(first.size()));
    client.flush();
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 1, 10000);
    QCOMPARE(origin.connections, 0); // Paused before the owned origin is reached.
    auto* raw = page->findChild<QPlainTextEdit*>("proxySourceHeader");
    QVERIFY(raw);
    QTRY_VERIFY_WITH_TIMEOUT(raw->toPlainText().contains("GET /owned-first"), 5000);
    page->findChild<QLineEdit*>("proxyFieldName")->setText("X-Public-Note");
    page->findChild<QLineEdit*>("proxyFieldValue")->setText("sent");
    press(page->findChild<QPushButton*>("proxyApplyHeader"));
    QTRY_VERIFY_WITH_TIMEOUT(page->findChild<QLabel*>("proxyEditState")->text().contains(
                                 "Revision 2"), 5000);
    press(page->findChild<QPushButton*>("proxyForward"));
    QByteArray answer;
    QTRY_VERIFY_WITH_TIMEOUT((answer += client.readAll()).contains("OWNED-OK"), 10000);
    QVERIFY(answer.startsWith("HTTP/1.1 200"));
    QTRY_COMPARE_WITH_TIMEOUT(origin.received.size(), 1, 5000);
    QVERIFY(origin.received.front().contains("X-Public-Note: sent\r\n"));
    QVERIFY(!origin.received.front().contains("Proxy-Authorization"));
    QTRY_VERIFY_WITH_TIMEOUT(history->rowCount() >= 1 &&
                                 history->item(0, 4)->text() == "200", 10000);
    QVERIFY(history->item(0, 2)->text().contains(QString::number(origin.port())));
    QCOMPARE(history->item(0, 2)->toolTip(),
             QString("127.0.0.1:%1").arg(origin.port()));
    QVERIFY(page->findChild<QLabel*>("proxyHistoryDetails")->text().contains(
        QString("127.0.0.1:%1").arg(origin.port())));
    QTRY_VERIFY_WITH_TIMEOUT(history->item(0, 5)->text() == "complete" &&
                                 history->item(0, 7)->text() != "—", 5000);
    QCOMPARE(views->currentIndex(), 1);
    auto* comparison = page->findChild<QTableView*>("comparison");
    QVERIFY(comparison);
    const auto hasField = [comparison](int column, const QString& value) {
        for (int row = 0; row < comparison->model()->rowCount(); ++row)
            if (comparison->model()->index(row, column).data().toString().contains(value))
                return true;
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(hasField(1, "GET http://") &&
                                 hasField(4, "GET /owned-first"), 5000);
    QVERIFY(hasField(1, "X-Public-Note: [redacted]"));
    QVERIFY(hasField(4, "X-Public-Note: [redacted]"));
    int maskedFieldRow = -1;
    for (int row = 0; row < comparison->model()->rowCount(); ++row)
        if (comparison->model()->index(row, 1).data().toString().startsWith("X-Public-Note:")) {
            maskedFieldRow = row;
            break;
        }
    QVERIFY(maskedFieldRow >= 0);
    comparison->setCurrentIndex(comparison->model()->index(maskedFieldRow, 1));
    auto* beforePane = page->findChild<QPlainTextEdit*>("profileA");
    auto* afterPane = page->findChild<QPlainTextEdit*>("profileB");
    QTRY_COMPARE(beforePane->toPlainText(), QString("X-Public-Note: [redacted]"));
    QTRY_COMPARE(afterPane->toPlainText(), QString("X-Public-Note: [redacted]"));

    const auto shots = qEnvironmentVariable("MAPP_SHOTS");
    if (!shots.isEmpty()) {
        comparison->scrollTo(comparison->currentIndex());
        workspace.resize(1280, 800);
        QTest::qWait(50);
        QVERIFY(workspace.grab().save(shots + "/proxy-owned-forward-history.png"));
    }

    views->setCurrentIndex(0);
    QTcpSocket dropped;
    dropped.connectToHost(QHostAddress::LocalHost, port);
    QTRY_COMPARE(dropped.state(), QAbstractSocket::ConnectedState);
    const QByteArray unicode = QByteArray::fromHex("c3a9");
    const auto second = request(origin.port(), "/owned-drop-" + QString(510, 'a') + "%c3%a9",
                                "X-Long-Note: " + unicode.repeated(70) + "\r\n");
    QCOMPARE(dropped.write(second), qint64(second.size()));
    dropped.flush();
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 1, 10000);
    QCOMPARE(origin.connections, 1);
    press(page->findChild<QPushButton*>("proxyDrop"));
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 0, 5000);
    QCOMPARE(origin.connections, 1);
    QTRY_VERIFY_WITH_TIMEOUT(history->rowCount() == 2, 5000);
    QVERIFY(page->findChild<QLabel*>("proxyHistoryLimit")->text().contains("limited"));
    const auto projected = history->item(1, 0)->data(Qt::UserRole).toJsonObject();
    QCOMPARE(projected.value("original_request").toObject().value("target").toString()
                 .toUtf8().size(), 512);
    QVERIFY(second.size() > 512); // The client request exceeds this view's field limit.
    history->setCurrentCell(1, 0);
    for (int row = 0; row < comparison->model()->rowCount(); ++row)
        for (int column : {1, 4})
            QVERIFY(!comparison->model()->index(row, column).data().toString().contains(
                QChar::ReplacementCharacter));

    // Two captured exchanges can share a keep-alive client connection. Jump
    // to the exact queued exchange, rather than its earlier connection peer.
    views->setCurrentIndex(0);
    QTcpSocket reused;
    reused.connectToHost(QHostAddress::LocalHost, port);
    QTRY_COMPARE(reused.state(), QAbstractSocket::ConnectedState);
    const auto reusedFirst = request(origin.port(), "/same-client-first", {}, true);
    QCOMPARE(reused.write(reusedFirst), qint64(reusedFirst.size()));
    reused.flush();
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 1, 10000);
    const auto reusedConnection = queue->item(0, 0)->data(Qt::UserRole + 2).toLongLong();
    const auto firstExchange = queue->item(0, 0)->data(Qt::UserRole + 3).toLongLong();
    QVERIFY(reusedConnection > 0 && firstExchange > 0);
    press(page->findChild<QPushButton*>("proxyForward"));
    QByteArray reusedAnswer;
    QTRY_VERIFY_WITH_TIMEOUT((reusedAnswer += reused.readAll()).contains("OWNED-OK"), 10000);
    QTRY_COMPARE(reused.state(), QAbstractSocket::ConnectedState);
    QTRY_VERIFY_WITH_TIMEOUT(history->rowCount() == 3, 5000);
    views->setCurrentIndex(0);
    const auto reusedSecond = request(origin.port(), "/same-client-second");
    QCOMPARE(reused.write(reusedSecond), qint64(reusedSecond.size()));
    reused.flush();
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 1, 10000);
    QCOMPARE(queue->item(0, 0)->data(Qt::UserRole + 2).toLongLong(), reusedConnection);
    const auto secondExchange = queue->item(0, 0)->data(Qt::UserRole + 3).toLongLong();
    QVERIFY(secondExchange > 0 && secondExchange != firstExchange);
    press(page->findChild<QPushButton*>("proxyForward"));
    reusedAnswer.clear();
    QTRY_VERIFY_WITH_TIMEOUT((reusedAnswer += reused.readAll()).contains("OWNED-OK"), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(history->currentRow() >= 0 &&
        history->item(history->currentRow(), 0)->data(Qt::UserRole).toJsonObject()
            .value("id").toInteger() == secondExchange, 10000);
    QVERIFY(page->findChild<QLabel*>("proxyHistoryDetails")->text().contains(
        "/same-client-second"));
    QTRY_COMPARE_WITH_TIMEOUT(origin.received.size(), 3, 5000);
    // Revisit the earlier exchange using the actual captured rows. A
    // connection-ID jump would incorrectly choose the later exchange here.
    QJsonArray capturedRows;
    for (int row = 0; row < history->rowCount(); ++row)
        capturedRows.append(history->item(row, 0)->data(Qt::UserRole).toJsonObject());
    auto* activePage = qobject_cast<ProxyPage*>(page);
    QVERIFY(activePage);
    activePage->jumpExchange = firstExchange;
    activePage->applyHistory(QJsonObject{{"rows", capturedRows},
                                         {"visible", capturedRows.size()}});
    QCOMPARE(history->item(history->currentRow(), 0)->data(Qt::UserRole)
                 .toJsonObject().value("id").toInteger(), firstExchange);
    QVERIFY(page->findChild<QLabel*>("proxyHistoryDetails")->text().contains(
        "/same-client-first"));

    views->setCurrentIndex(0);
    QTcpSocket cancelled;
    cancelled.connectToHost(QHostAddress::LocalHost, port);
    QTRY_COMPARE(cancelled.state(), QAbstractSocket::ConnectedState);
    const auto third = request(origin.port(), "/owned-stop");
    QCOMPARE(cancelled.write(third), qint64(third.size()));
    cancelled.flush();
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 1, 10000);
    auto* inspect = page->findChild<QPushButton*>("proxyInspect");
    for (int attempt = 0; attempt < 10; ++attempt)
        press(inspect);
    QVERIFY(page->findChild<QLabel*>("proxyMessage")->text().contains("busy"));
    press(stop);
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("Stopped"), 10000);
    QCOMPARE(count->text(), "0 queued");
    QCOMPARE(armed->text(), "Interception off");
    QCOMPARE(origin.connections, 3);
    QVERIFY(raw->toPlainText().isEmpty());
    QTcpSocket closed;
    closed.connectToHost(QHostAddress::LocalHost, port);
    QTRY_VERIFY_WITH_TIMEOUT(closed.state() == QAbstractSocket::UnconnectedState, 5000);

    const auto sibling = QCoreApplication::applicationDirPath() +
#ifdef _WIN32
                         "/mapp.exe";
#else
                         "/mapp";
#endif
    QVERIFY(QFileInfo(sibling).isExecutable());
    QProcess mismatch;
    mismatch.start(sibling, {"proxy", "serve", "--project", project,
                             "--expected-project-id", QString(32, '0'),
                             "--bearer-file", secret, "--http-origin",
                             QString::number(origin.port())});
    QVERIFY(mismatch.waitForStarted(5000));
    QVERIFY(mismatch.waitForFinished(10000));
    QVERIFY(mismatch.exitCode() != 0);
    QVERIFY(mismatch.readAllStandardError().contains("identity changed"));

    // The original writer returns after the child has exited; switching the
    // project must also leave no live queue or recoverable raw editor bytes.
    press(start);
    QTRY_VERIFY_WITH_TIMEOUT(state->text().startsWith("running"), 15000);
    QVERIFY(workspace.createProject(root.filePath("second-project.db")));
    QCOMPARE(state->text(), "Stopped");
    QCOMPARE(queue->rowCount(), 0);
    QVERIFY(raw->toPlainText().isEmpty());
    mapp::Project previous(QFile(project).filesystemFileName(), mapp::Project::Open::existing);
    QCOMPARE(QString::fromStdString(previous.id()).size(), 32);

    // A process failure must not leave the desktop showing a live queue or
    // keeping parsed application bytes in an editor or its undo buffer.
    auto* controller = workspace.findChild<ProxyPage*>("proxyWorkspace");
    QVERIFY(controller);
    press(start);
    QTRY_VERIFY2_WITH_TIMEOUT(state->text().startsWith("running"),
                              qPrintable("Post-switch listener state: " + state->text() +
                                         "; message: " +
                                         page->findChild<QLabel*>("proxyMessage")->text()),
                              15000);
    const auto failedPort = address.match(state->text()).captured(1).toUShort();
    QVERIFY(failedPort > 0);
    press(page->findChild<QPushButton*>("proxyInterceptOn"));
    QTRY_VERIFY_WITH_TIMEOUT(armed->text().contains("armed"), 5000);
    QTcpSocket failedClient;
    failedClient.connectToHost(QHostAddress::LocalHost, failedPort);
    QTRY_COMPARE(failedClient.state(), QAbstractSocket::ConnectedState);
    const auto pending = request(origin.port(), "/owned-failure",
                                 "Content-Length: 0\r\n");
    QCOMPARE(failedClient.write(pending), qint64(pending.size()));
    failedClient.flush();
    QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 1, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!raw->toPlainText().isEmpty(), 5000);
    auto* staged = page->findChild<QPlainTextEdit*>("proxyStagedBody");
    QVERIFY(staged->isReadOnly());
    press(page->findChild<QPushButton*>("proxyPrepare"));
    QTRY_VERIFY_WITH_TIMEOUT(!staged->isReadOnly(), 5000);
    views->setCurrentIndex(3);
    QVERIFY(staged->isReadOnly());
    QVERIFY(staged->toPlainText().isEmpty());
    views->setCurrentIndex(0);
    press(page->findChild<QPushButton*>("proxyApplyBody"));
    QVERIFY(page->findChild<QLabel*>("proxyMessage")->text().contains(
        "Prepare a bounded body"));
    QCOMPARE(queue->item(0, 0)->data(Qt::UserRole + 1).toLongLong(), qint64(1));
    press(page->findChild<QPushButton*>("proxyInspect"));
    QTRY_VERIFY_WITH_TIMEOUT(!staged->isReadOnly(), 5000);
    page->findChild<QLineEdit*>("proxyFieldName")->setText("X-Fictional");
    page->findChild<QLineEdit*>("proxyFieldValue")->setText("typed-secret-marker");
    controller->rawExpiry->start(1);
    QTRY_VERIFY_WITH_TIMEOUT(raw->toPlainText().isEmpty(), 3000);
    QVERIFY(staged->isReadOnly());
    QCOMPARE(page->findChild<QLineEdit*>("proxyFieldName")->text(), "");
    QCOMPARE(page->findChild<QLineEdit*>("proxyFieldValue")->text(), "");
    staged->undo();
    QVERIFY(staged->toPlainText().isEmpty());
    press(page->findChild<QPushButton*>("proxyApplyBody"));
    QVERIFY(page->findChild<QLabel*>("proxyMessage")->text().contains(
        "Prepare a bounded body"));
    QCOMPARE(queue->item(0, 0)->data(Qt::UserRole + 1).toLongLong(), qint64(1));
    controller->child.kill();
    QTRY_COMPARE_WITH_TIMEOUT(state->text(), QString("Failed"), 5000);
    QCOMPARE(count->text(), "0 queued");
    QVERIFY(armed->text().contains("unavailable"));
    QVERIFY(raw->toPlainText().isEmpty());
    QCOMPARE(origin.connections, 3);
    QVERIFY(workspace.createProject(root.filePath("third-project.db")));
    mapp::Project afterFailure(QFile(root.filePath("second-project.db")).filesystemFileName(),
                               mapp::Project::Open::existing);
    QCOMPARE(QString::fromStdString(afterFailure.id()).size(), 32);
}
} // namespace desktop

int main(int argc, char** argv) {
    if (argc == 3 && QByteArray(argv[1]) == "--firefox-prefs") {
        const auto port = QByteArray(argv[2]).toUShort();
        if (!port) return 2;
        std::cout << desktop::ProxyClients::firefoxPreferences(port).toStdString();
        return 0;
    }
    if (argc == 5 && QByteArray(argv[1]) == "--new-instance" && QByteArray(argv[2]) == "--profile") {
        QCoreApplication app(argc, argv);
        QFile proof(QString::fromLocal8Bit(argv[3]) + "/launched.json");
        if (!proof.open(QIODevice::WriteOnly)) return 2;
        proof.write(QJsonDocument(QJsonArray::fromStringList(app.arguments())).toJson());
        proof.close();
        QTimer::singleShot(60000, &app, &QCoreApplication::quit);
        return app.exec();
    }
    QApplication app(argc, argv);
    desktop::DesktopProxyProductTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "proxy_product_test.moc"
