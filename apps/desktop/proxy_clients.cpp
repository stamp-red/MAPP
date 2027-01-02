#include "proxy_clients.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

namespace desktop {
namespace {
QLabel* label(const QString& text, const char* name) {
    auto* value = new QLabel(text);
    value->setObjectName(name);
    value->setTextFormat(Qt::PlainText);
    value->setWordWrap(true);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return value;
}
QString firefox() {
#ifdef Q_OS_MACOS
    return "/Applications/Firefox.app/Contents/MacOS/firefox";
#elif defined(Q_OS_WIN)
    return QDir(qEnvironmentVariable("ProgramFiles")).filePath("Mozilla Firefox/firefox.exe");
#else
    return QStandardPaths::findExecutable("firefox");
#endif
}
QString quoted(QString text) {
    // curl config quoting, not shell syntax. No secret goes in process arguments.
    text.replace('\\', "\\\\");
    text.replace('"', "\\\"");
    text.replace('\r', "\\r");
    text.replace('\n', "\\n");
    return '"' + text + '"';
}
} // namespace

ProxyClients::ProxyClients(QWidget* parent) : QWidget(parent) {
    setObjectName("proxyClients");
    auto* layout = new QVBoxLayout(this);
    configuration = label("Start a listener to connect a browser or client.", "proxyClientConfiguration");
    layout->addWidget(configuration);
    auto* form = new QFormLayout;
    executable = new QLineEdit(firefox());
    executable->setObjectName("proxyFirefoxExecutable");
    executable->setAccessibleName("Firefox executable (absolute path)");
    form->addRow("Firefox executable", executable);
    layout->addLayout(form);
    auto* actions = new QHBoxLayout;
    auto action = [this, actions](const char* name, const QString& text) {
        auto* button = new QPushButton(text, this);
        button->setObjectName(name);
        actions->addWidget(button);
        return button;
    };
    open = action("proxyOpenBrowser", "Open browser");
    remove = action("proxyRemoveBrowser", "Close browser and remove profile");
    testHttp = action("proxyTestHttp", "Test HTTP connection");
    testHttps = action("proxyTestHttps", "Test HTTPS connection");
    layout->addLayout(actions);
    profileState = label("No dedicated browser profile.", "proxyBrowserProfile");
    layout->addWidget(profileState);
    layout->addWidget(label(
        "Firefox uses a new private profile with an explicit proxy and no direct fallback. "
        "At the proxy sign-in prompt use username mapp and the contents of the private token file as password. "
        "Do not save that password. For HTTPS, import only the exported public inspection CA into this "
        "profile's Settings → Privacy & Security → Certificates → View Certificates → Authorities. "
        "Check its fingerprint first. OS root import is disabled in this profile. "
        "Certificate verification remains enabled; do not add a certificate exception.", "proxyBrowserTrust"));
    commands = new QPlainTextEdit;
    commands->setObjectName("proxyClientCommands");
    commands->setAccessibleName("External client setup");
    commands->setReadOnly(true);
    commands->setMaximumHeight(150);
    layout->addWidget(commands);
    result = label("No connectivity check yet. Tests send one GET / through MAPP; turn interception off first.",
                   "proxyClientResult");
    layout->addWidget(result);
    layout->addStretch();
    timeout = new QTimer(this);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, &probe, &QProcess::kill);
    connect(open, &QPushButton::clicked, this, &ProxyClients::openBrowser);
    connect(remove, &QPushButton::clicked, this, [this] { (void)removeProfile(); });
    connect(testHttp, &QPushButton::clicked, this, [this] { testConnection(false); });
    connect(testHttps, &QPushButton::clicked, this, [this] { testConnection(true); });
    browser.setStandardOutputFile(QProcess::nullDevice());
    browser.setStandardErrorFile(QProcess::nullDevice());
    connect(&browser, &QProcess::finished, this, [this] {
        profileState->setText("Browser exited. Remove the dedicated profile: " + profilePath());
        updateControls();
    });
    connect(&browser, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            result->setText("Firefox could not start. Check the executable path, then retry or remove the profile.");
            updateControls();
        }
    });
    probe.setStandardErrorFile(QProcess::nullDevice());
    connect(&probe, &QProcess::readyReadStandardOutput, this, [this] {
        const auto bytes = probe.readAllStandardOutput();
        if (probeOutput.size() + bytes.size() > 64) {
            probe.kill();
            return;
        }
        probeOutput += bytes;
    });
    connect(&probe, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        timeout->stop();
        const auto statusCode = probeOutput.trimmed().toInt();
        if (status == QProcess::NormalExit && code == 0 && statusCode >= 200 && statusCode < 400)
            result->setText(QString("%1 connected through MAPP · HTTP %2. Confirm the request in HTTP history.")
                                .arg(checkingHttps ? "HTTPS (CA verified)" : "HTTP")
                                .arg(statusCode));
        else if (statusCode == 407)
            result->setText("Proxy authentication failed. Check the session's private token file.");
        else if (code == 60)
            result->setText("TLS trust failed. Check the exported public CA and the origin's certificate; verification stays enabled.");
        else
            result->setText(QString("Connection check failed (curl %1, HTTP %2). Check listener, origin, scope and interception queue.")
                                .arg(code).arg(statusCode));
        updateControls();
    });
    connect(&probe, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            timeout->stop();
            result->setText("curl could not start. Install curl or use the external client instructions.");
            updateControls();
        }
    });
    updateControls();
}

