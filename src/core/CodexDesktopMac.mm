#include "core/IdeLauncher.hpp"

#include <QElapsedTimer>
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

std::optional<bool> IdeLauncher::closeCodexDesktop(QString &outError)
{
    @autoreleasepool {
        const auto apps = [NSRunningApplication runningApplicationsWithBundleIdentifier:codexBundleId];
        if (apps.count == 0) {
            return false;
        }
        for (NSRunningApplication *app in apps) {
            [app terminate];
        }
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 7000 && !QThread::currentThread()->isInterruptionRequested()) {
            bool running = false;
            for (NSRunningApplication *app in apps) {
                running |= !app.terminated;
            }
            if (!running) {
                return true;
            }
            QThread::msleep(100);
        }
        outError = QStringLiteral("Codex desktop is still open. Quit it to switch accounts.");
        return std::nullopt;
    }
}
