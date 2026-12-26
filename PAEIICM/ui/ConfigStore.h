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
    bool preserveJsonPolarity = false; // Invalid v2 settings must survive the first correction intact.
};
paf8::ControlConfig load(const QString &path, Migration *migration = nullptr);
void save(const QString &path, const paf8::ControlConfig &config);
} // namespace ConfigStore
