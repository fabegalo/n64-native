#pragma once

#include <QString>

namespace nl {
// Resolve a verified cartridge locally. Only catalog keys may leave the machine.
QString cover_key(const QString& path, const QString& sha256);
} // namespace nl
