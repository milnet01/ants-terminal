# ANTS-1150 — UI / chrome state persistence (Phase 1)

**Status:** shipped 0.7.76 (2026-05-02), Phase 1 only. Phase 2 (§ Out of scope) is not built.
**Kind:** implement (new persistence keys + load/save hooks; no.

- **Source:** user-2026-05-01 ("Everything that makes sense to
  persist across sessions, please make that persist.")
- **Lanes:** Config, SettingsDialog, RoadmapDialog, AuditDialog
  behavioural change to the underlying dialog logic)
- **Out of scope (Phase 2):** RoadmapDialog splitter position,
  AuditDialog filter-bar splitter, RoadmapDialog search-box content
  + per-tab terminal search-bar content + last-search direction,
  AuditDialog last-selected finding, AuditDialog confidence-sort
  toggle, AuditDialog recent-only / recent-lines-only toggles,
  SettingsDialog last-active sub-state inside any tab,
  CommandPalette recent-actions cache. Splitters are deferred
  because they require base64 `saveState` and `restoreState` (both not built) blobs
  (cheap, but adds JSON shape) and the user signed off on the
  "obvious-yes" Phase 1 only.

## Problem

Today's restart UX has uneven state retention. Some bits stick
(window geometry, theme, opacity, tab session content, tab order,
RoadmapDialog window geometry, repo-visibility cache, latest known
remote version) — see `Config::*Geometry`, `SessionManager::*`,
the existing `roadmap_dialog_geometry` key. Other equally-frequent
choices reset on every launch:

1. **SettingsDialog tab.** Open Settings, click Appearance, tweak,
   close. Re-open Settings — back to General. The tab choice is
   throwaway state that the user re-makes every visit.

2. **RoadmapDialog active preset.** User switches to "Current" or
   "Next" (per their typical workflow), closes the dialog. Next
   open — back to "Full roadmap" by default
   (`roadmapdialog.cpp:1025`: `applyPreset(Preset::Full)`).

3. **RoadmapDialog Kind facets.** Per ANTS-1106 spec the Kind-facet
   checkbox set was explicitly chosen to reset on each open. User
   ask 2026-05-01 reverses that decision — power users who slice
   the roadmap by `audit-fix` or `fix` want the slice to survive
   a restart.

4. **RoadmapDialog 5 status-emoji checkboxes** (Done / Planned /
   In progress / Considered / Currently being tackled). For named
   presets these are derived from the preset; for Custom they're
   user-tuned. Today: lost on close.

5. **AuditDialog severity-filter chips** (BLK / CRT / MAJ / MIN /
   INF). The user toggled MIN + INF off because they were drowning
   in noise. Re-open the dialog after a re-run — all five back on.
   Has to be re-toggled every audit session.

6. **AuditDialog "Show new since baseline" toggle.** Once a user
   has saved a baseline, this is the most common review mode.
   Resets to off on every re-open.

## Discovery during exploration (deviations from the meta-bullet's
candidate list)

The 2026-05-01 meta-bullet listed **AuditDialog "Source-filter
chips"** as a Phase 1 candidate. There is no source-filter chip
group in `auditdialog.cpp` — actual filter widgets are: text
filter (`m_filterInput`), severity pills (`m_sevPills`),
confidence-sort toggle (`m_confidenceSortBtn`), show-new-only
toggle (`m_newOnlyBtn`), recent-only / recent-lines-only toggles.
Dropped from Phase 1; substitution candidates (confidence-sort,
recent-only, recent-lines-only) deferred to Phase 2 to keep this
release tight.

The meta-bullet also listed **active terminal tab index across
launch** as a candidate. `SessionManager::saveTabOrder(tabIds,
activeIndex)` (`sessionmanager.cpp:471`) already persists the
active index when `session_persistence` is enabled; when it is
not, only the default empty tab exists at next launch and the
question is moot. Already-shipped — dropped from Phase 1.

Net Phase 1 cohort = **6 items**, listed in the Fix section
below.

