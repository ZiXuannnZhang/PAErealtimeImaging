#pragma once
#include "FpgaConfig.h"
#include <QString>

namespace ConfigStore
{
struct Migration
{
    QString warning;
    bool requiresConfirm = false;
    bool backupFailed = false;
};
paf8::ControlConfig load(const QString &path, Migration *migration = nullptr);
void save(const QString &path, const paf8::ControlConfig &config);
} // namespace ConfigStore
