# dependency_inventory — feature contract (ANTS-5515)

What this project pins and where, for the `check-dependencies` skill, which found
these with a hand grep. It reads tracked files and asks no network: finding the
latest version or an end-of-life date stays with the skill.

## Invariants

| INV | Statement |
|---|---|
| INV-1 | Every row carries `kind`, `file` and `line`. A workflow `uses:` is `action` (`repo`, `ref`, `subpath` for a reusable workflow, `version_comment` from a trailing comment), `local_action` (`path`) or `docker_action` (`image`), so third-party refs stay apart. A commented-out line draws no row. *Test:* `McpDependencyInventory.Ants5515UsesFormsStayApart` |
| INV-2 | `runs-on` yields one `runner` row per label, in its scalar, inline-list and block-list forms. *Test:* `McpDependencyInventory.Ants5515RunnerForms` |
| INV-3 | A workflow `container:` or `image:` and a Dockerfile `FROM` yield `container` rows with `image`, `tag` and `digest`. A registry port is not a tag; `scratch` and an earlier stage's alias draw no row. A value holding `$` is `unresolved:true`. *Test:* `McpDependencyInventory.Ants5515ContainerImages` |
| INV-4 | A runtime version names the file it came from: version files, `.tool-versions`, a `requires-python` with an upper bound or an exact version, `engines.node`, a workflow's `*-version:` and a Qt `find_package`. *Test:* `McpDependencyInventory.Ants5515RuntimeVersionsNameTheirFile` |
| INV-5 | A marker file with no version anywhere draws a `runtime` row with `version:null` and `no_authoritative_source:true`, never a guess. A version in a README draws nothing. *Test:* `McpDependencyInventory.Ants5515NoSourceIsSaid` |
| INV-6 | No tracked-file list names `tracked_files` in `skipped`, and every reply lists `not_covered`. A vendored folder draws no row beyond INV-9's. *Test:* `McpDependencyInventory.Ants5515SilenceIsNamed` |
| INV-7 | The verb is registered and declared, with `caller_cwd` required, and its code opens no network. *Test:* `McpDependencyInventory.Ants5515VerbIsWiredAndOffline` |
| INV-8 | `files_read` counts each file once, though a `CMakeLists.txt` yields a runtime and a floor (ANTS-6637). *Test:* `McpDependencyInventory.Ants6637CMakeListsIsReadOnce` |
| INV-9 | A `MANIFEST.json` in a vendored folder yields one `vendored` row per object carrying `repo`, at its top level or in a top-level array: `name` (or `lang`), `repo`, and `tag`, `commit` and `pin_reason` where present, on the line of its commit, in file order (ANTS-7305). *Test:* `McpDependencyInventory.Ants7305VendoredManifestPins` |
| INV-10 | A YAML file with a top-level `app-id:` or `id:` and `modules:` is a Flatpak manifest. Its `runtime-version` is a `runtime` row named by `runtime`. Each `archive`, `git` or `file` source is a `flatpak_source` row with its `module`, `type`, and `url`, `tag`, `commit`, `branch` and `sha256` where present. Other YAML draws nothing (ANTS-7305). *Test:* `McpDependencyInventory.Ants7305FlatpakManifestSources` |
| INV-11 | Each `FetchContent_Declare` in a `CMakeLists.txt` is a `fetchcontent` row: `name`, and `repo`, `url`, `tag` and `hash` from `GIT_REPOSITORY`, `URL`, `GIT_TAG` and `URL_HASH`, read in the same pass as INV-8's (ANTS-7305). *Test:* `McpDependencyInventory.Ants7305FetchContentPins` |
| INV-12 | `cmake_minimum_required` is the oldest CMake a build accepts, so it is a `floor` row (`name`, `version`), never a `runtime` row, sourced or not (ANTS-7807). *Test:* `McpDependencyInventory.Ants7807CMakeMinimumIsAFloor` |
| INV-14 | `go.mod`'s `go` line, `rust-version` and a `requires-python` that sets only a minimum (`>=3.11`), with or without excluded versions (ANTS-8084), are `floor` rows, never `runtime` rows (ANTS-7963). *Test:* `McpDependencyInventory.Ants7963LanguageMinimumsAreFloors` |
| INV-13 | A reply with no rows carries a `hint` naming `audit_run` for library dependencies. A project tracking `pyproject.toml`, `setup.py`, `Pipfile` or a `requirements*.txt`, outside vendored folders, and no Python lock file, gets a `hint` naming `pip-audit` (ANTS-7832). *Test:* `McpDependencyInventory.Ants7832EmptyRunNamesTheNextStep` |
