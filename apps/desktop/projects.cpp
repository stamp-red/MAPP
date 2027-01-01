#include "project_tabs.hpp"
#include "proxy_page.hpp"
#include "workspace.hpp"
#include <QApplication>
#include <QCloseEvent>
#include <QFileInfo>
#include <QInputDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTemporaryFile>
#include <QTimer>
#include <memory>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#endif

namespace desktop {
namespace {
using Project = mapp::Project;

std::filesystem::path localPath(const QString& name) {
    return QFileInfo(name).filesystemAbsoluteFilePath();
}

#ifdef _WIN32
// The proxy refuses a project with inherited or shared Windows access. Secure
// the new temporary file before its SQLite contents are initialized or renamed.
bool protectNewProjectFile(const std::filesystem::path& file) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD size = 0;
    (void)GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> identity(size);
    const bool identified = size >= sizeof(TOKEN_USER) &&
        GetTokenInformation(token, TokenUser, identity.data(), size, &size) != 0;
    CloseHandle(token);
    if (!identified)
        return false;
    const auto* user = reinterpret_cast<const TOKEN_USER*>(identity.data());
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = GENERIC_ALL;
    entry.grfAccessMode = SET_ACCESS;
    entry.grfInheritance = NO_INHERITANCE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = TRUSTEE_IS_USER;
    entry.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user->User.Sid);
    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &entry, nullptr, &acl) != ERROR_SUCCESS || !acl)
        return false;
    auto name = file.wstring();
    const auto applied = SetNamedSecurityInfoW(
        name.data(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
            PROTECTED_DACL_SECURITY_INFORMATION,
        user->User.Sid, nullptr, acl, nullptr);
    LocalFree(acl);
    if (applied != ERROR_SUCCESS)
        return false;

    PSID owner = nullptr;
    PACL actual = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                              &owner, nullptr, &actual, nullptr, &raw) != ERROR_SUCCESS)
        return false;
    std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw, LocalFree);
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    void* ace = nullptr;
    if (!raw || !owner || !EqualSid(owner, user->User.Sid) || !actual ||
        actual->AceCount != 1 ||
        !GetSecurityDescriptorControl(raw, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0 || !GetAce(actual, 0, &ace))
        return false;
    const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(ace);
    return allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
           (allowed->Mask & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL)) != 0 &&
           EqualSid(reinterpret_cast<PSID>(const_cast<DWORD*>(&allowed->SidStart)),
                    user->User.Sid);
}
#endif

mapp::Revision latest(const Project& file) {
    return file.latest().value_or(mapp::Revision{file.id(), 0});
}

Snapshot read(const Project& file, const mapp::Revision& key) {
    return key.number ? file.load(key) : Snapshot{};
}
} // namespace

QString Workspace::context() const {
    if (!project)
        return "Local session";
    return (project->read_only() ? "Read-only project " : "Project ") +
           QString::fromStdString(project->id()).left(10);
}

void Workspace::chooseProject(bool create) {
    const bool stoppedImport = largeInFlight;
    cancelLarge();
    const auto ticket = generation;
    // Do not add project paths to a persistent recent-files list.
    const auto path = QInputDialog::getText(this, create ? "Create project" : "Open project",
                                            create ? "New local file path (existing files are kept)"
                                                   : "Existing local MAPP file path");
    activateWindow();
    if (ticket != generation)
        return;
    if (path.isEmpty()) {
        statusBar()->showMessage(stoppedImport
                                     ? "Project selection cancelled; pending Large import stopped."
                                     : "Project selection cancelled.");
        return;
    }
    if (create)
        createProject(path);
    else
        openProject(path);
}

bool Workspace::createProject(const QString& path) {
    cancelLarge();
    if (path.isEmpty())
        return false;
    if (proxyPage && !proxyPage->shutdownForProjectChange())
        return false;
    // Initialize privately next to the destination. rename refuses an existing target.
    QTemporaryFile temp(QFileInfo(path).absolutePath() + "/.mapp-XXXXXX");
    if (temp.open()) {
        temp.close();
#ifdef _WIN32
        if (!protectNewProjectFile(localPath(temp.fileName()))) {
            statusBar()->showMessage("Cannot create a private project file in this folder.");
            return false;
        }
#endif
        try {
            {
                Project initialized(localPath(temp.fileName()));
            }
            if (temp.rename(path)) {
                temp.setAutoRemove(false);
                return openProject(path);
            }
        } catch (const mapp::ProjectError&) {
        }
    }
    statusBar()->showMessage("Cannot create project. Choose a new name in a writable folder.");
    return false;
}

