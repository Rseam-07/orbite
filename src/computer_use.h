#pragma once

#include "common.h"

namespace orbite {

enum class DriverDaemon { Unconfirmed, Stopped, Reachable };

struct DriverTarget {
    QString program;
    QString endpoint;

    bool valid() const { return !program.isEmpty() && !endpoint.isEmpty(); }
    QStringList mcpArguments() const { return valid() ? QStringList{"mcp", "--socket", endpoint} : QStringList{}; }
};

struct DriverReport {
    DriverDaemon daemon = DriverDaemon::Unconfirmed;
    QString version;
    QString protocol;
    bool toolListComplete = false;
    int toolCount = 0;
    bool readOnlyPermissionCheck = false;
    QStringList missingTools;
    QJsonObject permissions;
    QString permissionSource;
    QStringList issues;
};

DriverTarget resolveDriverTarget(const QString &program);
DriverReport inspectDriver(const QString &driver);
void driverSelfTest(const QString &driver);
void driverAuthorize(const QString &driver);

}