## Fix

### Cohort

1. **SettingsDialog last-active tab** — `settings_dialog_last_tab`
   (int; tab index 0..8). Restored on dialog ctor after
   `loadSettings()`; saved on `m_tabs->currentChanged(int)`
   signal.
2. **RoadmapDialog active preset** — `roadmap_active_preset`
   (string; one of `"full"`, `"history"`, `"current"`, `"next"`,
   `"far_future"`, `"custom"`). Restored at end of ctor (replaces
   the unconditional `applyPreset(Preset::Full)` at
   `roadmapdialog.cpp:1025`); saved inside `applyPreset(Preset)`
   for named-preset transitions and inside `onCheckboxToggled()`
   when the preset flips to Custom.
3. **RoadmapDialog Kind facet checkbox set** —
   `roadmap_kind_filters` (array of strings; values from the
   `KindEntry` table at `roadmapdialog.cpp:846` — `"implement"`,
   `"fix"`, `"audit-fix"`, `"review-fix"`, `"doc"`, `"doc-fix"`,
   `"refactor"`, `"test"`, `"chore"`, `"release"`, `"research"`,
   `"ux"`). Restored in ctor before `applyPreset` (so the kind
   checkboxes reflect the persisted set when the dialog first
   paints); saved in the per-checkbox lambda alongside
   `m_kindFilter.insert` and `m_kindFilter.remove` (`roadmapdialog.cpp`).
4. **RoadmapDialog 5 status-emoji checkboxes** —
   `roadmap_status_filters` (object: `{ "done": bool, "planned":
   bool, "in_progress": bool, "considered": bool, "current":
   bool }`). Restored in ctor (silent — wrap in
   `m_suppressCheckboxSignal = true` to avoid bouncing into
   `onCheckboxToggled` during restore); saved in
   `onCheckboxToggled()` after the divergence-from-named-preset
   check fires.
5. **AuditDialog severity-filter chips** — `audit_severity_filters`
   (object: `{ "blocker": bool, "critical": bool, "major": bool,
   "minor": bool, "info": bool }`). Keys match
   `Severity::Blocker..Info` enum names lowercased. Restored when
   the filter bar is built (`auditdialog.cpp:3442`-`3462`) — pill
   `setChecked()` reads the persisted bool; saved in the
   per-pill `toggled` lambda alongside the existing
   `m_activeSeverities.insert` and `m_activeSeverities.remove`.
6. **AuditDialog show-new-only toggle** — `audit_show_new_only`
   (bool). Restored when `m_newOnlyBtn` is built
   (`auditdialog.cpp:3232`-`3243`) — `setChecked()` reads the
   persisted bool, gated on `m_hasBaseline` (no point restoring
   to checked when there is no baseline); saved in the existing
   `m_newOnlyBtn` `toggled` lambda alongside `m_showNewOnly = on`.

### Config plumbing

Six new public getters and six new setters on `Config`. All
follow the established `storeIfChanged` + `save()` short-circuit
pattern from `Config::setTheme` etc. Sample shape:

```cpp
// config.h
int settingsDialogLastTab() const;
void setSettingsDialogLastTab(int index);

QString roadmapActivePreset() const;
void setRoadmapActivePreset(const QString &name);

QStringList roadmapKindFilters() const;
void setRoadmapKindFilters(const QStringList &kinds);

QJsonObject roadmapStatusFilters() const;
void setRoadmapStatusFilters(const QJsonObject &filters);

QJsonObject auditSeverityFilters() const;
void setAuditSeverityFilters(const QJsonObject &filters);

bool auditShowNewOnly() const;
void setAuditShowNewOnly(bool enabled);
```

Defaults on first read (no persisted key yet):