bool Workspace::openProject(const QString& path) {
    cancelLarge();
    if (!QFileInfo(path).isFile()) {
        statusBar()->showMessage("Project file missing. Check the path or use Create project.");
        return false;
    }
    if (proxyPage && !proxyPage->shutdownForProjectChange())
        return false;
    try {
        const auto candidate = localPath(path);
        auto open = [&](Project::Open mode) {
            std::vector<std::string> active;
            for (auto* widget : QApplication::topLevelWidgets()) {
                auto* owner = dynamic_cast<Workspace*>(widget);
                if (!owner || !owner->project)
                    continue;
                std::error_code error;
                if (std::filesystem::equivalent(candidate, owner->projectPath, error)) {
                    if (owner == this)
                        throw mapp::ProjectInUse{};
                    // A second view of this file is safe. Copies with this ID still conflict.
                    if (mode == Project::Open::read_only || owner->project->read_only())
                        continue;
                }
                active.push_back(owner->project->id());
            }
            return std::make_unique<Project>(candidate, mode, active);
        };
        std::unique_ptr<Project> file;
        try {
            file = open(Project::Open::existing);
        } catch (const mapp::ProjectWriterBusy&) {
            const auto ticket = generation;
            QMessageBox prompt(QMessageBox::Information, "Project in use",
                               "Another writer has this project open. Inspect committed "
                               "revisions and notes without saving changes?",
                               QMessageBox::Cancel, this);
            prompt.setInformativeText("To edit, close the writer and reopen the project. "
                                      "After an interruption the operating system releases the "
                                      "lock. Leave recovery files in place.");
            auto* inspect = prompt.addButton("Open read-only", QMessageBox::AcceptRole);
            prompt.setDefaultButton(QMessageBox::Cancel);
            prompt.exec();
            activateWindow();
            if (ticket != generation || prompt.clickedButton() != inspect)
                return false;
            file = open(Project::Open::read_only);
        }
        auto key = latest(*file);
        auto snapshot = read(*file, key);
        const bool saved = !project || projectTabs->save();
        projectPath = candidate;
        project = std::move(file);
        projectTabs->open(std::move(snapshot), key);
        if (!saved)
            statusBar()->showMessage("Could not save the previous project's workspace.");
        return true;
    } catch (const mapp::ProjectInUse&) {
        statusBar()->showMessage("This project is already open. Close it before opening a copy.");
        return false;
    } catch (const mapp::ProjectError&) {
        statusBar()->showMessage(
            "Cannot open project. Choose a readable, supported MAPP database.");
        return false;
    }
}

void Workspace::restore(Snapshot snapshot, const mapp::Revision& revision) {
    showSource(std::move(snapshot), revision,
               revision.number ? QString("Committed r%1").arg(revision.number)
                               : QString("Empty project"),
               true); // Keep the selected workspace while handing off the project.
    if (project->read_only())
        statusBar()->showMessage("Read-only. Use Recover last commit to refresh this view.");
    else if (!revision.number)
        statusBar()->showMessage(
            "Open a fictional text pair, then use Project → Commit text pair.");
}

void Workspace::commitPair() {
    if (!project || !draft) {
        statusBar()->showMessage(
            "Open a project first, then open two fictional texts or the delivery example.");
        return;
    }
    auto ticket = generation;
    auto answer = QMessageBox::question(
        this, "Commit text pair",
        context() + "\nStore both full fictional texts, including filtered rows, in clear text? "
                    "Approve only content you have reviewed.",
        QMessageBox::Save | QMessageBox::Cancel, QMessageBox::Cancel);
    activateWindow();
    if (ticket != generation || answer != QMessageBox::Save)
        return;
    try {
        auto pair = rows.snapshot();
        pair.policy = "desktop-pair-v1";
        if (auto key = project->save(pair))
            projectTabs->replace(std::move(pair), *key);
    } catch (const mapp::ProjectError&) {
        statusBar()->showMessage("Commit failed. Check access and free space before retrying.");
    }
}

void Workspace::recoverProject() {
    if (!project) {
        statusBar()->showMessage("Open a project to recover its last commit.");
        return;
    }
    cancelLarge();
    const auto ticket = generation;
    const auto revision = rows.revision();
    QTimer::singleShot(0, this, [this, ticket, revision] {
        if (!project || generation != ticket || rows.revision() != revision)
            return;
        try {
            auto key = latest(*project);
            projectTabs->replace(read(*project, key), key);
        } catch (const mapp::ProjectError&) {
            statusBar()->showMessage("Cannot recover. Check the database and retry.");
        }
    });
}

void Workspace::closeProject() {
    cancelLarge();
    if (proxyPage && !proxyPage->shutdownForProjectChange())
        return;
    if (!project) {
        statusBar()->showMessage("No project is open in this window.");
        return;
    }
    const bool saved = projectTabs->save();
    project.reset();
    projectPath.clear();
    setWindowTitle("MAPP   /   Comparison workspace");
    showSource({}, {"", 0}, "Local workspace", true);
    statusBar()->showMessage(saved ? "Project closed. Use Open project to recover its last commit."
                                   : "Project closed. Could not save the workspace layout.");
}

void Workspace::closeEvent(QCloseEvent* event) {
    cancelLarge();
    if (proxyPage && !proxyPage->shutdownForProjectChange()) {
        event->ignore();
        return;
    }
    if (project)
        closeProject();
    QMainWindow::closeEvent(event);
}
} // namespace desktop