ProxyClients::~ProxyClients() {
    probe.disconnect(this);
    browser.disconnect(this);
    (void)clearSession();
}

QByteArray ProxyClients::firefoxPreferences(quint16 port) {
    return QByteArray(
        "// MAPP dedicated profile. No credentials or system proxy changes.\n"
        "user_pref(\"network.proxy.type\", 1);\n"
        "user_pref(\"network.proxy.http\", \"127.0.0.1\");\n"
        "user_pref(\"network.proxy.ssl\", \"127.0.0.1\");\n"
        "user_pref(\"network.proxy.no_proxies_on\", \"\");\n"
        "user_pref(\"network.proxy.allow_hijacking_localhost\", true);\n"
        "user_pref(\"network.proxy.failover_direct\", false);\n"
        "user_pref(\"network.trr.mode\", 5);\n"
        "user_pref(\"network.http.http3.enable\", false);\n"
        "user_pref(\"security.enterprise_roots.enabled\", false);\n"
        "user_pref(\"security.certerrors.mitm.auto_enable_enterprise_roots\", false);\n"
        "user_pref(\"signon.rememberSignons\", false);\n"
        "user_pref(\"browser.shell.checkDefaultBrowser\", false);\n"
        "user_pref(\"browser.startup.homepage_override.mstone\", \"ignore\");\n"
        "user_pref(\"browser.aboutwelcome.enabled\", false);\n") +
        "user_pref(\"network.proxy.http_port\", " + QByteArray::number(port) + ");\n" +
        "user_pref(\"network.proxy.ssl_port\", " + QByteArray::number(port) + ");\n";
}

QString ProxyClients::target(bool https) const {
    return https ? QString("https://localhost:%1/").arg(session.httpsOrigin)
                 : QString("http://127.0.0.1:%1/").arg(session.httpOrigin);
}

void ProxyClients::setSession(Session value) {
    if (!clearSession())
        return;
    session = std::move(value);
    configuration->setText(QString("Proxy: 127.0.0.1:%1 (HTTP and HTTPS CONNECT)\n"
                                    "HTTP origin: %2\nHTTPS origin: %3\n"
                                    "Private token file: %4\nPublic inspection CA: %5\nCA SHA-256: %6")
                               .arg(session.port).arg(target(false),
                                    session.httpsOrigin ? target(true) : "Not configured",
                                    session.tokenFile, session.publicCa.isEmpty() ? "Not configured" : session.publicCa,
                                    session.caFingerprint.isEmpty() ? "Not configured" : session.caFingerprint));
    const auto proxy = QString("http://127.0.0.1:%1").arg(session.port);
    commands->setPlainText(
        "External Firefox: use a separate profile; set HTTP and HTTPS proxy to the address above, "
        "clear No proxy for, and enable network.proxy.allow_hijacking_localhost for loopback fixtures.\n"
        "curl prompts for the token as proxy password (username mapp). Never put the token in shell history.\n"
        "curl -q --noproxy \"\" --proxy " + proxy + " --proxy-basic --proxy-user mapp " + target(false) +
        (session.httpsOrigin ? "\nFor HTTPS add --cacert <public-inspection-CA.pem> and use " + target(true) : QString{}) +
        "\nChrome/Edge/Safari use different trust stores; see docs/proxy-clients.md before importing a CA.");
    result->setText("No connectivity check yet. Tests send one GET / through MAPP; turn interception off first.");
    updateControls();
}

QString ProxyClients::profilePath() const { return ownedProfilePath; }

