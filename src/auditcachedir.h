#pragma once

// ANTS-6299 — the per-project audit cache folder's name, in one place.
// Header-only and Qt6::Core-only, so every user can include it without a
// new link dependency or a widget include (AuditEngine allows Qt6::Core
// only, and BuildCache / TestResCache do not link ants_audit_lib).

#include <QString>

namespace AuditCacheDir {

// The folder's name, relative to the project root.
inline constexpr char kName[] = ".audit_cache";

// `<projectRoot>/.audit_cache`. No empty-root check: a caller that must
// refuse an empty root does so itself.
inline QString path(const QString &projectRoot) {
    return projectRoot + QLatin1Char('/') + QLatin1String(kName);
}

}  // namespace AuditCacheDir
