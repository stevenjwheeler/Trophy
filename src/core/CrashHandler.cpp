/*
 * Trophy - Game recording and clipping
 * Copyright (C) 2026
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "CrashHandler.h"

#include <QByteArray>
#include <QCoreApplication>

#include <fcntl.h>
#include <unistd.h>

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <ctime>

namespace TrophyBackend {

namespace {

int g_logFd = -1;
char g_version[64] = "unknown";
volatile sig_atomic_t g_inHandler = 0;

// The handler runs in signal context, where locks may be held by the
// interrupted code. Only async-signal-safe operations are used there:
// write(2), time(2), raise(2), and plain integer arithmetic on stack
// buffers. No allocation, no stdio, no localtime/strftime (timezone locks),
// and no backtrace() (not guaranteed signal-safe); symbolisation is left
// to the core dump the re-raised signal produces.
void writeAll(const char *data, size_t size) {
    while (size > 0 && g_logFd >= 0) {
        const ssize_t written = ::write(g_logFd, data, size);
        if (written <= 0)
            break;
        data += written;
        size -= static_cast<size_t>(written);
    }
}

void writeCString(const char *text) {
    size_t length = 0;
    while (text[length] != '\0')
        ++length;
    writeAll(text, length);
}

// Decimal conversion into a stack buffer; the handler never allocates.
void writeUnsigned(uint64_t value) {
    char buffer[20];
    int count = 0;
    do {
        buffer[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value > 0);
    while (count > 0)
        writeAll(&buffer[--count], 1);
}

void writePadded(uint64_t value, int width) {
    char buffer[20];
    int count = 0;
    for (int i = 0; i < width; ++i) {
        buffer[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    }
    while (count > 0)
        writeAll(&buffer[--count], 1);
}

void writeHexAddress(const void *address) {
    writeCString("0x");
    uint64_t value = reinterpret_cast<uint64_t>(address);
    if (value == 0) {
        writeCString("0");
        return;
    }
    char buffer[16];
    int count = 0;
    while (value > 0) {
        const unsigned digit = static_cast<unsigned>(value & 0xf);
        buffer[count++] = static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
        value >>= 4;
    }
    while (count > 0)
        writeAll(&buffer[--count], 1);
}

// UTC "YYYY-MM-DD HH:MM:SS" from time(2) by pure arithmetic (civil-from-days
// algorithm), avoiding gmtime_r/strftime and their timezone state.
void writeTimestampUtc() {
    const int64_t now = static_cast<int64_t>(::time(nullptr));
    const int64_t days = now >= 0 ? now / 86400 : -((-now + 86399) / 86400);
    const int64_t secsOfDay = now - days * 86400;

    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const uint64_t doe = static_cast<uint64_t>(z - era * 146097);
    const uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t yearBase = static_cast<int64_t>(yoe) + era * 400;
    const uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const uint64_t mp = (5 * doy + 2) / 153;
    const uint64_t day = doy - (153 * mp + 2) / 5 + 1;
    const uint64_t month = mp < 10 ? mp + 3 : mp - 9;
    const int64_t year = yearBase + (month <= 2 ? 1 : 0);

    if (year >= 0 && year <= 9999)
        writePadded(static_cast<uint64_t>(year), 4);
    else
        writeUnsigned(static_cast<uint64_t>(year < 0 ? -year : year));
    writeCString("-");
    writePadded(month, 2);
    writeCString("-");
    writePadded(day, 2);
    writeCString(" ");
    writePadded(static_cast<uint64_t>(secsOfDay / 3600), 2);
    writeCString(":");
    writePadded(static_cast<uint64_t>(secsOfDay % 3600 / 60), 2);
    writeCString(":");
    writePadded(static_cast<uint64_t>(secsOfDay % 60), 2);
    writeCString(" UTC");
}

const char *signalNameC(int signalNumber) {
    switch (signalNumber) {
    case SIGSEGV:
        return "SIGSEGV";
    case SIGBUS:
        return "SIGBUS";
    case SIGILL:
        return "SIGILL";
    case SIGFPE:
        return "SIGFPE";
    case SIGABRT:
        return "SIGABRT";
    case SIGTRAP:
        return "SIGTRAP";
    default:
        return "signal";
    }
}

void restoreAndReraise(int signalNumber) {
    ::signal(signalNumber, SIG_DFL);
    ::raise(signalNumber);
}

void crashHandler(int signalNumber, siginfo_t *info, void *) {
    if (g_inHandler) {
        // Recursive fault (e.g. inside the logger): get out immediately.
        restoreAndReraise(signalNumber);
        return;
    }
    g_inHandler = 1;

    writeCString("\n[CRASH] ");
    writeCString(signalNameC(signalNumber));
    writeCString(" (");
    writeUnsigned(static_cast<uint64_t>(signalNumber));
    writeCString(") at address ");
    writeHexAddress(info != nullptr ? info->si_addr : nullptr);
    writeCString(" | version ");
    writeCString(g_version);
    writeCString(" | ");
    writeTimestampUtc();
    writeCString("\n");
    writeCString("[CRASH] re-raising with the default handler "
                 "(see 'coredumpctl info trophy' for a core dump)\n");

    restoreAndReraise(signalNumber);
}

void terminateHandler() {
    if (g_inHandler) {
        restoreAndReraise(SIGABRT);
        return;
    }
    g_inHandler = 1;
    writeCString("\n[CRASH] std::terminate called "
                 "(uncaught exception or forced termination)\n");
    writeCString("[CRASH] aborting\n");
    restoreAndReraise(SIGABRT);
    ::_exit(134);
}

} // namespace

QString describeSignal(int signalNumber) {
    switch (signalNumber) {
    case SIGSEGV:
        return QStringLiteral("SIGSEGV");
    case SIGBUS:
        return QStringLiteral("SIGBUS");
    case SIGILL:
        return QStringLiteral("SIGILL");
    case SIGFPE:
        return QStringLiteral("SIGFPE");
    case SIGABRT:
        return QStringLiteral("SIGABRT");
    case SIGTRAP:
        return QStringLiteral("SIGTRAP");
    default:
        return QStringLiteral("signal %1").arg(signalNumber);
    }
}

void installCrashHandlerForFd(int fd, const char *version) {
    if (fd < 0 || g_logFd >= 0)
        return;
    g_logFd = fd;
    std::snprintf(g_version, sizeof(g_version), "%s", version != nullptr ? version : "unknown");

    // A stack-overflow SIGSEGV cannot run on the exhausted stack.
    static char altStack[64 * 1024];
    stack_t stack{};
    stack.ss_sp = altStack;
    stack.ss_size = sizeof(altStack);
    ::sigaltstack(&stack, nullptr);

    struct sigaction action {};
    action.sa_sigaction = crashHandler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    ::sigemptyset(&action.sa_mask);
    for (const int signalNumber : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        ::sigaction(signalNumber, &action, nullptr);

    std::set_terminate(terminateHandler);
}

void installCrashHandler(const QString &logPath) {
    if (g_logFd >= 0)
        return;
    const int fd =
        ::open(logPath.toUtf8().constData(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0)
        return;
    const QByteArray version = QCoreApplication::applicationVersion().toUtf8();
    installCrashHandlerForFd(fd, version.constData());
}

} // namespace TrophyBackend