void ProxyClients::openBrowser() {
    if (!session.port || browser.state() != QProcess::NotRunning)
        return;
    const QFileInfo program(executable->text());
    if (!program.isAbsolute() || !program.isFile() || !program.isExecutable()) {
        result->setText("Choose the absolute path to the Firefox executable.");
        return;
    }
    if (profile && !removeProfile())
        return;
    profile = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/mapp-browser-XXXXXX");
    profile->setAutoRemove(false);
    if (!profile->isValid()) {
        profile.reset();
        result->setText("Could not create a private browser profile.");
        return;
    }
    ownedProfilePath = QFileInfo(profile->path()).canonicalFilePath();
    QFile prefs(ownedProfilePath + "/user.js");
    const auto bytes = firefoxPreferences(session.port);
    if (!prefs.open(QIODevice::WriteOnly | QIODevice::NewOnly) || prefs.write(bytes) != bytes.size()) {
        prefs.close();
        (void)removeProfile();
        result->setText("Could not write the dedicated browser configuration.");
        return;
    }
    prefs.close();
    browser.start(program.absoluteFilePath(), {"--new-instance", "--profile", ownedProfilePath, target(false)});
    profileState->setText("Dedicated Firefox profile: " + ownedProfilePath + "\nClose and remove it when finished.");
    updateControls();
}

bool ProxyClients::removeProfile() {
    if (browser.state() != QProcess::NotRunning) {
        browser.terminate();
        if (!browser.waitForFinished(2500)) {
            browser.kill();
            if (!browser.waitForFinished(2500)) {
                result->setText("Browser has not exited. Profile retained: " + ownedProfilePath);
                return false;
            }
        }
    }
    if (profile) {
        const QFileInfo directory(ownedProfilePath);
        // Never follow a replaced root, or accept a path supplied by a user.
        if (directory.exists() && (directory.isSymLink() ||
            directory.canonicalFilePath() != ownedProfilePath || !profile->remove())) {
            result->setText("Profile cleanup failed. Close Firefox and remove only this dedicated directory: " + ownedProfilePath);
            return false;
        }
        profile.reset();
        ownedProfilePath.clear();
    }
    profileState->setText("No dedicated browser profile. Normal browser settings were not changed.");
    updateControls();
    return true;
}

bool ProxyClients::clearSession() {
    timeout->stop();
    if (probe.state() != QProcess::NotRunning) {
        probe.kill();
        (void)probe.waitForFinished(2500);
    }
    session = {};
    configuration->setText("Start a listener to connect a browser or client.");
    commands->clear();
    result->setText("No active connection check.");
    const bool removed = removeProfile();
    updateControls();
    return removed;
}

void ProxyClients::updateControls() {
    open->setEnabled(session.port && browser.state() == QProcess::NotRunning);
    remove->setEnabled(bool(profile));
    testHttp->setEnabled(session.port && probe.state() == QProcess::NotRunning);
    testHttps->setEnabled(session.port && session.httpsOrigin && probe.state() == QProcess::NotRunning);
}

void ProxyClients::testConnection(bool https) {
    if (!session.port || (https && !session.httpsOrigin) || probe.state() != QProcess::NotRunning)
        return;
    QFile token(session.tokenFile);
    if (!token.open(QIODevice::ReadOnly) || token.size() > 66) {
        result->setText("Cannot read the session's private token file.");
        return;
    }
    const auto secret = token.readAll().trimmed();
    if (!QRegularExpression("^[0-9a-f]{64}$").match(QString::fromLatin1(secret)).hasMatch()) {
        result->setText("The private token file must contain the listener's 64-character token.");
        return;
    }
    const auto curl = QStandardPaths::findExecutable("curl");
    if (curl.isEmpty()) {
        result->setText("curl is unavailable. Install curl or use the external client instructions.");
        return;
    }
    checkingHttps = https;
    probeOutput.clear();
    result->setText("Testing through MAPP… (10-second timeout)");
    // -q must be first: ignore ~/.curlrc. Empty noproxy defeats environment bypass.
    // No redirects, retries, verbose output or response body are retained.
    QStringList args{"-q", "--config", "-", "--noproxy", "", "--proxy",
                     QString("http://127.0.0.1:%1").arg(session.port), "--proxy-basic",
                     "--max-time", "10", "--silent", "--output", QProcess::nullDevice(),
                     "--write-out", "%{http_code}", "--url", target(https)};
    if (https)
        args << "--cacert" << session.publicCa;
    probe.start(curl, args);
    probe.write(("proxy-user = " + quoted("mapp:" + QString::fromLatin1(secret)) + "\n").toUtf8());
    probe.closeWriteChannel();
    timeout->start(12000);
    updateControls();
}
} // namespace desktop
