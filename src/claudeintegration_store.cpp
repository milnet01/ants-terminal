// ANTS-1677 claudeintegration piece 7/9 — tool descriptors in wire order:
// roadmap_log .. session_cost
#include "claudeintegration_internal.h"
#include "roadmapparse.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace claudeintegrationdetail {

namespace {

// ANTS-1424 — roadmap_log: append a new bullet to
// ROADMAP.md. Mutates project state (counter +
// markdown), so Required-contract gated and path-
// validated. Schema mirrors the field set in
// docs/standards/roadmap-format.md § 3.5.
// ANTS-7059 — its own piece: the schema runs to some 1700 lines.
void appendToolSchemasRoadmapLog(QJsonArray &tools) {
                    QJsonObject t;
                    t["name"] = "roadmap_log";
                    t["description"] = QStringLiteral(
                        "Append or flip/annotate ROADMAP.md bullets (GFM or "
                        "Ants-v1 emoji format, auto-detected). ops: see `op`, "
                        "default append. append needs caller_cwd, "
                        "section, status, headline, kind, source; flip needs "
                        "to_status + one of (id|anchor|headline). An open "
                        "item without `layman` refuses render_gate_unmet. "
                        "dry_run:true previews. Refusals: bullet_not_found, "
                        "bullet_ambiguous, anchor_unsafe_context, "
                        "bad_op_combo, bad_case, missing_field, "
                        "unrecognised_format. SIZE NOTE: keep append bodies "
                        "small — large payloads can drop in transit "
                        "(ANTS-1853); use Edit for long prose. "
                        // ANTS-4465 — the amend_headline warning generalised.
                        // The hazard is not the headline; it is that on a
                        // migrated project the render owns the WHOLE file.
                        // INV-5 caps this string at 800 B on the tools/list
                        // wire, so the reasoning lives in `detail` and only
                        // the warning itself is spent here.
                        "MIGRATED: every op re-renders the WHOLE file, so a "
                        "hand-edit outside the store is reverted; the write "
                        "reports `publish_overwrote_file_text` (ANTS-4462). "
                        "caller_cwd Required.");
                    // ANTS-2079 — full per-op reference in `detail`
                    // (stripped from the tools/list wire; served by
                    // tool_info {name:"roadmap_log"}).
                    t["detail"] = QStringLiteral(
                        "Writes ROADMAP.md bullets on a GFM task-list or "
                        "ants-v1 emoji roadmap (auto-detected); `op` picks "
                        "the mode (default \"append\"). op:\"append\" takes "
                        "the next id from .roadmap-counter (prefix: see "
                        "`id_prefix`), formats the bullet per "
                        "roadmap-format.md and inserts it at the end of "
                        "`section`. Required: caller_cwd, section, status, "
                        "headline, kind, source. Optional: body, layman, "
                        "lanes[], id_hint, id_prefix, dry_run. Slugs and ids "
                        "are case-sensitive: off-case refuses bad_case with "
                        "the canonical form. A headline resembling an "
                        "existing bullet adds an advisory "
                        "`possible_duplicates:[{id, headline, score}]` (100 = "
                        "exact normalised headline, 60-99 = token overlap; the "
                        "field is absent when none was found) "
                        "and still appends; append_batch gives it per bullet "
                        "as `[{bullet_index, id, candidates[]}]`. DIALECT: "
                        "append always writes an ants-v1 emoji bullet, so a "
                        "github-task-list roadmap becomes mixed, without "
                        "warning, until the store re-renders it; op:\"flip\" "
                        "keeps the bullet's own format (roadmap-format.md § "
                        "3.10.2). This verb calls that dialect `gfm` and "
                        "roadmap_query calls it `github-task-list`: map both. "
                        "op:\"flip\" sets status and injects an "
                        "`^prefix-NNNN` anchor on first touch. Required: "
                        "caller_cwd, to_status, and one of (id | anchor | "
                        "headline). Optional: prefix_hint, `note` (a "
                        "resolution line, in the same call). "
                        "op:\"annotate\" (ANTS-1717) appends `note` to the "
                        "body with no status change and no anchor. Required: "
                        "caller_cwd, note, and one of (id | anchor | "
                        "headline); to_status refuses bad_op_combo. Refusal "
                        "codes: bullet_not_found, bullet_ambiguous, "
                        "anchor_unsafe_context, bad_op_combo, missing_field, "
                        "unrecognised_format. Returns {ok, id?, file, line, "
                        "bytes_written, note_appended?, note_line?, "
                        "...op-specific} or {ok:false, error, code}. Locators "
                        "find top-level bullets only: a phase line nested in "
                        "a bullet's body is bullet_not_found; edit ROADMAP.md "
                        "to tick it. PASS-HEADINGS (`#### Pass N.M`, ids "
                        "`PASS-N-M[-SUB]`): "
                        "append/append_batch/flip/flip_batch/annotate write "
                        "(see `pass`; .roadmap-counter is untouched); "
                        "flip/annotate locate by that id or `headline`; a "
                        "missing required arg is `bad_args`. On a markdown "
                        "one, create_section, amend_body, amend_headline and "
                        "set_body refuse `unsupported_format`; on a "
                        "store-backed project they write. "
                        "SIZE NOTE (ANTS-1853): keep op:\"append\" calls "
                        "small. A large multi-paragraph `body` can be dropped "
                        "in transit: the arguments arrive empty and the call "
                        "refuses arguments_empty; resend it, or write long "
                        "prose with the Edit tool. MIGRATED PROJECT: every op "
                        "re-renders the whole file from the store, reverting "
                        "any byte the store does not model (the preamble "
                        "above the first heading most of all). The write "
                        "diffs the pre-mutation render against the file and "
                        "reports `publish_overwrote_file_text` (bool; a hand "
                        "edit and a stale render look alike; absent means not "
                        "measured, not clean). It counts only content the "
                        "file held (a line the render adds, like the format "
                        "marker, is no discard), and never refuses. Expect "
                        "one true report on the first write after a "
                        "migration. When true it adds `discarded_edit_lines` "
                        "(both directions), `discarded_restyled_lines` (text "
                        "survives), `discarded_text_lines` (text lost: act on "
                        "this), `discarded_text[]` (capped at 20, "
                        "`discarded_text_truncated`), "
                        "`discarded_repunctuated_lines` (terminal punctuation "
                        "only), `discarded_structure_lines` (whitespace only) "
                        "and `discard_reason`: text_lost | structure | "
                        "punctuation | restyle_only (safe to overwrite). A "
                        "dry run says `would_discard_*`. The counters "
                        "classify the file's lines and need not sum to the "
                        "total; an unclassifiable line counts as text. When "
                        "text is lost the file is first copied outside the "
                        "project and `discarded_backup_paths[]` names the "
                        "copies (not on a dry run). op:\"replace_text\" "
                        "replaces every exact, case-sensitive occurrence of "
                        "`old_text` with `new_text` in every stored body, in "
                        "one commit; a phrase split by a hard wrap is missed. "
                        "`section` and `status` narrow it. Store-only. Reply: "
                        "`amended[]` {id, hits}, `amended_count`, "
                        "`replacements`. Refuses body_match_not_found when "
                        "nothing matches, too_many_matches above 500 items. "
                        "Preview it with dry_run:true first.");
                    t["selection_hint"] = QStringLiteral(
                        "Use to append a new bullet or flip an "
                        "existing one's status on ROADMAP.md. "
                        "Mutates project state — caller_cwd "
                        "required. Keep append bodies small — large "
                        "payloads can be dropped in transit "
                        "(ANTS-1853); use Edit for long prose.");
                    QJsonObject schema;
                    schema["type"] = "object";

                    QJsonObject callerProp;
                    callerProp["type"] = "string";
                    callerProp["description"] = QStringLiteral(
                        "Your $PWD. REQUIRED — anchors the write to "
                        "your project's ROADMAP.md.");

                    QJsonObject sectionProp;
                    sectionProp["type"] = "string";
                    sectionProp["description"] = QStringLiteral(
                        "Slug of a ## or ### heading (e.g. "
                        "\"performance-2\"); on append and append_batch the "
                        "heading's text works too. New bullets go at the end "
                        "of this section. Valid slugs: `roadmap_query` "
                        "mode:\"section_index\". An unknown slug refuses with "
                        "`candidates[]`, the closest slugs (capped at 10), "
                        "and `sections_total`, so an empty list means \"no "
                        "near miss\", not \"no sections\". A pure case "
                        "mismatch refuses bad_case with `canonical_slug`. "
                        "Under op:\"replace_text\" it limits the edit to this "
                        "section and its sub-sections.");

                    QJsonObject statusProp;
                    statusProp["type"] = "string";
                    // The lifecycle statuses (ANTS-6907: from
                    // RoadmapParse::kStatuses), shared by `status`,
                    // `to_status` and locators[].to_status.
                    QJsonArray lifecycleEnum;
                    for (const auto &st : RoadmapParse::kStatuses)
                        lifecycleEnum.append(QLatin1String(st.word));
                    // ANTS-7910 — and each emoji, an alias every status
                    // argument accepts.
                    for (const auto &st : RoadmapParse::kStatuses)
                        lifecycleEnum.append(QString::fromUtf8(st.glyph));
                    statusProp["enum"] = lifecycleEnum;
                    statusProp["description"] = QStringLiteral(
                        "Lifecycle status, as a word or its 📋/🚧/✅/💭/🚫 "
                        "emoji; the verb writes the emoji. `dropped` (🚫) is "
                        "closed, deliberately not done. Under "
                        "op:\"append_batch\" it is the fallback for a bullet "
                        "without one. Under op:\"replace_text\" it limits the "
                        "edit to items with this status.");

                    QJsonObject headlineProp;
                    headlineProp["type"]      = "string";
                    headlineProp["maxLength"] = 200;
                    headlineProp["description"] = QStringLiteral(
                        "One-line bold headline ending in a period "
                        "(per roadmap-format.md § 3.5).");

                    QJsonObject kindProp;
                    kindProp["type"] = "string";
                    // ANTS-7426 — the set roadmap_log validates against,
                    // sorted, since a set has no order.
                    QStringList kinds(RoadmapParse::canonicalKinds().cbegin(),
                                      RoadmapParse::canonicalKinds().cend());
                    kinds.sort();
                    kindProp["enum"] = QJsonArray::fromStringList(kinds);
                    kindProp["description"] = QStringLiteral(
                        "Work category (roadmap-format.md § 3.5.3). "
                        "Under op:\"append_batch\" the call-level value is "
                        "the fallback for a bullet without one.");

                    QJsonObject sourceProp;
                    sourceProp["type"]      = "string";
                    sourceProp["maxLength"] = 200;
                    sourceProp["description"] = QStringLiteral(
                        "Provenance (e.g. \"user-request-2026-05-16\"). "
                        "Under op:\"append_batch\" the call-level value is "
                        "the fallback for a bullet without one.");

                    // ANTS-8039 — the importance band and why.
                    QJsonObject priorityProp;
                    priorityProp["type"]    = "integer";
                    priorityProp["minimum"] = 1;
                    priorityProp["maximum"] = 5;
                    priorityProp["description"] = QStringLiteral(
                        "Importance, 1 (highest) to 5, as a `Priority:` line. "
                        "append_batch: the call-level pair is the fallback.");
                    QJsonObject priorityReasonProp;
                    priorityReasonProp["type"]      = "string";
                    priorityReasonProp["maxLength"] = 300;
                    priorityReasonProp["description"] = QStringLiteral(
                        "One line saying why; needs `priority` beside it, or "
                        "field:\"priority\" on an amend.");

                    QJsonObject bodyProp;
                    bodyProp["type"]      = "string";
                    bodyProp["maxLength"] = 4000;
                    bodyProp["description"] = QStringLiteral(
                        "Optional body prose. Written verbatim with "
                        "a 2-space indent; pre-wrap to ~70 columns.");

                    QJsonObject laymanProp;
                    laymanProp["type"]      = "string";
                    laymanProp["maxLength"] = 400;
                    laymanProp["description"] = QStringLiteral(
                        "One-sentence summary for non-technical readers. "
                        "On a store-backed roadmap an open item without "
                        "one refuses render_gate_unmet.");

                    QJsonObject lanesProp;
                    lanesProp["type"] = "array";
                    QJsonObject laneItem;
                    laneItem["type"] = "string";
                    lanesProp["items"] = laneItem;
                    lanesProp["description"] = QStringLiteral(
                        "Optional subsystem owners (a `Lanes:` line). "
                        "Under op:\"append_batch\" the call-level value is "
                        "the fallback for a bullet without one.");

                    // ANTS-3382 — optional evidence file paths for
                    // image/log-driven bullets (e.g. a bug diagnosed from
                    // screenshots). Emitted as an `Evidence: <paths>` line
                    // and echoed back by roadmap_query as an `evidence`
                    // array. Accepted on op:"append" / "append_batch".
                    QJsonObject evidenceProp;
                    evidenceProp["type"] = "array";
                    QJsonObject evidenceItem;
                    evidenceItem["type"]      = "string";
                    evidenceItem["maxLength"] = 500;
                    evidenceProp["items"] = evidenceItem;
                    evidenceProp["description"] = QStringLiteral(
                        "Optional file paths (screenshots, logs) that "
                        "evidence this item, written as an `Evidence: path1, "
                        "path2` line; roadmap_query returns them as an "
                        "`evidence` array. The field is comma-split, so give "
                        "paths, not prose; commas and newlines inside a path "
                        "fold to spaces. An element that does not look like a "
                        "path adds an `evidence_not_path_shaped` entry to the "
                        "reply's `warnings`, an advisory on a successful "
                        "write (store and markdown alike). Put explanations "
                        "in `body`.");

                    QJsonObject idHintProp;
                    idHintProp["type"]    = "integer";
                    idHintProp["minimum"] = 1;
                    idHintProp["description"] = QStringLiteral(
                        "Optional explicit ID under op:\"append\". "
                        "Must exceed the highest id or returns id_taken; "
                        "status:\"shipped\" may take a lower free one.");

                    // ANTS-1428 flip-mode fields.
                    QJsonObject opProp;
                    opProp["type"] = "string";
                    QJsonArray opEnum;
                    opEnum.append("append");
                    opEnum.append("append_batch");
                    opEnum.append("flip");
                    opEnum.append("flip_batch");
                    opEnum.append("annotate");
                    opEnum.append("annotate_batch");  // ANTS-4470
                    opEnum.append("amend_body");   // ANTS-3406
                    opEnum.append("amend_headline");  // ANTS-4372
                    opEnum.append("amend_field");  // ANTS-4667
                    opEnum.append("amend_field_batch");  // ANTS-5385
                    opEnum.append("amend_batch");        // ANTS-4669
                    opEnum.append("replace_text");       // ANTS-5760
                    // ANTS-4842 — set_body was dispatched and described for a
                    // release while absent here, so a caller that checked the
                    // enum concluded the op did not exist. That reasoning was
                    // right once: an earlier session correctly read its absence
                    // as a stale binary. The enum is the answer callers trust.
                    opEnum.append("set_body");  // ANTS-4808
                    opEnum.append("create_section");
                    opEnum.append("bundle_row");
                    opEnum.append("backfill_dates");  // ANTS-4501
                    opEnum.append("place_by_release");  // ANTS-5315
                    opEnum.append("repair_trailers");  // ANTS-4585
                    opEnum.append("render");  // ANTS-4614
                    opEnum.append("set_intro");     // ANTS-4949
                    opEnum.append("set_preamble");  // ANTS-4968
                    opEnum.append("amend_intro");   // ANTS-5373
                    opEnum.append("amend_preamble"); // ANTS-5523
                    opEnum.append("set_legend");     // ANTS-5615
                    opEnum.append("delete_section");  // ANTS-4958
                    opEnum.append("move_section");    // ANTS-4958
                    opEnum.append("retitle_section"); // ANTS-5557
                    opEnum.append("rotate_minor");    // ANTS-4081
                    opEnum.append("archive_section"); // ANTS-6737
                    opEnum.append("link");            // ANTS-4079
                    opEnum.append("unlink");          // ANTS-4079
                    opEnum.append("list_elements");    // ANTS-5379
                    opEnum.append("amend_element");    // ANTS-5379
                    opEnum.append("delete_element");   // ANTS-5379
                    opEnum.append("promote_element");  // ANTS-5379
                    // ANTS-5253 — convert shipped dispatched, described in the
                    // unknown-op refusal, and ABSENT here, which is ANTS-4842's
                    // defect repeated one op later. The guard that item left
                    // behind names the ops it knew about, so it cannot fail for
                    // the NEXT one; a mechanical enum-versus-dispatcher check is
                    // ANTS-5254.
                    opEnum.append("convert");  // ANTS-4491
                    opProp["enum"] = opEnum;
                    opProp["description"] = QStringLiteral(
                        "Verb mode; default \"append\". \"set_intro\" "
                        "replaces a section's intro prose: `section` + "
                        "`new_text`, verbatim; no `#` to `###` headings "
                        "(`####` is intro text). \"amend_intro\" replaces one "
                        "unique `old_text` in it with `new_text`. "
                        "\"set_preamble\" replaces the title and preamble: "
                        "`new_text`, one `# ` title line allowed, no format "
                        "marker or generated-file notice (the render adds "
                        "them). \"amend_preamble\" replaces one unique "
                        "`old_text` in it. \"set_intro\", \"amend_intro\", "
                        "\"set_preamble\" and \"amend_preamble\" are "
                        "store-only, dry_run previewable (echoing "
                        "previous_intro), and echo replaced_intro_chars (on "
                        "amend_intro, the matched old_text only). "
                        "\"rotate_minor\" (store-only) moves every section of "
                        "a closed `minor` (\"0.7\") to "
                        "docs/roadmap/<minor>.md, refusing minor_not_closed "
                        "while an item is open; run it only on a minor or "
                        "major bump. With `phase` (\"P02\") it moves a closed "
                        "phase to docs/roadmap/<phase>.md (open: "
                        "section_not_closed; the highest phase: bad_args). "
                        "\"archive_section\" (store-only) moves a closed "
                        "`section` naming no version to "
                        "docs/roadmap/unversioned.md (open: "
                        "section_not_closed). \"retitle_section\" "
                        "(store-only) renames `section` to `title` and "
                        "returns the new `slug`; a clash refuses bad_args. "
                        "\"link\" / \"unlink\" (store-only) write or remove "
                        "`type` relationship rows from `id` to each of "
                        "`targets`, read back by roadmap_query id: as "
                        "`links`. A same-type cycle refuses link_cycle "
                        "(`cycle`); a repeat lands in `unchanged`. A flip to "
                        "shipped refuses open_parts while a part split from "
                        "the item is open; an open blocker adds "
                        "`blocked_by_open`. \"delete_section\" (store-only) "
                        "removes `section` and returns its intro and "
                        "narration; it refuses section_not_empty while it "
                        "holds an item. \"move_section\" (store-only) moves "
                        "`section` and its subsections after `after_section` "
                        "or before `before_section`. \"amend_field\" writes "
                        "one trailer column: `id` + `field` + `value`; "
                        "store-only, id-only, dry_run previewable. It takes "
                        "no old_text: trailer lines are composed from columns "
                        "at render, so amend_body cannot reach them even "
                        "though include_body:true shows them (as old_text "
                        "they get body_match_not_found). On markdown, use "
                        "amend_body. Refuses field_shadowed_by_body when the "
                        "body declares that key at a line start, since that "
                        "declaration wins. `field:\"section\"` moves the item "
                        "to slug `value`; `locators[]` of {id} moves several. "
                        "\"render\" republishes ROADMAP.md from the store, "
                        "changing nothing in it (no other arguments), e.g. "
                        "after roadmap_migrate reports "
                        "markdown_rewritten:false. Idempotent, dry_run "
                        "previewable, runs every write gate. Reports "
                        "files_written / items_rendered / bytes_written and "
                        "the drift fields in `detail`; a dry run's "
                        "`would_change` says whether bytes would change. "
                        "Store-backed only, else `project_not_registered`. "
                        "\"append_batch\" appends `bullets[]` to one "
                        "`section` in one commit; per-bullet validation "
                        "failures land in `skipped[]`. \"flip_batch\" flips "
                        "`locators[]` to one `to_status` in one atomic "
                        "commit; an unresolvable locator lands in "
                        "`skipped[]`, one naming a bullet an earlier one "
                        "claimed is skipped `duplicate_locator`, and "
                        "`to_status` takes flip's synonyms "
                        "(done/wip/todo/maybe). "
                        "\"annotate_batch\" (ANTS-4470) is annotate over "
                        "flip_batch's `locators[]`, each with its own `note`, "
                        "in one atomic commit. `to_status` refuses "
                        "bad_op_combo. A locator with no `note`, its own or "
                        "call-level, goes to "
                        "`skipped[]`; if all lack one the call refuses. The "
                        "reply lists `annotated` / `annotated_count` / "
                        "`would_annotate_count`; each row's `to_status` is "
                        "the item's unchanged status, with none at top level. "
                        "A second locator for the same item is skipped "
                        "`duplicate_locator`: put both notes in one. Every "
                        "*_batch `skipped[]` row carries `input_index` (its "
                        "input position) beside bullet_index / locator_index "
                        "/ index. \"create_section\" (ANTS-1878) inserts a ## "
                        "/ ### heading: `after_section` or `before_section`, "
                        "`level`, `title` (or `headline`), optional "
                        "`intro_body`; missing_field lists every absent one "
                        "in `missing[]`. Returns the new slug. \"bundle_row\" "
                        "appends a Markdown table row under `section`: "
                        "`cells`, optional `header`, `position`, `sort_col`. "
                        "\"set_body\" replaces a located bullet's whole body "
                        "with `new_text` (empty clears it), for a change no "
                        "single match expresses; `old_text` refuses "
                        "bad_op_combo. Store-backed only, dry_run "
                        "previewable; it re-derives trailer columns, keeps "
                        "the old body in history and echoes "
                        "`replaced_body_chars`. \"amend_body\" (ANTS-3406) "
                        "replaces the exact, unique `old_text` in a located "
                        "bullet's body with `new_text` (status and headline "
                        "out of scope; dry_run previewable); a phrase "
                        "straddling the hard wrap matches (see `old_text`). "
                        "\"amend_headline\" replaces the exact, unique "
                        "`old_text` in a located bullet's headline with "
                        "`new_text`; see `old_text`. \"backfill_dates\", a "
                        "one-off, fills the `created` / `shipped` dates that "
                        "are NULL on items filed before 2026-08-20, so "
                        "roadmap_query mode:\"report\" covers the past. From "
                        "git history over the roadmap files, `created` is the "
                        "first commit showing the bullet and `shipped` the "
                        "first showing it ✅. Takes `caller_cwd` and "
                        "`dry_run`; returns `revisions_walked`, "
                        "`stopped_early` (no date was left to find), "
                        "`created_written`, `shipped_written`, "
                        "`undated_count` (+ capped `undated[]`), "
                        "`shipped_undated_count` (+ `shipped_undated[]`) and "
                        "`dialect`. It never overwrites a set date, never "
                        "invents one, skips `shipped` for items not now "
                        "shipped, and leaves `last_modified` alone; "
                        "re-runnable. Refusals: `not_a_git_repo`, "
                        "`project_not_registered` (the store holds no row for "
                        "that root: run roadmap_migrate), `git_failed` "
                        "(nothing was written). \"place_by_release\" files "
                        "each shipped item under its release (the lowest "
                        "CHANGELOG `## [X.Y.Z]` citing its id, else the "
                        "lowest stable tag with a commit whose subject starts "
                        "with the id), reusing or creating one `## X.Y.Z` "
                        "section per release; it moves a wave title's leading "
                        "version to its end and never moves open items or "
                        "ones a human moved. Send dry_run:true first "
                        "(required), read the counts and sampled moves "
                        "(`sample_limit`), then apply its plan_id. "
                        "\"repair_trailers\", a one-off, restores `layman` / "
                        "`source` / `lanes` values migration cut short, by "
                        "re-parsing each item's stored body (never the "
                        "render). It writes only where the stored value is a "
                        "strict prefix of the re-parse (`lanes` "
                        "element-wise), so it only extends; the rest is "
                        "skipped and counted. Takes `caller_cwd` and "
                        "`dry_run`. Returns `items`, `items_with_run`, "
                        "`repaired`, `layman_repaired` / `source_repaired` / "
                        "`lanes_repaired`, `chars_recovered`, `skipped`, "
                        "capped `skipped_ids[]`. Idempotent; an item whose "
                        "prose lost the run cannot be repaired. "
                        "`strip_runs:true` also drops a redundant trailer "
                        "run, adding `runs_stripped`, `strip_skipped`, "
                        "`strip_skipped_ids[]` (capped at 500, "
                        "`strip_skipped_truncated`), and a key declared at a "
                        "line start more than once mid-body "
                        "(`repeats_stripped`); removals go to history. "
                        "Refusals: `project_not_registered` (run "
                        "roadmap_migrate first), `store_failed`. A "
                        "store-served \"flip\" or \"annotate\" echoes "
                        "`post_bullets` {id, status, headline}; "
                        "`return:\"full\"` echoes the rendered `bullet` "
                        "(`would_be_bullet` on a dry run); "
                        "`fields:[\"ok\",\"id\"]` trims any reply. "
                        "\"convert\" republishes a `github-task-list` or "
                        "`pass-headings` roadmap as ants-v1 in one atomic "
                        "commit and render. Takes `caller_cwd` and its "
                        "options, no section or locator. Existing ids are "
                        "kept; an id-less bullet gets `<prefix>-S<NNNN>` from "
                        "its own counter. Reply: `source_dialect`, "
                        "`target_dialect`, `ids` {`allocated`, `parsed`, "
                        "`bullets_total`, capped `allocated_ids[]`, "
                        "`planned[]`}, one `planned` row per bullet: `id`, "
                        "`origin`, `in_file` (the file already has the id), "
                        "source `line`, `id_inferred`, `layman_missing`. "
                        "Check a dry run's rows against the file; `origin` "
                        "`absent` means the id will be issued or matched by "
                        "headline. Capped lists add `*_truncated` and "
                        "`*_shown`. An ants-v1 source is accepted. Refuses "
                        "`project_not_registered` (run roadmap_migrate "
                        "first), `unrecognised_format` (no dialect signal), "
                        "`id_format_required` (a pass-headings source until "
                        "`id_format` has a `prefix` and a `pattern`), "
                        "`backup_failed` (a real run snapshots the store to "
                        "`backup_path` first), `orphans_present` "
                        "(github-task-list; with `items_orphaned`, "
                        "`orphaned_ids`; deregister and re-migrate), "
                        "`text_lost` and `ambiguous_rematch` (unless "
                        "accept_text_loss / accept_ambiguous_rematch). "
                        "Nothing is written on a refusal.");
                    QJsonObject toStatusProp;
                    toStatusProp["type"] = "string";
                    toStatusProp["enum"] = lifecycleEnum;
                    toStatusProp["description"] = QStringLiteral(
                        "Target lifecycle status for op:\"flip\", as a word "
                        "or its emoji; the verb writes the emoji.");
                    QJsonObject idProp;
                    idProp["type"] = "string";
                    idProp["description"] = QStringLiteral(
                        "Bold-ID locator for op:\"flip\" (e.g. "
                        "\"Sh4\", \"VEST-0042\"). Highest precedence "
                        "locator; wins over anchor when both are "
                        "passed (INV-12).");
                    QJsonObject anchorProp;
                    anchorProp["type"] = "string";
                    anchorProp["description"] = QStringLiteral(
                        "Caret-anchor locator for op:\"flip\" (e.g. "
                        "\"vest-0042\"). Used when no bold-ID is "
                        "available.");
                    QJsonObject prefixHintProp;
                    prefixHintProp["type"] = "string";
                    prefixHintProp["pattern"] =
                        "^(?=[A-Za-z0-9_-]*[A-Za-z])[A-Za-z0-9][A-Za-z0-9_-]{0,15}$";
                    prefixHintProp["description"] = QStringLiteral(
                        "Optional prefix for newly-injected caret "
                        "anchors under op:\"flip\". Default: the first "
                        "4 id characters of caller_cwd's folder, "
                        "uppercased.");

                    // ANTS-1717/1793 — note to append to the located
                    // bullet's body. Required under op:\"annotate\";
                    // optional under op:\"flip\".
                    QJsonObject noteProp;
                    noteProp["type"]      = "string";
                    noteProp["maxLength"] = 4000;
                    noteProp["description"] = QStringLiteral(
                        "Prose appended as indented line(s) at the end of the "
                        "located bullet's body: the usual \"Resolved (date): "
                        "…\" / \"Progress (date): …\" line. Required under "
                        "op:\"annotate\" (status untouched); optional under "
                        "op:\"flip\". Under op:\"flip_batch\" and "
                        "op:\"annotate_batch\" it is appended to every locator "
                        "that carries no `note` of its own. Scrubbed of leaked tool-call XML like "
                        "op:\"append\"'s body; pre-wrap to ~70 columns. A "
                        "trailer key (`Kind:`, `Layman:`, `Source:`, "
                        "`Lanes:`, `Evidence:`) may appear only first on its "
                        "line, which declares it; mid-line it refuses "
                        "`body_shadowed`. Wrap the key in backticks to "
                        "mention it.");

                    // ANTS-3406 — op:"amend_body" operands: replace an
                    // exact single-line substring of the located bullet's
                    // continuation body.
                    QJsonObject oldTextProp;
                    oldTextProp["type"]      = "string";
                    oldTextProp["maxLength"] = 4000;
                    oldTextProp["description"] = QStringLiteral(
                        "op:\"amend_body\" / op:\"amend_headline\": the EXACT "
                        "text to replace in the located bullet's body "
                        "(amend_body) or headline (amend_headline). Must "
                        "occur exactly once (0 → body_match_not_found, >1 → "
                        "body_match_ambiguous). Case-sensitive. A miss "
                        "returns `body_tail`, the end of the STORED body "
                        "verbatim: it lacks the composed trailers "
                        "include_body shows, and a backslash in it is a "
                        "literal one. A phrase straddling the ~70-col hard "
                        "wrap matches in one call: a run of whitespace here "
                        "matches a run of whitespace in the body, so paste "
                        "the sentence as it reads. That pass runs only when "
                        "no exact match exists, under the same uniqueness "
                        "rule; it re-flows the spanned lines into one and the "
                        "reply says `wrapped_match:true`; on a store-backed "
                        "project the line is re-wrapped to the body's width "
                        "and the reply adds `rewrapped:true`. The wrapped "
                        "pass refuses `body_match_wrapped_block`, writing "
                        "nothing, when the spanned lines carry column "
                        "alignment (an internal run of 2+ spaces) or open a "
                        "new list item: amend ONE line, or rewrite the block. "
                        "A differing indent does not trigger it. "
                        "amend_headline edits the headline text only. On a "
                        "markdown project it patches the bullet line and "
                        "refuses bad_args when `new_text` would alter the `- "
                        "<emoji> [ID] **` prefix or the bold delimiters. On a "
                        "store-backed project it writes the `headline` column "
                        "and re-renders, refuses bad_args when the headline "
                        "would be empty, and echoes the new `headline`. Its "
                        "refusals are headline_match_not_found / "
                        "headline_match_ambiguous. The reply echoes "
                        "`body_paragraph` (the edited line with its wrapped "
                        "neighbours), saving a re-reading the file; on a "
                        "store project `body_chars_before` and `body_chars` "
                        "size the whole body. op:\"replace_text\": the "
                        "literal text to replace at EVERY occurrence in every "
                        "body in scope; exact, so a phrase split by a wrap is "
                        "missed.");
                    QJsonObject newTextProp;
                    newTextProp["type"]      = "string";
                    newTextProp["maxLength"] = 65536;   // ANTS-4841
                    newTextProp["description"] = QStringLiteral(
                        "op:\"amend_body\": replacement text for the unique "
                        "`old_text` match. Required (the key must be "
                        "present); an empty string deletes the matched "
                        "phrase. Scrubbed of leaked tool-call XML and guarded "
                        "like a `note`: naming a trailer key mid-line "
                        "(`Kind:`, `Source:`, `Lanes:`) refuses "
                        "body_shadowed. Backtick the key to mention it; put "
                        "it first on its own line to declare it. Deleting a "
                        "declaration is allowed: `kind` and `source` keep "
                        "their column value and the render re-emits the line "
                        "below the body (the reply says "
                        "`trailer_columns_kept`); `lanes` / `evidence` become "
                        "`[]`; `layman` clears. op:\"replace_text\" takes it "
                        "with the same guard, for every match. Capped at 4096 "
                        "characters for amend_body and amend_headline, 65536 "
                        "for set_body.");

                    // ANTS-1690 — flip_batch locators array. Each item
                    // carries one locator (id|anchor|headline|line_range)
                    // plus optional per-locator note + no_anchor opt-out.
                    QJsonObject locItem;
                    locItem["type"] = "object";
                    QJsonObject locItemProps;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Bold-ID / [PREFIX-NNNN] locator for this bullet.");
                        locItemProps["id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Caret-anchor locator (GFM only).");
                        locItemProps["anchor"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Headline locator (hash-matched, like op:\"flip\").");
                        locItemProps["headline"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "array";
                        QJsonObject ip; ip["type"] = "integer";
                        p["items"] = ip;
                        p["minItems"] = 2;
                        p["maxItems"] = 2;
                        p["description"] = QStringLiteral(
                            "[start,end] 1-based line range; flips every "
                            "bullet whose line falls inside it.");
                        locItemProps["line_range"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["maxLength"] = 4000;
                        p["description"] = QStringLiteral(
                            "Optional per-locator resolution note appended "
                            "to this bullet's body (scrubbed like a flip "
                            "note). Lets each bundle bullet carry its own "
                            "closure line; it replaces the call-level `note`.");
                        locItemProps["note"] = p;
                    }
                    {
                        // ANTS-5358 — a mixed-status batch in one call.
                        QJsonObject p;
                        p["type"] = "string";
                        p["enum"] = lifecycleEnum;
                        p["description"] = QStringLiteral(
                            "op:\"flip_batch\" — this locator's own target "
                            "status; the call-level `to_status` is the "
                            "fallback, and may be omitted when every locator "
                            "carries one (ANTS-5358). Refused on "
                            "op:\"annotate_batch\" and on a pass-headings "
                            "roadmap.");
                        locItemProps["to_status"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["description"] = QStringLiteral(
                            "If true, do NOT inject a caret anchor on a GFM "
                            "bullet that lacks an id/anchor (keeps a "
                            "narrator-format section anchor-free).");
                        locItemProps["no_anchor"] = p;
                    }
                    {   // ANTS-4669 — op:"amend_batch"'s per-item edit.
                        QJsonObject o; o["type"] = "string";
                        o["description"] = QStringLiteral(
                            "op:\"amend_batch\" — the exact text to replace in this "
                            "item's stored body, as amend_body's `old_text`. Each "
                            "locator is {id, old_text, new_text}; one read, one "
                            "commit; a refused locator lands in skipped[].");
                        locItemProps["old_text"] = o;
                        QJsonObject n; n["type"] = "string";
                        n["description"] = QStringLiteral(
                            "op:\"amend_batch\" — the replacement, as amend_body's "
                            "`new_text`.");
                        locItemProps["new_text"] = n;
                    }
                    locItem["properties"] = locItemProps;
                    QJsonObject locatorsProp;
                    locatorsProp["type"]  = "array";
                    locatorsProp["items"] = locItem;
                    locatorsProp["description"] = QStringLiteral(
                        "Required under op:\"flip_batch\": the bullets to "
                        "flip to `to_status`, in one read and one atomic "
                        "commit. Each is one locator "
                        "(id|anchor|headline|line_range) + optional `note` "
                        "and `no_anchor`. Also required, in the same shape, "
                        "under op:\"annotate_batch\", where `note` is "
                        "required (a locator without one is refused into "
                        "`skipped[]`), `no_anchor` is inert and `to_status` "
                        "is refused.");

                    // ANTS-1879 — bullets[] array for op:"append_batch".
                    // Each element carries the same shape as the
                    // single-bullet path's top-level fields.
                    QJsonObject bulletItem;
                    bulletItem["type"] = "object";
                    QJsonObject bulletItemProps;
                    bulletItemProps["headline"] = headlineProp;
                    bulletItemProps["status"] = statusProp;
                    bulletItemProps["kind"] = kindProp;
                    bulletItemProps["source"] = sourceProp;
                    bulletItemProps["priority"] = priorityProp;
                    bulletItemProps["priority_reason"] = priorityReasonProp;
                    bulletItemProps["body"] = bodyProp;
                    bulletItemProps["layman"] = laymanProp;
                    bulletItemProps["lanes"] = lanesProp;
                    bulletItemProps["evidence"] = evidenceProp;  // ANTS-3382
                    {
                        QJsonObject p = idHintProp;
                        p["description"] = QStringLiteral(
                            "Optional explicit ID under op:\"append_batch\". "
                            "Honoured ONLY on the first bullet (later "
                            "bullets follow first_id+i to keep the "
                            "allocation contiguous). Counter strategy only.");
                        bulletItemProps["id_hint"] = p;
                    }
                    {
                        // ANTS-2078 — per-bullet stable id. Required on
                        // every bullet when the batch-wide id_strategy is
                        // "stable_prefix"; the counter is skipped and this
                        // string is written verbatim.
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Full stable id string for THIS bullet when "
                            "the top-level id_strategy=\"stable_prefix\" "
                            "(e.g. \"Ts20-SP6\"). Must match "
                            "^[A-Za-z][A-Za-z0-9_-]+$ and be unique within "
                            "the batch. Ignored under the counter strategy "
                            "(ANTS-2078).");
                        bulletItemProps["stable_id"] = p;
                    }
                    {   // ANTS-5344 — per-bullet section.
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "This bullet's section slug; the call-level "
                            "`section` is the fallback, and may be omitted "
                            "when every bullet names one. Store-served "
                            "projects only: a markdown or pass-headings "
                            "roadmap refuses unsupported_format when a "
                            "bullet's section differs from the batch's.");
                        bulletItemProps["section"] = p;
                    }
                    {   // ANTS-4354 — per-bullet pass designator.
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Pass designator for THIS bullet on a "
                            "pass-headings roadmap (e.g. \"43.5\"), like "
                            "`stable_id`; the call-level `pass` is the "
                            "fallback for a bullet without one. Ignored on "
                            "GFM / ants-v1 roadmaps.");
                        bulletItemProps["pass"] = p;
                    }
                    bulletItem["properties"] = bulletItemProps;
                    QJsonObject bulletsProp;
                    bulletsProp["type"]  = "array";
                    bulletsProp["items"] = bulletItem;
                    bulletsProp["description"] = QStringLiteral(
                        "Required under op:\"append_batch\": the bullets to "
                        "append to `section`, in one read and one atomic "
                        "commit. Per-bullet validation failures land in "
                        "`skipped[]` while accepted bullets still apply. "
                        "`{{id:N}}` in a headline, body or layman becomes the "
                        "id bullet N (0-based) receives, so siblings can cite "
                        "each other; one naming a skipped or missing bullet "
                        "refuses the whole call.");

                    // ANTS-1878 — create_section params.
                    QJsonObject afterSectionProp;
                    afterSectionProp["type"] = "string";
                    afterSectionProp["description"] = QStringLiteral(
                        "Under op:\"create_section\", this or "
                        "`before_section` is required: slug of an existing ## "
                        "/ ### heading, at whose end the new one goes. "
                        "Optional for a level-2 release title such as "
                        "\"0.10.0 — Theme\": omitted, it is placed after the "
                        "greatest lower version (before the first release "
                        "when it is the lowest) and the reply carries "
                        "after_section or before_section with "
                        "placed_by_version:true. Also op:\"move_section\"'s "
                        "destination.");
                    QJsonObject beforeSectionProp;
                    beforeSectionProp["type"] = "string";
                    beforeSectionProp["description"] = QStringLiteral(
                        "op:\"move_section\" and op:\"create_section\" — put "
                        "the section before this slug instead of after "
                        "`after_section`. Not before a deeper section: that "
                        "refuses bad_args.");
                    QJsonObject levelProp;
                    levelProp["type"] = "integer";
                    QJsonArray levelEnum;
                    levelEnum.append(2);
                    levelEnum.append(3);
                    levelProp["enum"] = levelEnum;
                    levelProp["description"] = QStringLiteral(
                        "Required under op:\"create_section\": heading "
                        "depth (2 for `##`, 3 for `###`).");
                    QJsonObject titleProp;
                    titleProp["type"] = "string";
                    titleProp["maxLength"] = 200;
                    titleProp["description"] = QStringLiteral(
                        "Required under op:\"create_section\" (`headline` "
                        "also works): literal heading text, slugified as "
                        "RoadmapIndex does.");
                    QJsonObject introBodyProp;
                    introBodyProp["type"]      = "string";
                    introBodyProp["maxLength"] = 4000;
                    introBodyProp["description"] = QStringLiteral(
                        "Optional under op:\"create_section\": intro "
                        "paragraph(s) for the new section. Single "
                        "newlines = paragraph breaks; hard-wrapped at "
                        "80 cols on word boundaries. Lines matching "
                        "^#{1,6}\\s (a Markdown heading) refuse with "
                        "bad_intro.");

                    // ANTS-1905 — id_strategy + stable_id for projects
                    // that use stable string IDs (Sh4, Ts20-FL1, MT8…)
                    // instead of [PROJ-NNNN]. Optional escape hatch
                    // around .roadmap-counter for op:"append" so a
                    // project that never had a counter can still drive
                    // the verb from MCP instead of falling back to Edit.
                    QJsonObject idStrategyProp;
                    idStrategyProp["type"] = "string";
                    {
                        QJsonArray e;
                        e.append("counter");
                        e.append("stable_prefix");
                        idStrategyProp["enum"] = e;
                    }
                    idStrategyProp["description"] = QStringLiteral(
                        "Allocator under op:\"append\" / \"append_batch\". "
                        "\"counter\" (default) bumps .roadmap-counter and "
                        "renders an [ANTS-NNNN]-style id. \"stable_prefix\" "
                        "requires `stable_id` (op:\"append\") or a per-bullet "
                        "`stable_id` on EVERY bullet (op:\"append_batch\") "
                        "and writes it verbatim, for projects with stable "
                        "string ids (Sh4, Ts20-FL1, MT8…). When "
                        ".roadmap-counter is missing and stable ids are "
                        "detected, the counter path refuses "
                        "`stable_prefix_unsupported`, pointing at this "
                        "strategy.");
                    QJsonObject stableIdProp;
                    stableIdProp["type"] = "string";
                    stableIdProp["description"] = QStringLiteral(
                        "Full stable id string when id_strategy="
                        "\"stable_prefix\" (e.g. \"Ts20-SP6\"). Must "
                        "match ^[A-Za-z][A-Za-z0-9_-]+$. Not accepted "
                        "under the default counter strategy.");

                    // ANTS-2076 — explicit counter-ID prefix override.
                    QJsonObject idPrefixProp;
                    idPrefixProp["type"]    = "string";
                    // ANTS-3492 — prefix may be digit-led if letter-containing.
                    idPrefixProp["pattern"] =
                        "^(?=[A-Za-z0-9_-]*[A-Za-z])[A-Za-z0-9][A-Za-z0-9_-]{0,15}$";
                    idPrefixProp["description"] = QStringLiteral(
                        "Optional counter-id prefix for op:\"append\" / "
                        "\"append_batch\"; overrides both the prefix sniffed "
                        "from existing ids and the folder default. Use it to "
                        "pin a fresh roadmap's prefix (e.g. \"DOOM\" → "
                        "DOOM-0001). Omitted: sniffed from existing ids, else "
                        "the first 4 id characters of caller_cwd's leaf "
                        "directory, uppercased. Ignored under "
                        "id_strategy:\"stable_prefix\".");

                    // ANTS-2077 — dry_run preview flag; ANTS-2136 and
                    // ANTS-3798 extended it to every op. A new op must
                    // support it too, since the text below says "every op".
                    QJsonObject dryRunProp;
                    dryRunProp["type"] = "boolean";
                    dryRunProp["description"] = QStringLiteral(
                        "Optional, on every op: returns the resolved preview "
                        "without writing ROADMAP.md or bumping "
                        ".roadmap-counter. The reply carries dry_run:true and "
                        "`bytes` (would-be) instead of bytes_written; "
                        "append/append_batch add `would_be_id` / "
                        "`would_be_ids` (nothing is reserved: another write "
                        "can take the id), the formatted bullet(s) and "
                        "1-based insertion line(s), append_batch reporting "
                        "applied_count:0 + would_apply_count; bundle_row adds "
                        "the rendered `row` and row_index / columns / "
                        "created_table. On a store-backed project a dry run "
                        "emits `would_write:[...]` and (with a note) "
                        "`note_would_append`; `files_written` and "
                        "`note_appended` are absent, so a caller cannot read "
                        "a preview as a completed write. There "
                        "the preview is not a simulation: the store mutation "
                        "runs in a transaction that is rolled back, so CHECK "
                        "and NOT NULL refusals, the render gate and the "
                        "divergence guard all apply. It does not test the "
                        "commit or the file publish.");

                    // ANTS-2126 — pass designator for op:"append" on a
                    // `#### Pass N.M` heading roadmap.
                    QJsonObject passProp;
                    passProp["type"] = "string";
                    passProp["description"] = QStringLiteral(
                        "Pass designator for op:\"append\" / "
                        "op:\"append_batch\" on a pass-headings (`#### Pass "
                        "N.M`) roadmap, e.g. \"43.5\" or \"43.5.B\"; "
                        "validated ^\\d+\\.\\d+(?:\\.[A-Za-z][A-Za-z0-9]*)?$. "
                        "Required there; ignored on GFM / ants-v1. "
                        "Flip/annotate locate a pass by its synthesised "
                        "`PASS-N-M` id (the `id` locator) or `headline`, not "
                        "`pass`. Under op:\"append_batch\" a bullet may carry "
                        "its own `pass`; this value is the fallback. Append "
                        "renders `#### Pass <pass> <headline>` + `- "
                        "**Status**: <keyword>` + `body` verbatim (not "
                        "indented for you), where <keyword> is todo / "
                        "in-progress / done / deferred, not the `status` word "
                        "passed; `kind` / `source` / `lanes` / `layman` are "
                        "ignored. A trailing `---` is written only when the "
                        "file already separates pass blocks that way. Use "
                        "dry_run:true, or the reply's `bullet` field, to see "
                        "the block.");

                    // ANTS-2080 — confirm-after compact echo.
                    QJsonObject returnProp;
                    returnProp["type"] = "string";
                    {
                        QJsonArray e;
                        e.append("default");
                        e.append("headline_only");
                        e.append("full");   // ANTS-5263
                        returnProp["enum"] = e;
                    }
                    returnProp["description"] = QStringLiteral(
                        "Optional. \"headline_only\" on op:\"append\" / "
                        "\"append_batch\" / \"flip\" / \"flip_batch\" adds "
                        "`post_bullets` to the reply: the touched bullet(s) "
                        "as {id, status, headline_oneline}, as roadmap_query "
                        "mode:\"headline_only\" emits, saving a follow-up "
                        "read. \"default\" (omitted) keeps the lean reply. On "
                        "a store-served flip or annotate the default already "
                        "carries `post_bullets`, and \"full\" echoes the "
                        "whole rendered bullet instead.");

                    // ANTS-3432 — op:"bundle_row" params. The handler
                    // (cmdRoadmapLogBundleRow) has always read these, but
                    // they were never declared here, so with
                    // additionalProperties:false the client stripped them
                    // and `cells` reached the handler empty → missing_field.
                    // Declaring them completes the ANTS-1691 wiring.
                    QJsonObject cellsProp;
                    cellsProp["type"] = "array";
                    {
                        QJsonObject item;
                        item["type"] = "string";
                        cellsProp["items"] = item;
                    }
                    cellsProp["description"] = QStringLiteral(
                        "op:\"bundle_row\" — the row's cells, one string per "
                        "column (non-empty). It must match the table's column "
                        "count (or `header`'s length when creating it), else "
                        "column_mismatch. Each cell is pipe-escaped and its "
                        "newlines folded to <br>.");

                    QJsonObject headerProp;
                    headerProp["type"] = "array";
                    {
                        QJsonObject item;
                        item["type"] = "string";
                        headerProp["items"] = item;
                    }
                    headerProp["description"] = QStringLiteral(
                        "op:\"bundle_row\" — optional column names. When the "
                        "section has no Markdown table yet, `header` creates "
                        "one (header row + separator + the first data row); "
                        "when a table exists it is validated against the "
                        "column count. Omit to append to an existing table.");

                    QJsonObject positionProp;
                    positionProp["type"] = "string";
                    {
                        QJsonArray e;
                        e.append("end");
                        e.append("sorted");
                        positionProp["enum"] = e;
                    }
                    positionProp["description"] = QStringLiteral(
                        "op:\"bundle_row\" — where to insert the new row. "
                        "\"end\" (default) appends after the last data row; "
                        "\"sorted\" inserts in ascending order by `sort_col` "
                        "(numeric-aware collation) to keep the table sorted.");

                    QJsonObject sortColProp;
                    sortColProp["type"]    = "integer";
                    sortColProp["minimum"] = 0;
                    sortColProp["description"] = QStringLiteral(
                        "op:\"bundle_row\" — 0-based column index used when "
                        "`position` is \"sorted\". Ignored otherwise.");

                    QJsonObject props;
                    props["caller_cwd"]    = callerProp;
                    props["op"]            = opProp;
                    props["cells"]         = cellsProp;     // ANTS-3432
                    props["header"]        = headerProp;    // ANTS-3432
                    props["position"]      = positionProp;  // ANTS-3432
                    props["sort_col"]      = sortColProp;   // ANTS-3432
                    props["locators"]      = locatorsProp;
                    // ANTS-5385 — amendments[] for op:"amend_field_batch".
                    {
                        QJsonObject entryProps;
                        QJsonObject idP;    idP["type"] = "string";
                        QJsonObject fieldP; fieldP["type"] = "string";
                        fieldP["enum"] = QJsonArray{"layman", "kind", "source",
                                                    "lanes", "evidence", "priority"};
                        QJsonObject valueP;
                        valueP["type"] = QJsonArray{"string", "array", "integer", "null"};
                        entryProps["id"]    = idP;
                        entryProps["field"] = fieldP;
                        entryProps["value"] = valueP;
                        entryProps["priority_reason"] = priorityReasonProp;
                        QJsonObject entry;
                        entry["type"]       = "object";
                        entry["properties"] = entryProps;
                        entry["required"]   = QJsonArray{"id", "field", "value"};
                        QJsonObject amendmentsProp;
                        amendmentsProp["type"]  = "array";
                        amendmentsProp["items"] = entry;
                        amendmentsProp["description"] = QStringLiteral(
                            "op:\"amend_field_batch\" — {id, field, value} "
                            "entries, each checked as op:\"amend_field\" "
                            "checks one, all written in ONE commit and render, "
                            "so the Layman gate judges the final state. A "
                            "refused entry lands in skipped[] with its index; "
                            "all refused writes nothing. At most 500. To move "
                            "items, use op:\"amend_field\" field:\"section\" "
                            "with locators[], one call per destination.");
                        props["amendments"] = amendmentsProp;
                    }
                    props["bullets"]       = bulletsProp;
                    props["section"]       = sectionProp;
                    props["after_section"] = afterSectionProp;
                    props["before_section"] = beforeSectionProp;  // ANTS-4958
                    props["level"]         = levelProp;
                    props["title"]         = titleProp;
                    props["intro_body"]    = introBodyProp;
                    {   // ANTS-4081 — op:"rotate_minor"'s one argument.
                        QJsonObject minorProp;
                        minorProp["type"]        = "string";
                        minorProp["pattern"]     = "^[0-9]+\\.[0-9]+$";
                        minorProp["description"] =
                            "op:\"rotate_minor\" — the closed minor, "
                            "<MAJOR>.<MINOR> (\"0.7\").";
                        props["minor"] = minorProp;
                    }
                    {   // ANTS-4073 — rotate_minor's phase-block form.
                        QJsonObject phaseProp;
                        phaseProp["type"]        = "string";
                        phaseProp["pattern"]     = "^P[0-9]+(\\.[0-9]+)?$";
                        phaseProp["description"] =
                            "op:\"rotate_minor\" — instead of minor, the closed "
                            "phase as its heading writes it (\"P02\", \"P07.5\").";
                        props["phase"] = phaseProp;
                    }
                    {   // ANTS-5379 — the element ops' address.
                        QJsonObject elemPosProp;
                        elemPosProp["type"]    = "integer";
                        elemPosProp["minimum"] = 0;
                        elemPosProp["description"] = QStringLiteral(
                            "op:\"amend_element\" / \"delete_element\" / "
                            "\"promote_element\" — the element's `position` "
                            "as op:\"list_elements\" reports it. list_elements "
                            "returns a section's items, tables and narration in "
                            "order, a run of items as one {kind:\"items\", count, "
                            "first, last} row; amend_element replaces a narration's text "
                            "(`new_text`); delete_element removes a narration or "
                            "table; promote_element files a narration as an item "
                            "at the same place, taking op:\"append\"'s fields "
                            "(headline defaults to the narration's first line). "
                            "An item element is refused element_kind_refused.");
                        props["element_position"] = elemPosProp;
                        QJsonObject preambleProp;
                        preambleProp["type"] = "boolean";
                        preambleProp["description"] = QStringLiteral(
                            "The element ops: address the elements under the "
                            "roadmap's preamble instead of a `section`.");
                        props["preamble"] = preambleProp;
                        // ANTS-5615 — op:"set_legend"'s operand.
                        QJsonObject legendProp;
                        legendProp["type"] = "object";
                        legendProp["description"] = QStringLiteral(
                            "op:\"set_legend\" — {status: wording} for the status "
                            "legend under the preamble (planned, in-progress, "
                            "shipped, considered, dropped). Named statuses change, "
                            "others keep theirs; an empty string removes one. "
                            "Wording is one line opening with Done, In progress, "
                            "Planned, Considered or Dropped. Store-only, dry_run "
                            "previewable; echoes legend and previous_legend.");
                        props["legend"] = legendProp;
                    }
                    {   // ANTS-4079 — op:"link" / op:"unlink" operands.
                        QJsonObject linkTypeProp;
                        linkTypeProp["type"] = "string";
                        linkTypeProp["enum"] = QJsonArray::fromStringList(
                            RoadmapParse::authoredLinkTypes());
                        linkTypeProp["description"] = QStringLiteral(
                            "op:\"link\" / \"unlink\" — the relationship `id` has "
                            "to each of `targets`. relates-to and specified-by are "
                            "not written here: they come from the body's "
                            "Dependencies: and Spec: lines.");
                        props["type"] = linkTypeProp;
                        QJsonObject linkTargetsProp;
                        linkTargetsProp["type"]     = "array";
                        linkTargetsProp["minItems"] = 1;
                        linkTargetsProp["items"]    = QJsonObject{{"type", "string"}};
                        linkTargetsProp["description"] = QStringLiteral(
                            "op:\"link\" / \"unlink\" — the target ids, in this or "
                            "any registered project. An unfiled id of this project "
                            "refuses link_target_not_found; one of another project "
                            "is stored for when it is filed.");
                        props["targets"] = linkTargetsProp;
                    }
                    props["status"]        = statusProp;
                    props["to_status"]     = toStatusProp;
                    props["headline"]      = headlineProp;
                    props["kind"]          = kindProp;
                    props["source"]        = sourceProp;
                    props["priority"]      = priorityProp;
                    props["priority_reason"] = priorityReasonProp;
                    props["body"]          = bodyProp;
                    props["layman"]        = laymanProp;
                    props["lanes"]         = lanesProp;
                    props["evidence"]      = evidenceProp;   // ANTS-3382
                    props["id_hint"]       = idHintProp;
                    props["id"]            = idProp;
                    props["anchor"]        = anchorProp;
                    props["prefix_hint"]   = prefixHintProp;
                    props["note"]          = noteProp;
                    // ANTS-4667 — op:"amend_field" operands.
                    QJsonObject fieldProp;
                    fieldProp["type"] = QStringLiteral("string");
                    fieldProp["enum"] = QJsonArray{
                        QStringLiteral("layman"), QStringLiteral("kind"),
                        QStringLiteral("source"), QStringLiteral("lanes"),
                        QStringLiteral("evidence"), QStringLiteral("priority"),
                        QStringLiteral("section")};
                    fieldProp["description"] = QStringLiteral(
                        "op:\"amend_field\" — the trailer COLUMN to write, or "
                        "`section` to move the item to the section `value` "
                        "names. `headline` is op:\"amend_headline\", `status` "
                        "is op:\"flip\", body prose is op:\"amend_body\". "
                        "Only `layman` and `priority` can be cleared: an empty "
                        "kind or source refuses bad_args.");
                    QJsonObject valueProp;
                    valueProp["type"] = QJsonArray{"string", "array", "integer", "null"};
                    valueProp["description"] = QStringLiteral(
                        "op:\"amend_field\" — the replacement value. The "
                        "key must be PRESENT; for `layman` an empty string "
                        "clears the column. `lanes` / `evidence` take an "
                        "array of strings, or the comma-separated form the "
                        "trailer line uses — both are accepted, and the "
                        "stored bytes are canonicalised either way. "
                        "`priority` takes 1 to 5, or null to clear it.");
                    QJsonObject beforeIdProp;
                    beforeIdProp["type"] = QStringLiteral("string");
                    beforeIdProp["description"] = QStringLiteral(
                        "op:\"amend_field\" field:\"section\" — file the "
                        "moved items, in locator order, directly before this "
                        "item. It must be filed in the destination; their own "
                        "section reorders them. Omitted, they go after the "
                        "section's last element. Any other field refuses "
                        "bad_args. op:\"append\" / \"append_batch\" — file "
                        "the new items landing in `section`, in input order, "
                        "directly before this item, which must be filed "
                        "there; store-migrated projects only.");
                    props["field"]         = fieldProp;      // ANTS-4667
                    props["value"]         = valueProp;      // ANTS-4667
                    props["before_id"]     = beforeIdProp;   // ANTS-5380
                    props["old_text"]      = oldTextProp;     // ANTS-3406
                    props["new_text"]      = newTextProp;     // ANTS-3406
                    props["id_strategy"]   = idStrategyProp;  // ANTS-1905
                    props["stable_id"]     = stableIdProp;    // ANTS-1905
                    props["id_prefix"]     = idPrefixProp;    // ANTS-2076
                    props["dry_run"]       = dryRunProp;      // ANTS-2077
                    {   // ANTS-5315
                        QJsonObject sampleLimitProp;
                        sampleLimitProp["type"] = QStringLiteral("integer");
                        sampleLimitProp["description"] = QStringLiteral(
                            "place_by_release: cap on each sample array in the "
                            "reply (sections_* too), 1-200, default 50. Counts "
                            "are never capped.");
                        props["sample_limit"] = sampleLimitProp;
                    }
                    {   // ANTS-6725
                        QJsonObject unknownProp;
                        unknownProp["type"] = QStringLiteral("string");
                        unknownProp["description"] = QStringLiteral(
                            "place_by_release: title of a level-2 section for shipped "
                            "items with no evidence. Omitted, they stay put.");
                        props["unknown_section"] = unknownProp;
                    }
                    {   // ANTS-6725
                        QJsonObject commitProp;
                        commitProp["type"] = QStringLiteral("boolean");
                        commitProp["description"] = QStringLiteral(
                            "place_by_release: false ignores git commits as evidence; "
                            "status text and changelog still place. Default true.");
                        props["commit_evidence"] = commitProp;
                    }
                    {   // ANTS-5704
                        QJsonObject planIdProp;
                        planIdProp["type"] = QStringLiteral("string");
                        planIdProp["description"] = QStringLiteral(
                            "Apply a dry run without resending it: a successful "
                            "dry run returns `plan_id`, and a call carrying only "
                            "caller_cwd and that id runs the previewed request "
                            "for real, re-running every check. The previewed op "
                            "may be repeated; any other payload argument "
                            "refuses bad_args. A plan is used once, by "
                            "an apply that lands; it lasts 15 minutes and a "
                            "server restart forgets it, both refusing "
                            "plan_not_found.");
                        props["plan_id"] = planIdProp;
                    }
                    props["return"]        = returnProp;      // ANTS-2080
                    props["pass"]          = passProp;        // ANTS-2126
                    {   // ANTS-4487 § 4.5
                        QJsonObject forceProp;
                        forceProp["type"] = QStringLiteral("boolean");
                        forceProp["description"] = QStringLiteral(
                            "op:\"append\" / \"append_batch\" — file a bullet whose "
                            "headline exactly matches an existing item. Without it "
                            "that append refuses `duplicate_item` (a batch skips "
                            "the entry), naming the match in `duplicate_of`.");
                        props["force"] = forceProp;
                    }
                    QJsonObject stripRunsProp;
                    stripRunsProp["type"] = "boolean";
                    stripRunsProp["description"] = QStringLiteral(
                        "op:\"repair_trailers\" — also remove the legacy "
                        "trailer run a stored body ENDS in, where every value "
                        "it carries equals its column. A run that disagrees "
                        "is listed in strip_skipped_ids and never removed. "
                        "Default false.");
                    props["strip_runs"]    = stripRunsProp;   // ANTS-4507
                    QJsonObject clearPlaceholderProp;
                    clearPlaceholderProp["type"] = "boolean";
                    clearPlaceholderProp["description"] = QStringLiteral(
                        "op:\"repair_trailers\" — also blank a `source` of "
                        "\"planned\" that is asserted and undated (the "
                        "ANTS-1129 backfill), and remove a body line declaring "
                        "only it. Caller's project only. Reports "
                        "placeholder_sources_cleared, placeholder_lines_removed "
                        "and placeholder_cleared_ids. Default false.");
                    props["clear_placeholder_source"] = clearPlaceholderProp;   // ANTS-4595
                    QJsonObject acceptLossProp;
                    acceptLossProp["type"] = "boolean";
                    acceptLossProp["description"] = QStringLiteral(
                        "op:\"convert\" — proceed although the rewrite would "
                        "drop text the file holds. Without it a real convert "
                        "refuses `text_lost`, naming the lines, and writes "
                        "nothing. A dry run never refuses; it reports. Pass "
                        "only after inspecting the loss. Default false.");
                    props["accept_text_loss"] = acceptLossProp; // ANTS-5286
                    QJsonObject acceptAmbigProp;
                    acceptAmbigProp["type"] = "boolean";
                    acceptAmbigProp["description"] = QStringLiteral(
                        "op:\"convert\" — proceed although some bullets share "
                        "their section and headline with several stored "
                        "items and would be paired by order. Without it a "
                        "real convert refuses `ambiguous_rematch`, listing "
                        "each with `candidate_ids`. Default false.");
                    props["accept_ambiguous_rematch"] = acceptAmbigProp; // ANTS-5329
                    QJsonObject maxPlannedProp;
                    maxPlannedProp["type"] = "integer";
                    maxPlannedProp["minimum"] = 0;
                    maxPlannedProp["description"] = QStringLiteral(
                        "op:\"convert\" — cap on `ids.planned[]` rows "
                        "(default 200 on a dry run, 0 on a real convert; "
                        "clamped to 5000). 0 omits the rows and "
                        "keeps the counts. `planned_total` is the uncapped "
                        "count after `planned_filter`.");
                    props["max_planned"] = maxPlannedProp;       // ANTS-5328
                    QJsonObject plannedFilterProp;
                    plannedFilterProp["type"] = "string";
                    plannedFilterProp["enum"] =
                        QJsonArray{QStringLiteral("all"), QStringLiteral("needs_decision")};
                    plannedFilterProp["description"] = QStringLiteral(
                        "op:\"convert\" — `needs_decision` keeps only rows a "
                        "human must check: origin absent, id_inferred, or "
                        "ambiguous_rematch. Default `all`.");
                    props["planned_filter"] = plannedFilterProp; // ANTS-5328
                    QJsonObject backupToProp;
                    backupToProp["type"] = "string";
                    backupToProp["description"] = QStringLiteral(
                        "op:\"convert\" — the store snapshot's file path. "
                        "Default: pre-convert-<slug>-<UTC>.sqlite in the "
                        "snapshot folder.");
                    props["backup_to"] = backupToProp;           // ANTS-6724
                    schema["properties"]   = props;

                    // ANTS-1428 — only caller_cwd is unconditionally
                    // required across every op. op:"append" needs
                    // section+status+headline+kind+source; op:"flip"
                    // needs to_status + one locator. JSON Schema's
                    // top-level `required` can't express this without
                    // `oneOf`/`allOf`; the verb enforces the
                    // conditional logic at runtime via
                    // missing_field / bad_op_combo refusals.
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
}

}  // namespace