| Key | Default |
|---|---|
| `settings_dialog_last_tab` | `0` (General) |
| `roadmap_active_preset` | `"full"` |
| `roadmap_kind_filters` | `[]` (empty — show all kinds, matches today's "Kind filter resets on each open" behaviour for users who never tune it) |
| `roadmap_status_filters` | `{}` (empty object → falls through to per-preset default in `applyPreset`, matches today's first-launch behaviour) |
| `audit_severity_filters` | `{}` (empty → all five severities on, matches the `m_activeSeverities = {0,1,2,3,4}` default at `auditdialog.h:467`) |
| `audit_show_new_only` | `false` |

Validation in getters:
- `settingsDialogLastTab()` — clamps the read int to
  `[0, max-tab-index]` *at the call site* (the dialog ctor),
  not in the getter, because `Config` doesn't know how many
  tabs SettingsDialog has. Mirrors the
  `restoreSessions:3308` clamp pattern.
- `roadmapActivePreset()` — returns `"full"` if the persisted
  string is not in the known set. RoadmapDialog ctor then maps
  string → enum; unknown string → `Preset::Full`.
- `roadmapKindFilters()` — silently drops persisted strings that
  aren't in the known kind set (defends against a user editing
  config.json by hand and a stale value lingering after a
  KindEntry rename).
- `roadmapStatusFilters()` — returns whatever object is stored
  (empty → caller falls back to preset-derived defaults).
- `auditSeverityFilters()` — same shape; empty object means
  "all on."
- `auditShowNewOnly()` — defaults to `false`.

### Save / load wiring per dialog

**SettingsDialog** (`settingsdialog.cpp`):
- After `loadSettings()` at line 86: read `m_config->settingsDialogLastTab()`,
  clamp to `[0, m_tabs->count()-1]`, call `m_tabs->setCurrentIndex(clamped)`
  **wrapped in `QSignalBlocker block(m_tabs);`** so the restore
  doesn't write back through the just-installed `currentChanged`
  handler. Without the blocker, the restore writes the clamped
  value back to disk on every open — usually harmless but racy
  if two windows clamp to different limits (older window with 9
  tabs persists 5, newer window with 4 tabs reads 5 → clamps to 3
  → writes 3 → older window's later open reads 3 instead of 5).
- Add `connect(m_tabs, &QTabWidget::currentChanged, this,
  [this](int idx) { if (m_config) m_config->setSettingsDialogLastTab(idx); });`
  before the existing connects in the ctor.

**RoadmapDialog** (`roadmapdialog.cpp`):

**Order matters.** The ctor restore runs BEFORE the existing
`applyPreset(Preset::Full)` at line 1025. CRITICAL: restoring
status checkboxes silently and then calling `applyPreset(Full)`
would have applyPreset's mask-application block at line 1072-1085
overwrite every just-restored checkbox with the named-preset's
canonical mask — net effect, persisted status filters only matter
when the persisted preset is Custom. Sequence:

1. Restore Kind filter set (always — Kind is preset-orthogonal).
2. Determine persisted preset string → enum.
3. **Only if persisted == Custom**, restore status checkboxes
   silently. For named presets, applyPreset will write the
   canonical mask anyway, so the restore is dead code.
4. **Custom + empty status filters edge case:** if the persisted
   preset is `"custom"` AND `roadmap_status_filters` is empty/
   missing (e.g. hand-edited config, or ANTS-1106 spec migration),
   fall back to `Preset::Full` to avoid an empty-render dead-end.

**Two write sites for `m_activePreset`** — `applyPreset` (named-
preset path) and `onCheckboxToggled` (Custom-fallback path at
line 1119-1127). Both must persist or restore will silently regress
on every Custom-via-divergence flip. Spec uses a private helper
`persistActivePreset(Preset)` shared by both sites and a `switch`
statement (compiler-checked enum coverage; mirrors `filterFor` at
line 267-284) instead of a name array indexed by `int(Preset)` —
inserting a new Preset value before Custom would silently shift
indices.

**Lift the KindEntry table to file scope** so the build loop at
line 846 and the new restore loop both iterate the same table —
no name-prefix `findChildren` walk, no startsWith string magic,
no implicit naming-convention coupling. Cache the QCheckBox
pointers in a `QHash<QString, QCheckBox *> m_kindCheckboxes`
member during build for O(1) lookup during restore and for the
existing toggled-lambda reuse.

Replace the unconditional `applyPreset(Preset::Full)` at line
1025 with:

```cpp
// (1) Restore Kind filter set — always.
if (m_config) {
    const QStringList persistedKinds = m_config->roadmapKindFilters();
    m_kindFilter = QSet<QString>(persistedKinds.begin(), persistedKinds.end());
    for (auto it = m_kindCheckboxes.constBegin();
              it != m_kindCheckboxes.constEnd(); ++it) {
        QSignalBlocker block(it.value());
        it.value()->setChecked(m_kindFilter.contains(it.key()));
    }
    // Belt-and-suspenders: clear the rendered-html cache so the
    // first rebuild after restore re-renders with the restored
    // filter, even if a watcher fire raced ahead.
    if (m_lastHtml) m_lastHtml->clear();
}

// (2) Determine persisted preset.
Preset persisted = Preset::Full;
if (m_config) {
    const QString name = m_config->roadmapActivePreset();
    if      (name == "history")    persisted = Preset::History;
    else if (name == "current")    persisted = Preset::Current;
    else if (name == "next")       persisted = Preset::Next;
    else if (name == "far_future") persisted = Preset::FarFuture;
    else if (name == "custom")     persisted = Preset::Custom;
    // Unknown string → Preset::Full default.
}

// (3) For Custom only: restore status-checkbox mask silently.
//     For named presets: applyPreset writes the canonical mask;
//     the persisted status filter never applies.
if (persisted == Preset::Custom && m_config) {
    const QJsonObject sf = m_config->roadmapStatusFilters();
    if (sf.isEmpty()) {
        // Custom + empty mask = empty render dead-end. Fall back
        // to Full instead of leaving every checkbox off. Same
        // UX as today's first-launch behaviour.
        persisted = Preset::Full;
    } else {
        m_suppressCheckboxSignal = true;
        if (m_filterDone)        m_filterDone->setChecked(sf.value("done").toBool(true));
        if (m_filterPlanned)     m_filterPlanned->setChecked(sf.value("planned").toBool(true));
        if (m_filterInProgress)  m_filterInProgress->setChecked(sf.value("in_progress").toBool(true));
        if (m_filterConsidered)  m_filterConsidered->setChecked(sf.value("considered").toBool(true));
        if (m_filterCurrent)     m_filterCurrent->setChecked(sf.value("current").toBool(true));
        m_suppressCheckboxSignal = false;
    }
}

// (4) Apply the persisted preset (fires rebuild).
applyPreset(persisted);
```

Inside the per-Kind-checkbox lambda at line 865, after
`m_kindFilter.insert/remove` and before `rebuild()`:

```cpp
if (m_config) {
    m_config->setRoadmapKindFilters(
        QStringList(m_kindFilter.begin(), m_kindFilter.end()));
}
```

The setter sorts internally — no call-site `.sort()` needed.
Centralizing the sort in `Config::setRoadmapKindFilters` rather
than at every caller means future call sites (e.g. a
"Reset Kind filters" button) can't accidentally write an unsorted
list and break diffability. Every `setRoadmapKindFilters` write
produces the same byte-stream for a given set membership.

Inside `onCheckboxToggled()` at line 1119-1127, after `m_activePreset = p`:

```cpp
persistActivePreset(p);
if (m_config) {
    QJsonObject sf;
    sf["done"]        = m_filterDone        && m_filterDone->isChecked();
    sf["planned"]     = m_filterPlanned     && m_filterPlanned->isChecked();
    sf["in_progress"] = m_filterInProgress  && m_filterInProgress->isChecked();
    sf["considered"] = m_filterConsidered   && m_filterConsidered->isChecked();
    sf["current"]    = m_filterCurrent      && m_filterCurrent->isChecked();
    m_config->setRoadmapStatusFilters(sf);
}
```

Inside `applyPreset(Preset p)` at line 1042 (named-preset branch
at line 1066, AND inside the Custom early-return at line 1052),
after `m_activePreset = p`:

```cpp
persistActivePreset(p);
```

The shared helper:

```cpp
void RoadmapDialog::persistActivePreset(Preset p) {
    if (!m_config) return;
    const char *name = nullptr;
    switch (p) {
        case Preset::Full:      name = "full"; break;
        case Preset::History:   name = "history"; break;
        case Preset::Current:   name = "current"; break;
        case Preset::Next:      name = "next"; break;
        case Preset::FarFuture: name = "far_future"; break;
        case Preset::Custom:    name = "custom"; break;
    }
    if (name) m_config->setRoadmapActivePreset(QString::fromLatin1(name));
}
```

Compiler `-Wswitch-enum` catches future Preset additions.

**AuditDialog** (`auditdialog.cpp`, `auditdialog.h`):
- Extend ctor signature to take `Config *config` as a required
  third arg (no default — single call site at
  `mainwindow.cpp:1351` always has `&m_config` available; default-
  nullptr would be over-engineering for a hypothetical future
  test path that doesn't exist today). Store as `m_config`.
  Update the `mainwindow.cpp:1351` call site to pass `&m_config`.
- After the severity-pills construction loop at
  `auditdialog.cpp:3442`-`3462`, restore the persisted set:
  ```cpp
  if (m_config) {
      const QJsonObject sf = m_config->auditSeverityFilters();
      if (!sf.isEmpty()) {
          // Map: kSevs[i].sev → JSON key.
          static const char *sevKeys[] = {
              "blocker", "critical", "major", "minor", "info"
          };
          for (int i = 0; i < int(sizeof(kSevs)/sizeof(kSevs[0])); ++i) {
              const bool on = sf.value(QString::fromLatin1(sevKeys[i])).toBool(true);
              QSignalBlocker block(m_sevPills[i]);
              m_sevPills[i]->setChecked(on);
              const int sevIndex = static_cast<int>(kSevs[i].sev);
              if (on) m_activeSeverities.insert(sevIndex);
              else    m_activeSeverities.remove(sevIndex);
          }
      }
  }
  ```
- Inside the per-pill `toggled` lambda at `auditdialog.cpp:3455`-`3459`,
  after the `m_activeSeverities.insert` and `m_activeSeverities.remove` calls and `renderResults()` call, save:
  ```cpp
  if (m_config) {
      QJsonObject sf;
      static const char *sevKeys[] = {
          "blocker", "critical", "major", "minor", "info"
      };
      for (int i = 0; i < int(sizeof(kSevs)/sizeof(kSevs[0])); ++i) {
          const int sIdx = static_cast<int>(kSevs[i].sev);
          sf[QString::fromLatin1(sevKeys[i])] = m_activeSeverities.contains(sIdx);
      }
      m_config->setAuditSeverityFilters(sf);
  }
  ```
  (Same `kSevs` array is in scope at this point — it's defined at
  line 3435 above the loop.)
- Restore `audit_show_new_only` after `m_newOnlyBtn` is built at
  `auditdialog.cpp:3232`-`3243`, gated on `m_hasBaseline`:
  ```cpp
  if (m_config && m_hasBaseline && m_config->auditShowNewOnly()) {
      QSignalBlocker block(m_newOnlyBtn);
      m_newOnlyBtn->setChecked(true);
      m_showNewOnly = true;
  }
  ```
  **Stickiness rule:** the persisted bool is *not* cleared when
  the baseline is deleted. If user toggles on, baseline is
  removed, re-opens — `m_hasBaseline` is false, button is
  disabled, persisted value stays `true`. On a future
  `saveBaseline()` the next dialog open re-honors the persisted
  preference. Lazy-invalidate semantics — same surface as
  `~/.bashrc` aliases pointing at uninstalled commands (preference
  survives, only takes effect when the prerequisite is back). No
  cleanup code needed.
- Inside the `m_newOnlyBtn` `toggled` lambda at line 3239, after
  `m_showNewOnly = on;`, save:
  `if (m_config) m_config->setAuditShowNewOnly(on);`

## Acceptance (INVs)

`tests/features/ui_state_persistence/` —
`test_ui_state_persistence.cpp` linked against `Qt6::Core` +
`src/config.cpp` for the round-trip lane and source-grep against
`src/settingsdialog.cpp`, `src/roadmapdialog.cpp`,
`src/auditdialog.cpp`, `src/auditdialog.h` for the wiring lane.

### Round-trip INVs (link Config)

- **INV-1** — `Config::setSettingsDialogLastTab(int)` round-trip:
  set value 5, save (implicit via setter), reconstruct fresh
  `Config`, `settingsDialogLastTab() == 5`. Repeat for value 0
  (default-equal).
- **INV-2** — `Config::setRoadmapActivePreset("current")` round-
  trip; reconstruct; `roadmapActivePreset() == "current"`.
- **INV-3** — `Config::setRoadmapKindFilters({"fix","audit-fix"})`
  round-trip; reconstruct; getter returns the same two values
  (set-equality, not list-order — getter sorts on read OR caller
  sorts on write; spec mandates write-side sort for diffability).
- **INV-4** — `Config::setRoadmapStatusFilters({{"done", true},
  {"planned", false}, {"in_progress", true}, {"considered", false},
  {"current", true}})` round-trip; reconstruct; getter returns the
  same five booleans.
- **INV-5** — `Config::setAuditSeverityFilters` with three on /
  two off → round-trip → assert.
- **INV-6** — `Config::setAuditShowNewOnly(true)` round-trip;
  reconstruct; `auditShowNewOnly() == true`.
- **INV-7** — `storeIfChanged` short-circuit: calling each setter
  with the same value twice leaves `Config::rawData()` byte-
  identical between calls. Asserts at the in-memory layer (not
  via filesystem mtime, which has 1-second resolution on FAT /
  some Docker overlays / older tmpfs and varies in CI). Defends
  against the inotify-fileChanged loop class.
- **INV-8** — fresh-Config-with-no-config.json: each getter returns
  its documented default without throwing. (Defends first-launch.)

### Wiring INVs (source-grep)

INV labels in commit messages and test code identifiers are
qualified with the parent ID (`ANTS-1150-INV-N`) so cross-spec
references can't ambiguate.


- **INV-9** — `settingsdialog.cpp` contains
  `setSettingsDialogLastTab(` and a `currentChanged` connect on
  `m_tabs`.
- **INV-10** — `roadmapdialog.cpp` contains `setRoadmapActivePreset(`
  inside `applyPreset` (search the file for both, then verify
  the setter call is between `void RoadmapDialog::applyPreset` and
  the next `void RoadmapDialog::`).
- **INV-11** — `roadmapdialog.cpp` contains `setRoadmapKindFilters(`
  AND `setRoadmapStatusFilters(`.
- **INV-12** — `roadmapdialog.cpp` ctor restores all three
  persisted RoadmapDialog keys: greps for
  `roadmapKindFilters()`, `roadmapStatusFilters()`,
  `roadmapActivePreset()`.
- **INV-13** — `auditdialog.h` ctor signature includes
  `Config *config` (third param).
- **INV-14** — `auditdialog.cpp` contains
  `setAuditSeverityFilters(` AND `setAuditShowNewOnly(` AND the
  ctor restore reads `auditSeverityFilters()` AND
  `auditShowNewOnly()`.
- **INV-15** — `mainwindow.cpp:1351`-area passes `&m_config` to
  `new AuditDialog(...)` (extra arg). Multi-line-aware grep so
  a future line-wrap doesn't silently break the test:
  `grep -A3 'new AuditDialog' src/mainwindow.cpp | grep '&m_config'`
  must yield at least one hit.

## How to verify pre-fix code fails

Each round-trip INV (1-6) currently fails because the getter
doesn't exist. INV-7 + INV-8 trivially pass against pre-fix code
(no setter calls, so no writes). INV-9 through INV-15 fail
because the wiring isn't there.

To verify the test reproduces the gap, run `ctest -R
ui_state_persistence` against pre-fix `HEAD`; expect exit non-zero
with the missing-getter compile error.

## Risks / non-risks

- **No risk of clobbering an in-progress edit.** Every write goes
  through `storeIfChanged` → `save()`, which holds the
  `ConfigWriteLock` and uses the existing atomic-write +
  `m_loadFailed` suppression. If two Ants instances write
  simultaneously, the lock arbitrates — last-saver-wins per key
  is the documented behaviour and the user-facing UX is "your
  preset choice survives, except possibly when two windows toggle
  it within the same lock window."
- **No risk of inotify-loop regression.** `MainWindow`'s existing
  `onConfigFileChanged` handler relies on the
  `storeIfChanged` short-circuit at the setter level — adding
  new keys that follow the same pattern doesn't break that
  invariant. INV-7 locks it in for the new keys.
- **No risk of the persisted RoadmapDialog state masking a
  future Kind enum addition.** `roadmapKindFilters()` drops
  unknown strings on read (validation step in the getter
  implementation). New entries in the `KindEntry` table at
  `roadmapdialog.cpp:846` start unchecked, which is the same as
  today's first-launch behaviour.
- **Risk: SettingsDialog tab reorder.** If a future PR reorders
  the 9 SettingsDialog tabs, the saved index points at the wrong
  tab on the next launch. Acceptable: low frequency, recoverable
  in one click. Not enough to justify a stable-string-ID scheme.
- **Corrupt-config interaction.** When `Config::loadFailed()` is
  true, `save()` is suppressed for the rest of the session
  (`config.cpp:99-105`). All persisted-state restores fall through
  to defaults (because `m_data` is empty), and any UI toggles
  during that session evaporate at next launch — but the rotated-
  aside `config.json.corrupt-<timestamp>` is preserved for
  hand-recovery. Same UX as every other persisted Config key
  today.
- **Hand-edit of config.json with wrong types defaults to ON.**
  `QJsonValue::toBool(defaultValue)` returns the default for
  *both* missing keys *and* type-mismatched values (a string
  `"false"`, a number `0`, etc.). All status/severity restores in
  this spec use `.toBool(true)` defaults, so a hand-edit with the
  wrong JSON type silently restores to ON. Acceptable for
  checkbox-style filters (default-on matches first-launch
  behaviour); document for users editing config.json — bare
  `true`/`false` literals only.

## Phase 2 backlog (not in this release)

**No part of Phase 2 is approved.** Each Phase 2 item requires a
separate user sign-off and its own spec (or fold-in to the meta-
bullet ANTS-1150 with an updated cohort). Surfaced here so the
candidates don't get lost:

- RoadmapDialog QSplitter sidebar position — needs base64
  `saveState` and `restoreState` (both not built) blob on a new key
  `roadmap_dialog_splitter_state` (not built).
- AuditDialog confidence-sort + recent-only + recent-lines-only
  toggles — three more bools, same shape as `audit_show_new_only`.
- AuditDialog last-selected finding — fragile (finding IDs
  aren't stable across re-runs) — needs a stable-fingerprint
  scheme; defer until ANTS-1132 (audit-finding tagging) lands.
- RoadmapDialog search-box content + per-tab terminal search-bar
  content — debatable UX (re-opening to yesterday's search is
  surprising). Open as a separate user-asked sub-bullet later.
- SettingsDialog last-active sub-state inside any tab (e.g. which
  highlight rule was selected when the dialog last closed).
- CommandPalette recent-actions / fuzzy-match cache (needs MRU
  scoring scheme; defer to a dedicated bullet).
