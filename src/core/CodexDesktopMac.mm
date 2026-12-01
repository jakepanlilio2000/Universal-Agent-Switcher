#include "core/IdeLauncher.hpp"

#include <QFileInfo>
#include <QStandardPaths>
#include <QThread>
#import <AppKit/AppKit.h>

namespace {
NSString *const codexBundleId = @"com.openai.codex";
}

QString IdeLauncher::findCodexDesktopExecutable()
{
    @autoreleasepool {
        NSURL *url = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:codexBundleId];
        NSBundle *bundle = url ? [NSBundle bundleWithURL:url] : nil;
        const auto path = QString::fromNSString(bundle.executablePath);
        if (QFileInfo(path).isExecutable()) {
            return path;
        }
    }
    return QStandardPaths::findExecutable(QStringLiteral("chatgpt-desktop"));
}

std::optional<bool> IdeLauncher::closeCodexDesktop(QString &outError, bool force)
{
    @autoreleasepool {
        const auto apps = [NSRunningApplication runningApplicationsWithBundleIdentifier:codexBundleId];
        if (apps.count == 0) {
            return false;
        }
        for (NSRunningApplication *app in apps) {
            [app terminate];
        }
        const auto running = [&] {
            for (NSRunningApplication *app in apps) {
                if (!app.terminated) {
                    return true;
                }
            }
            return false;
        };
        if (waitForCodexDesktopExit(running, 7000)) {
            return true;
        }
        if (force && !QThread::currentThread()->isInterruptionRequested()) {
            for (NSRunningApplication *app in apps) {
                if (!app.terminated) {
                    [app forceTerminate];
                }
            }
            if (waitForCodexDesktopExit(running, 3000)) {
                return true;
            }
            outError = QStringLiteral("Could not force quit Codex desktop. Your current sign-in was kept.");
            return std::nullopt;
        }
        outError = QStringLiteral("Codex desktop is still open. Quit it to switch accounts.");
        return std::nullopt;
    }
}