void appendToolSchemasStore(QJsonArray &tools) {
                // ANTS-1247-INV-8: `status` filter declared in inputSchema
                // with enum [all|active|shipped] + description citing
                // token counts so Claude prefers `active` for planning
                // queries; the description carries the measured figure.
                QJsonObject roadmapTool;
                roadmapTool["name"] = "roadmap_query";
                // ANTS-1287 — `section` arg added. Description cites
                // the partial-query saving so Claude prefers section
                // slices when only one block is needed.
                // ANTS-3409 — the wire one-liner overran its 800 B budget
                // (mcp_tool_detail_field INV-5) by 14 B; the `bundles` mode
                // gloss said "bundle" twice, so its redundant middle was
                // trimmed (full per-op detail is in `detail` below / via
                // tool_info {name:"roadmap_query"}).
                roadmapTool["description"] = QStringLiteral(
                    "Query ROADMAP.md as structured bullets; a list row is "
                    "{id, status, headline_oneline, section_slug}. Filters: "
                    "status (all|active|shipped), section=<slug>, "
                    "query=<keyword>, id / "
                    "ids[]. mode: "
                    "bullets (default) | section_index (all slugs; one "
                    "item's: fetch by id) | "
                    "headline_only | bundles | report | sources | "
                    "ledger. Opt-in: include_body, "
                    "compact, fields, etag_match. Refusals: bad_case, "
                    "bad_section, bad_mode_combo, no_roadmap_loaded. "
                    "caller_cwd Required. "
                    "`source` = the backend that answered, not `path`.");
                // ANTS-2079 — full per-op reference lives in `detail`,
                // stripped from the tools/list wire and served on demand
                // by tool_info {name:"roadmap_query"}.
                roadmapTool["detail"] = QStringLiteral(
                    "ANTS-4611 — `no_roadmap_loaded` IS AN ANSWER, not a "
                    "failed call: this project keeps no ROADMAP.md, as many "
                    "projects do not. Branch on "
                    "it rather than retrying or switching tab. Where you "
                    "passed caller_cwd the envelope carries `resolved_root` "
                    "and the message names it, so a project that keeps no "
                    "roadmap is distinguishable from a root that resolved "
                    "somewhere you did not mean; the active tab is named only "
                    "where the tab is what supplied the path. "
                    "ANTS-4402 — WHICH BACKEND ANSWERED. The envelope "
                    "carries `source`: \"store\" or \"markdown\". `path` "
                    "names ROADMAP.md on BOTH, so it does not tell you. On "
                    "a migrated project the store is authoritative and an "
                    "edit made to ROADMAP.md by hand is NOT reflected here "
                    "— it will not appear in bullets, and an id filed that "
                    "way comes back in `missing_ids`. "
                    "`file_ahead_of_store:true` (with `file_highest_id` and "
                    "`store_high_water`) means the file holds ids the store "
                    "has never seen, so the answer is PROVABLY stale. It is "
                    "one-directional: absence is not proof of freshness, "
                    "because a status flip or a body edit moves no id. "
                    "ANTS-4462 — `check_sync:true` answers the SAME question "
                    "in both directions and by CONTENT rather than by id, "
                    "which is what that one-directional gap costs: two ✅ "
                    "headlines were served as 📋 with an ok:true envelope and "
                    "no id anywhere out of range. It renders the store and "
                    "compares it against the live file — the same render and "
                    "the same comparison roadmap_log runs before it "
                    "overwrites, so \"is my file in sync?\" and \"what would a "
                    "write overwrite?\" can never disagree. Returns "
                    "`file_in_sync`, plus `drift_lines` / `drift_restyled` / "
                    "`drift_lost` / `drift_lost_text` on the drifted arm only; "
                    "ANTS-5382 adds `drift_sample` ({file, render} rows) and "
                    "`drift_header_only`; ANTS-5381 adds `drift_cause` "
                    "(file, store, file_and_store, renderer, unknown). "
                    "`sync_checked:false` means nobody looked (not "
                    "store-backed, or the render failed) and must NOT be read "
                    "as in-sync. ANTS-4730 — it reports on EVERY arm, so its "
                    "absence means only that check_sync was not requested. "
                    "OPT-IN and never cached, deliberately: one "
                    "render of a 2,267-item store measures ~204 ms, more than "
                    "this verb's whole 100 ms bullet-cache TTL, so it cannot "
                    "ride every query — and a cached answer to \"is my file in "
                    "sync RIGHT NOW\" would be worse than none. Ask once at "
                    "orientation. "
                    "`query=<keyword>` is a CASE-INSENSITIVE substring "
                    "match over headline AND body; `id` fetches one bullet "
                    "and `ids[]` a bundle, both by [PROJ-NNNN]. (Both "
                    "glosses moved here from the wire description when "
                    "ANTS-4402 added `source` — the tools/list budget is "
                    "800 B and every session pays it, so the wire keeps "
                    "the names and this keeps the semantics.) "
                    "ANTS-4575 — WHETHER AN ID WAS WRITTEN DOWN. A bullet "
                    "carries `id_inferred:true` when the reader ADOPTED its "
                    "id from a bold prose lead-in instead of reading a "
                    "bracket token the author wrote: `- [ ] **Terrain "
                    "System** — …` is reported with id \"Terrain System\". "
                    "Gated, so a roadmap whose ids are all bracketed sends "
                    "the same bytes as before. Two things it does NOT say. "
                    "It is not `synthetic`, which flags a content-hash id "
                    "manufactured when there was no token at all — the two "
                    "never both fire. And it describes THE TEXT THIS CALL "
                    "READ: a migrated project's ROADMAP.md is rendered from "
                    "the store with every id in brackets, so the flag goes "
                    "quiet there rather than reporting on how the id was "
                    "first obtained. Nothing in the text separates an "
                    "inferred id from a real multi-word one, which is why "
                    "two bullets sharing a lead-in silently collide; "
                    "ANTS-3771 (declare the project's id format) is the "
                    "fix for that, and this flag is only the warning. "
                    "Query caller_cwd's project ROADMAP.md as structured "
                    "bullets. ANTS-5703 — a list row is {id, status, "
                    "headline_oneline, section_slug}; `include_body` or "
                    "`bullet_fields` gives the wide row {id, status, "
                    "headline, headline_oneline, kind, lanes, source, "
                    "section_slug}, and an id/ids fetch always does. "
                    "`headline_oneline` "
                    "(ANTS-1521) is `headline` with newlines + "
                    "whitespace runs collapsed to a single space — safe "
                    "to concatenate into a summary without post-"
                    "processing. When the parser capped a long headline at "
                    "120 chars, the bullet also carries `headline_full` "
                    "(ANTS-2075) — the untruncated text, usable as a "
                    "roadmap_log headline locator. Optional "
                    "`include_body:true` "
                    "(ANTS-1517) adds a `body` field (truncated to "
                    "~2000 chars, `body_truncated:true` set on "
                    "truncation; a truncated body keeps its head AND "
                    "its tail either side of an explicit elision "
                    "marker — ANTS-3736) — saves the 3-5 follow-up Reads a "
                    "session does to pick up Kind / Lanes / Source "
                    "prose from a dense bundle table. Optional "
                    "`status` filter — \"active\" "
                    "(📋+🚧, ~1.7 K tokens — recommended for planning "
                    "queries) / \"shipped\" (✅ only) / \"all\" (default, "
                    "~12 K tokens). Optional `section` slug — returns "
                    "only bullets within that ## or ### heading "
                    "(e.g. \"performance\", \"080\"); response carries "
                    "`section` echo. Optional `id` — fetch ONE bullet "
                    "by its [PROJ-NNNN] id (e.g. \"ANTS-1853\") in a "
                    "single call instead of paging; bypasses status + "
                    "pagination, includes the body by default, returns "
                    "{ok, bullets, count, id, found} (ANTS-1856). "
                    "Optional `ids` array — plural sibling of `id` for "
                    "N-bullet bundle fetches in one call; same bypass + "
                    "body-by-default, envelope adds matched_ids/"
                    "missing_ids accounting (ANTS-1726). Max 100 ids. "
                    "ANTS-1696 — section= empties also carry a "
                    "`section_shape` (\"table\"|\"prose\") + "
                    "`non_bullet_lines` hint when the slice has "
                    "non-bullet content (e.g. a planning table or prose "
                    "block); lets the caller skip a raw Read fallback. "
                    "Absent on bullet-rich and truly-empty sections "
                    "(back-compat). "
                    "Optional `mode` — \"bullets\" "
                    "(default) / \"section_index\" (returns a compact "
                    "{slug, headline, level, active_count, "
                    "shipped_count, total_count, active_count_id_only, "
                    "shipped_count_id_only, total_count_id_only}[] "
                    "index instead of bullets[] — use for slug discovery "
                    "before drilling in via section=; honours `status` so "
                    "status:\"active\" lists only sections with active work "
                    "(ANTS-1848)) / \"headline_only\" (ANTS-1881 — "
                    "bullets[] narrowed to id + status + headline_oneline "
                    "+ section_slug per bullet, ~10× smaller payload on "
                    "dense bundle sections; composes with section=, "
                    "status=, pagination, ETag). The `*_id_only` "
                    "parallels (ANTS-1622) count only bullets that "
                    "carry a [PROJ-NNNN] id, matching the default "
                    "bullets[] predicate — when `active_count > "
                    "active_count_id_only`, the section has legacy "
                    "narrator-prose entries that would be invisible to "
                    "a default `bullets[]` query; pass "
                    "include_narrator_bullets:true to retrieve them. "
                    "The envelope also surfaces a top-level "
                    "`legacy_format_sections[]` array listing slugs "
                    "where every direct bullet is narrator-only; the "
                    "same sections carry a per-section `legacy_format:"
                    "true` flag (ANTS-1714b) so you can spot them "
                    "without grepping the slug against the array. "
                    "ANTS-2052 — on a FULLY id-less roadmap status:active/"
                    "shipped would otherwise drop every section (all "
                    "*_id_only:0) and return sections:[]; the branch then "
                    "falls back to the raw emoji count so sections still "
                    "list, and the envelope carries top-level "
                    "`legacy_format:true` + `raw_active_count` + "
                    "`raw_shipped_count` (emoji-based) so a session_orient "
                    "bundle no longer reads as an empty queue. "
                    "ANTS-4964 — `parseable_bullets: 0` and its `warning` "
                    "appear only when the file holds no id-bearing bullet, "
                    "where count:0 means the format went unrecognised; their "
                    "absence means the roadmap parsed. A store-served read "
                    "(`source: store`) never carries them: every stored item "
                    "has an id, and a roadmap the store cannot recognise is "
                    "refused rather than served. "
                    "ANTS-1646 — every non-error response also carries "
                    "a top-level `duplicate_ids[]` field when the parser "
                    "saw the same id on more "
                    "than one bullet (each entry: `{id, occurrences:"
                    "[{section_slug, status}], truncated_count?}`); a "
                    "list or id/ids reply carries only the entries for "
                    "ids it returns (ANTS-7350). "
                    "ANTS-4546 — an AUTHORED id counts whatever its "
                    "shape: on a GFM roadmap two bullets leading with "
                    "the same bold span (`**Photo mode**`) BOTH carry "
                    "that id, and roadmap_log then refuses "
                    "`bullet_ambiguous` — so a silence here is paid for "
                    "at write time. Only the reader's own synthetic "
                    "content-hash nonces are excluded (ANTS-1688, where "
                    "they over-reported); `occurrences[]` "
                    "is capped at 3 with the dropped tail in "
                    "`truncated_count`. Absent when the roadmap is "
                    "clean. Read it as \"this id addresses more than one "
                    "bullet\" — which covers both hand-edited drift past "
                    "the `.roadmap-counter` guard and an inferred id two "
                    "bullets happen to share. "
                    "Envelope: {ok, bullets, path, "
                    "count, filter, section?, mode?, duplicate_ids?} or "
                    "{ok, sections, path, filter, mode, "
                    "legacy_format_sections?, legacy_format_hint?, "
                    "duplicate_ids?} for "
                    "section_index, or {ok:false, error, code} on error. "
                    "`bullets[].id` follows the shareable "
                    "docs/standards/roadmap-format.md § 3.5.1 spec — "
                    "any `[PROJ-NNNN]` token (letter-prefixed, "
                    "dash-then-digits) is recognised, e.g. "
                    "`[ANTS-1234]`, `[MAME-CURATOR-42]`, "
                    "`[mame-curator-7]` (ANTS-1405). "
                    "ANTS-4604 — MIXED-DIALECT ROADMAPS. `format` here means "
                    "\"the GFM adapter engaged, so kind/lanes/layman are "
                    "degraded\" — it is NOT a claim that the whole file is one "
                    "dialect, and roadmap_log's `format` answers a different "
                    "question again (the dialect of the bullet it touched, or "
                    "the one it wrote). On a file carrying BOTH shapes the "
                    "envelope adds `mixed:true` with `gfm_bullets` and "
                    "`non_gfm_bullets` counts, so a caller keying on "
                    "`format != \"ants-v1\"` can see it is not looking at a "
                    "uniform file. All three are ABSENT on a uniform roadmap, "
                    "so an envelope without them is not an older server. "
                    "`non_gfm_bullets` is deliberately not called a dialect: "
                    "the per-bullet tag is emitted only for github-task-list, "
                    "so the remainder is everything else. None of this decides "
                    "which backend serves the project — that is "
                    "migratedProject()'s own detector, which reads neither "
                    "field. ANTS-4606 — the two verbs also SPELL that dialect "
                    "differently: this verb reports `github-task-list` where "
                    "roadmap_log reports `gfm`. One format, two vocabularies, "
                    "so a caller comparing the two envelopes reads a "
                    "disagreement that is not one. Both spellings stand "
                    "deliberately: unifying them would silently break any "
                    "caller already keying on either, and this store is "
                    "machine-global, so that caller may be another project's "
                    "session. Compare dialects by mapping both spellings, "
                    "never by string equality across the two verbs.");
                roadmapTool["selection_hint"] = QStringLiteral(
                    "Use when you need to know which roadmap items "
                    "are active/shipped before quoting an ID. "
                    "Prefer over Read for triage queries; use Read "
                    "for full-text edits.");
                {
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    QJsonObject statusProp;
                    // ANTS-6907 — the two aggregates, every lifecycle word,
                    // then each word's emoji as the rendered roadmap shows it
                    // (ANTS-5695), all from RoadmapParse::kStatuses.
                    QJsonArray statusEnum{QStringLiteral("all"),
                                          QStringLiteral("active")};
                    for (const auto &st : RoadmapParse::kStatuses)
                        statusEnum.append(QLatin1String(st.word));
                    for (const auto &st : RoadmapParse::kStatuses)
                        statusEnum.append(QString::fromUtf8(st.glyph));
                    // ANTS-5376 — one value, or an array that is their union.
                    {
                        QJsonObject one;
                        one["type"] = "string";
                        one["enum"] = statusEnum;
                        QJsonObject many;
                        many["type"]     = "array";
                        many["items"]    = one;
                        many["minItems"] = 1;
                        statusProp["anyOf"] = QJsonArray{one, many};
                    }
                    statusProp["description"] = QStringLiteral(
                        "ANTS-5376 — an ARRAY of these values is their union. "
                        "Filter by lifecycle. Aggregates: \"active\" = "
                        "planned + in-progress (📋+🚧, ~7× smaller payload), "
                        "\"shipped\" = ✅, \"all\". ANTS-3400 — the granular "
                        "roadmap_log lifecycle names are also accepted and "
                        "map to a single emoji: \"planned\"=📋, "
                        "\"in-progress\"=🚧, \"considered\"=💭, "
                        "\"dropped\"=🚫 (bullets / "
                        "section= path; section_index collapses granular "
                        "names to their aggregate). An unknown value refuses "
                        "with bad_status + an `accepted` list. ANTS-3698 — "
                        "`filter` is accepted as an alias (the envelope "
                        "echoes the applied lifecycle under that name, so it "
                        "is what a caller writing the next call by hand "
                        "sends); sending both refuses bad_op_combo.");
                    props["status"] = statusProp;
                    // ANTS-3698 — `filter` alias. Declared so the arg is not
                    // reported in ignored_args now that it is honoured, and so
                    // the echo field's name resolves to a real parameter.
                    // ANTS-6626 — the same one-value-or-array shape.
                    QJsonObject filterAliasProp;
                    filterAliasProp["anyOf"] = statusProp.value("anyOf");
                    filterAliasProp["description"] = QStringLiteral(
                        "Alias for `status` (ANTS-3698) — same accepted "
                        "values. Exists because the response echoes the "
                        "applied lifecycle as `filter`; passing that name "
                        "used to be silently ignored and answered with the "
                        "full set. Sending both refuses bad_op_combo.");
                    props["filter"] = filterAliasProp;
                    // ANTS-1287 — `section` slug (optional). Unknown
                    // slug → ok:false with code=bad_section.
                    QJsonObject sectionProp;
                    sectionProp["type"] = "string";
                    sectionProp["description"] = QStringLiteral(
                        "Slug of a ## or ### heading (e.g. "
                        "\"performance-2\"). Returns the bullets "
                        "within that section AND within every section "
                        "nested inside it (ANTS-4819), so a level-2 "
                        "heading answers with its level-3 children's "
                        "items rather than nothing — the same "
                        "descendants mode:\"section_index\" rolls into "
                        "that slug's counts, on both backends; the reply "
                        "names those in `subsections`. Saves a "
                        "full reparse for partial queries. Slugs are canonically "
                        "lowercase; off-case spelling → code=bad_case "
                        "with `canonical_slug` surfaced (ANTS-1524). "
                        "Unknown slug → code=bad_section. ANTS-5285 — with "
                        "mode:\"headline_only\" and `status`, this is the "
                        "cheap way to list one section's open ids.");
                    props["section"] = sectionProp;
                    // ANTS-1856 — `id` single-item selector. The
                    // one-call answer to \"show me ANTS-NNNN\" without
                    // paging the whole roadmap.
                    QJsonObject idProp;
                    idProp["type"] = "string";
                    idProp["description"] = QStringLiteral(
                        "Fetch a single bullet by its [PROJ-NNNN] id "
                        "(e.g. \"ANTS-1853\") in one call instead of "
                        "paging. Returns {ok, bullets:[the item], "
                        "count, id, found}. Bypasses the `status` "
                        "filter + pagination (an id request wants THAT "
                        "item regardless of lifecycle), and includes "
                        "the body by default (pass include_body:false "
                        "to drop it). Case-sensitive exact match; a "
                        "case-only mismatch → code=bad_case with "
                        "`canonical_id`. Unknown id → {ok:true, "
                        "found:false, count:0}. Cannot combine with "
                        "`section` or mode:section_index "
                        "(bad_mode_combo). ANTS-4079 — on a store-backed "
                        "project the bullet carries `links` when it has any: "
                        "blocked_by / blocks, splits_from / parts, "
                        "duplicate_of / duplicated_by, supersedes / "
                        "superseded_by, relates_to, specified_by. `ids` "
                        "carries them too.");
                    props["id"] = idProp;
                    // ANTS-1726 — `ids` plural-selector. The N-call
                    // answer to "show me ANTS-1719..1724" in one go;
                    // pairs with the singular `id` selector for
                    // bundle-continuation sessions. Document-order
                    // result + matched/missing accounting.
                    QJsonObject idsProp;
                    idsProp["type"] = "array";
                    {
                        QJsonObject items;
                        items["type"] = "string";
                        idsProp["items"] = items;
                    }
                    idsProp["maxItems"] = 100;
                    idsProp["description"] = QStringLiteral(
                        "Fetch N bullets by their [PROJ-NNNN] ids "
                        "(e.g. [\"ANTS-1719\",\"ANTS-1721\"]) in one "
                        "call instead of N separate id= calls or a "
                        "status:all scan. Bypasses `status` filter + "
                        "pagination (same as singular `id`), keeps body "
                        "by default. Result is in DOCUMENT order, not "
                        "input order. Envelope: {ok, bullets, count, "
                        "matched_ids, missing_ids, found}. "
                        "ANTS-4400: each bullet carries `input_index` — its "
                        "position in the `ids` array you sent — so a caller "
                        "can restore its own ordering. Results stay in "
                        "DOCUMENT order; zipping them against your input array "
                        "without re-keying silently mis-pairs. "
                        "ANTS-4387: an id ROTATED into a docs/roadmap/*.md "
                        "archive (roadmap-format.md § 3.9) is reported in "
                        "`archived_ids` with its source in `archived_sources`, "
                        "NOT in `missing_ids` — those two were previously "
                        "indistinguishable, and for a release pre-flight or a "
                        "changelog audit (which check ids that are by "
                        "definition old) the only safe reading of \"missing\" is "
                        "to stop. `all_ids_resolved` is the flag to branch on: "
                        "`found:true` is true of a PARTIALLY resolved set, so a "
                        "caller reading it alone never learns two of its fifty "
                        "did not resolve. "
                        "Duplicates de-duped (first occurrence wins). "
                        "Empty array (zero elements) → falls through to "
                        "the normal list path. A comma/whitespace-joined "
                        "STRING (\"ANTS-1719,ANTS-1721\") is coerced to "
                        "this array form; a present-but-otherwise-typed or "
                        "non-empty-but-all-malformed ids refuses bad_args "
                        "rather than silently dumping the full list "
                        "(ANTS-3541). Cannot combine with `id`, `section`, "
                        "or `mode:section_index` (bad_mode_combo). Max 100 "
                        "items (bad_args). Pairs with singular `id` "
                        "(ANTS-1856).");
                    props["ids"] = idsProp;
                    // ANTS-1398 — opt-in to retain section-rollup
                    // bullets (empty id/headline, status emoji only).
                    // Default false; the dropped rollups are visual
                    // chrome the dialog uses but actionable-item
                    // clients never want them in bullets[].
                    QJsonObject inclHeadersProp;
                    inclHeadersProp["type"] = "boolean";
                    inclHeadersProp["default"] = false;
                    inclHeadersProp["description"] = QStringLiteral(
                        "If true, retain section-rollup bullets "
                        "(empty id+headline, status emoji only) in "
                        "bullets[]. Default false — drops them so "
                        "clients get only actionable entries. "
                        "Opt-in for back-compat callers (ANTS-1398).");
                    props["include_section_headers"] = inclHeadersProp;
                    // ANTS-1425 — opt-in for narrator bullets (empty
                    // id, non-empty headline — section-summary prose).
                    QJsonObject inclNarratorsProp;
                    inclNarratorsProp["type"] = "boolean";
                    inclNarratorsProp["default"] = false;
                    inclNarratorsProp["description"] = QStringLiteral(
                        "If true, retain narrator bullets (empty id, "
                        "non-empty headline — section-summary prose "
                        "like \"Trust-model gaps in IPC sockets.\"). "
                        "Default false — roadmap-format.md § 3.5.1 "
                        "makes the [PROJ-NNNN] ID mandatory for every "
                        "actionable bullet, so empty-id is a "
                        "non-actionable marker. Opt-in for back-compat "
                        "callers (ANTS-1425).");
                    props["include_narrator_bullets"] = inclNarratorsProp;
                    // ANTS-1517 — include_body opt-in. Default false.
                    QJsonObject inclBodyProp;
                    inclBodyProp["type"] = "boolean";
                    inclBodyProp["default"] = false;
                    inclBodyProp["description"] = QStringLiteral(
                        "ANTS-4362 — an `id`/`ids` fetch returns bodies "
                        "WITHOUT this flag; a status- or section-filtered "
                        "query withholds them unless it is set, because a "
                        "filter can match the whole roadmap. A filtered reply "
                        "that withheld them carries `bodies_omitted:true`, so "
                        "a missing body is never mistaken for a bullet that "
                        "has none; its rows carry id, status, "
                        "headline_oneline and section_slug unless "
                        "bullet_fields names others. "
                        "If true, each bullet carries a `body` field "
                        "(continuation prose, truncated to ~2000 chars "
                        "with `body_truncated:true` on truncation). "
                        "ANTS-4557 — `body` is the bullet's CONTINUATION "
                        "lines only: the head line is `headline` / "
                        "`headline_oneline` in the same envelope and is no "
                        "longer repeated as the body's first line. The "
                        "trailer lines ARE body lines and stay, on both "
                        "backends. ANTS-4599 — and a trailer line may be "
                        "COMPOSED rather than quoted: the record is built by "
                        "rendering the item and re-parsing it, and the render "
                        "emits a line for every column whose key the stored "
                        "prose does not declare at a line start. So a body "
                        "that never wrote `Lanes:` reads back carrying one. "
                        "This field answers WHAT THIS BULLET SAYS IN "
                        "ROADMAP.md — truthfully, since the file is generated "
                        "from the store — and NOT whether the stored body "
                        "declares that field. ANTS-4813 — "
                        "`composed_trailers` names the keys the render wrote, "
                        "so the two ARE distinguishable from the reply. Read "
                        "it before passing a trailer line back as "
                        "op:\"amend_body\" old_text: a key named there is a "
                        "COLUMN, reachable only by op:\"amend_field\", and "
                        "amend_body refuses on it however plainly it appears "
                        "in `body`. Emitted only when non-empty and only "
                        "alongside a body, so its absence is not a withheld "
                        "answer. On the markdown backend it is always empty, "
                        "and that is the TRUE answer rather than a divergence: "
                        "there every line was written by an author, so nothing "
                        "was composed. "
                        "ANTS-4558 — and they keep their own "
                        "indentation: the block is dedented by its COMMON "
                        "leading whitespace, so a nested list or an indented "
                        "command line comes back with its depth, and text you "
                        "read here can be handed straight back to "
                        "op:\"amend_body\". "
                        "ANTS-3736 — a truncated body keeps BOTH its head "
                        "and its final ~1 KiB, joined by an explicit "
                        "`… [body elided — tail follows; refetch by id "
                        "with max_body_bytes for more] …` marker, so an "
                        "append-only progress-log body still reports its "
                        "CURRENT state and not just its oldest text. "
                        "ANTS-4904 — a truncated body also carries "
                        "`body_bytes`, the WHOLE body's size, so you can tell "
                        "what fraction you are holding instead of inferring "
                        "one; and `body_from_end:true` on a TARGETED id/ids "
                        "fetch keeps the END of the body rather than head + "
                        "tail, with the elision marker at the FRONT. Reach "
                        "for it when the item is a progress log and the "
                        "answer is its last paragraph: a 1 KiB tail is a "
                        "sliver of it, and raising max_body_bytes to get more "
                        "raises the head with it until the reply spills and "
                        "the preview drops the body altogether. It is inert "
                        "where nothing was truncated, so it can be passed "
                        "unconditionally. "
                        "Default false. Use when triaging dense bundle "
                        "tables where the rationale lives in the body, "
                        "not the headline (ANTS-1517). ANTS-3402 — on a "
                        "TARGETED id=/ids= fetch, raise the cap with "
                        "`max_body_bytes` to read a large multi-phase epic "
                        "body in one call (list queries stay at 2000). For "
                        "a large section body, read_region section= is the "
                        "recommended untruncated path.");
                    props["include_body"] = inclBodyProp;
                    // ANTS-3402 — opt-in higher body cap for id/ids fetches.
                    QJsonObject maxBodyProp;
                    maxBodyProp["type"] = "integer";
                    maxBodyProp["description"] = QStringLiteral(
                        "Max body bytes for a TARGETED id=/ids= fetch. "
                        "ANTS-4630 — the ceiling depends on how many ids you "
                        "named: a fetch naming ONE id clamps to [2000, "
                        "1048576] and so can read a body of any realistic "
                        "size WHOLE, middle included; a wider ids= fetch "
                        "still clamps to [2000, 16384] so one call cannot "
                        "pull N oversized bodies inline. Before that fix the "
                        "ceiling was 16384 everywhere, which is also where "
                        "the elision fired — so for a body over 16 KiB the "
                        "remedy the elision marker names could not reach "
                        "past the wall that produced it, and the middle was "
                        "unreadable by any argument (read_spill did not help: "
                        "the body was elided before the response was "
                        "serialised, so the spill held elided text). "
                        "ANTS-4091 — the targeted "
                        "DEFAULT is no longer 2000: it is 16384/N for an "
                        "N-id fetch, floored at 2000, so a single-id fetch "
                        "returns any body under 16 KiB whole (elision drops "
                        "the MIDDLE, where a resume plan sits) while a wide "
                        "id-set stays payload-bounded. Pass this to override. "
                        "ANTS-5467 — on a list or section query it may only "
                        "LOWER the 2000 cap, clamped to [400, 2000]; a clamp "
                        "is announced with `body_cap_clamped`. Ignored on "
                        "section_index. "
                        "ANTS-7822 — when an ids fetch would be offloaded, it "
                        "returns the rows that fit whole and names the rest in "
                        "`remaining_ids`, with `page_reason`. ANTS-5477 — a "
                        "lone row still over is shortened with the elision "
                        "marker and carries `bodies_shrunk_to_fit`, "
                        "`max_body_bytes_effective` and `shrink_reason`. A "
                        "single id asked for by size is exempt. ANTS-5364 — this value also raises "
                        "the spill threshold for the call, to itself plus "
                        "4 KiB, at most 64 KiB; a larger reply still spills, "
                        "so read_spill reaches the middle.");
                    props["max_body_bytes"] = maxBodyProp;
                    // ANTS-4904 — read a progress-log bullet's TAIL.
                    QJsonObject fromEndProp;
                    fromEndProp["type"] = "boolean";
                    fromEndProp["default"] = false;
                    fromEndProp["description"] = QStringLiteral(
                        "TARGETED id/ids fetch only. Keep the END of an "
                        "over-cap body instead of ANTS-3736's head + 1 KiB "
                        "tail, with the elision marker at the FRONT. A "
                        "long-lived item is an append-only progress log, so "
                        "the sentence a resuming session wants is its LAST "
                        "paragraph — and raising `max_body_bytes` to reach "
                        "more of it raises the head too, until the reply "
                        "spills and the preview drops the body altogether. "
                        "With this, `max_body_bytes` sizes the TAIL, so one "
                        "small call answers 'where does this stand?'. Inert "
                        "where nothing was truncated, so it is safe to pass "
                        "unconditionally; ignored on list / section / "
                        "section_index paths, whose cap is a payload bound "
                        "across many rows rather than a question about one "
                        "item. Pair it with `body_bytes` (emitted on every "
                        "truncated body) to see how much you did not get.");
                    props["body_from_end"] = fromEndProp;
                    // ANTS-4836 — `kind` filter.
                    QJsonObject kindFilterProp;
                    kindFilterProp["type"] = "string";
                    kindFilterProp["description"] = QStringLiteral(
                        "Keep only bullets whose `kind` equals this, "
                        "case-folded — the one field that was settable and "
                        "readable but never selectable, so \"which review "
                        "fixes are still open?\" meant pulling every active "
                        "bullet and sorting by hand. Composes with `status`, "
                        "`section` and `query`. An unrecognised value REFUSES "
                        "with `bad_kind` and an `accepted` list, exactly as "
                        "`status` refuses `bad_status`: a silently ignored "
                        "filter returns the FULL set, which reads as \"nothing "
                        "matches that kind\" and is indistinguishable from a "
                        "real empty result. Applies under mode:"
                        "\"headline_only\" too — filtering runs before the "
                        "projection that drops the field.");
                    props["kind"] = kindFilterProp;
                    // ANTS-4985 — `source` provenance filter.
                    QJsonObject sourceFilterProp;
                    { QJsonArray ty; ty.append(QStringLiteral("string"));
                                     ty.append(QStringLiteral("array"));
                      sourceFilterProp["type"] = ty; }
                    sourceFilterProp["description"] = QStringLiteral(
                        "Keep only bullets whose `Source:` starts with this "
                        "PREFIX, case-folded. Prefix rather than equality "
                        "because the recognised values are DATED "
                        "(`indie-review-2026-05-13`), so equality answers "
                        "nothing a caller asks; and there is no `accepted` "
                        "list to refuse against the way `kind` has one, "
                        "because the column is free text (2599 distinct "
                        "values over 6706 items, measured 2026-09-09). "
                        "Accepts a STRING or an ARRAY of strings, matching if "
                        "ANY prefix hits, because stored items keep the "
                        "spelling they were filed under. For \"from any "
                        "review\" use `from_review`. "
                        "Composes with `status`, `kind`, `section` and "
                        "`query`. Present-but-empty REFUSES `bad_args` rather "
                        "than returning the full set, which reads as "
                        "\"everything came from there\". The envelope echoes "
                        "the applied prefixes as `source` plus "
                        "`source_filtered_out`, so a zero-row answer is "
                        "distinguishable from a filter that did nothing. Each "
                        "bullet now carries `source` as a field, beside `kind` "
                        "and `lanes`.");
                    props["source"] = sourceFilterProp;
                    // ANTS-8038 — the provenance question `source` cannot ask.
                    QJsonObject fromReviewProp;
                    fromReviewProp["type"] = "boolean";
                    fromReviewProp["description"] = QStringLiteral(
                        "Keep only items whose Source names a review or check, any "
                        "spelling (true), or only the rest (false). Refused with id, "
                        "ids, section_index.");
                    props["from_review"] = fromReviewProp;
                    // ANTS-8039
                    QJsonObject priorityFilterProp;
                    priorityFilterProp["type"] = QJsonArray{"integer", "array"};
                    priorityFilterProp["description"] = QStringLiteral(
                        "Keep only these priority bands, one number 1-5 or an array. "
                        "3 also matches items with no priority. Refused with id, "
                        "ids, section_index.");
                    props["priority"] = priorityFilterProp;
                    // ANTS-3391 — `query` keyword text-filter.
                    QJsonObject queryProp;
                    queryProp["type"] = "string";
                    queryProp["description"] = QStringLiteral(
                        "Case-insensitive keyword filter (substring). "
                        "Narrows the list to bullets whose headline (or "
                        "headline_full) OR body contains this text — or "
                        "whose id does, when the id holds a space (a "
                        "github-task-list title parsed as an id, ANTS-5257; "
                        "`query_fields` echoes what was searched), "
                        "composing with the status + section= filters — the "
                        "one-call \"find roadmap items mentioning X\". The "
                        "echoed `query` confirms it applied. Matches against "
                        "the same ~2000-char-capped body the list emits, so a "
                        "keyword only in a longer body's tail may be missed; "
                        "for an exact item use id / ids instead. Does NOT "
                        "combine with id / ids / mode:bundles (bad_mode_combo "
                        "— those are targeted or aggregate surfaces with no "
                        "per-bullet list to filter). ANTS-4610: "
                        "mode:section_index is the EXCEPTION — there `query` "
                        "narrows the INDEX by section name, matching the "
                        "headline or the slug (`query:\"dev experience\"` and "
                        "`query:\"dev-experience\"` both resolve), and the "
                        "reply carries `sections_considered` / "
                        "`sections_filtered_out` so zero matches is "
                        "distinguishable from a roadmap with no sections. It "
                        "is the cheap way to resolve the one slug "
                        "roadmap_log's `section` wants: unnarrowed that index "
                        "runs to tens of rows, and neither `fields` (top-level "
                        "keys, so [\"sections\"] keeps the array) nor "
                        "`compact` (drops empty values, not rows) cuts it. "
                        "ANTS-4367: a SHORT query needs narrowing — "
                        "`query:\"CI\"` matches \"decision\", \"efficiency\", "
                        "\"precision\" and \"facing\", and the damage is "
                        "REORDERING rather than padding, since genuine hits get "
                        "pushed off page one while truncated:true gives no clue "
                        "the answer is in the tail. Pass `whole_word:true` (or "
                        "`regex:true`) instead of raising `limit`, which grows "
                        "the payload at identical signal-to-noise.");
                    props["query"] = queryProp;
                    {   // ANTS-4927 — `q` as an alias for `query`. It must be
                        // DECLARED, not merely honoured: the dispatcher refuses
                        // a key these properties do not declare (ANTS-4659),
                        // even one the handler reads.
                        QJsonObject qAlias; qAlias["type"] = "string";
                        qAlias["description"] = QStringLiteral(
                            "Alias for `query` (ANTS-4927) — the short form a "
                            "caller naturally reaches for. Accepted for the "
                            "same reason `filter` aliases `status` and "
                            "`max_results` aliases `limit`: unrecognised, it "
                            "landed in ignored_args and the call returned an "
                            "UNFILTERED page, which is the one result shape "
                            "that cannot be told from an answer. Sending both "
                            "refuses bad_op_combo.");
                        props["q"] = qAlias;
                    }
                    // ANTS-4367 — the two narrowing knobs.
                    QJsonObject wwProp; wwProp["type"] = "boolean";
                                        wwProp["default"] = false;
                                        wwProp["description"] = QStringLiteral(
                        "Optional (ANTS-4367). Wrap `query` in word boundaries "
                        "so a short acronym stops matching inside longer words. "
                        "Still case-insensitive — it narrows the BOUNDARY, not "
                        "the casing, so \"CI\" still finds a bullet writing it "
                        "\"ci\". A hyphenated occurrence (`CI-parity`) DOES "
                        "match, because `-` is a word boundary. Default false, "
                        "so every existing caller is byte-identical.");
                    QJsonObject qReProp; qReProp["type"] = "boolean";
                                         qReProp["default"] = false;
                                         qReProp["description"] = QStringLiteral(
                        "Optional (ANTS-4367). Treat `query` as a regular "
                        "expression (case-insensitive) — the same knob "
                        "workspace_search spells the same way, so a caller who "
                        "knows one knows the other. Wins over `whole_word` when "
                        "both are sent. A malformed pattern refuses with "
                        "bad_args rather than matching nothing silently, since "
                        "zero hits with no explanation reads as \"the roadmap "
                        "has no such items\".");
                    props["whole_word"] = wwProp;
                    props["regex"]      = qReProp;
                    // ANTS-7297 — search the headline, not the body.
                    QJsonObject qHlProp; qHlProp["type"] = "boolean";
                                         qHlProp["default"] = false;
                                         qHlProp["description"] = QStringLiteral(
                        "Optional (ANTS-7297). Match `query` against the "
                        "headline, headline_full and a title-shaped id only, "
                        "not the body, so a broad term or regex stops pulling "
                        "in every item whose body mentions it. "
                        "`query_fields` then omits \"body\". Default false.");
                    props["query_headline_only"] = qHlProp;
                    // ANTS-5468 — per-row body line filter.
                    QJsonObject bmProp; bmProp["type"] = "string";
                                        bmProp["description"] = QStringLiteral(
                        "ANTS-5468. Keep only the body lines that contain this "
                        "text, case-insensitively. Matched against the "
                        "WHOLE body before any cap, on the list, section, id "
                        "and ids paths, and it turns bodies on. A list or "
                        "section drops rows with no matching line; id and ids "
                        "keep theirs. `body_match_rows_hit` counts rows that "
                        "kept a line. Plain text that reads as a pattern and "
                        "matches nothing refuses bad_args. Each row gains "
                        "`body_lines_dropped`; the envelope echoes it. Refuses "
                        "bad_mode_combo with include_body:false and on "
                        "headline_only, section_index, bundles and report.");
                    QJsonObject bmReProp; bmReProp["type"] = "boolean";
                                          bmReProp["default"] = false;
                                          bmReProp["description"] = QStringLiteral(
                        "ANTS-5468. Read `body_match` as a case-insensitive "
                        "regular expression. A malformed one refuses bad_args.");
                    QJsonObject bmCtxProp; bmCtxProp["type"] = "integer";
                                           bmCtxProp["minimum"] = 0;
                                           bmCtxProp["maximum"] = 10;
                                           bmCtxProp["description"] = QStringLiteral(
                        "ANTS-6996. Also keep this many lines either side of "
                        "each `body_match` line, as grep -C does (0-10, "
                        "default 0).");
                    props["body_match"]         = bmProp;
                    props["body_match_regex"]   = bmReProp;
                    props["body_match_context"] = bmCtxProp;
                    // ANTS-5315 — a release, resolved to its section.
                    QJsonObject verProp; verProp["type"] = "string";
                                         verProp["description"] = QStringLiteral(
                        "ANTS-5315. A release, such as \"0.10.0\" or a patch "
                        "stream \"0.4.x\": selects the section whose title "
                        "starts with it and answers as section= does. The "
                        "version IS the section title. Unknown refuses "
                        "bad_version with `versions`; refuses bad_mode_combo "
                        "with section, id, ids, section_index, bundles and "
                        "report.");
                    props["version"] = verProp;
                    // ANTS-1437 — mode arg. Default "bullets" (legacy).
                    // "section_index" returns a compact section index
                    // instead of bullets — use to discover slugs cheaply.
                    QJsonObject modeProp;
                    modeProp["type"] = "string";
                    QJsonArray modeEnum;
                    modeEnum.append("bullets");
                    modeEnum.append("section_index");
                    // ANTS-1881 — third mode value. Narrow per-bullet
                    // shape for callers that only want the catalogue.
                    modeEnum.append("headline_only");
                    // ANTS-1922 — fourth mode value. Groups active items
                    // into thematic work-bundles for session triage.
                    modeEnum.append("bundles");
                    // ANTS-4501 — fifth mode value. One aggregate over the
                    // store: totals, lifecycle, and throughput per period.
                    modeEnum.append("report");
                    // ANTS-4119 / ANTS-4993 — the provenance vocabulary.
                    modeEnum.append("sources");
                    // ANTS-5516 — stale in-progress items and commits with no id.
                    modeEnum.append("ledger");
                    // ANTS-7901 — every item with its whole body, one reply.
                    modeEnum.append("export");
                    modeProp["enum"] = modeEnum;
                    modeProp["default"] = "bullets";
                    // ANTS-4501 § 2.4 — the report's own arguments. `scope`
                    // opts into the cross-project view; `since`/`until` replace
                    // the four standard buckets with one half-open window.
                    QJsonObject scopeProp;
                    scopeProp["type"] = "string";
                    QJsonArray scopeEnum;
                    scopeEnum.append("project");
                    scopeEnum.append("all");
                    scopeProp["enum"] = scopeEnum;
                    scopeProp["default"] = "project";
                    scopeProp["description"] = QStringLiteral(
                        "mode:\"report\" only. \"project\" (default) reports "
                        "the project at caller_cwd; \"all\" sums every "
                        "registered project in the machine-global store — the "
                        "one view no single ROADMAP.md can give.");
                    props["scope"] = scopeProp;
                    QJsonObject sinceProp;
                    sinceProp["type"] = "string";
                    sinceProp["description"] = QStringLiteral(
                        "mode:\"report\" only. YYYY-MM-DD. Replaces the four "
                        "standard buckets with a single `periods.since` entry "
                        "over [since, until) — half-open at the top like every "
                        "standard bucket, so two adjacent windows tile without "
                        "overlapping.");
                    props["since"] = sinceProp;
                    QJsonObject untilProp;
                    untilProp["type"] = "string";
                    untilProp["description"] = QStringLiteral(
                        "mode:\"report\" only. YYYY-MM-DD, exclusive upper "
                        "bound for `since`. Defaults to tomorrow's boundary, "
                        "so the default window includes today.");
                    props["until"] = untilProp;
                    QJsonObject shipSinceProp;
                    shipSinceProp["type"] = "string";
                    shipSinceProp["description"] = QStringLiteral(
                        "ANTS-4715. YYYY-MM-DD. Narrows the LIST path — "
                        "mode:\"bullets\" and mode:\"headline_only\" — to items "
                        "the STORE says shipped in [shipped_since, "
                        "shipped_until), so it answers WHICH ids closed in a "
                        "window where mode:\"report\" answers only how many. "
                        "That gap is why a release gate had to open "
                        "roadmap.sqlite directly. Composes with `status` and "
                        "with pagination; REFUSES bad_mode_combo on id / ids / "
                        "section= / section_index / bundles / report rather "
                        "than being ignored, because an ignored window returns "
                        "something that looks like a release list and is not "
                        "one. Store-backed projects only (project_not_"
                        "registered otherwise) — the roadmap FILE carries no "
                        "ship date. Day granularity: the column is a DATE, so "
                        "items cannot be ordered within a day. The envelope "
                        "echoes the resolved window plus `shipped_in_window`, "
                        "the store's own count — compare it against the rows "
                        "returned, since an id the store dated but the file "
                        "lacks is exactly what an audit is hunting. "
                        "`shipped_undated` appears when the store holds "
                        "shipped items with NO date: those cannot appear in "
                        "any window, so a complete-looking result may not be. "
                        "Dates are stamped going forward only; "
                        "roadmap_log op:\"backfill_dates\" fills the rest from "
                        "git history.");
                    props["shipped_since"] = shipSinceProp;
                    QJsonObject shipUntilProp;
                    shipUntilProp["type"] = "string";
                    shipUntilProp["description"] = QStringLiteral(
                        "ANTS-4715. YYYY-MM-DD, EXCLUSIVE upper bound for "
                        "`shipped_since` — half-open like mode:\"report\"'s "
                        "buckets, so two adjacent windows tile without "
                        "double-counting a boundary date. Defaults to "
                        "tomorrow, so the default window includes today. May "
                        "be passed alone, which reads as everything shipped "
                        "BEFORE that date.");
                    props["shipped_until"] = shipUntilProp;
                    modeProp["description"] = QStringLiteral(
                        "Response mode. \"bullets\" (default) returns "
                        "bullets[]. \"section_index\" returns "
                        "sections[{slug, headline, level, active_count, "
                        "shipped_count, total_count, "
                        "active_count_id_only, shipped_count_id_only, "
                        "total_count_id_only, direct_active_count, "
                        "direct_shipped_count, direct_total_count}] (the "
                        "`*_id_only` parallels match the default bullets[] "
                        "predicate; ANTS-1622; the plain counts include "
                        "subsections and `direct_*` do not, so sum "
                        "`direct_*` for a total; ANTS-4986) and no bullets — "
                        "use for slug discovery (response < 5 KB on a "
                        "500-bullet roadmap). ANTS-1848 — honours `status`: "
                        "status:\"active\"/\"shipped\" drops sections whose "
                        "matching *_count_id_only is 0 (status:\"active\" is "
                        "the lean planning call); status:\"all\" (default) "
                        "emits every section. ANTS-1729 — section_index "
                        "now auto-truncates the sections[] array under the "
                        "~20 KB soft cap (emitting truncated/next_offset) "
                        "and accepts offset/limit to page through a "
                        "many-section roadmap. Cannot combine with "
                        "section= (bad_mode_combo). ANTS-1881 — "
                        "\"headline_only\" returns bullets[] narrowed to "
                        "{id, status, headline_oneline, section_slug} per "
                        "bullet (skips body/lanes/kind). ANTS-4699 — those "
                        "four keys are the MODE's contract (ANTS-1881 INV-2: "
                        "extra keys fail, missing keys fail), NOT a `fields` "
                        "default, so `kind` is not obtainable here by any "
                        "argument and a caller needing it wants an "
                        "unfiltered id/ids fetch. Stated because a project "
                        "doc had recorded the wider claim that a filtered "
                        "call still returns kind. ANTS-4712 — the `ids` path "
                        "is the ONE documented exemption: each bullet there "
                        "also carries `input_index` (ANTS-4400), so it emits "
                        "those four keys plus that one. Deliberate, because "
                        "results come back in DOCUMENT order and a lean shape "
                        "is exactly where a caller zipping them against its "
                        "own array mis-pairs — the bug `input_index` exists "
                        "to stop. The singular `id` path emits four. ~10× smaller "
                        "payload on dense bundle sections; composes with "
                        "section=, status=, id=, pagination, and ETag. "
                        "ANTS-1922 — \"bundles\" groups the active subset "
                        "(📋+🚧) into thematic work-bundles by headline-token "
                        "similarity (the one-call \"what's the next bundle "
                        "of related to-dos?\" view). Active-only — a passed "
                        "`status` is ignored; cannot combine with section=, "
                        "id, or ids (bad_mode_combo). Returns "
                        "bundles[{bundle_label, lanes, size, items[{id, "
                        "status, headline_oneline, lanes, "
                        "possibly_resolved_by?, possibly_resolved_score?, "
                        "gate_note?, blocked?}]}] sorted by size desc, plus "
                        "active_total / bundle_count / truncated. "
                        "`possibly_resolved_by` flags an item a shipped ✅ "
                        "sibling may already cover; `gate_note`/`blocked` "
                        "surface a body gate/blocker marker.");
                    // ANTS-4501 — appended after the base text above. The
                    // report's gloss lives HERE and not in the wire
                    // description, which is byte-capped at 800
                    // (mcp_tool_detail_field INV-5). This property has no cap.
                    modeProp["description"] = modeProp["description"].toString()
                        + QStringLiteral(
                        " ANTS-4501 — \"report\" returns ONE aggregate over the "
                        "store and no bullets[]: totals (items / open / "
                        "in_progress / shipped), by_status, by_kind (chosen "
                        "kinds; import-defaulted ones count as "
                        "kind_not_recorded), throughput "
                        "per day / week / month / year, age_open and "
                        "time_to_close. `open` is planned + in-progress + "
                        "considered — an enumeration, NOT status != shipped, "
                        "because a `dropped` item is not outstanding work. "
                        "Every bucketed figure ships beside a `coverage` block "
                        "counting the rows that could not be bucketed, so a "
                        "figure computed over dated rows can never read as a "
                        "total — on an unbackfilled store that is most of them. "
                        "Refuses section / id / ids with bad_mode_combo, and "
                        "writes nothing. \"sources\" lists the `Source:` "
                        "values with their counts (see source_group). "
                        "\"ledger\" lists stale in-progress items and commits "
                        "naming no roadmap id (see stale_days and range), "
                        "plus each cited id's first and last commit date, "
                        "cited ids the store lacks, and items shipped since "
                        "the oldest commit's day that no commit names.");
                    props["mode"] = modeProp;
                    // ANTS-1436 — offset/limit pagination args.
                    QJsonObject offsetProp;
                    offsetProp["type"] = "integer";
                    offsetProp["minimum"] = 0;
                    offsetProp["description"] = QStringLiteral(
                        "0-based start index into the post-filter "
                        "bullets array. Defaults to 0. Use with "
                        "`limit` to page through large responses. "
                        "Past-end returns empty bullets[] with "
                        "offset == total.");
                    props["offset"] = offsetProp;
                    QJsonObject limitProp;
                    limitProp["type"] = "integer";
                    limitProp["minimum"] = 1;
                    limitProp["maximum"] = 500;
                    limitProp["description"] = QStringLiteral(
                        "Cap on bullets[] length (1..500). If "
                        "omitted, server auto-truncates when the "
                        "response would exceed ~20 KB. ANTS-3543 — on "
                        "that auto path the server first downshifts the "
                        "whole list to headline-only rows ({id, status, "
                        "headline_oneline, section_slug}) so you keep "
                        "every id instead of losing the tail, emitting "
                        "`downshifted:true`; the drop signals "
                        "(`truncated`/`next_offset`) are cleared when the "
                        "lean list is complete, and only reappear if even "
                        "the lean list overflows. Explicit limit caps "
                        "rows, still cut by bytes; downshift only when omitted. "
                        "When pagination applies, envelope carries "
                        "offset/limit/total/truncated and next_offset "
                        "when truncated.");
                    props["limit"] = limitProp;
                    // ANTS-4701 — `max_results` alias, declared for the same
                    // reason ANTS-3698 declared `filter`: so the argument is
                    // not reported in ignored_args now that it is honoured.
                    // An undeclared-but-honoured arg is the worse of both
                    // states — it works, and the envelope says it was dropped.
                    QJsonObject maxResultsAliasProp;
                    maxResultsAliasProp["type"]    = "integer";
                    maxResultsAliasProp["minimum"] = 1;
                    maxResultsAliasProp["maximum"] = 500;
                    maxResultsAliasProp["description"] = QStringLiteral(
                        "Alias for `limit` (ANTS-4701) — same range and same "
                        "meaning; sending both refuses bad_op_combo. Accepted "
                        "because workspace_search, the other list verb a "
                        "session reaches for, spells this cap `max_results`, "
                        "so the name a caller naturally carries across used "
                        "to be dropped into ignored_args and answered with "
                        "the FULL set — on mode:\"headline_only\" that is "
                        "every row, which then spills. Learning after the "
                        "call that the cap applied to nothing costs most "
                        "exactly the caller who was trying to bound the "
                        "response.");
                    props["max_results"] = maxResultsAliasProp;
                    // ANTS-1391 — caller_cwd anchor.
                    props["caller_cwd"] = makeCallerCwdReadProp();
                    props["etag_match"] = makeEtagMatchProp();   // ANTS-1499
                    // ANTS-4837 — the PER-ROW counterpart of `fields`, which
                    // reaches top-level envelope keys only.
                    {
                        QJsonObject p;
                        p["type"] = QStringLiteral("array");
                        QJsonObject items;
                        items["type"] = QStringLiteral("string");
                        p["items"] = items;
                        p["description"] = QStringLiteral(
                            "Keep only these keys on each bullet -- the "
                            "per-row counterpart of `fields`, which reaches "
                            "top-level envelope keys only. Closes the two "
                            "shapes neither argument could express: "
                            "mode:\"headline_only\" has a fixed four-key "
                            "contract that cannot carry `kind`, and the wide "
                            "shape emits `headline` and `headline_oneline` as "
                            "byte-identical strings on a single-line headline. "
                            "`bullet_fields:[\"id\",\"status\",\"kind\"]` is "
                            "the triage shape. A key absent from a row is not "
                            "emitted rather than emitted null, since these "
                            "rows are already gated (`evidence`, `anchor`, "
                            "`bold_id`, `headline_full`). A name no row "
                            "carries is reported in `bullet_fields_unmatched` "
                            "beside `bullet_fields_available`, so a "
                            "misspelling is visible rather than an empty row. "
                            "REFUSED with bad_mode_combo on headline_only / "
                            "section_index / bundles / report, each of which "
                            "owns its row shape. On the ids path "
                            "`input_index` survives a projection that does not "
                            "name it (ANTS-4712), because results come back in "
                            "DOCUMENT order and zipping without it mis-pairs. "
                            "It also suppresses the automatic downshift to the "
                            "lean shape, which would otherwise discard the "
                            "projection you asked for.");
                        props["bullet_fields"] = p;
                    }
                    props["fields"] = makeFieldsProp();          // ANTS-1720
                    props["compact"] = makeCompactProp();        // ANTS-2091
                    // ANTS-1907 — per-section ETag short-circuit (section=
                    // mode) + opt-in per-section etag emission
                    // (section_index mode). Independent of the dispatch-
                    // layer file-level etag; lets a /cold-eyes or
                    // /test-audit loop reading many sections per pass
                    // skip the re-emit on sections that didn't change.
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Per-section ETag short-circuit (ANTS-1907). "
                            "On a section= query, pass back the "
                            "`section_etag` field returned by a previous "
                            "call; when the section's bytes are unchanged "
                            "the verb returns "
                            "{ok:true, unchanged:true, section, "
                            "section_etag, path} — saves the bullets[] "
                            "body. Independent of `etag_match` (file-"
                            "level); use this when /cold-eyes / /test-"
                            "audit loops touch many sections per pass "
                            "and most are stable across an edit to one. "
                            "ANTS-4732 — it is the `section` ARGUMENT that "
                            "selects this, never `mode`: the short-circuit "
                            "returns from inside the section branch before "
                            "any projection runs, so it IS honoured under "
                            "mode:\"headline_only\" (this row previously said "
                            "it was ignored there). mode:\"section_index\" and "
                            "mode:\"bundles\" take their own branches and "
                            "never reach it. The etag keys on the section's "
                            "BYTES and not on `mode`, so a caller that varies "
                            "`mode` between calls can be answered `unchanged` "
                            "for a payload shape it did not ask for.");
                        props["section_etag_match"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "If true, each section in section_index "
                            "carries a `section_etag` field (ANTS-1907) "
                            "— a SHA-256 hash of the section's byte slice "
                            "stable under edits to OTHER sections. Pair "
                            "with `section_etag_match` on follow-up "
                            "section= calls to avoid re-emitting "
                            "unchanged bullets. Default false (envelope "
                            "shape unchanged when omitted; opt-in pays "
                            "a one-time per-section slicing cost).");
                        props["include_section_etags"] = p;
                    }
                    // ANTS-4467 — the slug projection for section_index.
                    {
                        QJsonObject p; p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "mode:\"section_index\" only (ANTS-4467). Return "
                            "a flat `slugs` array of slug strings instead of "
                            "the section objects. section_index exists to hand "
                            "back the slugs roadmap_log's `section` argument "
                            "requires, and on a large roadmap the full objects "
                            "overflow the inline budget and spill — which "
                            "keeps whole bodies for a PREFIX of rows and "
                            "shape-only stubs for the rest, the worst split "
                            "for a reply whose caller needs one key from every "
                            "row. Measured: 84 sections returned slugs for 8. "
                            "The flat array is well under 2 KB at that size "
                            "and does not spill. Same filter, same drop rules, "
                            "same order — only the row shape changes.");
                        props["slugs_only"] = p;
                    }
                    {   // ANTS-5154 — titles beside the flat slug list.
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["description"] = QStringLiteral(
                            "With slugs_only:true, also return `slug_titles`, "
                            "[{slug, headline}] in the same order, to find a "
                            "section by name without the full rows. Default "
                            "false.");
                        props["with_titles"] = p;
                    }
                    {   // ANTS-4119 / ANTS-4993 — mode:"sources" grouping.
                        QJsonObject p;
                        p["type"] = "string";
                        p["enum"] = QJsonArray{QStringLiteral("stem"), QStringLiteral("exact")};
                        p["description"] = QStringLiteral(
                            "mode:\"sources\" only. mode:\"sources\" lists the "
                            "`Source:` values with active_count, shipped_count and "
                            "total_count each, busiest first, so you can pick a "
                            "`source` prefix instead of guessing one. \"stem\" "
                            "(default) groups a value with its first date and "
                            "everything after it removed; \"exact\" keeps each "
                            "value. Counts the list `status`, `kind`, `source` and "
                            "`query` select; capped at `limit` (default 200) with "
                            "distinct_count and truncated. Refuses section, id and "
                            "ids.");
                        props["source_group"] = p;
                    }
                    {   // ANTS-5516 — mode:"ledger"'s two arguments.
                        QJsonObject p;
                        p["type"] = "integer";
                        p["minimum"] = 1;
                        p["description"] = QStringLiteral(
                            "mode:\"ledger\" only. An in-progress item untouched "
                            "this many days is stale. Default 14.");
                        props["stale_days"] = p;
                        QJsonObject r;
                        r["type"] = "string";
                        r["description"] = QStringLiteral(
                            "mode:\"ledger\" only. Git range whose commits are "
                            "checked for a roadmap id. Default: newest release "
                            "tag..HEAD.");
                        props["range"] = r;
                    }
                    {   // ANTS-4462 — opt-in file-vs-store staleness check.
                        QJsonObject p;
                        p["type"]    = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "Optional (ANTS-4462). Answer \"is ROADMAP.md in "
                            "sync with the store?\" by rendering the store and "
                            "comparing it against the live file — the same "
                            "render and the same comparison roadmap_log runs "
                            "before it overwrites, so the two surfaces can "
                            "never disagree. Adds `file_in_sync`, plus "
                            "`drift_lines` / `drift_restyled` / `drift_lost` / "
                            "`drift_lost_text` on the drifted arm only; "
                            "ANTS-5382 adds `drift_sample` ({file, render} "
                            "rows) and `drift_header_only`. ANTS-5381 adds "
                            "`drift_cause`: which side moved since the last "
                            "publish (file, store, file_and_store, renderer, "
                            "unknown); re-render on renderer or store, "
                            "re-migrate only on file. "
                            "`sync_checked:false` means nobody looked — not "
                            "store-backed, or the render failed — and is NOT a "
                            "clean bill of health. ANTS-4730 — it is emitted "
                            "on EVERY arm, so absence means only that "
                            "check_sync was not requested. This is the "
                            "two-directional "
                            "answer `file_ahead_of_store` cannot give: that "
                            "flag fires only on an ID the store has never "
                            "seen, so a hand status flip or a body edit moves "
                            "nothing and reads as healthy. OPT-IN and never "
                            "cached: one render of a 2,267-item store measures "
                            "~204 ms, more than this verb's entire 100 ms "
                            "bullet-cache TTL, so it cannot ride every query "
                            "— and a cached answer to a question about RIGHT "
                            "NOW would be worse than no answer. Ask once at "
                            "orientation, not per call. ANTS-4818 — "
                            "answered on the LIST path, on mode:\"report\" and "
                            "(ANTS-7184) on mode:\"ledger\", "
                            "which is where a project-level question about the "
                            "file is most naturally asked. Under scope:\"all\" "
                            "it reports checked:false, because the question is "
                            "about ONE file and that scope spans every "
                            "registered project.");
                        props["check_sync"] = p;
                    }
                    props["encoding"] = makeEncodingProp();      // ANTS-2090
                    props["offload"] = makeOffloadProp();        // ANTS-8011
                    schema["properties"] = props;
                    roadmapTool["inputSchema"] = schema;
                }
                tools.append(roadmapTool);

                appendToolSchemasRoadmapLog(tools);
                // ANTS-3855 — roadmap_migrate: load one project's markdown
                // roadmap into the roadmap store. The only production entry
                // point into the migration engine (read half ANTS-3757, load
                // half ANTS-3765), so Required-contract gated like the other
                // whole-project write verbs.
                {
                    QJsonObject t;
                    t["name"] = "roadmap_migrate";
                    t["description"] = QStringLiteral(
                        "Load ONE project's markdown roadmap (ROADMAP.md + "
                        "docs/roadmap/ archives) into the machine-global roadmap store, "
                        "resolved from caller_cwd. dry_run:true plans, reports counts "
                        "and rolls back (it still opens the store). It never writes "
                        "ROADMAP.md. Read store_backed, updated_items[] and "
                        "notes_summary before acting on counts. A missing item is "
                        "kept on a store-served project (absent_kept), else "
                        "DELETED. op:\"deregister\" removes "
                        "a project's roadmap and keeps its mailbox (confirm:true "
                        "while its root exists). Refusals: tool_info lists "
                        "them all. caller_cwd Required.");
                    t["detail"] = QStringLiteral(
                        "ANTS-4617 — op:\"deregister\" is the INVERSE and the "
                        "catalogue had none: migrating a scratch copy to test "
                        "something destructive in isolation is the careful "
                        "instinct, and it left a permanent row that "
                        "roadmap_query mode:\"report\" scope:\"all\" sums into "
                        "machine-wide figures forever. Keyed by caller_cwd's "
                        "root, or by `export_slug` when the files are already "
                        "gone. It REFUSES `confirm_required` while the root "
                        "still exists on disk, because the store is primary and "
                        "ROADMAP.md is its render — the rows are the only copy "
                        "of the history, relationships and citations the file "
                        "does not carry. Pass `confirm:true` to override; an "
                        "absent root needs no ceremony. `dry_run:true` reports "
                        "what would go WITHOUT deleting it. The delete is one "
                        "transaction in foreign-key order and rolls back whole "
                        "on any failure. ANTS-5366 — the project row and its "
                        "mail are KEPT, marked deregistered: mail still reaches "
                        "it, its export_slug stays taken, its id is never "
                        "reused, and migrating its root again revives it. "
                        "Distinct "
                        "from ANTS-4600's `transient_root` guard, which stops a "
                        "scratchpad under the system temp dir being registered "
                        "at all. "
                        "Load ONE project's markdown roadmap (ROADMAP.md + any "
                        "rotated archives under docs/roadmap/) into the roadmap "
                        "store, resolved from caller_cwd. One project per call. "
                        "`dry_run:true` plans every write, reports the counts and "
                        "rolls back — note it still OPENS the store, and creates "
                        "an EMPTY schema if none exists, because its counts are a "
                        "diff against existing rows. Optional project_name / "
                        "export_slug default from caller_cwd's leaf directory "
                        "(export_slug slugified); a supplied export_slug is "
                        "validated verbatim, never rewritten, and must match "
                        "[a-z0-9][a-z0-9-]*. Re-running over an unchanged project "
                        "is idempotent in INTENT — but parse(render(x)) is not "
                        "yet identity (ANTS-4507), so `items_updated` can count "
                        "a stored column that disagrees with its own body text "
                        "rather than drift in the file. Read `updated_items[]` "
                        "before acting on a non-zero count: each entry's "
                        "`values[]` gives every column's stored `from` and "
                        "planned `to` text around the first difference "
                        "(`diff_at`). Re-running "
                        "with a different name or slug "
                        "is refused rather than silently applied. ANTS-4482 — it "
                        "NEVER writes ROADMAP.md, it only reads: the file is "
                        "first re-rendered by the next roadmap_log write, so a "
                        "byte-identical file and a clean `git status` right after "
                        "a migration are EXPECTED and are not a sign it did not "
                        "run (query the store to confirm). ANTS-4490 — and only "
                        "an `ants-v1` roadmap is SERVED from the store "
                        "afterwards: a github-task-list or pass-headings project "
                        "migrates ok:true and roadmap_query keeps answering "
                        "source:\"markdown\". Both facts are now FIELDS a caller "
                        "can branch on rather than prose it must read: "
                        "`store_backed` (will roadmap_query serve this project "
                        "from the store afterwards — the source-dialect answer, "
                        "unchanged by dry_run) and `markdown_rewritten` (always "
                        "false). ANTS-4479 — `updated_items:[{id,fields,values}]` names "
                        "WHICH items `items_updated` counted and which columns "
                        "moved, so a dry run is a reviewable plan rather than a "
                        "bare count; capped at 200 with `updated_items_truncated`, "
                        "and `items_updated` stays the true total. ANTS-4490 — "
                        "`sections_unchanged` accompanies `sections_written`, so "
                        "`0 written` reads as an idempotent re-run rather than as "
                        "a dead counter. ANTS-7315 — `elements_unchanged` "
                        "does the same for `elements_written`: a section whose "
                        "stored rows already match the plan is not rewritten. "
                        "ANTS-4694 — the non-item content carried (prose, older-dialect "
                        "bullets, tables and legends) all become `narration` / "
                        "`table` elements under the section they sat in. The "
                        "item count is therefore NOT a coverage figure, and on "
                        "a prose-heavy roadmap it is small by construction — a "
                        "`coverage_hint` says so on the arm where that could "
                        "mislead (more elements than items). Nothing is "
                        "dropped: the line partition is total and tested as "
                        "one, so every non-blank source line lands in exactly "
                        "one item, element, section or legend. ANTS-4478 — "
                        "`project_id` is the real id "
                        "whenever a row for this root already exists, on the dry "
                        "path too; 0 means only that the root is not registered "
                        "yet, so `project_id > 0` on a preview reads as \"already "
                        "migrated\". ANTS-4559 — `notes[]`'s row bound is a "
                        "DEFAULT of 200 and `max_notes` moves it (clamped to "
                        "[1, 2000]; the envelope echoes the EFFECTIVE value). "
                        "`notes_summary` maps each note `code` to its total "
                        "count over ALL notes, tallied before the cap and "
                        "never truncated, so a caller holding a truncated "
                        "array can still name the population it did not "
                        "receive — `notes_count` is one scalar over every code "
                        "and cannot. Repetition collapses below the cap, so "
                        "what overflows it is a code whose `detail` is unique "
                        "per occurrence: `quarantined_id` carries the id "
                        "token. ANTS-4656 — a `field_conflict` note names the "
                        "item in `id` and only the column in `detail`, so one "
                        "column's conflicts collapse into one row carrying up "
                        "to three `sample_ids`; a merged row of line-less "
                        "notes omits `sample_lines`. ANTS-5394 — on a pass-headings source, a "
                        "`####` block with a Status line and no `Pass N.M` id "
                        "is prose, not an item; `unparsed_headings[]` names "
                        "each (heading, line, status_line) at the top level "
                        "when there is one; `unparsed_headings_count` is on "
                        "every reply, 0 included. The store is machine-global "
                        "(~/.local/share/ants-terminal/roadmap.sqlite), not "
                        "per-project. Refusals: "
                        "no_project, no_roadmap, case_ambiguous, not_utf8, io_error, "
                        "too_large (sources over 32 MiB), format_mismatch, bad_args, "
                        "slug_collision, store_failed, migrate_failed, "
                        "mass_deletion, confirm_required, transient_root, "
                        "bad_mode, missing_field, not_found, roadmap_busy, "
                        "roadmap_exists, backup_failed, write_failed. caller_cwd "
                        "Required.");
                    // ANTS-1453 — selection_hint: one sentence on WHEN to
                    // reach for this verb. Tested: at most 240 chars
                    // (McpSelectionHint HINT-3) and it opens with "Use "
                    // (McpOrientation_Inv7.SelectionHintFormat).
                    // ANTS-4480 — say that re-running is the routine drift
                    // repair, or a session reads the verb as one-shot.
                    t["selection_hint"] = QStringLiteral(
                        "Use it once to move a project onto the roadmap store, "
                        "and again to reconcile real drift. dry_run:true first: "
                        "items_updated may be a re-parse artefact, not drift "
                        "(ANTS-4507), so read updated_items[] before acting. "
                        "Never writes ROADMAP.md.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Your $PWD. REQUIRED — the project root to migrate.");
                        props["caller_cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Optional display name stored as project.name. "
                            "Defaults to caller_cwd's leaf directory verbatim. "
                            "Must be non-empty after trimming.");
                        props["project_name"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Optional export key stored as project.export_slug "
                            "(UNIQUE across the store). Defaults to the "
                            "slugified leaf directory (Ants_Terminal → "
                            "ants-terminal). A SUPPLIED value is validated "
                            "verbatim and never slugified for you: it must start "
                            "with [a-z0-9] and contain only [a-z0-9-], else "
                            "bad_args.");
                        props["export_slug"] = p;
                    }
                    // ANTS-4621 — declared because the HANDLER READS THEM.
                    // ANTS-4617 shipped both documented in the description and
                    // in neither the properties nor the enum, and this schema
                    // sets additionalProperties:false — so a strictly
                    // validating client refuses the call before the handler is
                    // reached, and on a permissive one the dispatcher refuses
                    // an argument inputSchema.properties does not declare
                    // (ANTS-4659).
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        QJsonArray e;
                        e.append(QStringLiteral("migrate"));
                        e.append(QStringLiteral("deregister"));
                        e.append(QStringLiteral("init"));
                        e.append(QStringLiteral("reroot"));   // ANTS-3857
                        e.append(QStringLiteral("rename"));   // ANTS-7886
                        p["enum"] = e;
                        p["description"] = QStringLiteral(
                            "Verb mode. Default \"migrate\" (omit it) — load "
                            "this project's markdown roadmap into the store. "
                            "\"deregister\" (ANTS-4617) is the INVERSE: it "
                            "DELETES the project's roadmap rows (the project "
                            "row and its mail are KEPT, marked deregistered), "
                            "keyed by caller_cwd's root or by "
                            "`export_slug` when the files are already gone. "
                            "It refuses `confirm_required` while the root "
                            "still exists on disk — pass `confirm:true` to "
                            "override. Preview it with `dry_run:true`, which "
                            "reports the per-table counts and deletes "
                            "nothing. \"init\" (ANTS-4740) is the BOOTSTRAP, "
                            "for a project with no roadmap at all: it writes a "
                            "conforming ants-v1 skeleton carrying one "
                            "`## Backlog` section, migrates it and renders it "
                            "(ANTS-5671), so "
                            "registration takes the same path a migrated "
                            "project takes. Add a release block with "
                            "roadmap_log op:\"create_section\" before the "
                            "first append: Backlog is never selected for "
                            "work. Until it existed, both routes into "
                            "the store required a parseable file to already "
                            "exist, so a greenfield project had to hand-author "
                            "one — and a mis-cased trailer label there is "
                            "silently invisible, so the bootstrap file could "
                            "migrate cleanly while dropping fields. Refuses "
                            "`roadmap_exists` when there is already one, since "
                            "that project wants the plain migrate. The id "
                            "prefix is stored nowhere: pass `id_prefix` on the "
                            "first roadmap_log op:\"append\" to pin it, or it "
                            "is derived from the directory name. Preview with "
                            "`dry_run:true`, which returns the skeleton and "
                            "writes nothing. \"reroot\" (ANTS-3857) points "
                            "the project `export_slug` names at caller_cwd's "
                            "root, after its tree moved; nothing else changes. "
                            "It refuses `confirm_required` while the old root "
                            "still exists (a copy, not a move) and `bad_args` "
                            "when another project holds the new root; "
                            "`dry_run:true` previews. \"rename\" (ANTS-7886) "
                            "gives caller_cwd's project the `export_slug` and/or "
                            "`project_name` passed; mail and roadmap rows stay. "
                            "A slug another project holds refuses "
                            "`slug_collision`.");
                        props["op"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["description"] = QStringLiteral(
                            "op:\"deregister\" and op:\"reroot\" only. Clears "
                            "the `confirm_required` refusal raised when the "
                            "project root (for reroot, the OLD root) still "
                            "EXISTS on disk: the store is primary and "
                            "ROADMAP.md is its render, so the rows are the "
                            "only copy of that project's history, "
                            "relationships and citations. An absent root needs "
                            "no confirmation. Ignored by the migrate op.");
                        props["confirm"] = p;
                    }
                    {
                        // ANTS-4559 — the escape hatch for a corpus whose note
                        // groups exceed the default. Declared here as well as
                        // read by the handler for ANTS-4621's reason: this
                        // schema sets additionalProperties:false, so an
                        // undeclared argument is a refusal on a strict client
                        // and on a permissive one (ANTS-4659).
                        QJsonObject p;
                        p["type"] = "integer";
                        p["minimum"] = 1;
                        p["maximum"] = 2000;
                        p["description"] = QStringLiteral(
                            "Row bound for `notes[]`. Default 200, clamped to "
                            "[1, 2000]; the envelope echoes the EFFECTIVE "
                            "value after the clamp, so a caller passing 5000 "
                            "learns it received 2000. Raise it when "
                            "`notes_truncated` is true and `notes_summary` "
                            "names a population you need: repetition is "
                            "collapsed before this cap, so what overflows it "
                            "is a code whose `detail` is unique per "
                            "occurrence — `quarantined_id` carries the id "
                            "token, and no two of those ever merge. Measured "
                            "on one project: 442 groups against the default, "
                            "of which 438 were quarantined ids at count 1, so "
                            "242 ids were dropped and named nowhere. At the "
                            "ceiling the reply is large enough to be offloaded "
                            "and read back with read_spill, which is expected "
                            "rather than a failure.");
                        props["max_notes"] = p;
                    }
                    {   // ANTS-4992 — scope the report to named ids.
                        QJsonObject p;
                        p["type"] = "array";
                        p["items"] = QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}};
                        p["description"] = QStringLiteral(
                            "Report only these ids in updated_items[] "
                            "(case-insensitive), so one item's answer is "
                            "reachable past the 200 cap. The migration still "
                            "runs whole and items_updated stays the full count. "
                            "Echoes only_ids and only_ids_not_updated, the ids "
                            "that do not move. Pair with dry_run:true to ask "
                            "\"does this item still change?\".");
                        props["only_ids"] = p;
                    }
                    // ANTS-4499 — the pre-migration snapshot. Declared for the
                    // reason the ANTS-4429 note below gives: this schema sets
                    // additionalProperties:false, so an undeclared argument
                    // never reaches the handler at all.
                    {
                        QJsonObject p;
                        p["type"] = QStringLiteral("boolean");
                        p["description"] = QStringLiteral(
                            "Snapshot the machine-global store before "
                            "migrating (default true). A FAILED snapshot "
                            "refuses the call `backup_failed` and migrates "
                            "nothing: this verb rewrites rows in a store every "
                            "project on the machine shares, with no undo. Pass "
                            "false to migrate without one. A dry run never "
                            "snapshots -- it commits nothing to protect. The "
                            "copy uses SQLite's own VACUUM INTO, so it is safe "
                            "while a live Ants holds a connection; a plain "
                            "`cp` of the .sqlite is NOT, because the store "
                            "runs in WAL and the copy silently loses the most "
                            "recent writes.");
                        props["backup"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = QStringLiteral("string");
                        p["description"] = QStringLiteral(
                            "Where that snapshot goes; a failure refuses. "
                            "Omitted: `pre-migrate.sqlite` in the folder "
                            "config key claude.roadmap_snapshot_dir names, "
                            "else the weekly snapshot's recorded folder, else "
                            "beside the store (ANTS-5247). A named folder must "
                            "exist; one that fails falls back beside the store "
                            "and says so in `backup_fallback`. "
                            "`backup_path_source` names which. It is "
                            "ROLLING -- each run overwrites it -- so name your "
                            "own path to keep a particular one. An existing "
                            "file there that is not a roadmap store copy is "
                            "never replaced: the call refuses `backup_failed` "
                            "naming it. NOT validated "
                            "against the project root, because the store is "
                            "machine-global and its backup belongs beside it "
                            "or on another drive. Deliberately not named "
                            "`roadmap-*.sqlite`: that glob is what "
                            "tools/roadmap-store-backup.sh prunes to its KEEP "
                            "limit, so a matching name would quietly cost the "
                            "weekly rotation one snapshot. The envelope echoes "
                            "the resolved path as `backup_path`.");
                        props["backup_to"] = p;
                    }
                    {
                        // ANTS-5287 — an item removed from the roadmap file is
                        // deleted on migrate; a large deletion needs this.
                        QJsonObject p;
                        p["type"] = QStringLiteral("boolean");
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "Once the store serves a project, an item missing "
                            "from the roadmap file is kept (`absent_kept: "
                            "true`) unless this is true; then every unreferenced "
                            "one is DELETED (its history too; the snapshot is "
                            "the undo) and reported in `items_deleted` / "
                            "`deleted_ids`. On a project the store does not "
                            "serve, missing items are deleted, and a run "
                            "deleting more than a quarter of the items refuses "
                            "`mass_deletion` unless this is true.");
                        props["accept_deletions"] = p;
                    }
                    props["dry_run"] = makeDryRunProp();
                    // ANTS-4429 — declared for the same reason ANTS-4621
                    // declared `op` and `confirm`: this schema sets
                    // additionalProperties:false, so an undeclared argument is
                    // refused by a strict client before the dispatcher is
                    // reached, and on a permissive one the dispatcher refuses
                    // it (ANTS-4659).
                    // Consumed by the dispatcher rather than the handler, so
                    // they narrow the report and never the migration.
                    props["fields"]  = makeFieldsProp();         // ANTS-1720
                    props["compact"] = makeCompactProp();        // ANTS-2091
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
                // ANTS-4622 — session_message: the cross-session mailbox.
                // Every property below is declared because the HANDLER READS
                // IT (INV-7). ANTS-4621 is why that is an invariant: this
                // schema sets additionalProperties:false, so an undeclared
                // argument is refused by a strict client before the handler
                // runs, and on the permissive path the dispatcher refuses it
                // against these same properties (ANTS-4659).
                {
                    QJsonObject t;
                    t["name"] = "session_message";
                    t["selection_hint"] = QStringLiteral(
                        "Use to leave a message for another project's next "
                        "Claude session, read your own inbox, or ack mail "
                        "you have read. Addressed by project export_slug, "
                        "not by session. Ends in a receipt, not a roadmap "
                        "id.");
                    t["description"] = QStringLiteral(
                        "Leave mail for another project and see when it is read. "
                        "Addressed by export_slug, never to a session. op:\"send\" (needs `to` + "
                        "`body`; to:\"*\" reaches every registered project, a list "
                        "each named one; both return sent[] and refused[]), op:\"inbox\" (default: your unacked mail, newest "
                        "first; include_body adds long bodies), op:\"outbox\" (mail you sent), op:\"ack\" (needs "
                        "`message_id`; idempotent), op:\"snooze\" (also needs "
                        "`days`), op:\"projects\" (every "
                        "registered slug, root and github_repo), op:\"unread\" (needs "
                        "`folders`: each one's unread count). `acked_at` "
                        "marks mail as read. Refusals: no_project (run "
                        "roadmap_migrate first), unknown_project, inbox_full, "
                        "not_found. Distinct from the *_Ants_MCP_Feedback.md corpus, "
                        "which files work.");
                    t["detail"] = QStringLiteral(
                        "ANTS-4622 — leave a message for whoever picks up "
                        "another project next, and see when it has been read. "
                        "Addressed to a PROJECT by its export_slug, never to a "
                        "session: a session is its shell PID, which is "
                        "ephemeral and OS-reused, so mail addressed to one is "
                        "undeliverable the moment that session ends. "
                        "op:\"send\" (needs `to` + `body`), op:\"inbox\" (the "
                        "default — YOUR unacked mail, newest first) and "
                        "op:\"ack\" (needs `message_id`; idempotent, and the "
                        "FIRST ack is the fact). op:\"outbox\" (ANTS-5255) lists "
                        "the mail you sent, newest first, optionally for one "
                        "`to`, with a body preview; no `acked_at` means not acked "
                        "yet, and acked mail disappears when it is pruned. "
                        "op:\"projects\" (ANTS-6720) lists every registered "
                        "project's export_slug, name, root and, for a GitHub "
                        "origin, github_repo (owner/name), plus github_repos "
                        "(ANTS-6726: every GitHub remote, origin first, so a "
                        "fork matches too), so a caller outside "
                        "Claude can find the slug for a repo. "
                        "op:\"unread\" (ANTS-8149) takes `folders`, up to 200 "
                        "project folders, and answers inboxes[] in their order: "
                        "folder, unacked_count and, with mail waiting, the "
                        "newest message_id and its from; a folder that is missing "
                        "or in no project carries code `no_project`. It marks "
                        "nothing, and the caller's own project need not be "
                        "registered. `dedupe:true` on "
                        "a send answers with the id of your identical unacked "
                        "message to that project instead of writing a second; "
                        "once that one is acked, the same body sends again. "
                        "`days` (ANTS-6758) on a send makes the message lapse: "
                        "unread by then, it leaves the inbox and every count. "
                        "op:\"snooze\" puts one of your messages aside for "
                        "`days`, stays unacked, and never lapses after that; "
                        "days:0 brings it back. inbox reports `snoozed_count` "
                        "when there is any, and include_acked lists snoozed and "
                        "lapsed mail too. "
                        "Confirmation is two states in "
                        "one nullable column: an entry carrying `acked_at` has "
                        "been read. Every op but unread needs the CALLING project "
                        "registered in the roadmap store, else `no_project` — "
                        "run roadmap_migrate first. An unresolvable `to` "
                        "refuses `unknown_project` rather than accepting mail "
                        "that could never be delivered, with `candidates[]` "
                        "naming the nearest registered slugs; a recipient already "
                        "holding 500 unacked messages refuses `inbox_full` "
                        "rather than dropping the oldest, because a silently "
                        "dropped message is indistinguishable from one never "
                        "sent. `ack` on a message addressed to another project "
                        "answers `not_found`, the same code an absent id gets, "
                        "so a probe cannot learn that an id exists. Acked mail "
                        "is pruned 30 days after `acked_at`, opportunistically "
                        "on ops that already write; UNACKED mail with no "
                        "`days` is never auto-pruned at any age, because an old unread message "
                        "means nobody has picked that project up, which is "
                        "exactly when it still matters. DISTINCT from the "
                        "*_Ants_MCP_Feedback.md corpus and does not replace "
                        "it: that channel asks for work to be FILED and ends "
                        "in a roadmap id, this one asks for a person to KNOW "
                        "something and ends in an ack.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Your $PWD. REQUIRED — resolves WHICH project's "
                            "mailbox this is; op:\"unread\" names folders instead.");
                        props["caller_cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        QJsonArray e;
                        e.append(QStringLiteral("send"));
                        e.append(QStringLiteral("inbox"));
                        e.append(QStringLiteral("outbox"));
                        e.append(QStringLiteral("ack"));
                        e.append(QStringLiteral("snooze"));
                        e.append(QStringLiteral("projects"));
                        e.append(QStringLiteral("unread"));
                        p["enum"] = e;
                        p["description"] = QStringLiteral(
                            "Default \"inbox\". \"outbox\": mail you sent. \"send\" "
                            "needs `to`, `body`; \"ack\", \"snooze\": "
                            "`message_id`. \"unread\": `folders`.");
                        props["op"] = p;
                    }
                    {
                        // ANTS-8149 — read by op:"unread".
                        QJsonObject p;
                        p["type"] = "array";
                        p["items"] = QJsonObject{{"type", "string"}};
                        p["description"] = QStringLiteral(
                            "op:\"unread\" — absolute project folders, 1 to 200, "
                            "whose unread mail to count.");
                        props["folders"] = p;
                    }
                    {
                        // ANTS-6758 — read by op:"send" and op:"snooze".
                        QJsonObject p;
                        p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "send: unread mail lapses after this many days "
                            "(1-365; default never). snooze: hide it this long "
                            "(0-365; 0 = show now).");
                        props["days"] = p;
                    }
                    {
                        // ANTS-6720 — read only by op:"send" to one slug.
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "op:\"send\" — send nothing while your identical "
                            "unacked message to `to` exists; reply with its id "
                            "and deduplicated:true.");
                        props["dedupe"] = p;
                    }
                    {
                        QJsonObject p;
                        // ANTS-5700 — one slug, or a list of them.
                        {
                            QJsonObject one;
                            one["type"] = "string";
                            QJsonObject many;
                            many["type"]     = "array";
                            many["items"]    = one;
                            many["minItems"] = 1;
                            QJsonObject toProp;
                            toProp["anyOf"] = QJsonArray{one, many};
                            p = toProp;
                        }
                        p["description"] = QStringLiteral(
                            "op:\"send\" — the recipient project's "
                            "export_slug (e.g. \"vestige\"). Resolved against "
                            "the store; an unregistered slug refuses "
                            "`unknown_project`. Self-addressed mail is allowed "
                            "on purpose: it is the note for the next session on "
                            "THIS project. \"*\" sends one copy to every "
                            "registered project but yours (ANTS-5741). A list "
                            "of slugs sends one copy to each (ANTS-5700). "
                            "op:\"outbox\" — optional: only mail to this slug.");
                        props["to"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"send\" — the message. Non-empty, and at most "
                            "4096 BYTES. The cap is byte-valued, not "
                            "character-valued: SQLite's length() counts "
                            "characters on a TEXT value, so a character cap "
                            "would admit up to four times as much UTF-8.");
                        props["body"] = p;
                    }
                    {
                        // ANTS-7825 — inbox rows show a subject, so send takes one.
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"send\" — optional one-line subject, sent as the "
                            "body's first line; the inbox shows it as the row's "
                            "subject. Counts toward the body's 4096 bytes.");
                        props["subject"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"send\" — optional free-text provenance for "
                            "the sending session. At most 128 bytes. NOTHING "
                            "routes on it; it is there so a reader can tell who "
                            "was working, not so anything can address a reply.");
                        props["from_session"] = p;
                    }
                    {
                        // ANTS-5741 — read only on a `to:"*"` broadcast.
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "to:\"*\" only — also send a copy to your own "
                            "project. Default false.");
                        props["include_self"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "integer";
                        p["description"] = QStringLiteral(
                            "op:\"ack\", \"snooze\" — the message to mark. "
                            "op:\"inbox\" — return just this message, acked "
                            "or not.");
                        props["message_id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "op:\"inbox\" — also return acked, snoozed and "
                            "lapsed mail. Default false, which is the useful view: "
                            "what still needs reading.");
                        props["include_acked"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "op:\"inbox\" — return every body. Default false: a "
                            "longer message shows `subject` and `body_bytes`.");
                        props["include_body"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "integer";
                        p["default"] = 20;
                        p["description"] = QStringLiteral(
                            "op:\"inbox\" or \"outbox\" — cap on `messages[]`, at most 200; "
                            "0 or less asks for 200. `unacked_count` is the TRUE "
                            "total either way, so a capped page still reports "
                            "how much is waiting.");
                        props["limit"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "integer";
                        p["default"] = 0;
                        p["description"] = QStringLiteral(
                            "op:\"inbox\" or \"outbox\" — 0-based offset into the result, for "
                            "paging past `limit`.");
                        props["offset"] = p;
                    }
                    props["dry_run"] = makeDryRunProp();
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
                // ANTS-4908 — colony: which worker session holds which queued
                // roadmap item.
                {
                    QJsonObject t;
                    t["name"] = "colony";
                    t["selection_hint"] = QStringLiteral(
                        "Use when several Claude sessions work one project at once, "
                        "each in its own git worktree: queue roadmap items, claim "
                        "one, report it, and see who holds what.");
                    t["description"] = QStringLiteral(
                        "A work queue of roadmap items for parallel sessions. The "
                        "orchestrator, in the main checkout: op:\"queue\" (id, lane), "
                        "\"release\" (id, reason), \"remove\" (id). A worker, in its own "
                        "git worktree: \"claim\" (id optional; empty:true means no "
                        "work is left), \"heartbeat\" (id), \"report\" (id, outcome, "
                        "summary, commit, changes), \"release\". Either: \"list\" (the "
                        "default). Refusals: claim_held, claim_lost (stop work), "
                        "not_queued, item_closed, not_a_worktree, worktree_write.");
                    t["detail"] = QStringLiteral(
                        "ANTS-4908 — a claim lives in the roadmap store, never in "
                        "ROADMAP.md, and does not change the item's status. The owner "
                        "is the worker's worktree root, taken from caller_cwd. A "
                        "repeated claim returns the task already held, with "
                        "resumed:true, so a lost reply is safe to retry. Heartbeat at "
                        "least every 15 minutes: an older claim lists as stale:true. "
                        "It is never handed on by itself; the orchestrator checks the "
                        "worker is gone, then releases it. A heartbeat within 60 s of "
                        "the last writes nothing (renewed:false). store_failed means "
                        "nothing changed: call again. Contract: "
                        "docs/specs/ANTS-4908-colony-work-queue.md.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Your $PWD. REQUIRED: names the project, and in a git worktree the worker.");
                        props["caller_cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["enum"] = QJsonArray{"list", "queue", "claim", "heartbeat",
                                               "report", "release", "remove"};
                        p["description"] = QStringLiteral("Default \"list\".");
                        props["op"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "The roadmap item. Optional on claim (takes the longest queued) and list (gives the whole record).");
                        props["id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "array";
                        p["items"] = QJsonObject{{"type", "string"}};
                        p["description"] = QStringLiteral(
                            "queue: the project-relative paths the task may change, 1 to "
                            "500; a trailing / covers a folder.");
                        props["lane"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["enum"] = QJsonArray{"done", "blocked", "failed"};
                        p["description"] = QStringLiteral("report: how the task ended.");
                        props["outcome"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "report: what was done, or what stopped it.");
                        props["summary"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "report: the branch's last commit. Required when done.");
                        props["commit"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "array";
                        p["items"] = QJsonObject{{"type", "object"}};
                        p["description"] = QStringLiteral(
                            "report: changes no compiler checks, [] for none; "
                            "{kind:name,old,new,language} or "
                            "{kind:behaviour,sites,reader,language:null}.");
                        props["changes"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "release: what the next worker must know.");
                        props["reason"] = p;
                    }
                    props["compact"] = makeCompactProp();
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
                // ANTS-4909 — colony_spawn: a tab running a worker session.
                {
                    QJsonObject t;
                    t["name"] = "colony_spawn";
                    t["selection_hint"] = QStringLiteral(
                        "Use as the orchestrator to start a second Claude session on "
                        "a task queued with colony, in the task's own git worktree.");
                    t["description"] = QStringLiteral(
                        "Opens a background terminal tab in a task's git worktree and "
                        "starts claude there with your prompt. For a task already "
                        "queued with colony op:\"queue\"; the worker claims it itself. "
                        "The user's tab and typing are left alone. Refusals: "
                        "worktree_busy, worker_limit, not_a_worktree, not_queued, "
                        "item_closed, unsupported_shell, worktree_write.");
                    t["detail"] = QStringLiteral(
                        "ANTS-4909 — returns {ok, id, cwd, index}. The worker runs under "
                        "the user's own Claude settings: no program, flag or "
                        "permission mode can be passed. The config key "
                        "colony_max_workers (default 2, 0 turns the verb off) caps the "
                        "worktrees of one project that hold a shell. shell_failed means "
                        "the tab opened with no shell. Contract: "
                        "docs/specs/ANTS-4909-colony-spawn.md.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Your $PWD, in the project's main checkout. REQUIRED.");
                        props["caller_cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral("The queued roadmap item.");
                        props["id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "The absolute root of the task's git worktree, already created.");
                        props["cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "What the worker is told: one line of plain ASCII, no backslash. Anything longer goes in a file it names.");
                        props["prompt"] = p;
                    }
                    props["compact"] = makeCompactProp();
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd", "id", "cwd", "prompt"});
                    tools.append(t);
                }
                // ANTS-6310 — know_how: how-to facts any project writes once
                // and any session finds. Every property below is read by
                // cmdKnowHow or KnowHowStore (ANTS-4621).
                {
                    QJsonObject t;
                    t["name"] = "know_how";
                    t["selection_hint"] = QStringLiteral(
                        "Use to look up, or record once, a lasting how-to fact about a "
                        "machine, tool or environment that helps more than one "
                        "project. Not for chat, status or one project's internals.");
                    t["description"] = QStringLiteral(
                        "A machine-global store of lasting how-to facts: how to reach a "
                        "machine, how to use a tool. op:\"find\" (default; `query` and/or "
                        "`tag`) returns snippets, op:\"get\" one topic's body, op:\"list\" "
                        "topics. op:\"add\", op:\"update\" and op:\"retire\" write, from a "
                        "registered project. op:\"purge\" permanently erases a topic or one "
                        "old version from the live file only: a backup, or a block the "
                        "disk's firmware remapped, is out of its reach. The secret check "
                        "catches known secret shapes only, so an entry says how to "
                        "authenticate, never the secret. Refusals: bad_args, missing_field, "
                        "no_project, io_error, not_found, topic_exists, conflict, "
                        "secret_detected, store_full.");
                    t["detail"] = QStringLiteral(
                        "ANTS-6310. Contract: docs/specs/ANTS-6310-know-how-store.md. "
                        "Belongs: how-to facts useful to more than one project. Not chat, "
                        "status or requests (session_message), not one project's internals, "
                        "and never a credential. find matches any token, so a sentence works, "
                        "and ranks a match in topic, title or tags above one in the body. "
                        "An entry not verified for over 90 days is flagged stale. update with "
                        "no field records that the entry was checked and is still true, and "
                        "it makes a retired entry active again. Pass the revision you read as "
                        "expected_revision, so a change someone made since refuses conflict. "
                        "Only purge and the 20-row history trim delete a row.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    const auto add = [&props](const char *name, const char *type, const char *text) {
                        QJsonObject p;
                        p["type"] = QString::fromLatin1(type);
                        p["description"] = QString::fromUtf8(text);
                        props[QString::fromLatin1(name)] = p;
                    };
                    add("caller_cwd", "string", "Your $PWD (required). A write records this project as the author.");
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        QJsonArray e;
                        e.append(QStringLiteral("find"));
                        e.append(QStringLiteral("get"));
                        e.append(QStringLiteral("list"));
                        e.append(QStringLiteral("add"));
                        e.append(QStringLiteral("update"));
                        e.append(QStringLiteral("retire"));
                        e.append(QStringLiteral("purge"));
                        p["enum"] = e;
                        p["description"] = QStringLiteral("Default find.");
                        props["op"] = p;
                    }
                    add("query", "string", "find: words or a sentence; any word may match.");
                    add("tag", "string", "find, list: keep entries holding this tag whole.");
                    add("limit", "integer", "find: default 5, max 20. list: default 50, max 200.");
                    add("offset", "integer", "list: 0-based start; a reply with more carries next_offset.");
                    add("topic", "string", "Slug, ^[a-z0-9-]+$, at most 64 bytes. Needed by all but find and list.");
                    add("history", "boolean", "get: also return the older versions.");
                    add("title", "string", "add, update: one line, at most 120 bytes.");
                    add("body", "string", "add, update: at most 16 KiB. How to authenticate, never the secret.");
                    {
                        QJsonObject item;
                        item["type"] = "string";
                        QJsonObject p;
                        p["type"] = "array";
                        p["items"] = item;
                        p["description"] = QStringLiteral(
                            "add, update: at most 8, each ^[a-z0-9-]+$, at most 32 bytes.");
                        props["tags"] = p;
                    }
                    add("expected_revision", "integer", "update: optional. purge: required. A stale value refuses conflict.");
                    add("revision", "integer", "purge: erase this old version; omit it to erase the topic and its history.");
                    add("reason", "string", "purge: required, at most 200 bytes. Kept in the purge log.");
                    props["dry_run"] = makeDryRunProp();
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
                // ANTS-5299 — run_trace: a review run records its trace-index
                // row. Every property below is read by cmdRunTrace (ANTS-4621).
                {
                    QJsonObject t;
                    t["name"] = "run_trace";
                    t["selection_hint"] = QStringLiteral(
                        "Use to mint a review run's id and write its trace-index "
                        "row, detail file and cost row instead of hand-editing "
                        "gate-log.md. start before dispatching, finish after.");
                    t["description"] = QStringLiteral(
                        "Record a review run in the project's trace index "
                        "(`gate_log`, default docs/reviews/gate-log.md) as "
                        "`| Run | Date | Subject | Lanes | Outcome |`. op:\"start\" "
                        "(needs `kind` G|C|V|E|F|R|A|L + `subject`) mints "
                        "<K>-<YYYYMMDD>-<4 hex> and writes nothing tracked. "
                        "op:\"finish\" (needs `id`, `lanes` — 0 is a value, never a "
                        "default — and `outcome`) writes docs/reviews/<id>.md, the "
                        "optional `cost` row, then the index row. op:\"get\" reads "
                        "either state. Refusals: missing_field, bad_args, "
                        "format_mismatch, already_recorded, coverage_required, "
                        "not_found, bad_path, file_busy. caller_cwd Required.");
                    t["detail"] = QStringLiteral(
                        "ANTS-5299 (with ANTS-5298's record half). Contract: "
                        "tests/features/run_trace/spec.md. The row format is the "
                        "v2 workflow's standards/documents.md § The header. "
                        "start parks a pending record in the user cache "
                        "(ants-terminal/run-trace/), outside the project, so a run "
                        "in flight dirties nothing git sees; it survives a "
                        "relaunch. It returns `env.CLAUDE_RUN_ID` for the caller to "
                        "export, because a verb cannot set the caller's shell. "
                        "finish writes the detail file, then the cost row, then "
                        "the index row LAST, since the row is what the gate-record "
                        "hook checks. A detail text with no Genre: line gets "
                        "`Genre: record` prepended; with no `detail`, an existing "
                        "<id>.md is accepted untouched and a missing one refuses "
                        "missing_field. An index whose table header is not the "
                        "fixed row refuses format_mismatch and is never rewritten. "
                        "`cost` needs `verified` (else coverage_required), `kind`, "
                        "`loop`, `executed`, `arm`, and `transcript` or "
                        "`session_id` — the transcript is NAMED, never guessed, "
                        "because two sessions in one project otherwise read each "
                        "other's usage. Usage counts each message.id once: the "
                        "harness writes one line per content block, each with the "
                        "whole message's usage. A cost with lanes 0 refuses: a "
                        "run that dispatched nobody records no cost. The root is "
                        "the nearest ancestor holding .git, where gate-record "
                        "looks. Every mutating op takes dry_run.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Your $PWD. REQUIRED — the project whose "
                        "trace index this is, on every op.");
                        props["caller_cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        QJsonArray e;
                        e.append(QStringLiteral("start"));
                        e.append(QStringLiteral("finish"));
                        e.append(QStringLiteral("get"));
                        p["enum"] = e;
                        p["description"] = QStringLiteral(
                            "start mints the id; finish writes the row; get reads "
                            "a run. No default.");
                        props["op"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        QJsonArray e;
                        for (const char *k : {"G", "C", "V", "E", "F", "R", "A", "L"})
                            e.append(QLatin1String(k));
                        p["enum"] = e;
                        p["description"] = QStringLiteral(
                            "op:\"start\" — the run kind: G gate, C code review, "
                            "V verify, E edit, F close-findings, R review-rules, "
                            "A adoption, L release.");
                        props["kind"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"start\" — what the run was against: a "
                        "path, a claim, a version. One line.");
                        props["subject"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"finish\" / op:\"get\" — the id start returned.");
                        props["id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "integer";
                        p["minimum"] = 0;
                        p["description"] = QStringLiteral(
                            "op:\"finish\" — how many lanes read the subject. "
                            "REQUIRED, never defaulted: 0 is what marks a self-read.");
                        props["lanes"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"finish\" — one line: what the run concluded.");
                        props["outcome"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"finish\" — markdown for <index dir>/<id>.md. "
                        "Omit when you already wrote that file.");
                        props["detail"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "object";
                        p["description"] = QStringLiteral(
                            "op:\"finish\" — append a docs/reviews/run-costs.tsv row: "
                            "{verified (REQUIRED), dismissed, loop, kind, executed "
                            "yes|no|partial, outcome complete|stopped-early|open, "
                            "arm live|draft}. agents = lanes. Needs transcript or "
                            "session_id.");
                        props["cost"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"finish\" with cost — absolute path of "
                        "YOUR session's .jsonl under ~/.claude/projects.");
                        props["transcript"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "op:\"finish\" with cost — your session id; "
                        "resolves to ~/.claude/projects/<cwd slug>/<id>.jsonl.");
                        props["session_id"] = p;
                    }
                    props["dry_run"] = makeDryRunProp();
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd", "op"});
                    tools.append(t);
                }
                // ANTS-4746 — session_returns. Every property below is read by
                // cmdSessionReturns.
                {
                    QJsonObject t;
                    t["name"] = "session_returns";
                    t["selection_hint"] = QStringLiteral(
                        "Use after compaction to recover your work with mode digest "
                        "or read helper agents' reports.");
                    t["description"] = QStringLiteral(
                        "Mode digest returns a session record in digest with the last "
                        "prompt and reply, open tasks, edits, failed commands, roadmap "
                        "ids, commits and interruption status. Otherwise list helper "
                        "returns or read one back. Without index: {index, label, "
                        "bytes, first_line} per return, oldest first. With index: "
                        "its text, at most max_bytes from offset; truncated and "
                        "next_offset page a long one. Reads the newest transcript "
                        "for caller_cwd (session_inferred; check "
                        "other_active_sessions) unless session_id names one. Takes "
                        "no path. Refusals: bad_args, not_found, no_project. "
                        "caller_cwd Required.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    const auto prop = [&props](const char *name, const char *type,
                                               const QString &description) {
                        props[QLatin1String(name)] = QJsonObject{
                            {"type", QLatin1String(type)}, {"description", description}};
                    };
                    prop("caller_cwd", "string",
                         QStringLiteral("Your $PWD (required); picks the transcript folder."));
                    prop("mode", "string",
                         QStringLiteral("Use digest for a work record of up to 2500 bytes. Omit to list or read helper returns."));
                    prop("session", "string",
                         QStringLiteral("Main session id in this project for digest mode. Defaults to the newest main session. Omit session_id when set."));
                    prop("index", "integer",
                         QStringLiteral("The return to read, from the list. Omit to list."));
                    prop("max_bytes", "integer",
                         QStringLiteral("Byte cap on text. Default 16000, at most 100000."));
                    prop("offset", "integer",
                         QStringLiteral("Byte to read from: a reply's next_offset."));
                    prop("session_id", "string",
                         QStringLiteral("Session id, or agent-<id> for helper returns only. Defaults to the newest session."));
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
                // ANTS-5698 — session_cost: a session's context rent, read from
                // its transcript. Every property below is read by cmdSessionCost
                // (ANTS-4621).
                {
                    QJsonObject t;
                    t["name"] = "session_cost";
                    t["selection_hint"] = QStringLiteral(
                        "Use to see what this session pays per request and what "
                        "holds its context, before deciding to /clear or start fresh.");
                    t["description"] = QStringLiteral(
                        "Report a Claude Code session's context rent from its "
                        "transcript: requests, context size at the first request, "
                        "now and at peak (tokens), token totals, estimated "
                        "cost_usd (null names unpriced models), the start-up "
                        "payload (system prompt and tool definitions, in bytes, "
                        "largest tools first) and the largest items the session "
                        "holds (tool results by tool, text blocks; bytes). Images "
                        "are counted, not sized. Also rent (bytes x requests held) "
                        "per tool, MCP server and hook. Without session_id it reads the "
                        "newest transcript for caller_cwd and says "
                        "session_inferred. session_id \"agent-<id>\" reads a helper "
                        "agent's transcript; \"self\" reads the newest session or "
                        "helper agent, the caller when it is the one writing "
                        "(also inferred). Refusals: bad_args, not_found, "
                        "no_project. caller_cwd Required.");
                    QJsonObject schema;
                    schema["type"] = "object";
                    QJsonObject props;
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Your $PWD (required); picks the transcript folder.");
                        props["caller_cwd"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "string";
                        p["description"] = QStringLiteral(
                            "Session to read: a transcript name, \"agent-<id>\" for a "
                            "helper agent, or \"self\". Default: the newest session.");
                        props["session_id"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "integer";
                        p["minimum"] = 1;
                        p["maximum"] = 50;
                        p["default"] = 8;
                        p["description"] = QStringLiteral("Cap on each list.");
                        props["top"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "Add the session's helper agents' summed requests, "
                            "token totals and rent (ANTS-6697).");
                        props["include_agents"] = p;
                    }
                    {
                        QJsonObject p;
                        p["type"] = "boolean";
                        p["default"] = false;
                        p["description"] = QStringLiteral(
                            "Add the helpers this helper agent started, and theirs; "
                            "for a session, all of them. Sums and a row each.");
                        props["include_descendants"] = p;
                    }
                    schema["properties"] = props;
                    setInputSchema(t, schema, {"caller_cwd"});
                    tools.append(t);
                }
}

void appendToolSchemasRequestSecret(QJsonArray &tools) {
    const auto str = [](const char *d) {
        return QJsonObject{{"type", "string"}, {"description", QString::fromUtf8(d)}};
    };
    QJsonObject t;
    t["name"] = "request_secret";
    t["selection_hint"] = QStringLiteral(
        "Use when a project needs an API key, password or token the user has. "
        "Never ask them to paste one into the chat.");
    t["description"] = QStringLiteral(
        "Opens a window in which the user types a secret value; it is saved as "
        "NAME=value in the project's .env file, which git is made to ignore first. "
        "You are told the name, never the value. Replies status saved, declined or "
        "waiting. Refusals: bad_args, bad_path, file_tracked, file_unusable, "
        "git_failed, prompt_unavailable, too_many_open.");
    t["detail"] = QStringLiteral(
        "ANTS-7223 — the call waits for the user up to five minutes, then "
        "replies status \"waiting\": the window stays open, and the same call "
        "again waits on for its answer. saved carries replaced and "
        "gitignore_added; declined carries last_error, the code of a save "
        "that failed (gitignore_failed, write_failed, or one of the refusals), "
        "and gitignore_added if that save left its line. "
        "Three windows at most. Load the file in the command that needs it: "
        "set -a; . ./.env; set +a. Contract: docs/specs/ANTS-7223-secret-box.md.");
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject{
        {"caller_cwd", str("Your $PWD, in the project that needs the value. REQUIRED.")},
        {"name", str("The variable's name, such as STRIPE_KEY: letters, digits and _.")},
        {"reason", str("What the value is for, in 1 to 300 characters. The user reads it in the window.")},
        {"file", str("The .env or .env.<name> file to save in, in a folder that exists. Default .env.")}};
    setInputSchema(t, schema, {"caller_cwd", "name", "reason"});
    tools.append(t);
}

void appendToolSchemasProcesses(QJsonArray &tools) {
    const auto arg = [](const char *type, const char *d) {
        return QJsonObject{{"type", type}, {"description", QString::fromUtf8(d)}};
    };
    QJsonObject t;
    t["name"] = "processes";
    t["selection_hint"] = QStringLiteral(
        "Use for 'address already in use', or to find and stop a server or "
        "background job left running.");
    t["description"] = QStringLiteral(
        "Lists what runs in this session's tab: each process with its command, age and "
        "listening TCP ports, and the project's cc-job jobs with state and log tail. "
        "port: who holds one port. op:\"stop\" ends one process this session started, "
        "and everything below it. Refusals: bad_args, bad_mode, not_found, process_protected.");
    t["detail"] = QStringLiteral(
        "ANTS-5172 — list replies tabs[] {root_pid, root, cwd, mine, processes[]} and "
        "jobs[]. root is \"shell\" for an Ants tab, else \"claude\". A process row "
        "carries pid, ppid, start, age_s, command, and where they apply ports, "
        "detached (it let go of its parent), protected (stop refuses it) and helper "
        "(a server Claude itself uses, such as an MCP server; leave it running). "
        "truncated: over 100 processes; jobs_truncated: older ended jobs may be left out. "
        "port replies in_use and holders[], from any tab or none. stop asks with "
        "SIGTERM, waits grace_ms, then ends the rest with SIGKILL; it replies "
        "ended[], killed[], still_running[] and not_permitted[]. It takes only what "
        "this Claude started, or one that has ended in the same tab; never what the "
        "user started, another Claude, or a tree holding one, an Ants terminal or a "
        "terminal window of its own. Stop a job "
        "with cc-job stop <name>. Contract: tests/features/session_processes/spec.md.");
    QJsonObject op = arg("string", "list (default) or stop.");
    op["enum"] = QJsonArray{"list", "stop"};
    QJsonObject schema;
    schema["type"] = "object";
    schema["properties"] = QJsonObject{
        {"caller_cwd", arg("string", "Your $PWD, in the project whose jobs to list. REQUIRED.")},
        {"op", op},
        {"all_tabs", arg("boolean", "list: every Ants tab, and the jobs of every project. Default false.")},
        {"port", arg("integer", "list: only who listens on this TCP port, wherever it runs.")},
        {"tail_lines", arg("integer", "list: last log lines per job, 0 to 50. Default 3.")},
        {"pid", arg("integer", "stop: the process to end, with everything below it.")},
        {"start", arg("integer", "stop: that row's start, so a reused pid is never hit.")},
        {"grace_ms", arg("integer", "stop: how long to wait before SIGKILL, 0 to 10000. Default 3000.")}};
    setInputSchema(t, schema, {"caller_cwd"});
    tools.append(t);
}

}  // namespace claudeintegrationdetail
