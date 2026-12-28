#pragma once
#include "VersionInfo.h"
#include <QString>
#include <QStringView>

inline QString formatAppWindowTitle(QStringView version = QStringLiteral(PAEIICM_VERSION_STRING),
                                    QStringView gitSha = QStringLiteral(PAEIICM_GIT_SHA),
                                    bool trackedDirty = PAEIICM_TRACKED_DIRTY)
{
    const QStringView sha = gitSha.trimmed();
    const QString shortSha = sha.isEmpty() ? QStringLiteral("unknown") : sha.left(7).toString();
    return QStringLiteral("PAEIICM v%1 (%2%3) · 光声内窥控制模块")
        .arg(version.toString(), shortSha, trackedDirty ? QStringLiteral("-dirty") : QString());
}

inline QString formatVersionSummary()
{
    const QString sha = QStringLiteral(PAEIICM_GIT_SHA).trimmed();
    const QString shortSha = sha.isEmpty() ? QStringLiteral("unknown") : sha.left(7);
    return QStringLiteral("PAEIICM v%1 (git=%2%3, firmware=%4, exe=%5.exe)")
        .arg(QStringLiteral(PAEIICM_VERSION_STRING), shortSha,
             PAEIICM_TRACKED_DIRTY ? QStringLiteral("-dirty") : QString(),
             QStringLiteral(PAEIICM_FIRMWARE_TARGET), QStringLiteral(PAEIICM_OUTPUT_NAME));
}
